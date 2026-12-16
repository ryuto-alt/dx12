#!/usr/bin/env python
"""ApplicationRender.cpp の分割（docs/REFACTOR_MAP.md の R5）が「逐語の移動だけ」であることを機械で確かめる。

使い方: python tools/refactor/verify_render_split.py [--orig-ref c1892780]

確かめること:
  1. 元（v3.5.0 の ApplicationRender.cpp）の非空行が、移動先のどこかに必ず 1 回だけ入っている（取りこぼし・重複なし）。
  2. 各移動先ファイルの非空行の連結 = 「足した行（この下の SPEC に書いたものだけ）」+「元の行範囲（SPEC のとおり）」。
     つまり、元に無い行はこのスクリプトの SPEC に書いたものだけ。1 文字でも違えば落ちる。
  3. 元の全非空行の多重集合 + SPEC の追加行 + SPEC の重複行（各ファイルが持つ namespace の開き・閉じ）
     = 移動先の全非空行の多重集合（ファイルの並びに依らない確認）。
元からの変更は EDITS（`inline` を足す 1 行）だけ。
"""
import argparse
import collections
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ORIG_PATH = "src/core/ApplicationRender.cpp"

# 元の行に対する編集（行番号 → (置換前, 置換後)）。共有ヘッダへ移す関数に inline を付けるだけ。
EDITS = {
    174: ("void ComputeMeshUvScaleOffset(", "inline void ComputeMeshUvScaleOffset("),
}

# 関数の先頭行（元の行番号）→ 移動先。コメント行（直前の連続する // 行）は一緒に動く。
FUNC_START = [
    ("BuildDrawList", 226, "DrawList"),
    ("OcclusionReportJson", 870, "DrawList"),
    ("OcclusionStateJson", 905, "DrawList"),
    ("RecordPerfFrame", 926, "Render"),
    ("RenderSceneMeshes", 1062, "ScenePass"),
    ("DrawWorldSprites", 1994, "ScenePass"),
    ("RenderDepthOnlyScene", 2071, "ShadowPasses"),
    ("RecordPerceptionIds", 2597, "Render"),
    ("ComputeCascades", 2761, "ShadowPasses"),
    # 2873-2879 は Render() の分割の説明（Render）、2881-2958 は 3 つの入れ子型（共有ヘッダ）、2960-2961 は s_editorIconsFeature（Render）
    ("Render", 2963, "Render"),
    ("RenderCoverFrame", 3006, "Render"),
    ("BeginRenderFrame", 3029, "Render"),
    ("ProcessFrameBoundaryCommands", 3120, "FrameCommands"),
    ("PrepareFrame", 4825, "PrepareFrame"),
    ("MakeMainViewDesc", 5568, "Render"),
    ("RenderView", 5605, "Render"),
    ("RenderPostChain", 7672, "PostChain"),
    ("FillSceneFrameConstants", 8254, "FrameConstants"),
    ("CollectLightsAndDecals", 8476, "FrameConstants"),
    ("SyncLightCookies", 8725, "FrameConstants"),
    ("BuildContactLocalLights", 8788, "FrameConstants"),
    ("RenderSplitViews", 8825, "ProbeCapture"),
    ("RenderViewportOverlays", 8889, "Render"),
    ("RenderImGuiFrame", 9230, "ImGuiFrame"),
    ("SubmitFrame", 9860, "Render"),
    ("RenderReflectionProbeCaptures", 9944, "ProbeCapture"),   # 直前の constexpr（9939）も一緒
    ("CaptureReflectionProbe", 9989, "ProbeCapture"),
    ("RenderCameraRenderTargets", 10048, "ProbeCapture"),
]
CONSTEXPR_LINE = 9939   # kReflProbeMaxCapturesPerFrame（RenderReflectionProbeCaptures の直前）

FILES = {
    "Render":         "src/core/ApplicationRender.cpp",
    "DrawList":       "src/core/ApplicationDrawList.cpp",
    "ScenePass":      "src/core/ApplicationScenePass.cpp",
    "ShadowPasses":   "src/core/ApplicationShadowPasses.cpp",
    "PostChain":      "src/core/ApplicationPostChain.cpp",
    "FrameConstants": "src/core/ApplicationFrameConstants.cpp",
    "FrameCommands":  "src/core/ApplicationFrameCommands.cpp",
    "PrepareFrame":   "src/core/ApplicationPrepareFrame.cpp",
    "ImGuiFrame":     "src/core/ApplicationImGuiFrame.cpp",
    "ProbeCapture":   "src/core/ApplicationProbeCapture.cpp",
}
HEADER = "src/core/ApplicationRenderInternal.h"

