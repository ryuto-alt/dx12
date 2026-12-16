#pragma once
// ===== UI v2（A+ / Graphite Gauge 第 2 版）のトークン =====
// 正本: assets/editor/theme/aplus/tokens.json（identity/ui-v2/aplus/tokens.json の写し）。
// このヘッダは手書きで、値が正本と一致することを tests/ui_v2_test.cpp（UiV2Tests）が確かめる（kColorTable / kNumberTable）。
// 色は 0xRRGGBBAA。ImGui の ImU32（ABGR）へは ToImU32() で変換する。
// 依存なし（imgui.h を読まない）ので、どの TU からも include してよい。

#include <cstdint>

namespace dx12e::ui::v2::tok
{

using Rgba = uint32_t;   // 0xRRGGBBAA

constexpr Rgba Hex6(uint32_t rgb) { return (rgb << 8) | 0xFFu; }

// ImGui の ImU32（0xAABBGGRR）へ。
constexpr uint32_t ToImU32(Rgba c)
{
    return ((c & 0xFFu) << 24) | (((c >> 8) & 0xFFu) << 16) | (((c >> 16) & 0xFFu) << 8) | ((c >> 24) & 0xFFu);
}
// alpha だけ差し替える（0..255）。
constexpr Rgba WithAlpha(Rgba c, uint32_t a) { return (c & 0xFFFFFF00u) | (a & 0xFFu); }

// ---- 面の段 ----
inline constexpr Rgba kGroove  = 0x090908FF;
inline constexpr Rgba kS0      = 0x121211FF;
inline constexpr Rgba kS1      = 0x1B1A19FF;
inline constexpr Rgba kS2      = 0x232220FF;
inline constexpr Rgba kS3      = 0x2C2B28FF;
inline constexpr Rgba kS4      = 0x363430FF;
inline constexpr Rgba kPopup   = 0x2A2927FF;
inline constexpr Rgba kWell    = 0x131312FF;
inline constexpr Rgba kView    = 0x0F0F0EFF;
inline constexpr Rgba kSel     = 0x34322EFF;
inline constexpr Rgba kZebra   = 0x1F1E1CFF;
inline constexpr Rgba kCode    = 0x161615FF;

// ---- 線 ----
inline constexpr Rgba kLineHair   = 0x2A2926FF;
inline constexpr Rgba kLineStrong = 0x3D3B37FF;
inline constexpr Rgba kLineRing   = 0x4A4843FF;
inline constexpr Rgba kLineHi     = 0xFFFFFF0D;
inline constexpr Rgba kLineHi2    = 0xFFFFFF1A;

// ---- 文字 ----
inline constexpr Rgba kT1  = 0xEDE9E1FF;
inline constexpr Rgba kT2  = 0xD2CDC4FF;
inline constexpr Rgba kT3  = 0xB4AFA6FF;
inline constexpr Rgba kT4  = 0xA39E94FF;
inline constexpr Rgba kTDis = 0x8A857BFF;

// ---- アクセント ----
inline constexpr Rgba kAcc           = 0xF0C23BFF;
inline constexpr Rgba kAccHover      = 0xF6D265FF;
inline constexpr Rgba kOnAcc         = 0x1C1705FF;
inline constexpr Rgba kAccBg         = 0xF0C23B1F;
inline constexpr Rgba kPrimary       = 0xE9E5DDFF;
inline constexpr Rgba kPrimaryHover  = 0xF7F4EEFF;
inline constexpr Rgba kPrimaryActive = 0xCFCAC1FF;
inline constexpr Rgba kPrimaryFg     = 0x171614FF;
inline constexpr Rgba kFocus         = 0xEDE9E1FF;

// ---- 状態 ----
inline constexpr Rgba kInfo    = 0x9DBBE0FF;
inline constexpr Rgba kInfoBg  = 0x8FB0D61A;
inline constexpr Rgba kOk      = 0x9CCB8AFF;
inline constexpr Rgba kOkBg    = 0x9CCB8A1A;
inline constexpr Rgba kWarn    = 0xEBA765FF;
inline constexpr Rgba kWarnBg  = 0xEBA7651C;
inline constexpr Rgba kBad     = 0xF2688FFF;
inline constexpr Rgba kBadText = 0xFF8AAAFF;
inline constexpr Rgba kBadBg   = 0xEC54801C;
inline constexpr Rgba kBadEdge = 0xEC548066;

// ---- 軸 ----
inline constexpr Rgba kAxisX = 0xE98A93FF;
inline constexpr Rgba kAxisY = 0xB4E08EFF;
inline constexpr Rgba kAxisZ = 0x86AEEAFF;

// ---- 影の補助色（elevation の文字列から）----
inline constexpr Rgba kEdgeE1 = 0x46443FFF;   // e1 / e2 の 1px の縁
inline constexpr Rgba kEdgeE3 = 0x4A4843FF;   // e3 の縁
inline constexpr Rgba kRaisedRing = 0x3F3D38FF;   // ボタンの凸の縁
inline constexpr Rgba kWellRing   = 0x2C2B28FF;   // 入力欄の凹みの縁

// ---- 透明・暗幕（R3: 直書きの ImVec4(0,0,0,..) を置き換える）----
inline constexpr Rgba kClear = 0x00000000;
inline constexpr Rgba kScrim = 0x00000094;   // モーダルの暗幕（黒 58%。見本 modal.png）

// ---- 半径（px、論理）----
inline constexpr float kRadiusXs = 3.0f;
inline constexpr float kRadiusS = 4.0f;
inline constexpr float kRadiusM = 6.0f;
inline constexpr float kRadiusL = 8.0f;
inline constexpr float kRadiusFloating = 10.0f;
inline constexpr float kRadiusPill = 11.0f;

// ---- 影の 2 層（オフセット y、ぼかし、色）。論理 px ----
struct ShadowLayer { float dy; float blur; Rgba color; };
struct Elevation { Rgba edge; ShadowLayer wide; ShadowLayer narrow; };
inline constexpr Elevation kE1{ kEdgeE1, { 8.0f, 24.0f, 0x000000A0 }, { 2.0f, 4.0f, 0x00000080 } };
inline constexpr Elevation kE2{ kEdgeE1, { 28.0f, 64.0f, 0x000000B0 }, { 4.0f, 12.0f, 0x00000080 } };
inline constexpr Elevation kE3{ kEdgeE3, { 36.0f, 80.0f, 0x000000D0 }, { 6.0f, 16.0f, 0x00000080 } };

// ---- 動き（ms）----
inline constexpr float kMsHover = 90.0f;
inline constexpr float kMsPress = 60.0f;
inline constexpr float kMsTab = 120.0f;
inline constexpr float kMsMenuIn = 120.0f;
inline constexpr float kMsCollapse = 160.0f;
inline constexpr float kMsPopupIn = 200.0f;
inline constexpr float kMsModalIn = 200.0f;
inline constexpr float kMsModalDelay = 40.0f;
inline constexpr float kMsExit = 140.0f;
inline constexpr float kMsToastIn = 240.0f;
inline constexpr float kMsToastOut = 160.0f;
inline constexpr float kMsPage = 280.0f;
inline constexpr float kMsGaugeStep = 420.0f;
inline constexpr float kReducedMotionMs = 1.0f;

struct Bezier { float x1, y1, x2, y2; };
inline constexpr Bezier kEase{ 0.2f, 0.8f, 0.2f, 1.0f };
inline constexpr Bezier kEaseIn{ 0.4f, 0.0f, 1.0f, 1.0f };

// ---- 計器 ----
inline constexpr Rgba kCellOn = 0xD2CDC4FF;
inline constexpr Rgba kCellOff = 0x34322FFF;
inline constexpr float kCellW = 4.0f, kCellGap = 2.0f, kCellH = 10.0f;
inline constexpr int   kCellsDefault = 12;
inline constexpr int   kDialTicks = 100;
inline constexpr float kDialSweepDeg = 270.0f;

// ---- 寸法（標準密度）----
inline constexpr float kRowH = 32.0f, kControlH = 34.0f, kFieldH = 40.0f, kTabH = 42.0f;
inline constexpr float kDockGap = 2.0f, kPanelPad = 16.0f;

// ---- 正本との照合表（テストが tokens.json の同じ場所を読んで比べる）----
struct ColorEntry { const char* path; Rgba value; };
inline constexpr ColorEntry kColorTable[] = {
    {"surface_tiers.groove.value", kGroove}, {"surface_tiers.s0_chrome.value", kS0}, {"surface_tiers.s1_panel.value", kS1},
    {"surface_tiers.s2_header.value", kS2}, {"surface_tiers.s3_control.value", kS3}, {"surface_tiers.s4_pressed.value", kS4},
    {"surface_tiers.popup.value", kPopup}, {"surface_tiers.well.value", kWell}, {"surface_tiers.view.value", kView},
    {"surface_tiers.sel.value", kSel}, {"surface_tiers.zebra.value", kZebra}, {"surface_tiers.code.value", kCode},
    {"color.line.hair", kLineHair}, {"color.line.strong", kLineStrong}, {"color.line.ring", kLineRing},
    {"color.line.hi", kLineHi}, {"color.line.hi2", kLineHi2},
    {"color.text.t1", kT1}, {"color.text.t2", kT2}, {"color.text.t3", kT3}, {"color.text.t4", kT4}, {"color.text.tdis", kTDis},
    {"color.accent.acc", kAcc}, {"color.accent.acc-hover", kAccHover}, {"color.accent.on-acc", kOnAcc}, {"color.accent.acc-bg", kAccBg},
    {"color.accent.primary", kPrimary}, {"color.accent.primary-hover", kPrimaryHover}, {"color.accent.primary-active", kPrimaryActive},
    {"color.accent.primary-fg", kPrimaryFg}, {"color.accent.focus", kFocus},
    {"color.status.info", kInfo}, {"color.status.info-bg", kInfoBg}, {"color.status.ok", kOk}, {"color.status.ok-bg", kOkBg},
    {"color.status.warn", kWarn}, {"color.status.warn-bg", kWarnBg}, {"color.status.bad", kBad}, {"color.status.bad-text", kBadText},
    {"color.status.bad-bg", kBadBg}, {"color.status.bad-edge", kBadEdge},
    {"color.axis.x", kAxisX}, {"color.axis.y", kAxisY}, {"color.axis.z", kAxisZ},
    {"instruments.cells.on", kCellOn}, {"instruments.cells.off", kCellOff},
};

struct NumberEntry { const char* path; float value; const char* unit; };   // unit: "px" / "ms" / "" （json の文字列から数値だけ取り出して比べる）
inline constexpr NumberEntry kNumberTable[] = {
    {"radius.xs", kRadiusXs, "px"}, {"radius.s", kRadiusS, "px"}, {"radius.m", kRadiusM, "px"}, {"radius.l", kRadiusL, "px"},
    {"radius.floating", kRadiusFloating, "px"},
    {"motion.hover.duration", kMsHover, "ms"}, {"motion.press.duration", kMsPress, "ms"}, {"motion.tab.duration", kMsTab, "ms"},
    {"motion.menu_in.duration", kMsMenuIn, "ms"}, {"motion.collapse.duration", kMsCollapse, "ms"},
    {"motion.popup_in.duration", kMsPopupIn, "ms"}, {"motion.modal_in.duration", kMsModalIn, "ms"},
    {"motion.modal_in.delay", kMsModalDelay, "ms"}, {"motion.exit.duration", kMsExit, "ms"},
    {"motion.toast_in.duration", kMsToastIn, "ms"}, {"motion.toast_out.duration", kMsToastOut, "ms"},
    {"motion.page.duration", kMsPage, "ms"}, {"motion.gauge_step.duration", kMsGaugeStep, "ms"},
    {"density.standard.row", kRowH, "px"}, {"density.standard.control", kControlH, "px"},
    {"density.standard.field", kFieldH, "px"}, {"density.standard.tab", kTabH, "px"},
    {"instruments.cells.default_cells", static_cast<float>(kCellsDefault), ""},
};

// elevation の文字列（"0 0 0 1px #46443F, 0 8px 24px #000000a0, 0 2px 4px #00000080"）から、出てくる #色 と dy / blur の並びを取り出して比べる。
struct ElevationEntry { const char* path; const Elevation* value; };
inline constexpr ElevationEntry kElevationTable[] = {
    {"elevation.e1_menu_tooltip", &kE1}, {"elevation.e2_floating_window", &kE2}, {"elevation.e3_modal", &kE3},
};

} // namespace dx12e::ui::v2::tok
