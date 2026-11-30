#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""コンテンツキット(AS-1)の取得。manifest.json の資産の生データを、PC ごとのキャッシュへ置く。

  python -I tools/content/fetch_kit.py                 # 足りないものだけ取る(2 回目は 0 件)
  python -I tools/content/fetch_kit.py --offline       # キャッシュだけで確かめる。足りなければ名前を並べて終了コード 2
  python -I tools/content/fetch_kit.py --only <id>,<id>

キャッシュ: %LOCALAPPDATA%\\UnoEngine\\content\\raw\\<source>\\<id>\\<ファイル名>   (UNO_CONTENT_RAW か --raw-dir で変えられる)
終了コード: 0 = 全部そろった / 1 = 失敗(CC0 でない・sha256 が合わない・通信) / 2 = --offline で足りないものがある

守ること:
  ・要求ごとに User-Agent: UnoEngine-ContentKit/1(個人の情報は入れない。Poly Haven の API の約束)
  ・ダウンロードの前に API のライセンスの欄を見る。欄があって CC0 でなければ捨てる。欄の無い出どころ
    (Poly Haven / ambientCG はアセットごとの欄を返さない)は、サイト全体が CC0 という方針(manifest の
    licenseEvidenceUrl)を根拠にする。manifest の url は出どころごとのホストに固定
  ・sha256 が manifest と合わなければ保存せずに失敗(キャッシュに残さない)
  ・並列は 2 本まで(API の負荷を上げない。Poly Haven API ToS 2.6)
  ・forge の fetch_cc0.py(ambientCG v2 の旧い流れ)には触らない