DESC = {
    "Render":         "Render() / RenderView() と、フレームの入口・出口",
    "DrawList":       "描画リストの構築（BuildDrawList）と遮蔽カリングの状態 JSON",
    "ScenePass":      "シーンの本パス（RenderSceneMeshes / DrawWorldSprites）",
    "ShadowPasses":   "影と深度のパス（RenderDepthOnlyScene / ComputeCascades）",
    "PostChain":      "ポストチェーン（RenderPostChain）",
    "FrameConstants": "フレーム定数・ライト・デカールの収集",
    "FrameCommands":  "フレーム境界のコマンド実行（ProcessFrameBoundaryCommands）",
    "PrepareFrame":   "フレームの準備（PrepareFrame）",
    "ImGuiFrame":     "エディタ UI の描画（RenderImGuiFrame）",
    "ProbeCapture":   "反射プローブの撮影・カメラ RT・分割ビュー",
}


def load_orig(ref):
    out = subprocess.run(["git", "show", f"{ref}:{ORIG_PATH}"], cwd=ROOT, capture_output=True, check=True).stdout
    return out.decode("utf-8").replace("\r\n", "\n").split("\n")


def comment_start(lines, ln):
    """ln（1 始まり）の直前に連続する // 行があれば、その先頭行。"""
    s = ln
    while s - 1 >= 1 and lines[s - 2].lstrip().startswith("//"):
        s -= 1
    return s


def build_spec(lines):
    """各ファイルの項目リスト。項目: ("add", [行...]) / ("src", a, b) / ("dup", a, b)。a..b は元の 1 始まりの行番号（両端含む）。"""
    starts = []
    for name, ln, dest in FUNC_START:
        cs = comment_start(lines, ln)
        if ln == 9944:
            cs = CONSTEXPR_LINE
        starts.append((name, cs, dest))
    chunks = {d: [] for d in FILES}
    for i, (name, cs, dest) in enumerate(starts):
        end = starts[i + 1][1] - 1 if i + 1 < len(starts) else 10131
        # Render() の直前は「banner（2873-2879）/ 入れ子型（2881-2958）/ static（2960-2961）」。関数の塊から外す
        if name == "ComputeCascades":
            end = 2872
        chunks[dest].append((name, cs, end))
    spec = {}
    pre = lambda d: [("add", ["// ===========================================================================",
                              f"// Application: {DESC[d]}",
                              "// ---------------------------------------------------------------------------",
                              "// ApplicationRender.cpp から関数単位で逐語に移した実装 TU（docs/REFACTOR_MAP.md の R5）。",
                              "// 共有の include / 入れ子型 / 補助関数は ApplicationRenderInternal.h。",
                              "// ===========================================================================",
                              '#include "core/ApplicationRenderInternal.h"']),
                     ("dup", 132, 134)]
    for d in FILES:
        if d == "Render":
            items = [("src", 1, 5), ("add", ['#include "core/ApplicationRenderInternal.h"']), ("src", 132, 134)]
        elif d == "FrameCommands":
            items = [pre(d)[0], ("src", 108, 129), ("dup", 132, 134)]
        else:
            items = pre(d)
        if d == "Render":
            items += [("src", 136, 137), ("src", 191, 221), ("src", 222, 222)]
        if d == "PrepareFrame":
            items += [("dup", 136, 137), ("src", 138, 158), ("dup", 222, 222)]
        for (name, a, b) in chunks[d]:
            if d == "Render" and name == "Render":
                items += [("src", 2873, 2880)]       # banner（2873-2879）
                items += [("src", 2960, 2962)]       # s_editorIconsFeature
            items.append(("src", a, b))
        items.append(("src", 10133, 10133) if d == "Render" else ("dup", 10133, 10133))
        spec[d] = items
    # 共有ヘッダ
    hdr = [("add", ["// ===========================================================================",
                    "// ApplicationRender.cpp の分割（docs/REFACTOR_MAP.md の R5）の共有ヘッダ。",
                    "// ---------------------------------------------------------------------------",
                    "// ・include の一式（旧 ApplicationRender.cpp の先頭からそのまま移した）",
                    "// ・Application の入れ子型 FrameConstants / RenderFrameContext / PostChainInputs（複数の TU が使う）",
                    "// ・複数の TU が使う補助関数（RtHashMix* / ComputeMeshUvScaleOffset）",
                    "// 描画の TU（ApplicationRender*.cpp 以外の Application*.cpp）は include しない。",
                    "// ===========================================================================",
                    "#pragma once"]),
           ("src", 6, 105),
           ("add", ["namespace dx12e", "{", "namespace appdetail", "{"]),
           ("src", 160, 169), ("src", 170, 190),
           ("add", ["} // namespace appdetail"]),
           ("src", 2881, 2958),
           ("add", ["} // namespace dx12e"])]
    spec["__header__"] = hdr
    return spec


