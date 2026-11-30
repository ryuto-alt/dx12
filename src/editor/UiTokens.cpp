// 直書き色の置き場の本体（W2-A9）。仕様は UiTokens.h。
// ここは「テーマの定義そのもの」なので、色の値を直接書いてよい（tests/ui_token_lint_test.cpp が除外している）。
// 旧テーマの値は、各パネルに書かれていた従来の値をそのまま移した（旧テーマの UI ゴールデンがビット一致するため。数値は変えない）。
#include "editor/UiTokens.h"

#include "editor/EditorTheme.h"
#include "editor/ThemeGraphite.gen.h"

#include <algorithm>

namespace dx12e::ui::tok
{

namespace th = dx12e::theme;

namespace
{
// 0..255 の 4 つ組（IM_COL32 と同じ値）→ ImVec4。ColorConvertFloat4ToU32 で元の整数へ戻る。
ImVec4 L8(int r, int g, int b, int a)
{
    return ImVec4(static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f, static_cast<float>(b) / 255.0f,
                  static_cast<float>(a) / 255.0f);
}
// 小数の 4 つ組（旧コードの ImVec4(r, g, b, a) と同じ値）
ImVec4 Lf(float r, float g, float b, float a) { return ImVec4(r, g, b, a); }
ImVec4 WithA(ImVec4 c, int a8) { c.w = static_cast<float>(a8) / 255.0f; return c; }
ImVec4 Opaque(ImVec4 c) { c.w = 1.0f; return c; }
ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t)
{
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, 1.0f);
}