"""
import argparse
import json
import os
import re
import sys
import tempfile
import threading
import time
import urllib.parse
import urllib.request
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import kit_lib as K  # noqa: E402

MAX_PARALLEL = 2
POLYHAVEN_INFO = "https://api.polyhaven.com/info/%s"
AMBIENTCG_V3 = "https://ambientcg.com/api/v3/assets?id=%s&include=downloads,url"


def default_raw_root():
    env = os.environ.get("UNO_CONTENT_RAW")
    if env:
        return env
    base = os.environ.get("LOCALAPPDATA") or os.path.join(os.path.expanduser("~"), ".local", "share")
    return os.path.join(base, "UnoEngine", "content", "raw")


class FetchError(Exception):
    pass


class UrllibTransport:
    """本物の通信。すべての要求に User-Agent を付ける。"""

    def __init__(self, tries=3, timeout=120):
        self.tries = tries
        self.timeout = timeout

    def get(self, url):
        last = None
        for i in range(self.tries):
            try:
                req = urllib.request.Request(url, headers={"User-Agent": K.USER_AGENT})
                with urllib.request.urlopen(req, timeout=self.timeout) as r:
                    return r.read()
            except Exception as e:  # noqa: BLE001
                last = e
                time.sleep(1 + 2 * i)
        raise FetchError("通信に失敗: %s (%s)" % (url, last))


def raw_path(raw_root, rec):
    name = os.path.basename(urllib.parse.urlparse(rec["url"]).path) or rec["id"]
    q = urllib.parse.parse_qs(urllib.parse.urlparse(rec["url"]).query)
    if "file" in q:  # ambientCG の https://ambientcg.com/get?file=X.zip
        name = os.path.basename(q["file"][0])
    return os.path.join(raw_root, rec["source"], rec["id"], name)


def _norm_license(v):
    s = str(v).strip().lower().replace("_", "-").replace(" ", "-")
    return s in ("cc0", "cc0-1.0", "cc0-1", "cc0-1.0-universal", "cc-zero", "creative-commons-zero", "public-domain-cc0")


def api_license_field(info):
    """API の応答からアセットごとの license の値を探す。無ければ None。"""
    if not isinstance(info, dict):
        return None
    for k in ("license", "licence", "licenses", "licenseType"):
        if k in info and info[k] not in (None, "", []):
            return info[k]
    return None


def check_license(rec, transport):
    """ダウンロードの前に API のライセンスの欄を確かめる。CC0 でなければ FetchError。"""
    src = rec["source"]
    if src == "polyhaven":
        info = json.loads(transport.get(POLYHAVEN_INFO % urllib.parse.quote(rec["apiId"])).decode("utf-8"))
    elif src == "ambientcg":
        data = json.loads(transport.get(AMBIENTCG_V3 % urllib.parse.quote(rec["apiId"])).decode("utf-8"))
        found = [a for a in data.get("assets", []) if a.get("id", "").lower() == rec["apiId"].lower()]
        if not found:
            raise FetchError("%s: ambientCG の API にこの ID が無い" % rec["id"])
        info = found[0]
    elif src == "quaternius":
        info = None  # API なし。manifest の licenseEvidenceUrl と固定した sha256 が根拠
    else:
        raise FetchError("%s: source=%s は取得できない" % (rec["id"], src))
    val = api_license_field(info)
    if val is not None:
        vals = val if isinstance(val, list) else [val]
        if not all(_norm_license(v) for v in vals):
            raise FetchError("%s: API のライセンスが CC0 でない(%r)。捨てる" % (rec["id"], val))
    elif src not in K.SITE_WIDE_CC0 and src != "quaternius":
        raise FetchError("%s: ライセンスの根拠が無い" % rec["id"])
    return True


def _atomic_write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=".part-", dir=os.path.dirname(path))
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
        os.replace(tmp, path)
    finally:
        if os.path.exists(tmp):
            os.remove(tmp)


def cache_state(raw_root, rec):
    """('ok'|'missing'|'mismatch', path)"""
    p = raw_path(raw_root, rec)
    if not os.path.isfile(p):
        return "missing", p
    return ("ok" if K.sha256_file(p) == rec["sha256Raw"] else "mismatch"), p


def fetch_one(rec, raw_root, transport):
    """1 件を取る。戻り値は 'cached' か 'downloaded'。失敗は FetchError。"""
    state, path = cache_state(raw_root, rec)
    if state == "ok":
        return "cached"
    if state == "mismatch":
        os.remove(path)  # 壊れたキャッシュは捨てて取り直す
    check_license(rec, transport)
    data = transport.get(rec["url"])
    got = K.sha256_bytes(data)
    if got != rec["sha256Raw"]:
        raise FetchError("%s: sha256 が manifest と合わない(manifest %s…, 実際 %s…)。保存しない"
                         % (rec["id"], rec["sha256Raw"][:12], got[:12]))
    _atomic_write(path, data)
    return "downloaded"


def run(manifest_path=K.MANIFEST_PATH, raw_root=None, offline=False, only=None, transport=None, out=print):
    """戻り値: (終了コード, {'downloaded':[], 'cached':[], 'missing':[], 'failed':[]})"""
    raw_root = raw_root or default_raw_root()
    data, errs = K.load_manifest(manifest_path)
    res = {"downloaded": [], "cached": [], "missing": [], "failed": []}
    if errs:
        for e in errs:
            out("manifest: " + e)
        return 1, res
    recs = [r for r in K.manifest_records(data) if r["source"] != "self"]
    if only:
        want = {x.lower() for x in only}
        recs = [r for r in recs if r["id"].lower() in want]
        unknown = want - {r["id"].lower() for r in recs}
        if unknown:
            out("manifest に無い ID: " + ", ".join(sorted(unknown)))
            return 1, res
    transport = transport or UrllibTransport()

    if offline:
        for r in recs:
            state, _ = cache_state(raw_root, r)
            if state == "ok":
                res["cached"].append(r["id"])
            elif state == "mismatch":
                res["failed"].append(r["id"])
                out("sha256 が合わない(キャッシュが壊れている): %s" % r["id"])
            else:
                res["missing"].append(r["id"])
        if res["missing"]:
            out("オフライン: キャッシュに無い資産 %d 件: %s" % (len(res["missing"]), ", ".join(res["missing"])))
        out("cached=%d missing=%d failed=%d" % (len(res["cached"]), len(res["missing"]), len(res["failed"])))
        return (1 if res["failed"] else 2 if res["missing"] else 0), res

    lock = threading.Lock()

    def work(r):
        try:
            kind = fetch_one(r, raw_root, transport)
            with lock:
                res[kind].append(r["id"])
                out("%s: %s" % (kind, r["id"]))
        except FetchError as e:
            with lock:
                res["failed"].append(r["id"])
                out("失敗: %s" % e)

    with ThreadPoolExecutor(max_workers=MAX_PARALLEL) as ex:
        list(ex.map(work, recs))
    out("downloaded=%d cached=%d failed=%d" % (len(res["downloaded"]), len(res["cached"]), len(res["failed"])))
    return (1 if res["failed"] else 0), res


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--manifest", default=K.MANIFEST_PATH)
    ap.add_argument("--raw-dir", default=None)
    ap.add_argument("--offline", action="store_true", help="キャッシュだけで動く。足りなければ終了コード 2")
    ap.add_argument("--only", default=None, help="ID をカンマ区切りで")
    a = ap.parse_args(argv)
    only = [x for x in re.split(r"[,\s]+", a.only) if x] if a.only else None
    code, _ = run(a.manifest, a.raw_dir, a.offline, only)
    return code


if __name__ == "__main__":
    sys.exit(main())
