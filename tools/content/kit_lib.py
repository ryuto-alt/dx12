#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""コンテンツキット(AS-1)の共通部品。標準ライブラリだけ(python -I で動く)。

  ・JSON Schema 2020-12 の「使う部分だけ」の検証器(type / required / properties / additionalProperties /
    enum / const / pattern / items / minItems / uniqueItems / minimum / min,maxLength / allOf / if-then)
  ・manifest の読み込みと意味の検査(重複 ID、cooked の安全な相対パス、url のホスト)
  ・glob(**, *, ?)→ 正規表現
  ・CREDITS.md の生成(決定論。時刻・絶対パス・ユーザー名を入れない)

リポジトリは公開。ここで作る文字列(User-Agent、CREDITS、ログ)に個人の名前やパスを入れない。
"""
import hashlib
import json
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
KIT_DIR = os.path.join(REPO_ROOT, "assets", "engine", "kit")
MANIFEST_PATH = os.path.join(KIT_DIR, "manifest.json")
SCHEMA_PATH = os.path.join(HERE, "kit_schema.json")
CREDITS_PATH = os.path.join(KIT_DIR, "CREDITS.md")

USER_AGENT = "UnoEngine-ContentKit/1"
MANIFEST_SCHEMA_ID = "uno/content_kit@1"

# 許すライセンス(license_audit.py と共有)。ISC は lucide のアイコン(O8 で承認)だけで、ライセンス文の実体を要る
ALLOWED_LICENSES = ("CC0-1.0", "OFL-1.1", "MIT", "LicenseRef-UnoSelfMade")
ISC_LICENSE = "ISC"

# 受け付けない出どころ(部分一致、小文字)。Sketchfab、Blender MCP の generate_3d の出力、Poly Pizza
FORBIDDEN_SOURCE_WORDS = ("sketchfab", "blender-mcp", "blender_mcp", "blendermcp", "generate_3d", "generate3d",
                          "poly.pizza", "polypizza", "poly pizza")

# source ごとに、manifest の url に許すホスト(取得先を固定して、manifest の書き換えで別の場所から取らせない)
SOURCE_HOSTS = {
    "polyhaven": ("dl.polyhaven.org",),
    "ambientcg": ("ambientcg.com",),
    "quaternius": ("quaternius.com", "www.quaternius.com", "github.com", "raw.githubusercontent.com"),
}
# API が「アセットごとの license」を返さない出どころは、サイト全体の方針(CC0)を根拠にする(証拠の URL は manifest の
# licenseEvidenceUrl)。API がアセットごとの license を返してきたときは、必ず CC0 であることを確かめる。
SITE_WIDE_CC0 = ("polyhaven", "ambientcg")


# ---------------------------------------------------------------- JSON ----------------------------------------------

def load_json(path):
    with open(path, "r", encoding="utf-8-sig") as f:
        return json.load(f)


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def sha256_bytes(b):
    return hashlib.sha256(b).hexdigest()


# ---------------------------------------------------------------- mini JSON Schema ---------------------------------

_TYPES = {
    "object": lambda v: isinstance(v, dict),
    "array": lambda v: isinstance(v, list),
    "string": lambda v: isinstance(v, str),
    "integer": lambda v: isinstance(v, int) and not isinstance(v, bool),
    "number": lambda v: isinstance(v, (int, float)) and not isinstance(v, bool),
    "boolean": lambda v: isinstance(v, bool),
    "null": lambda v: v is None,
}


def validate(inst, schema, path="$", root=None):
    """違反の文字列のリストを返す(空なら適合)。"""
    if root is None:
        root = schema
    if "$ref" in schema:
        ref = schema["$ref"]
        if not ref.startswith("#/"):
            raise ValueError("未対応の $ref: " + ref)
        node = root
        for part in ref[2:].split("/"):
            node = node[part]
        return validate(inst, node, path, root)
    errs = []
    t = schema.get("type")
    if t is not None:
        types = t if isinstance(t, list) else [t]
        if not any(_TYPES[x](inst) for x in types):
            return ["%s: 型が %s ではない" % (path, "/".join(types))]
    if "const" in schema and inst != schema["const"]:
        errs.append("%s: %r は許されない(const %r)" % (path, inst, schema["const"]))
    if "enum" in schema and inst not in schema["enum"]:
        errs.append("%s: %r は列挙の外(%s)" % (path, inst, ", ".join(map(str, schema["enum"]))))
    if isinstance(inst, str):
        if "pattern" in schema and not re.search(schema["pattern"], inst):
            errs.append("%s: %r が pattern %s に合わない" % (path, inst, schema["pattern"]))
        if "minLength" in schema and len(inst) < schema["minLength"]:
            errs.append("%s: 短すぎる" % path)
        if "maxLength" in schema and len(inst) > schema["maxLength"]:
            errs.append("%s: 長すぎる" % path)
    if isinstance(inst, (int, float)) and not isinstance(inst, bool):
        if "minimum" in schema and inst < schema["minimum"]:
            errs.append("%s: %r < %r" % (path, inst, schema["minimum"]))
    if isinstance(inst, list):
        if "minItems" in schema and len(inst) < schema["minItems"]:
            errs.append("%s: 要素が少ない" % path)
        if schema.get("uniqueItems") and len({json.dumps(x, sort_keys=True) for x in inst}) != len(inst):
            errs.append("%s: 要素が重複している" % path)
        if "items" in schema:
            for i, x in enumerate(inst):
                errs += validate(x, schema["items"], "%s[%d]" % (path, i), root)
    if isinstance(inst, dict):
        props = schema.get("properties", {})
        for k in schema.get("required", []):
            if k not in inst:
                errs.append("%s: 必須の %r が無い" % (path, k))
        for k, v in inst.items():
            if k in props:
                errs += validate(v, props[k], "%s.%s" % (path, k), root)
            elif schema.get("additionalProperties") is False:
                errs.append("%s: 未知のキー %r" % (path, k))
    for sub in schema.get("allOf", []):
        errs += validate(inst, sub, path, root)
    if "if" in schema and not validate(inst, schema["if"], path, root):
        if "then" in schema:
            errs += validate(inst, schema["then"], path, root)
    elif "if" in schema and "else" in schema:
        errs += validate(inst, schema["else"], path, root)
    return errs


# ---------------------------------------------------------------- manifest -----------------------------------------

def url_host(url):
    m = re.match(r"^https://([^/:?#]+)", url or "")
    return m.group(1).lower() if m else ""


def validate_manifest(data, schema=None):
    """スキーマ + 意味の検査。違反の文字列のリストを返す。"""
    if schema is None:
        schema = load_json(SCHEMA_PATH)
    errs = validate(data, schema)
    if errs:
        return errs
    seen = {}
    for i, rec in enumerate(data["assets"]):
        rid = rec["id"]
        key = rid.lower()  # Windows は大文字小文字を区別しない
        if key in seen:
            errs.append("assets[%d]: id %r が重複している(assets[%d] と、大文字小文字を無視して)" % (i, rid, seen[key]))
        seen[key] = i
        src = rec["source"]
        if src != "self":
            host = url_host(rec.get("url", ""))
            if host not in SOURCE_HOSTS.get(src, ()):
                errs.append("assets[%d] %s: url のホスト %r は source=%s に許されない" % (i, rid, host, src))
        for w in FORBIDDEN_SOURCE_WORDS:
            blob = (rec.get("url", "") + " " + rec.get("licenseEvidenceUrl", "") + " " + rec.get("author", "")).lower()
            if w in blob:
                errs.append("assets[%d] %s: 受け付けない出どころ(%s)" % (i, rid, w))
        for c in rec["cooked"]:
            if c.startswith("/") or ".." in c.split("/") or "\\" in c or ":" in c:
                errs.append("assets[%d] %s: cooked %r は kit 内の安全な相対パスでない" % (i, rid, c))
    return errs


def load_manifest(path=MANIFEST_PATH, schema_path=SCHEMA_PATH):
    data = load_json(path)
    errs = validate_manifest(data, load_json(schema_path))
    return data, errs


def manifest_records(data):
    return sorted(data["assets"], key=lambda r: (r["source"], r["id"].lower()))


# ---------------------------------------------------------------- glob ---------------------------------------------

def glob_to_regex(glob):
    """`**` は 0 個以上のフォルダ、`*` と `?` は '/' を越えない。"""
    i, out, n = 0, [], len(glob)
    while i < n:
        c = glob[i]
        if c == "*":
            if glob[i:i + 3] == "**/":
                out.append("(?:.*/)?")
                i += 3
                continue
            if glob[i:i + 2] == "**":
                out.append(".*")
                i += 2
                continue
            out.append("[^/]*")
        elif c == "?":
            out.append("[^/]")
        else:
            out.append(re.escape(c))
        i += 1
    return re.compile("^" + "".join(out) + "$")


# ---------------------------------------------------------------- CREDITS ------------------------------------------

_SOURCE_LABEL = {
    "polyhaven": "Poly Haven (https://polyhaven.com)",
    "ambientcg": "ambientCG (https://ambientcg.com)",
    "quaternius": "Quaternius (https://quaternius.com)",
    "self": "Uno Engine (self-made)",
}


def render_credits(data):
    """manifest から CREDITS.md を作る。決定論(並びは source、id。時刻・パス・環境の値を入れない)。LF 改行。"""
    lines = [
        "# Content kit credits",
        "",
        "<!-- Generated by tools/content/cook_kit.py --credits from manifest.json. Do not edit by hand. -->",
        "",
        "Every asset below is released under CC0 1.0 (public domain dedication). No attribution is required;",
        "the sources are listed as a courtesy to the artists and sites that made them.",
        "",
    ]
    recs = manifest_records(data)
    if not recs:
        lines += ["(no assets yet)", ""]
    cur = None
    for r in recs:
        if r["source"] != cur:
            cur = r["source"]
            lines += ["## %s" % _SOURCE_LABEL[cur], ""]
        if r["source"] == "polyhaven":
            page = "https://polyhaven.com/a/%s" % r["apiId"]
        elif r["source"] == "ambientcg":
            page = "https://ambientcg.com/a/%s" % r["apiId"]
        else:
            page = r.get("url", "")
        lines.append("- **%s** (%s) by %s. CC0 1.0. %s" % (r["id"], r["kind"], r["author"], page))
    lines.append("")
    return "\n".join(lines)


def read_text_lf(path):
    with open(path, "r", encoding="utf-8") as f:
        return f.read().replace("\r\n", "\n")
