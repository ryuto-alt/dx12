#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""コンテンツキット(AS-1)の試験。通信しない(偽の通信と一時フォルダだけ)。

  python -I tools/content/test_manifest.py

12 ケース(test_01 .. test_12)が受け入れ。13 以降は補助(w1 の先端の監査、配布への同梱、公開リポジトリの衛生)。
"""
import copy
import io
import json
import os
import subprocess
import sys
import tempfile
import threading
import unittest
import urllib.request
from contextlib import redirect_stdout
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import cook_kit  # noqa: E402
import fetch_kit  # noqa: E402
import kit_lib as K  # noqa: E402
import license_audit as LA  # noqa: E402


def good_record(**over):
    r = {
        "id": "test_hdri_one", "kind": "hdri", "source": "polyhaven",
        "url": "https://dl.polyhaven.org/file/ph-assets/HDRIs/hdr/2k/test_hdri_one_2k.hdr",
        "apiId": "test_hdri_one", "license": "CC0-1.0", "licenseEvidenceUrl": "https://polyhaven.com/license",
        "author": "Test Author", "sha256Raw": K.sha256_bytes(b"DATA-ONE"),
        "cooked": ["hdri/test_hdri_one/test_hdri_one_2k.hdr"], "tags": ["t"], "resolution": "2k",
    }
    r.update(over)
    return r


def manifest_of(*recs):
    return {"schema": K.MANIFEST_SCHEMA_ID, "assets": list(recs)}


class FakeTransport:
    """通信の代わり。要求を記録する。routes は url の前方一致 -> bytes。"""

    def __init__(self, routes):
        self.routes = routes
        self.requests = []
        self.lock = threading.Lock()

    def get(self, url):
        with self.lock:
            self.requests.append(url)
        for prefix, body in self.routes.items():
            if url.startswith(prefix):
                if isinstance(body, Exception):
                    raise body
                return body if isinstance(body, bytes) else json.dumps(body).encode("utf-8")
        raise fetch_kit.FetchError("想定外の URL: " + url)


def ph_routes(rec, body=b"DATA-ONE", info=None):
    return {fetch_kit.POLYHAVEN_INFO % rec["apiId"]: info if info is not None else {"name": "x", "type": 0},
            rec["url"]: body}


class Tmp:
    def __enter__(self):
        self._td = tempfile.TemporaryDirectory()
        return self._td.name

    def __exit__(self, *a):
        self._td.cleanup()


def write_manifest(d, data):
    p = os.path.join(d, "manifest.json")
    with open(p, "w", encoding="utf-8") as f:
        json.dump(data, f)
    return p


def put(root, rel, content=b"x"):
    p = os.path.join(root, *rel.split("/"))
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        f.write(content if isinstance(content, bytes) else content.encode("utf-8"))


ISC_TEXT = ("ISC License\n\nCopyright (c) 2026 Someone\n\nPermission to use, copy, modify, and/or distribute this software for any\n"
            "purpose with or without fee is hereby granted.\n")


class ManifestTests(unittest.TestCase):
    # 1 -----------------------------------------------------------------------------------------------------------
    def test_01_schema(self):
        data, errs = K.load_manifest()
        self.assertEqual(errs, [], "実物の manifest が通らない")
        self.assertGreaterEqual(len(data["assets"]), 2)
        self.assertEqual(K.validate_manifest(manifest_of(good_record())), [])
        for bad in (
            {k: v for k, v in good_record().items() if k != "sha256Raw"},        # 必須が無い
            good_record(kind="video"),                                           # 列挙の外
            good_record(sha256Raw="ABC"),                                        # sha256 の形
            dict(good_record(), surprise=1),                                     # 未知のキー
            good_record(cooked=["../escape.hdr"]),                               # 安全でない相対パス
            good_record(url="http://dl.polyhaven.org/x.hdr"),                    # https でない
        ):
            self.assertNotEqual(K.validate_manifest(manifest_of(bad)), [], bad)
        self.assertNotEqual(K.validate_manifest({"schema": "x", "assets": []}), [])
        # source=self は url / sha256 を要らない
        self.assertEqual(K.validate_manifest(manifest_of(
            {"id": "mine_one", "kind": "sfx", "source": "self", "license": "CC0-1.0",
             "licenseEvidenceUrl": "https://example.com/own", "author": "Uno", "cooked": [], "tags": []})), [])
        # url のホストは source に固定
        self.assertNotEqual(K.validate_manifest(manifest_of(good_record(url="https://evil.example/x.hdr"))), [])

    # 2 -----------------------------------------------------------------------------------------------------------
    def test_02_duplicate_id(self):
        errs = K.validate_manifest(manifest_of(good_record(), good_record(id="TEST_HDRI_ONE", apiId="other")))
        self.assertTrue(any("重複" in e for e in errs), errs)

    # 3 -----------------------------------------------------------------------------------------------------------
    def test_03_non_cc0_rejected(self):
        self.assertNotEqual(K.validate_manifest(manifest_of(good_record(license="CC-BY-4.0"))), [])
        # API が CC0 でないと答えたら、ダウンロードせず保存しない
        rec = good_record()
        with Tmp() as d:
            tr = FakeTransport(ph_routes(rec, info={"name": "x", "license": "CC-BY-4.0"}))
            mp = write_manifest(d, manifest_of(rec))
            raw = os.path.join(d, "raw")
            code, res = fetch_kit.run(mp, raw, transport=tr, out=lambda s: None)
            self.assertEqual(code, 1)
            self.assertEqual(res["failed"], [rec["id"]])
            self.assertNotIn(rec["url"], tr.requests, "ライセンスを見る前にダウンロードした")
            self.assertFalse(os.path.exists(os.path.join(raw, "polyhaven")))
            # CC0 と書いてあれば通る
            tr2 = FakeTransport(ph_routes(rec, info={"license": "CC0"}))
            code, res = fetch_kit.run(mp, raw, transport=tr2, out=lambda s: None)
            self.assertEqual((code, res["downloaded"]), (0, [rec["id"]]))

    # 4 -----------------------------------------------------------------------------------------------------------
    def test_04_sha256_mismatch(self):
        rec = good_record()
        with Tmp() as d:
            mp = write_manifest(d, manifest_of(rec))
            raw = os.path.join(d, "raw")
            code, res = fetch_kit.run(mp, raw, transport=FakeTransport(ph_routes(rec, body=b"TAMPERED")), out=lambda s: None)
            self.assertEqual(code, 1)
            self.assertEqual(res["failed"], [rec["id"]])
            self.assertEqual(fetch_kit.cache_state(raw, rec)[0], "missing", "不一致のデータを保存した")
            # 壊れたキャッシュはオフラインで失敗にする
            p = fetch_kit.raw_path(raw, rec)
            put(raw, os.path.relpath(p, raw).replace("\\", "/"), b"CORRUPT")
            code, res = fetch_kit.run(mp, raw, offline=True, out=lambda s: None)
            self.assertEqual((code, res["failed"]), (1, [rec["id"]]))

    # 5 -----------------------------------------------------------------------------------------------------------
    def test_05_user_agent(self):
        seen = []

        class Resp:
            def __enter__(self):
                return self

            def __exit__(self, *a):
                return False

            def read(self):
                return b"{}"

        def fake_urlopen(req, timeout=None):
            seen.append(req)
            return Resp()

        with mock.patch.object(urllib.request, "urlopen", fake_urlopen):
            fetch_kit.UrllibTransport(tries=1).get("https://api.polyhaven.com/info/x")
            fetch_kit.UrllibTransport(tries=1).get("https://dl.polyhaven.org/file/x.hdr")
        self.assertEqual(len(seen), 2)
        for req in seen:
            self.assertEqual(req.get_header("User-agent"), "UnoEngine-ContentKit/1")
        self.assertEqual(K.USER_AGENT, "UnoEngine-ContentKit/1")

    # 6 -----------------------------------------------------------------------------------------------------------
    def test_06_offline_lists_missing(self):
        a, b = good_record(), good_record(id="test_hdri_two", apiId="test_hdri_two",
                                          url="https://dl.polyhaven.org/f/test_hdri_two_2k.hdr",
                                          sha256Raw=K.sha256_bytes(b"TWO"), cooked=["hdri/test_hdri_two/t.hdr"])
        with Tmp() as d:
            mp = write_manifest(d, manifest_of(a, b))
            raw = os.path.join(d, "raw")
            put(raw, "polyhaven/test_hdri_one/test_hdri_one_2k.hdr", b"DATA-ONE")  # 1 件だけキャッシュにある
            lines = []
            tr = FakeTransport({})
            code, res = fetch_kit.run(mp, raw, offline=True, transport=tr, out=lines.append)
            self.assertEqual(code, 2)
            self.assertEqual(res["missing"], ["test_hdri_two"])
            self.assertEqual(res["cached"], ["test_hdri_one"])
            self.assertTrue(any("test_hdri_two" in ln for ln in lines))
            self.assertEqual(tr.requests, [], "オフラインで通信した")

    # 7 -----------------------------------------------------------------------------------------------------------
    def test_07_second_run_downloads_nothing(self):
        recs = [good_record(), good_record(id="test_hdri_two", apiId="test_hdri_two",
                                          url="https://dl.polyhaven.org/f/test_hdri_two_2k.hdr",
                                          sha256Raw=K.sha256_bytes(b"TWO"), cooked=["hdri/test_hdri_two/t.hdr"])]
        routes = {}
        routes.update(ph_routes(recs[0]))
        routes.update(ph_routes(recs[1], body=b"TWO"))
        with Tmp() as d:
            mp = write_manifest(d, manifest_of(*recs))
            raw = os.path.join(d, "raw")
            tr = FakeTransport(routes)
            code, res = fetch_kit.run(mp, raw, transport=tr, out=lambda s: None)
            self.assertEqual((code, len(res["downloaded"])), (0, 2))
            n = len(tr.requests)
            code, res = fetch_kit.run(mp, raw, transport=tr, out=lambda s: None)
            self.assertEqual((code, len(res["downloaded"]), len(res["cached"])), (0, 0, 2))
            self.assertEqual(len(tr.requests), n, "2 回目に通信した")

    # 8 -----------------------------------------------------------------------------------------------------------
    def test_08_audit_three_routes(self):
        with Tmp() as root:
            rec = good_record(cooked=["hdri/test_hdri_one/a.hdr"])
            os.makedirs(os.path.join(root, "assets", "engine", "kit"), exist_ok=True)
            with open(os.path.join(root, "assets", "engine", "kit", "manifest.json"), "w", encoding="utf-8") as f:
                json.dump(manifest_of(rec), f)
            put(root, "assets/engine/kit/hdri/test_hdri_one/a.hdr")                    # (a)
            put(root, "assets/pack/LICENSE.txt", "License: CC0-1.0\nSource: self\n")
            put(root, "assets/pack/sub/b.bin")                                          # (b) 上のフォルダの LICENSE
            put(root, "assets/LICENSES.json", json.dumps({"entries": [
                {"glob": "assets/misc/**", "license": "MIT", "source": "https://example.com/lib"},
                {"glob": "assets/LICENSES.json", "license": "MIT", "source": "self"},
                {"glob": "assets/engine/kit/manifest.json", "license": "MIT", "source": "self"}]}))
            put(root, "assets/misc/deep/c.bin")                                         # (c)
            put(root, "third_party/fonts/f.txt")                                        # 覆われていない
            v, files, _ = LA.audit(root)
            self.assertEqual([str(x).split(":")[0] for x in v], ["third_party/fonts/f.txt"])
            # ライセンスの無いダミーを置くと exit 1
            put(root, "assets/dummy.png")
            with redirect_stdout(io.StringIO()):
                self.assertEqual(LA.main(["--root", root]), 1)
            os.remove(os.path.join(root, "assets", "dummy.png"))
            os.remove(os.path.join(root, "third_party", "fonts", "f.txt"))
            with redirect_stdout(io.StringIO()):
                self.assertEqual(LA.main(["--root", root]), 0)
            # (b) の LICENSE の License: が許可の外なら違反
            put(root, "assets/pack/LICENSE.txt", "License: CC-BY-4.0\nSource: x\n")
            v, _, _ = LA.audit(root)
            self.assertTrue(any("b.bin" in str(x) for x in v))

    # 9 -----------------------------------------------------------------------------------------------------------
    def test_09_isc(self):
        with Tmp() as root:
            put(root, "assets/fonts/icons.ttf")
            put(root, "assets/fonts/LICENSE-isc.txt", ISC_TEXT)
            ent = {"glob": "assets/fonts/icons.ttf", "license": "ISC", "source": "https://lucide.dev",
                   "licenseFile": "assets/fonts/LICENSE-isc.txt"}
            put(root, "assets/LICENSES.json", json.dumps({"entries": [ent, {"glob": "assets/LICENSES.json", "license": "MIT", "source": "self"}]}))
            self.assertEqual(LA.audit(root)[0], [])
            # ライセンス文の実体が無い ISC は違反
            ent2 = dict(ent)
            del ent2["licenseFile"]
            put(root, "assets/LICENSES.json", json.dumps({"entries": [ent2, {"glob": "assets/LICENSES.json", "license": "MIT", "source": "self"}]}))
            self.assertTrue(any("ISC" in str(x) for x in LA.audit(root)[0]))
            # 実体が ISC の本文でなければ違反
            put(root, "assets/fonts/LICENSE-isc.txt", "nothing here\n")
            put(root, "assets/LICENSES.json", json.dumps({"entries": [ent, {"glob": "assets/LICENSES.json", "license": "MIT", "source": "self"}]}))
            self.assertTrue(any("ISC" in str(x) for x in LA.audit(root)[0]))
            # 台帳(kit の manifest)には ISC を載せられない
            self.assertNotEqual(K.validate_manifest(manifest_of(good_record(license="ISC"))), [])
        # 実リポジトリの lucide は通っている
        v, _, _ = LA.audit(K.REPO_ROOT)
        self.assertFalse([x for x in v if "lucide" in str(x)])

    # 10 ----------------------------------------------------------------------------------------------------------
    def test_10_forbidden_sources(self):
        for bad in ("https://sketchfab.com/3d-models/x", "https://poly.pizza/m/abc", "blender-mcp generate_3d output"):
            rec = good_record(author=bad)
            self.assertTrue(any("受け付けない" in e for e in K.validate_manifest(manifest_of(rec))), bad)
        self.assertNotEqual(K.validate_manifest(manifest_of(good_record(source="sketchfab"))), [])
        with Tmp() as root:
            put(root, "assets/x/LICENSE", "License: CC0-1.0\nSource: https://sketchfab.com/models/1\n")
            put(root, "assets/x/m.glb")
            self.assertTrue(any("sketchfab" in str(x) for x in LA.audit(root)[0]))
            put(root, "assets/x/LICENSE", "License: CC0-1.0\nSource: self\n")
            put(root, "assets/LICENSES.json", json.dumps({"entries": [
                {"glob": "assets/y/*", "license": "CC0-1.0", "source": "Poly Pizza"}]}))
            put(root, "assets/y/m.glb")
            self.assertTrue(any("m.glb" in str(x) and "出どころ" in str(x) for x in LA.audit(root)[0]))

    # 11 ----------------------------------------------------------------------------------------------------------
    def test_11_credits_deterministic(self):
        data, _ = K.load_manifest()
        a, b = K.render_credits(data), K.render_credits(copy.deepcopy(data))
        self.assertEqual(a, b)
        shuffled = copy.deepcopy(data)
        shuffled["assets"].reverse()
        self.assertEqual(a, K.render_credits(shuffled), "manifest の並びで CREDITS が変わる")
        self.assertNotIn("\r", a)
        self.assertEqual(K.read_text_lf(K.CREDITS_PATH), a, "コミットした CREDITS.md が manifest と合わない")
        for rec in data["assets"]:
            self.assertIn(rec["id"], a)
        # 公開リポジトリ: パス・ユーザー名・時刻が入らない
        import re
        self.assertIsNone(re.search(r"(?<![A-Za-z])[A-Za-z]:[\\/]|/home/|/Users/|\d{4}-\d{2}-\d{2}", a))
        with Tmp() as d:
            p = os.path.join(d, "CREDITS.md")
            self.assertEqual(cook_kit.write_credits(K.MANIFEST_PATH, p, out=lambda s: None), 0)
            self.assertEqual(cook_kit.write_credits(K.MANIFEST_PATH, p, check=True, out=lambda s: None), 0)
            with open(p, "a", encoding="utf-8") as f:
                f.write("tamper\n")
            self.assertEqual(cook_kit.write_credits(K.MANIFEST_PATH, p, check=True, out=lambda s: None), 1)

    # 12 ----------------------------------------------------------------------------------------------------------
    def test_12_gitignore(self):
        def ignored(rel):
            return subprocess.run(["git", "-C", K.REPO_ROOT, "check-ignore", "-q", rel]).returncode == 0

        self.assertTrue(ignored("assets/engine/kit/hdri/belfast_sunset_puresky/belfast_sunset_puresky_2k.hdr"))
        self.assertTrue(ignored("assets/engine/kit/material/Concrete034/Concrete034_2K-PNG_Color.png"))
        for keep in ("assets/engine/kit/manifest.json", "assets/engine/kit/README.md", "assets/engine/kit/CREDITS.md",
                     "assets/engine/kit/thumbs/belfast_sunset_puresky.png", "assets/LICENSES.json"):
            self.assertFalse(ignored(keep), keep)

    # ---- 補助 ------------------------------------------------------------------------------------------------------
    def test_13_w1_tip_has_zero_violations(self):
        if subprocess.run(["git", "-C", K.REPO_ROOT, "rev-parse", "-q", "--verify", "refs/tags/w1"],
                          capture_output=True).returncode != 0:
            self.skipTest("タグ w1 が無い")
        v, files, _ = LA.audit(K.REPO_ROOT, rev="w1")
        self.assertGreater(len(files), 100)
        self.assertEqual([str(x) for x in v], [])

    def test_14_distribution_carries_credits(self):
        build = K.read_text_lf(os.path.join(K.REPO_ROOT, "installer", "build.ps1"))
        iss = K.read_text_lf(os.path.join(K.REPO_ROOT, "installer", "dx12engine.iss"))
        self.assertIn('Copy-Item (Join-Path $repoRoot "assets") -Destination (Join-Path $stage "assets") -Recurse', build)
        self.assertIn('Source: "{#RepoRoot}\\assets\\*"', iss)
        excl = [ln for ln in iss.splitlines() if "{#RepoRoot}\\assets\\*" in ln][0]
        self.assertNotIn("kit", excl.split("Excludes:")[1].split(";")[0])
        self.assertTrue(os.path.isfile(K.CREDITS_PATH))

    def test_15_public_repo_hygiene(self):
        bad = [r"[A-Za-z]:\\Users\\", r"/Users/[a-z]", "r" + "yuto" + r"(?!-alt)", r"@[a-z0-9-]+\.(com|jp|net)\b"]
        import re
        files = [os.path.join(HERE, n) for n in os.listdir(HERE) if n.endswith((".py", ".json"))]
        files += [os.path.join(K.KIT_DIR, n) for n in ("manifest.json", "README.md", "CREDITS.md")]
        files += [os.path.join(K.REPO_ROOT, "assets", "LICENSES.json"), os.path.join(K.REPO_ROOT, "docs", "CONTENT_KIT.md")]
        for p in files:
            text = K.read_text_lf(p)
            for pat in bad:
                m = re.search(pat, text)
                self.assertIsNone(m, "%s に個人情報らしき文字列: %s" % (os.path.basename(p), m and m.group(0)))


if __name__ == "__main__":
    unittest.main(verbosity=2)
