#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""assets/** と third_party/fonts/** の全ファイルが、ライセンスの根拠で覆われているかを調べる(AS-1)。

  python -I tools/content/license_audit.py                 # git が管理するファイル(+ 未追跡で ignore されていないもの)
  python -I tools/content/license_audit.py --rev w1        # タグ / コミットの先端の全件
  python -I tools/content/license_audit.py --fs            # ディスク上の全ファイル(配布の zip に入る形。cook 済みの kit を含む)
  違反があれば 1 件ずつ出して終了コード 1。0 件なら 0。

各ファイルは次の 3 経路のどれかで覆われている必要がある(上から順に見て、最初に合ったもの):
  (a) kit の manifest のレコード(cooked に挙げたファイル。レコードは CC0-1.0 しか通らない)
  (b) 同じかより上のフォルダの LICENSE*(先頭 20 行に `License:` と `Source:` の行)
  (c) assets/LICENSES.json の glob(entries[].glob / license / source)
許すライセンス: CC0-1.0, OFL-1.1, MIT, LicenseRef-UnoSelfMade(自作。CC0 として出す)。
ISC は lucide のアイコンだけ(O8 で承認)。ライセンス文の実体(licenseFile、または (b) の LICENSE 自身)が要る。
Sketchfab、Blender MCP の generate_3d の出力、Poly Pizza は出どころとして受け付けない。
"""
import argparse
import json
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import kit_lib as K  # noqa: E402

SCAN_ROOTS = ("assets", "third_party/fonts")
LICENSES_JSON = "assets/LICENSES.json"
HEADER_LINES = 20
_HDR = re.compile(r"^\s*(License|Source)\s*:\s*(.+?)\s*$", re.IGNORECASE)


class Violation:
    def __init__(self, path, why):
        self.path, self.why = path, why

    def __str__(self):
        return "%s: %s" % (self.path, self.why)


class Tree:
    """監査の対象のファイル一覧と読み出し。working = ディスク / git ls-files、rev = git の先端、fs = ディスクの全件。"""

    def __init__(self, root, rev=None, fs=False):
        self.root, self.rev, self.fs = root, rev, fs

    def _git(self, *args):
        return subprocess.run(["git", "-C", self.root] + list(args), capture_output=True, check=True).stdout

    def files(self):
        if self.rev:
            out = self._git("ls-tree", "-r", "-z", "--name-only", self.rev, "--", *SCAN_ROOTS)
            names = [n for n in out.decode("utf-8").split("\0") if n]
        elif not self.fs and os.path.exists(os.path.join(self.root, ".git")):  # worktree では .git はファイル
            out = self._git("ls-files", "-z", "--cached", "--others", "--exclude-standard", "--", *SCAN_ROOTS)
            names = [n for n in out.decode("utf-8").split("\0") if n]
            names = [n for n in names if os.path.isfile(os.path.join(self.root, n))]
        else:
            names = []
            for sr in SCAN_ROOTS:
                base = os.path.join(self.root, *sr.split("/"))
                for d, _dirs, fs in os.walk(base):
                    for f in fs:
                        names.append(os.path.relpath(os.path.join(d, f), self.root).replace("\\", "/"))
        return sorted(set(n.replace("\\", "/") for n in names))

    def read(self, rel):
        if self.rev:
            return self._git("show", "%s:%s" % (self.rev, rel))
        with open(os.path.join(self.root, *rel.split("/")), "rb") as f:
            return f.read()

    def exists(self, rel):
        if self.rev:
            try:
                self._git("cat-file", "-e", "%s:%s" % (self.rev, rel))
                return True
            except subprocess.CalledProcessError:
                return False
        return os.path.isfile(os.path.join(self.root, *rel.split("/")))


def parse_license_header(text):
    """LICENSE* の先頭の License: / Source: の行。無ければ None。"""
    lic = src = None
    for line in text.splitlines()[:HEADER_LINES]:
        m = _HDR.match(line)
        if not m:
            continue
        if m.group(1).lower() == "license" and lic is None:
            lic = m.group(2)
        elif m.group(1).lower() == "source" and src is None:
            src = m.group(2)
    return (lic, src) if lic and src else None


def forbidden_word(*texts):
    blob = " ".join(t for t in texts if t).lower()
    for w in K.FORBIDDEN_SOURCE_WORDS:
        if w in blob:
            return w
    return None


def judge(license_id, source, evidence_text):
    """許すライセンスと出どころか。違反の理由(無ければ None)。evidence_text はライセンス文の実体(ISC に要る)。"""
    w = forbidden_word(source)
    if w:
        return "受け付けない出どころ(%s)" % w
    if license_id == "OFL-1.1" and evidence_text is not None and "open font license" not in evidence_text.lower():
        return "licenseFile が SIL Open Font License の本文でない"
    if license_id in K.ALLOWED_LICENSES:
        return None
    if license_id == K.ISC_LICENSE:
        if evidence_text and "isc license" in evidence_text.lower() and "permission to use, copy, modify" in evidence_text.lower():
            return None
        return "ISC はライセンス文の実体(ISC License の本文)が要る"
    return "許していないライセンス %r(許す: %s, ISC は lucide のみ)" % (license_id, ", ".join(K.ALLOWED_LICENSES))


def load_entries(tree, violations):
    """LICENSES.json(作業ツリーの正。--rev でも今の台帳で覆う)。"""
    p = os.path.join(tree.root, *LICENSES_JSON.split("/"))
    if not os.path.isfile(p):
        return []
    try:
        data = K.load_json(p)
    except ValueError as e:
        violations.append(Violation(LICENSES_JSON, "JSON として読めない: %s" % e))
        return []
    ents = []
    for i, e in enumerate(data.get("entries", [])):
        if not all(isinstance(e.get(k), str) and e.get(k) for k in ("glob", "license", "source")):
            violations.append(Violation(LICENSES_JSON, "entries[%d] に glob / license / source が揃っていない" % i))
            continue
        ents.append((K.glob_to_regex(e["glob"]), e))
    return ents


def audit(root, rev=None, fs=False, manifest_path=None):
    tree = Tree(root, rev, fs)
    violations = []
    files = tree.files()
    fileset = set(files)

    # (a) manifest
    manifest_cover = {}
    mp = manifest_path or os.path.join(root, "assets", "engine", "kit", "manifest.json")
    if os.path.isfile(mp):
        data, errs = K.load_manifest(mp)
        for e in errs:
            violations.append(Violation("assets/engine/kit/manifest.json", e))
        if not errs:
            for rec in data["assets"]:
                for c in rec["cooked"]:
                    manifest_cover["assets/engine/kit/" + c] = rec

    entries = load_entries(tree, violations)

    def covered_by_header(rel):
        parts = rel.split("/")
        floor = 1 if parts[0] == "assets" else 3  # assets / third_party/fonts まで遡る
        for depth in range(len(parts) - 1, floor - 1, -1):
            d = "/".join(parts[:depth])
            cands = sorted(f for f in fileset if f.startswith(d + "/") and "/" not in f[len(d) + 1:]
                           and os.path.basename(f).upper().startswith("LICENSE"))
            for lf in cands:
                text = tree.read(lf).decode("utf-8", errors="replace")
                hdr = parse_license_header(text)
                if hdr:
                    return judge(hdr[0], hdr[1], text), True
        return None, False

    for rel in files:
        base = os.path.basename(rel)
        if base.upper().startswith("LICENSE"):
            # ライセンス文そのもの。先頭の行があれば、その出どころは検査する
            hdr = parse_license_header(tree.read(rel).decode("utf-8", errors="replace"))
            if hdr:
                w = forbidden_word(hdr[1])
                if w:
                    violations.append(Violation(rel, "受け付けない出どころ(%s)" % w))
            continue
        if rel in manifest_cover:
            continue
        why, found = covered_by_header(rel)
        if found:
            if why:
                violations.append(Violation(rel, why))
            continue
        hit = next((e for rx, e in entries if rx.match(rel)), None)
        if hit is None:
            violations.append(Violation(rel, "ライセンスの根拠が無い(manifest にも LICENSE* の License:/Source: にも LICENSES.json の glob にも無い)"))
            continue
        evidence = None
        lf = hit.get("licenseFile")
        if lf:
            if tree.exists(lf):
                evidence = tree.read(lf).decode("utf-8", errors="replace")
            else:
                violations.append(Violation(rel, "LICENSES.json の licenseFile %r が無い" % lf))
                continue
        why = judge(hit["license"], hit["source"], evidence)
        if why:
            violations.append(Violation(rel, why))
    return violations, files, entries


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--root", default=K.REPO_ROOT)
    ap.add_argument("--rev", default=None, help="git のタグ / コミット(その先端の全件を調べる)")
    ap.add_argument("--fs", action="store_true", help="ディスク上の全ファイルを調べる(cook 済みの kit を含む)")
    ap.add_argument("--manifest", default=None)
    a = ap.parse_args(argv)
    violations, files, _ = audit(os.path.abspath(a.root), a.rev, a.fs, a.manifest)
    for v in violations:
        print("VIOLATION " + str(v))
    print("license_audit: %d files, %d violations%s" % (len(files), len(violations), " (rev %s)" % a.rev if a.rev else ""))
    return 1 if violations else 0


if __name__ == "__main__":
    sys.exit(main())
