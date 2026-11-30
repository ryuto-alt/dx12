#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""コンテンツキット(AS-1)の仕上げ(W2 の範囲)と CREDITS.md の生成。

  python -I tools/content/cook_kit.py                 # キャッシュの生データを assets/engine/kit/<kind>/<id>/ へ置く
  python -I tools/content/cook_kit.py --credits       # manifest から CREDITS.md を作り直す
  python -I tools/content/cook_kit.py --credits --check   # CREDITS.md が manifest と合っているか(合わなければ終了コード 1)

W2 の範囲: HDRI(2K の .hdr)と PBR(2K の PNG)を置くだけ。BC7 などの圧縮は W3 の AS-2(texcook)、
モデル / アニメの書き出しは W3〜W4 の AS-4 / AS-6 で足す(下の COOKERS の口)。
cook の出力は .gitignore で除く(git には manifest、README、CREDITS、サムネイルだけ)。
"""
import argparse
import os
import shutil
import sys
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fetch_kit  # noqa: E402
import kit_lib as K  # noqa: E402

PBR_KEEP = ("Color", "NormalGL", "Roughness", "Metalness", "AmbientOcclusion", "Opacity", "Displacement")


class CookError(Exception):
    pass


def _write(dst, data):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    tmp = dst + ".part"
    with open(tmp, "wb") as f:
        f.write(data)
    os.replace(tmp, dst)


def cook_hdri(rec, raw, kit_dir):
    out = []
    for c in rec["cooked"]:
        dst = os.path.join(kit_dir, *c.split("/"))
        if not (os.path.isfile(dst) and K.sha256_file(dst) == rec["sha256Raw"]):
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copyfile(raw, dst)
        out.append(dst)
    return out


def cook_material(rec, raw, kit_dir):
    """ambientCG の 2K-PNG の zip から、必要な地図だけを取り出す(zip は kit に残さない)。"""
    out = []
    want = {c.split("/")[-1]: c for c in rec["cooked"]}
    with zipfile.ZipFile(raw) as z:
        for name in z.namelist():
            stem, ext = os.path.splitext(name)
            if ext.lower() != ".png" or stem.split("_")[-1] not in PBR_KEEP:
                continue
            base = os.path.basename(name)
            rel = want.get(base)
            if rel is None:
                continue
            dst = os.path.join(kit_dir, *rel.split("/"))
            _write(dst, z.read(name))
            out.append(dst)
    return out


def _not_yet(what):
    def f(rec, raw, kit_dir):
        raise CookError("%s: kind=%s の cook は W3 の AS-2 / AS-4 / AS-6 で足す(W2 では未対応)" % (rec["id"], rec["kind"]))
    f.__doc__ = what
    return f


COOKERS = {
    "hdri": cook_hdri,
    "material": cook_material,
    "decal": cook_material,
    "model": _not_yet("W3 の AS-4 / AS-6"),
    "anim": _not_yet("W3 の AS-6"),
    "flipbook": _not_yet("W3 の AS-2"),
    "sfx": _not_yet("W3 の AS-2"),
}


def cook(manifest_path=K.MANIFEST_PATH, raw_root=None, kit_dir=K.KIT_DIR, only=None, out=print):
    """戻り値: 終了コード(0 = 全部置けた / 1 = 失敗 / 2 = 生データのキャッシュが足りない)"""
    raw_root = raw_root or fetch_kit.default_raw_root()
    data, errs = K.load_manifest(manifest_path)
    if errs:
        for e in errs:
            out("manifest: " + e)
        return 1
    missing, failed, done = [], [], 0
    for rec in K.manifest_records(data):
        if rec["source"] == "self" or (only and rec["id"].lower() not in {x.lower() for x in only}):
            continue
        state, raw = fetch_kit.cache_state(raw_root, rec)
        if state != "ok":
            (missing if state == "missing" else failed).append(rec["id"])
            continue
        try:
            files = COOKERS[rec["kind"]](rec, raw, kit_dir)
        except CookError as e:
            failed.append(rec["id"])
            out("cook 失敗: %s" % e)
            continue
        absent = [c for c in rec["cooked"] if not os.path.isfile(os.path.join(kit_dir, *c.split("/")))]
        if absent:
            failed.append(rec["id"])
            out("cook 失敗: %s: cooked に書いたファイルができていない: %s" % (rec["id"], ", ".join(absent)))
            continue
        done += 1
        out("cooked: %s (%d files)" % (rec["id"], len(files)))
    if missing:
        out("生データが無い(先に fetch_kit.py): " + ", ".join(missing))
    if failed:
        out("失敗: " + ", ".join(failed))
    return 1 if failed else 2 if missing else 0


def write_credits(manifest_path=K.MANIFEST_PATH, credits_path=K.CREDITS_PATH, check=False, out=print):
    data, errs = K.load_manifest(manifest_path)
    if errs:
        for e in errs:
            out("manifest: " + e)
        return 1
    text = K.render_credits(data)
    if check:
        have = K.read_text_lf(credits_path) if os.path.isfile(credits_path) else None
        if have != text:
            out("CREDITS.md が manifest と合わない。python -I tools/content/cook_kit.py --credits で作り直す")
            return 1
        out("CREDITS.md は manifest と一致")
        return 0
    with open(credits_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    out("wrote " + os.path.basename(credits_path))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--manifest", default=K.MANIFEST_PATH)
    ap.add_argument("--raw-dir", default=None)
    ap.add_argument("--only", default=None)
    ap.add_argument("--credits", action="store_true", help="CREDITS.md を manifest から作る")
    ap.add_argument("--check", action="store_true", help="--credits と一緒に。書かずに一致だけ確かめる")
    a = ap.parse_args(argv)
    if a.credits:
        return write_credits(a.manifest, check=a.check)
    only = [x for x in (a.only or "").replace(",", " ").split() if x] or None
    return cook(a.manifest, a.raw_dir, only=only)


if __name__ == "__main__":
    sys.exit(main())
