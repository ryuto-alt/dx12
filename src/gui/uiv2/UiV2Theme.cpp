#include "gui/uiv2/UiV2Theme.h"

#include "editor/EditorTheme.h"
#include "gui/uiv2/UiShapes.h"

namespace dx12e::ui::v2
{
namespace
{
bool g_dense = false;
// 見本（aplus/tokens.json の density）。標準: 行 32 / 部品 34 / 部品見出し 42 / タブ 42 / ツールバー 58 / タイトル 40 / ステータス 38。
// 詰め: 行 26（見本は 28 だが指示で 26）/ 部品 30 / 見出し 36 / タブ 36 / ツールバー 50 / タイトル 40 / ステータス 34。
constexpr DensityMetrics kStandard{32.0f, 34.0f, 42.0f, 42.0f, 58.0f, 40.0f, 38.0f};
constexpr DensityMetrics kDense{26.0f, 30.0f, 36.0f, 36.0f, 50.0f, 40.0f, 34.0f};
} // namespace

bool Active() { return ShapeStore::Get().Enabled(); }
bool Dense() { return g_dense; }
void SetDense(bool on) { g_dense = on; }
const DensityMetrics& Metrics() { return g_dense ? kDense : kStandard; }

void PatchTheme()
{
    namespace th = ::dx12e::theme;
    th::Bg0 = V4(tok::kS0); th::Bg1 = V4(tok::kS1); th::Bg2 = V4(tok::kS2); th::Bg3 = V4(tok::kS3); th::Bg4 = V4(tok::kS4);
    th::InputBg = V4(tok::kWell); th::InputBgHover = V4(0x171716FF); th::InputBgActive = V4(0x171716FF);
    th::InputBorder = V4(tok::kWellRing); th::InputBorderHover = V4(tok::kEdgeE1);
    th::Border = V4(tok::kLineHair); th::BorderStrong = V4(tok::kLineStrong);
    th::Accent = V4(tok::kAcc); th::AccentHover = V4(tok::kAccHover); th::AccentPressed = V4(0xC9A02FFF); th::OnAccent = V4(tok::kOnAcc);
    th::Selection = V4(tok::kSel); th::SelectionHover = V4(tok::kS3); th::SelectionActive = V4(tok::kSel);
    th::Text = V4(tok::kT1); th::TextHi = th::Text; th::TextMid = V4(tok::kT2); th::TextDim = V4(tok::kT3); th::TextFaint = V4(tok::kT4);
    th::Good = V4(tok::kOk); th::Warn = V4(tok::kWarn); th::Bad = V4(tok::kBad);
    th::TypeMesh = th::TypeLight = th::TypeCamera = th::TypeAudio = th::TypeScript = th::TypePhysics = th::TypeUi = th::TypePrefab = V4(tok::kT2);
    th::TypeEmpty = V4(tok::kT3); th::TypeFolder = V4(tok::kT2); th::TypeScene = V4(tok::kT2);
    th::AppBg = th::Bg0; th::PanelBg = th::Bg1; th::Chrome = th::Bg1; th::GroupBg = th::Bg2;
    th::FrameBg = th::InputBg; th::FrameBgHi = th::InputBgHover; th::FrameBgActive = th::InputBgActive;
    th::BorderSoft = th::InputBorder; th::AccentLight = th::AccentHover; th::AccentDim = th::SelectionHover; th::AccentDim2 = th::Selection;
    th::NeedleDim = V4(tok::kT4); th::InLine = V4(tok::kLineHair); th::Info = V4(tok::kInfo);
    th::WarnText = V4(tok::kWarn); th::BadText = V4(tok::kBadText);
    th::AxisX = V4(tok::kAxisX); th::AxisY = V4(tok::kAxisY); th::AxisZ = V4(tok::kAxisZ);
    th::GridMinor = V4(tok::kLineHair); th::GridMajor = V4(tok::kLineStrong); th::GridOrigin = V4(tok::kLineRing);
    th::TlTick = V4(tok::kLineStrong); th::TlTickMajor = V4(tok::kLineRing); th::TlRange = V4(tok::kSel); th::TlOutOfRange = V4(tok::kS0);
    th::TlKey = V4(tok::kT1); th::TlKeyEdge = V4(tok::kS0); th::TlKeySel = V4(tok::kAcc);
    th::StatusGoodBg = V4(0x232B22FF); th::StatusWarnBg = V4(0x2D2822FF); th::StatusBadBg = V4(0x2D2025FF); th::StatusInfoBg = V4(0x222830FF);
    th::StatusGoodEdge = V4(tok::kOk); th::StatusWarnEdge = V4(tok::kWarn); th::StatusBadEdge = V4(tok::kBad); th::StatusInfoEdge = V4(tok::kInfo);
}

void PatchStyle(ImGuiStyle& s)
{
    const DensityMetrics& m = Metrics();
    // ---- 形（A+ の半径。ドックは角丸なし・溝 2px）----
    s.WindowRounding = 0.0f;
    s.ChildRounding = tok::kRadiusS;
    s.FrameRounding = tok::kRadiusM;   // ボタン 6（入力欄の凹みは形の層が半径 4 で描く）
    s.GrabRounding = tok::kRadiusS;
    s.PopupRounding = tok::kRadiusL;
    s.TabRounding = 0.0f;
    s.ScrollbarRounding = 3.0f;
    s.DockingSeparatorSize = tok::kDockGap;
    s.TabBarBorderSize = 1.0f;
    s.TabBarOverlineSize = 2.0f;
    s.FrameBorderSize = 0.0f;       // 入力欄の縁は形の層（WellFrame）が描く
    s.WindowBorderSize = 0.0f;
    s.PopupBorderSize = 1.0f;
    // ---- 余白（行高 = controlH。FontSizeBase は ApplyFontMetricsToStyle が決めた値）----
    const float fs = s.FontSizeBase > 1.0f ? s.FontSizeBase : 16.0f;
    s.FramePadding = ImVec2(10.0f, (m.controlH - fs) * 0.5f);
    s.ItemSpacing = ImVec2(8.0f, 6.0f);
    s.ItemInnerSpacing = ImVec2(6.0f, 6.0f);
    s.CellPadding = ImVec2(8.0f, 3.0f);
    s.WindowPadding = ImVec2(12.0f, 10.0f);
    s.IndentSpacing = 18.0f;
    s.ScrollbarSize = 10.0f;
    // ---- 色 ----
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = V4(tok::kT1);
    // R3: メニューのショートカット表示・無効項目も読める濃さに（kTDis は popup 面で 4.5:1 に届かない）。無効は T4（5.4:1 以上）で、T1 との差で示す。
    c[ImGuiCol_TextDisabled] = V4(tok::kT4);
    c[ImGuiCol_TextSelectedBg] = V4(tok::WithAlpha(tok::kInfo, 0x55));
    c[ImGuiCol_TextLink] = V4(tok::kInfo);
    c[ImGuiCol_WindowBg] = V4(tok::kS1);
    c[ImGuiCol_PopupBg] = V4(tok::kPopup);
    c[ImGuiCol_Border] = V4(tok::kLineHair);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = V4(tok::kS2);   // ドックのタブ帯の面（見本は S2）
    c[ImGuiCol_MenuBarBg] = V4(tok::kS0);
    c[ImGuiCol_FrameBg] = V4(tok::kWell);
    c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_FrameBgActive] = V4(0x171716FF);
    c[ImGuiCol_Button] = V4(tok::kS3);
    c[ImGuiCol_ButtonHovered] = V4(0x393833FF);
    c[ImGuiCol_ButtonActive] = V4(0x262522FF);
    c[ImGuiCol_Header] = V4(tok::kSel);
    c[ImGuiCol_HeaderHovered] = V4(tok::kS3);
    c[ImGuiCol_HeaderActive] = V4(tok::kSel);
    c[ImGuiCol_Tab] = V4(tok::kS2);
    c[ImGuiCol_TabHovered] = V4(tok::kS3);
    c[ImGuiCol_TabSelected] = V4(tok::kS1);
    c[ImGuiCol_TabSelectedOverline] = V4(tok::kT1);   // フォーカス中のドックの選択タブだけ上線
    c[ImGuiCol_TabDimmed] = V4(tok::kS2);
    c[ImGuiCol_TabDimmedSelected] = V4(tok::kS1);
    c[ImGuiCol_TabDimmedSelectedOverline] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = V4(tok::kS4);
    c[ImGuiCol_ScrollbarGrabHovered] = V4(tok::kLineRing);
    c[ImGuiCol_ScrollbarGrabActive] = V4(tok::kT4);
    c[ImGuiCol_SliderGrab] = V4(tok::kPrimary);
    c[ImGuiCol_SliderGrabActive] = V4(tok::kPrimaryHover);
    c[ImGuiCol_CheckMark] = V4(tok::kPrimaryFg);
    c[ImGuiCol_Separator] = V4(tok::kLineHair);
    c[ImGuiCol_SeparatorHovered] = V4(tok::kLineRing);
    c[ImGuiCol_SeparatorActive] = V4(tok::kFocus);
    c[ImGuiCol_ResizeGripHovered] = V4(tok::kLineRing);
    c[ImGuiCol_ResizeGripActive] = V4(tok::kFocus);
    c[ImGuiCol_DockingPreview] = V4(tok::WithAlpha(tok::kT1, 0x40));
    c[ImGuiCol_DockingEmptyBg] = V4(tok::kGroove);
    c[ImGuiCol_TableHeaderBg] = V4(tok::kS2);
    c[ImGuiCol_TableBorderStrong] = V4(tok::kLineStrong);
    c[ImGuiCol_TableBorderLight] = V4(tok::kLineHair);
    c[ImGuiCol_TableRowBgAlt] = V4(tok::kZebra);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.58f);   // R3: モーダルの暗幕（見本 modal.png）
    c[ImGuiCol_NavCursor] = V4(tok::kFocus);
    c[ImGuiCol_DragDropTarget] = V4(tok::kFocus);
    c[ImGuiCol_TreeLines] = V4(tok::kLineStrong);
    c[ImGuiCol_PlotLines] = V4(tok::kT3);
    c[ImGuiCol_PlotLinesHovered] = V4(tok::kT1);
    c[ImGuiCol_PlotHistogram] = V4(tok::kT2);
    c[ImGuiCol_PlotHistogramHovered] = V4(tok::kT1);
}

} // namespace dx12e::ui::v2
