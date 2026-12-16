#!/usr/bin/env python3
"""UI v2（A+）のアイコン 73 個を 16 / 20 / 24 / 32 px のアルファ・アトラスにして C++ ヘッダへ書く。

入力: identity/ui-v2/aplus/aplus.js の UNO_ICONS（20px 格子の SVG 断片。線 1.5px・丸め端・丸め角）。
出力: src/gui/uiv2/UiV2IconAtlas.gen.h（名前の表と、サイズごとの A8 のビットマップ）。
ラスタライズ: Edge（ヘッドレス）で SVG をそのサイズに描き、輝度をアルファにする（既存の依存だけで足りる。nanosvg 等は入れない）。

使い方: python tools/theme/gen_ui_v2_icons.py <icons_v2.json（自作アイコン v2 の small 162 個）または aplus.js のパス> [出力ヘッダ]
現行の生成物は assets/editor/icons_v2/icons_v2.json から作る（R1 で aplus 73 個 → 自作 162 個に拡張）。
一時ファイルはこのスクリプトが作った一時フォルダの中だけ。終わったら消す。
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

from PIL import Image

SIZES = (16, 20, 24, 32)
EDGE_CANDIDATES = (
    r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
    r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
    r"C:\Program Files\Google\Chrome\Application\chrome.exe",
)


def load_icons_v2(json_path):
    """自作アイコン v2（assets/editor/icons_v2/icons_v2.json）の small（20px 格子 SVG）を {名前: 中身} で返す。
    名前は ID の "ui." を除いたもの（ファイル名の語幹）。"""
    import re
    base = os.path.dirname(json_path)
    with open(json_path, encoding="utf-8") as f:
        meta = json.load(f)
    out = {}
    for ic in meta["icons"]:
        if ic.get("kind") != "small":
            continue
        with open(os.path.join(base, ic["file"]), encoding="utf-8") as f:
            svg = f.read()
        m = re.search(r"<svg[^>]*>(.*)</svg>", svg, re.S)
        if not m:
            raise SystemExit("svg が読めない: " + ic["file"])
        name = ic["id"][3:] if ic["id"].startswith("ui.") else ic["id"]
        out[name] = m.group(1).strip()
    return out


def load_icons(js_path):
    if js_path.lower().endswith(".json"):
        return load_icons_v2(js_path)
    node_code = (
        "const fs=require('fs');const t=fs.readFileSync(process.argv[1],'utf8');"
        "const a=t.indexOf('var ICONS = ')+'var ICONS = '.length;"
        "const b=t.indexOf('\\n  };',a)+4;"
        "const o=eval('('+t.slice(a,b)+')');"
        "process.stdout.write(JSON.stringify(o));"
    )
    out = subprocess.check_output(["node", "-e", node_code, js_path], encoding="utf-8")
    return json.loads(out)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    js_path = sys.argv[1]
    out_path = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(__file__), "..", "..", "src", "gui", "uiv2", "UiV2IconAtlas.gen.h")
    icons = load_icons(js_path)
    names = list(icons.keys())
    n = len(names)
    edge = next((p for p in EDGE_CANDIDATES if os.path.exists(p)), None)
    if not edge:
        print("Edge / Chrome が見つからない")
        return 1

    row_y, y = {}, 0
    for s in SIZES:
        row_y[s] = y
        y += s
    sheet_w, sheet_h = n * 32, y

    tmp = tempfile.mkdtemp(prefix="uiv2icons_")
    try:
        cells = []
        for s in SIZES:
            for i, name in enumerate(names):
                svg = icons[name]
                cells.append(
                    f'<svg style="position:absolute;left:{i * s}px;top:{row_y[s]}px" width="{s}" height="{s}" viewBox="0 0 20 20" '
                    f'fill="none" stroke="#fff" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" color="#fff">{svg}</svg>'
                )
        html = (
            '<!doctype html><meta charset="utf-8"><style>html,body{margin:0;background:#000;overflow:hidden}'
            'body{position:relative;width:%dpx;height:%dpx}</style><body>%s</body>' % (sheet_w, sheet_h, "".join(cells))
        )
        html_path = os.path.join(tmp, "sheet.html")
        png_path = os.path.join(tmp, "sheet.png")
        with open(html_path, "w", encoding="utf-8") as f:
            f.write(html)
        subprocess.check_call([
            edge, "--headless=new", "--disable-gpu", "--hide-scrollbars", "--force-device-scale-factor=1",
            f"--user-data-dir={os.path.join(tmp, 'profile')}",
            f"--window-size={sheet_w},{sheet_h + 120}", f"--screenshot={png_path}", "file:///" + html_path.replace("\\", "/"),
        ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=120)
        img = Image.open(png_path).convert("L")
        if img.size[0] < sheet_w or img.size[1] < sheet_h:
            print("スクリーンショットが小さい:", img.size)
            return 1

        lines = []
        lines.append("// ★自動生成: tools/theme/gen_ui_v2_icons.py（入力 identity/ui-v2/aplus/aplus.js の UNO_ICONS）。手で直さない。")
        lines.append("// UI v2 のアイコン %d 個 × 16/20/24/32 px の A8 ビットマップ（白 + アルファ。ImGui の頂点色で着色する）。" % n)
        lines.append("// kBitmapNN は アイコン番号 × NN × NN の行優先（アイコン i は kBitmapNN + i * NN * NN）。")
        lines.append("#pragma once")
        lines.append("#include <cstdint>")
        lines.append("namespace dx12e::ui::v2::icons")
        lines.append("{")
        lines.append("inline constexpr int kIconCount = %d;" % n)
        lines.append("inline constexpr const char* kIconNames[kIconCount] = {")
        for i in range(0, n, 6):
            lines.append("    " + ", ".join('"%s"' % x for x in names[i:i + 6]) + ",")
        lines.append("};")
        for s in SIZES:
            data = []
            for i in range(n):
                tile = img.crop((i * s, row_y[s], i * s + s, row_y[s] + s))
                data.extend(tile.tobytes())
            lines.append("inline constexpr uint8_t kBitmap%d[kIconCount * %d * %d] = {" % (s, s, s))
            for k in range(0, len(data), 32):
                lines.append("    " + ",".join(str(v) for v in data[k:k + 32]) + ",")
            lines.append("};")
        lines.append("} // namespace dx12e::ui::v2::icons")
        lines.append("")
        with open(out_path, "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(lines))
        print("icons:", n, "->", os.path.abspath(out_path))
        # 目視確認用（呼び出し側が消す）
        if len(sys.argv) > 3:
            img.crop((0, 0, sheet_w, sheet_h)).save(sys.argv[3])
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
