#pragma once

// 直書き色の置き場（W2-A9 / GG-5）。パネルの描画コードは色を直接書かず、ここの名前（ui::tok::K）で引く。
//   ・旧テーマ（ネオン / B / C）: 従来のコードに書いてあった値と同じ（旧テーマの UI はビット一致）。
//   ・Graphite: ThemeGraphite.gen.h の kGgSpec（viewport / timeline / axis / status / chrome）と Palette から引く。
// 値の定義は UiTokens.cpp だけ（テーマ本体と同じ扱い。tests/ui_token_lint_test.cpp の IsThemeSource）。
// ★テーマ切替に追従するよう、色は「使う時点」で引く。static / constexpr に色の値をキャッシュしない（constexpr Lazy は可）。
// ★重ヘッダ（UiWidgets.h）から include されるので、ここは imgui.h だけに依存する。

#include <imgui.h>

#include <cstdint>

namespace dx12e::ui::tok
{

enum class K : uint16_t
{
    // ---- 共通 ----
    Clear,          // 完全な透明（ImGui の面を消すとき）
    HiWhite,        // 白の重ね（面のハイライト）。U(K::HiWhite, a8) で alpha を指定する。Graphite は text 色
    Black,          // 影・縁取りの黒。U(K::Black, a8)
    RowZebra,       // 表の縞（ごく薄い白）
    LabelShadow,    // 文字の影
    HandleHalo,     // ハンドルの縁取り
    DropTint,       // ドラッグ中のドロップ先の面
    // ---- カメラのガイド ----
    GuideFrame, GuideThird, GuideCross,
    // ---- 文字の状態色（旧テーマの値が箇所ごとに違うので記号を分ける。Graphite は全部 status 系の 1 色）----
    TextWarnA, TextWarnB, TextWarnC, TextWarnD, TextWarnE, TextWarnF, TextWarnG,
    TextBadA, TextBadB, TextBadC, TextBadD, TextBadE, TextBadF, TextBadSoft,
    TextGoodSoft, TextGoodMid, TextGoodC,
    TextVirtual, TextPrefab, TextInfoB,
    ScriptRunning, ScriptIdle,
    // ---- ハードウェア窓 ----
    HwOk, HwWarn, HwErr, HwIdle,
    // ---- 面 ----
    PrefabBannerBg, IssueWellBg, ThumbPlaceholder, ChipActiveBtn, MuteBtn, RecordBtn,
    CloseHoverBg, CloseHoverFg, DiscardBtn, DiscardBtnHover,
    // ---- ミキサーのメーター ----
    MeterHot, MeterWarn, MeterOk, MeterWell,
    // ---- 物理デバッグの凡例 ----
    SwatchDynamic, SwatchStatic, SwatchKinematic, SwatchCharacter, SwatchTrigger, SwatchOrphan,
    // ---- 地形 / スカルプト / 植生のブラシ ----
    BrushErase, BrushAdd, BrushRingSculpt, BrushHandleSculpt, BrushRingTerrain, BrushHandleTerrain,
    // ---- プレビュー / タイル ----
    PreviewLabelBg, PreviewLabelBg2, PreviewWell, PreviewFrame, SceneTagA, SceneTagB,
    TileLabel, TileLabelSel, TileEdge, TileEdgeHover, TileEdgeSel,
    // ---- UI エディタのキャンバス ----
    UiEdSel, UiEdHandle, UiEdHandleHot, UiEdHover, UiEdAnchor, UiEdScreenBorder, UiEdRegionBg,
    UiEdScreenBgA, UiEdScreenBgB, UiEdGrid, UiEdGuide, UiEdHintStrong, UiEdHintWeak, UiEdHintFaint,
    // ---- AI デバッグ（ビューポートの上の線）----
    AiSeen, AiVisible, AiSight, AiNear, AiRayIdle, AiRayBlocked, AiRayClear, AiHeardOccluded, AiHeard,
    AiLastKnown, AiPath, AiLabelBg, AiLabelText, AiTopAction, AiOtherAction,
    // ---- タイムライン ----
    TlBg, TlRangeBg, TlTick, TlTickLabel, TlRulerLine, TlRowSel, TlRowSep, TlKeyLink, TlEvent,
    TlPlayhead, KeyFill, KeyFillSel, KeyEdge, KeyEdgeSel,
    // ---- ノードグラフ ----
    NodeBadgeInk, KeyCapInk,
    // ---- 部品 ----
    VariantBEdge,
    // ---- 内容を表す色（プレビュー描画の背景の消去色。テーマで変えない。Fill4 で float[4] へ）----
    PreviewClearMat, PreviewClearTrans, PreviewClearVfx, ThumbClear,
    // ---- 軸（PropertyGrid の色帯。旧テーマは C だけ彩度を落とす）----
    AxisX, AxisY, AxisZ, AxisW,
    Count
};

// ImVec4 / ImU32（ImGui::ColorConvertFloat4ToU32 と同じ丸め。style.Alpha は掛けない）。
// a8 >= 0 なら alpha をその値（0..255）で置き換える。
ImVec4 V(K k, int a8 = -1);
ImU32  U(K k, int a8 = -1);

// RGBA を float[4] へ（レンダーターゲットの消去色など、ImGui の外へ渡す色）。
void Fill4(K k, float out[4]);

// 軸の色（0:X 1:Y 2:Z 3:W）。
ImU32 AxisU32(int axis);
// Graphite の軸札の幅（物理 px）。旧テーマは 0（札を出さず、従来の細い色帯）。
float AxisTagW();
// Graphite のインスペクターのラベル列の幅（物理 px。inspectorLabelW）。旧テーマは 0（従来の比率）。
float InspectorLabelW();

// テーマに依らない定数（static 初期化から呼んでよい）
ImVec4 White();
ImVec4 Black();

// static / constexpr な変数名のまま使うための遅延評価の色。ImVec4 / ImU32 へ暗黙変換する。
struct Lazy
{
    K k;
    operator ImVec4() const { return V(k); }
};
struct LazyU
{
    K k;
    operator ImU32() const { return U(k); }
};

} // namespace dx12e::ui::tok