ImVec4 Def(K k)
{
    const th::Spec& sp = th::CurrentSpec();
    const bool G = sp.gg != nullptr;          // Graphite（登録の無い環境のスタブは旧値）
    const th::gg::GgSpec& g = th::gg::kGgSpec;
    const th::Palette& p = sp.pal;
    const th::Extra& e = sp.ext;
    const th::Variant v = th::CurrentVariant();

    switch (k)
    {
    case K::Clear:       return ImVec4();
    case K::HiWhite:     return G ? p.text : L8(255, 255, 255, 255);
    case K::Black:       return G ? Opaque(g.viewport.iconHalo) : L8(0, 0, 0, 255);
    case K::RowZebra:    return G ? p.tableRowAlt : th::Hex(0xffffff, 0.02f);
    case K::LabelShadow: return G ? g.viewport.iconHalo : L8(0, 0, 0, 200);
    case K::HandleHalo:  return G ? g.viewport.iconHalo : L8(0, 0, 0, 160);
    case K::DropTint:    return G ? g.status.infoBg : Lf(0.2f, 0.4f, 0.8f, 0.1f);

    case K::GuideFrame:  return G ? g.viewport.gridOrigin : L8(255, 255, 255, 70);
    case K::GuideThird:  return G ? g.viewport.gridMajor : L8(255, 255, 255, 45);
    case K::GuideCross:  return G ? g.viewport.handle : L8(255, 220, 60, 200);

    // 文字の状態色（Graphite は status 系の文字色 1 色に畳む）
    case K::TextWarnA:   return G ? e.warnText : Lf(1.0f, 0.6f, 0.4f, 1.0f);
    case K::TextWarnB:   return G ? e.warnText : Lf(1.0f, 0.65f, 0.2f, 1.0f);
    case K::TextWarnC:   return G ? e.warnText : Lf(1.0f, 0.75f, 0.3f, 1.0f);
    case K::TextWarnD:   return G ? e.warnText : Lf(1.0f, 0.75f, 0.35f, 1.0f);
    case K::TextWarnE:   return G ? e.warnText : Lf(1.0f, 0.62f, 0.45f, 1.0f);
    case K::TextWarnF:   return G ? e.warnText : Lf(0.95f, 0.75f, 0.35f, 1.0f);
    case K::TextWarnG:   return G ? e.warnText : Lf(1.0f, 0.55f, 0.4f, 1.0f);
    case K::TextBadA:    return G ? e.badText : Lf(1.0f, 0.4f, 0.4f, 1.0f);
    case K::TextBadB:    return G ? e.badText : Lf(1.0f, 0.45f, 0.40f, 1.0f);
    case K::TextBadC:    return G ? e.badText : Lf(1.0f, 0.42f, 0.38f, 1.0f);
    case K::TextBadD:    return G ? e.badText : Lf(1.0f, 0.3f, 0.3f, 1.0f);
    case K::TextBadE:    return G ? e.badText : Lf(1.0f, 0.55f, 0.5f, 1.0f);
    case K::TextBadF:    return G ? e.badText : Lf(1.0f, 0.45f, 0.45f, 1.0f);
    case K::TextBadSoft: return G ? e.badText : Lf(1.0f, 0.5f, 0.5f, 1.0f);
    case K::TextGoodSoft: return G ? p.good : Lf(0.5f, 0.9f, 0.5f, 1.0f);
    case K::TextGoodMid: return G ? p.good : Lf(0.45f, 0.85f, 0.55f, 1.0f);
    case K::TextGoodC:   return G ? p.good : Lf(0.5f, 1.0f, 0.6f, 1.0f);
    case K::TextVirtual: return G ? p.textDim : Lf(0.7f, 0.7f, 0.75f, 1.0f);
    case K::TextPrefab:  return G ? g.kind.prefabText : Lf(0.55f, 0.85f, 0.95f, 1.0f);
    case K::TextInfoB:   return G ? e.info : Lf(0.55f, 0.85f, 1.0f, 1.0f);
    case K::ScriptRunning: return G ? p.good : Lf(0.4f, 1.0f, 0.4f, 1.0f);
    case K::ScriptIdle:  return G ? p.textDim : Lf(0.7f, 0.7f, 0.7f, 1.0f);

    case K::HwOk:        return G ? p.good : Lf(0.45f, 0.85f, 0.50f, 1.0f);
    case K::HwWarn:      return G ? e.warnText : Lf(1.00f, 0.80f, 0.35f, 1.0f);
    case K::HwErr:       return G ? e.badText : Lf(1.00f, 0.45f, 0.40f, 1.0f);
    case K::HwIdle:      return G ? p.textDim : Lf(0.65f, 0.65f, 0.68f, 1.0f);

    case K::PrefabBannerBg: return G ? p.bg2 : Lf(0.16f, 0.20f, 0.26f, 1.0f);
    case K::IssueWellBg: return G ? Mix(p.inputBg, p.bad, 0.12f) : Lf(0.16f, 0.10f, 0.10f, 1.0f);
    case K::ThumbPlaceholder: return G ? p.bg3 : L8(38, 40, 46, 255);
    case K::ChipActiveBtn: return G ? p.btnActive : Lf(0.3f, 0.5f, 0.8f, 1.0f);
    case K::MuteBtn:     return G ? p.bad : Lf(0.75f, 0.25f, 0.2f, 1.0f);
    case K::RecordBtn:   return G ? p.bad : Lf(0.75f, 0.18f, 0.18f, 1.0f);
    case K::CloseHoverBg: return G ? p.bad : L8(232, 17, 35, 255);
    case K::CloseHoverFg: return G ? p.text : L8(255, 255, 255, 255);
    case K::DiscardBtn:      return G ? Mix(p.bg3, p.bad, 0.35f) : Lf(0.45f, 0.18f, 0.18f, 1.0f);
    case K::DiscardBtnHover: return G ? Mix(p.bg3, p.bad, 0.50f) : Lf(0.60f, 0.22f, 0.22f, 1.0f);

    case K::MeterHot:    return G ? p.bad : L8(235, 80, 70, 255);
    case K::MeterWarn:   return G ? p.warn : L8(235, 200, 70, 255);   // Graphite は status.warn（黄の予算の外）
    case K::MeterOk:     return G ? p.good : L8(90, 200, 120, 255);
    case K::MeterWell:   return G ? p.bg0 : L8(24, 26, 30, 255);

    case K::SwatchDynamic:   return G ? Opaque(g.viewport.collider) : Lf(0.0f, 1.0f, 0.0f, 1.0f);
    case K::SwatchStatic:    return G ? Opaque(g.viewport.frustum) : Lf(0.5f, 0.5f, 1.0f, 1.0f);
    case K::SwatchKinematic: return G ? Opaque(g.viewport.lightRange) : Lf(1.0f, 1.0f, 0.0f, 1.0f);
    case K::SwatchCharacter: return G ? p.warn : Lf(1.0f, 0.6f, 0.0f, 1.0f);
    case K::SwatchTrigger:   return G ? g.kind.texture : Lf(1.0f, 0.35f, 1.0f, 1.0f);
    case K::SwatchOrphan:    return G ? p.bad : Lf(1.0f, 0.25f, 0.25f, 1.0f);

    // ブラシ: 待機の十字 = viewport.handle、半径の輪 = viewport.lightRange（final にブラシ専用のトークンが無いため。EXEC §2.12 の O3）
    case K::BrushErase:  return G ? WithA(p.bad, 230) : L8(255, 110, 92, 230);
    case K::BrushAdd:    return G ? WithA(p.good, 230) : L8(120, 230, 130, 230);
    case K::BrushRingSculpt:    return G ? g.viewport.lightRange : L8(126, 204, 255, 220);
    case K::BrushHandleSculpt:  return G ? g.viewport.handle : L8(126, 204, 255, 220);
    case K::BrushRingTerrain:   return G ? g.viewport.lightRange : L8(255, 214, 92, 220);
    case K::BrushHandleTerrain: return G ? g.viewport.handle : L8(255, 214, 92, 220);

    case K::PreviewLabelBg:  return G ? g.viewport.labelBg : L8(12, 14, 20, 200);
    case K::PreviewLabelBg2: return G ? g.viewport.labelBg : L8(8, 9, 14, 205);
    case K::PreviewWell:     return G ? p.bg0 : L8(18, 19, 24, 255);
    case K::PreviewFrame:    return G ? p.borderStrong : L8(70, 72, 82, 255);
    case K::SceneTagA:       return G ? e.info : L8(90, 175, 235, 255);
    case K::SceneTagB:       return G ? g.kind.texture : L8(150, 120, 235, 255);
    case K::TileLabel:       return G ? p.textMid : L8(205, 205, 212, 255);
    case K::TileLabelSel:    return G ? p.text : L8(120, 190, 255, 255);
    case K::TileEdge:        return G ? p.border : L8(64, 65, 74, 180);
    case K::TileEdgeHover:   return G ? p.inputBorderHover : L8(150, 152, 162, 220);
    case K::TileEdgeSel:     return G ? g.viewport.selOutline : L8(60, 140, 245, 255);

    // UI エディタのキャンバス（旧アクセントの青 #4C8DFF は Graphite では使わない）
    case K::UiEdSel:         return G ? g.viewport.selOutline : L8(76, 141, 255, 255);
    case K::UiEdHandle:      return G ? g.viewport.handle : L8(255, 255, 255, 255);
    case K::UiEdHandleHot:   return G ? g.axis.hot : L8(255, 204, 26, 255);   // final に viewport.handleHot が無いので axis.hot（ホバー・ドラッグの色）
    case K::UiEdHover:       return G ? g.viewport.hoverOutline : L8(200, 200, 200, 160);
    case K::UiEdAnchor:      return G ? g.viewport.handle : L8(255, 255, 255, 210);
    case K::UiEdScreenBorder: return G ? p.borderStrong : L8(110, 110, 120, 255);
    case K::UiEdRegionBg:    return G ? p.bg0 : L8(24, 24, 27, 255);
    case K::UiEdScreenBgA:   return G ? g.viewport.bgMid : L8(38, 38, 42, 255);
    case K::UiEdScreenBgB:   return G ? g.viewport.bgLow : L8(32, 32, 36, 255);
    case K::UiEdGrid:        return G ? g.viewport.gridMinor : L8(255, 255, 255, 14);
    case K::UiEdGuide:       return G ? g.viewport.dimLine : L8(255, 70, 160, 220);
    case K::UiEdHintStrong:  return G ? p.textDim : L8(255, 255, 255, 170);
    case K::UiEdHintWeak:    return G ? p.textFaint : L8(255, 255, 255, 110);
    case K::UiEdHintFaint:   return G ? p.textFaint : L8(255, 255, 255, 90);

    case K::AiSeen:          return G ? WithA(p.bad, 220) : L8(255, 70, 60, 220);
    case K::AiVisible:       return G ? WithA(p.warn, 220) : L8(255, 170, 40, 220);
    case K::AiSight:         return G ? WithA(e.info, 170) : L8(255, 230, 90, 170);
    case K::AiNear:          return G ? WithA(e.info, 90) : L8(255, 230, 90, 90);
    case K::AiRayIdle:       return G ? g.viewport.iconDim : L8(150, 150, 150, 90);
    case K::AiRayBlocked:    return G ? WithA(p.bad, 220) : L8(255, 60, 60, 220);
    case K::AiRayClear:      return G ? WithA(p.good, 230) : L8(60, 255, 120, 230);
    case K::AiHeardOccluded: return G ? Opaque(g.viewport.frustum) : L8(120, 160, 255, 255);
    case K::AiHeard:         return G ? Opaque(g.viewport.audioRange) : L8(90, 220, 255, 255);
    case K::AiLastKnown:     return G ? WithA(e.badText, 230) : L8(255, 120, 220, 230);
    case K::AiPath:          return G ? WithA(e.info, 200) : L8(80, 220, 255, 200);
    case K::AiLabelBg:       return G ? g.viewport.labelBg : L8(10, 10, 14, 170);
    case K::AiLabelText:     return G ? p.text : L8(255, 255, 255, 255);
    case K::AiTopAction:     return G ? p.text : L8(255, 230, 120, 255);
    case K::AiOtherAction:   return G ? p.textDim : L8(200, 200, 200, 255);

    case K::TlBg:        return G ? p.bg1 : L8(28, 28, 32, 255);
    case K::TlRangeBg:   return G ? p.bg2 : L8(38, 38, 44, 255);
    case K::TlTick:      return G ? g.timeline.tick : L8(70, 70, 80, 160);
    case K::TlTickLabel: return G ? p.textDim : L8(160, 160, 175, 255);
    case K::TlRulerLine: return G ? g.timeline.tickMajor : L8(90, 90, 100, 255);
    case K::TlRowSel:    return G ? p.selection : L8(60, 70, 95, 120);
    case K::TlRowSep:    return G ? p.border : L8(55, 55, 62, 255);
    case K::TlKeyLink:   return G ? g.timeline.key : L8(150, 130, 70, 180);
    case K::TlEvent:     return G ? p.good : L8(120, 220, 140, 255);
    case K::TlPlayhead:  return G ? p.accent : L8(255, 90, 90, 230);
    case K::KeyFill:     return G ? g.timeline.key : L8(210, 170, 70, 255);
    case K::KeyFillSel:  return G ? g.timeline.keySel : L8(255, 220, 120, 255);
    case K::KeyEdge:     return G ? g.timeline.keyEdge : L8(40, 40, 40, 255);
    case K::KeyEdgeSel:  return G ? g.timeline.keySel : L8(255, 255, 255, 255);

    case K::NodeBadgeInk: return G ? p.bg0 : L8(20, 20, 24, 240);
    case K::KeyCapInk:   return G ? p.onAccent : L8(6, 16, 31, 255);
    case K::VariantBEdge: return th::Hex(0xC8D2FF);

    // プレビュー描画の背景の消去色は内容の色。Graphite でも変えない
    case K::PreviewClearMat:   return Lf(0.05f, 0.05f, 0.06f, 1.0f);
    case K::PreviewClearTrans: return Lf(0.02f, 0.02f, 0.03f, 1.0f);
    case K::PreviewClearVfx:   return Lf(0.03f, 0.03f, 0.045f, 1.0f);
    case K::ThumbClear:        return Lf(0.15f, 0.15f, 0.18f, 1.0f);

    case K::AxisX:       return G ? g.axis.x : (v == th::Variant::C ? L8(184, 118, 114, 255) : L8(226, 84, 84, 255));
    case K::AxisY:       return G ? g.axis.y : (v == th::Variant::C ? L8(148, 176, 128, 255) : L8(126, 204, 88, 255));
    case K::AxisZ:       return G ? g.axis.z : (v == th::Variant::C ? L8(124, 148, 194, 255) : L8(84, 132, 240, 255));
    case K::AxisW:       return G ? p.textDim : (v == th::Variant::C ? L8(150, 150, 150, 255) : L8(160, 162, 170, 255));
    case K::Count:       break;
    }
    return ImVec4();
}
} // namespace