def nonblank(s):
    return [x.rstrip() for x in s if x.strip()]


def expand(spec_items, lines):
    """spec の項目から、移動先に入るはずの非空行（編集後）を作る。"""
    out = []
    for it in spec_items:
        if it[0] == "add":
            out += nonblank(it[1])
        else:
            for ln in range(it[1], it[2] + 1):
                t = lines[ln - 1]
                if ln in EDITS:
                    a, b = EDITS[ln]
                    assert a in t, f"EDITS の置換前が元の {ln} 行に無い"
                    t = t.replace(a, b, 1)
                if t.strip():
                    out.append(t.rstrip())
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--orig-ref", default="c1892780")
    ap.add_argument("--dump", action="store_true", help="SPEC の要約を出す")
    args = ap.parse_args()
    lines = load_orig(args.orig_ref)
    spec = build_spec(lines)
    errors = []

    # 1. 元の全行が、非 dup の src で 1 回ずつ覆われている
    covered = collections.Counter()
    for d, items in spec.items():
        for it in items:
            if it[0] == "src":
                for ln in range(it[1], it[2] + 1):
                    covered[ln] += 1
    dropped = []
    for ln, t in enumerate(lines, start=1):
        if not t.strip():
            continue
        c = covered.get(ln, 0)
        if c != 1:
            errors.append(f"元の {ln} 行が {c} 回覆われている（1 回のはず）: {t[:60]}")
        if c == 0:
            dropped.append(ln)

    # 2. 各ファイルの非空行 = SPEC から作った期待値
    all_dest = collections.Counter()
    for d, items in spec.items():
        path = ROOT / (HEADER if d == "__header__" else FILES[d])
        if not path.exists():
            errors.append(f"{path} が無い")
            continue
        got = nonblank(path.read_text(encoding="utf-8").replace("\r\n", "\n").split("\n"))
        want = expand(items, lines)
        all_dest.update(got)
        if got != want:
            for i, (g, w) in enumerate(zip(got, want)):
                if g != w:
                    errors.append(f"{path.name}: {i + 1} 非空行目が違う\n    実際: {g[:100]}\n    期待: {w[:100]}")
                    break
            else:
                errors.append(f"{path.name}: 非空行の数が違う（実際 {len(got)} / 期待 {len(want)}）")

    # 3. 全体の多重集合: 元（編集後）+ 追加行 + 重複行 = 移動先
    expect = collections.Counter()
    for ln, t in enumerate(lines, start=1):
        if t.strip():
            if ln in EDITS:
                t = t.replace(EDITS[ln][0], EDITS[ln][1], 1)
            expect[t.rstrip()] += 1
    extra = 0
    for d, items in spec.items():
        for it in items:
            if it[0] == "add":
                expect.update(nonblank(it[1])); extra += len(nonblank(it[1]))
            elif it[0] == "dup":
                dup = expand([("src", it[1], it[2])], lines)
                expect.update(dup); extra += len(dup)
    if expect != all_dest:
        diff = (expect - all_dest) + (all_dest - expect)
        errors.append(f"全体の多重集合が一致しない（差 {sum(diff.values())} 行）: " + "; ".join(f"{k[:50]!r}" for k in list(diff)[:5]))

    n_src = sum(1 for t in lines if t.strip())
    print(f"元の非空行 {n_src} 行 / 移動先の非空行 {sum(all_dest.values())} 行（うち追加・重複した境界の行 {extra} 行）")
    print(f"編集した元の行: {sorted(EDITS)}（inline を足しただけ）")
    for d, items in spec.items():
        path = HEADER if d == "__header__" else FILES[d]
        srcs = [f"{it[1]}-{it[2]}" for it in items if it[0] == "src"]
        print(f"  {path}: 元の行 " + ", ".join(srcs))
    if errors:
        print("\nNG:")
        for e in errors:
            print("  " + e)
        return 1
    print("OK: 移動は逐語（元に無い行は SPEC の追加行と境界の重複行だけ）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