ImVec4 V(K k, int a8)
{
    ImVec4 c = Def(k);
    if (a8 >= 0) c.w = static_cast<float>(std::min(a8, 255)) / 255.0f;
    return c;
}

ImU32 U(K k, int a8) { return ImGui::ColorConvertFloat4ToU32(V(k, a8)); }

void Fill4(K k, float out[4])
{
    const ImVec4 c = V(k);
    out[0] = c.x; out[1] = c.y; out[2] = c.z; out[3] = c.w;
}

ImU32 AxisU32(int axis)
{
    static constexpr K kAxes[4] = { K::AxisX, K::AxisY, K::AxisZ, K::AxisW };
    return U(kAxes[axis < 0 ? 0 : (axis > 3 ? 3 : axis)]);
}

float AxisTagW()
{
    const th::Spec& sp = th::CurrentSpec();
    return sp.gg ? th::Px(static_cast<float>(th::gg::kGgSpec.layout.axisTagW)) : 0.0f;
}

float InspectorLabelW()
{
    const th::Spec& sp = th::CurrentSpec();
    return sp.gg ? th::Px(static_cast<float>(th::gg::kGgSpec.layout.inspectorLabelW)) : 0.0f;
}

ImVec4 White() { return L8(255, 255, 255, 255); }
ImVec4 Black() { return L8(0, 0, 0, 255); }

} // namespace dx12e::ui::tok
