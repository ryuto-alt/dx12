#pragma once
// ===== UI v2 R1: エディタ側から v2 の形の層を呼ぶ薄いヘルパ（ヘッダオンリー）=====
// ・ui.v2 が OFF のときは v2e::On() が false を返す。呼び出し側は必ず On() で分岐し、OFF の経路は一切変えない。
// ・座標はすべて物理 px（ImGui の座標）。半径・太さの論理 px は theme::PxF を通す。
// ・アイコンは「Lucide のグリフ → アトラスの ID」の表（kGlyphIds）で引く。自作アイコン（I レーン）が揃ったら、
//   アトラスの画像を入れ替えるか、この表の ID を差し替えるだけで済む（呼び出し側は glyph のまま）。

#include <imgui.h>

#include <cmath>
#include <cstring>

#include "editor/EditorIcons.h"
#include "editor/EditorTheme.h"
#include "gui/uiv2/GraphiteTokensV2.h"
#include "gui/uiv2/UiShapes.h"
#include "gui/uiv2/UiV2Icons.h"
#include "gui/uiv2/UiV2Motion.h"
#include "gui/uiv2/UiV2Theme.h"

namespace dx12e::ui::v2e
{

namespace v2 = ::dx12e::ui::v2;
namespace tok = ::dx12e::ui::v2::tok;
namespace paint = ::dx12e::ui::v2::paint;

inline bool On() { return v2::Active(); }
inline float PF(float logical) { return ::dx12e::theme::PxF(logical); }
inline paint::Rect R(ImVec2 mn, ImVec2 mx) { return paint::Rect{mn.x, mn.y, mx.x, mx.y}; }
inline paint::Corners RC(float logicalRadius) { return paint::Corners::All(PF(logicalRadius)); }
inline ImU32 U(tok::Rgba c) { return v2::U32(c); }
inline ImU32 UA(tok::Rgba c, float a) { return v2::U32A(c, a); }

// 面の色を 2 色の間で補間（0xRRGGBBAA）。
inline tok::Rgba Mix(tok::Rgba a, tok::Rgba b, float t)
{
    auto ch = [&](int sh) { return static_cast<uint32_t>(static_cast<float>((a >> sh) & 0xFF) * (1 - t) + static_cast<float>((b >> sh) & 0xFF) * t + 0.5f) & 0xFF; };
    return (ch(24) << 24) | (ch(16) << 16) | (ch(8) << 8) | ch(0);
}

// ---- アイコン（グリフ → ID）----
struct GlyphId { const char* glyph; const char* id; };
inline constexpr GlyphId kGlyphIds[] = {
    {ICON_CHEVRON_DOWN, "chev-down"}, {ICON_CHEVRON_RIGHT, "chev-right"}, {ICON_CHEVRON_UP, "chev-up"}, {ICON_CHEVRON_LEFT, "chev-left"},
    {ICON_ELLIPSIS, "more"}, {ICON_SEARCH, "search"}, {ICON_CLOSE, "close"}, {ICON_PLUS, "plus"}, {ICON_MINUS, "minus"}, {ICON_CHECK, "check"},
    {ICON_EYE, "eye"}, {ICON_EYE_OFF, "eye-off"}, {ICON_LOCK, "lock"}, {ICON_UNLOCK, "unlock"}, {ICON_REFRESH, "refresh"},
    {ICON_FILTER, "filter"}, {ICON_LIST, "list"}, {ICON_MOVE, "move"}, {ICON_ROTATE, "rotate"}, {ICON_SCALE, "scale"},
    {ICON_SPACE_WORLD, "globe"}, {ICON_PLAY, "play"}, {ICON_STOP, "stop"}, {ICON_PAUSE, "pause"}, {ICON_WINDOWS, "layout"},
    {ICON_SAVE, "save"}, {ICON_UNDO, "undo"}, {ICON_REDO, "redo"}, {ICON_COPY, "copy"}, {ICON_TRASH, "trash"},
    {ICON_FILE, "file"}, {ICON_FOLDER, "folder"}, {ICON_FOLDER_OPEN, "folder-open"}, {ICON_IMAGE, "image"},
    {ICON_DOWNLOAD, "download"}, {ICON_UPLOAD, "upload"}, {ICON_EXTERNAL, "external"}, {ICON_INFO, "info"},
    {ICON_WARN, "warning"}, {ICON_ERROR, "error"}, {ICON_OK, "check"}, {ICON_BUG, "bug"}, {ICON_TERMINAL, "terminal"},
    {ICON_GIT_BRANCH, "git-branch"}, {ICON_CPU, "cpu"}, {ICON_GAUGE, "gauge"}, {ICON_LINK, "link"}, {ICON_CLOCK, "clock"},
    {ICON_PIN, "pin"}, {ICON_STAR, "star"}, {ICON_T_MESH, "cube"}, {ICON_T_LIGHT, "light"}, {ICON_T_SUN, "light"},
    {ICON_T_CAMERA, "camera"}, {ICON_CAMERA, "camera"}, {ICON_T_AUDIO, "audio"}, {ICON_T_SCRIPT, "script"}, {ICON_T_UI, "layout"},
    {ICON_T_GROUP, "group"}, {ICON_T_PARTICLE, "particles"}, {ICON_T_MATERIAL, "material"}, {ICON_T_LAYERS, "layers"},
    {ICON_T_PREFAB, "group"}, {ICON_T_SLIDERS, "sliders"}, {ICON_T_TRIGGER, "bolt"}, {ICON_ARROW_RIGHT, "arrow-right"},
    {ICON_MUSIC, "audio"}, {ICON_SETTINGS, "sliders"}, {ICON_FILE_TEXT, "file"}, {ICON_VIEW_3D, "cube"},
};

// グリフ（UTF-8 の 1 文字）から atlas の番号。無ければ -1。
inline int IconIndex(const char* glyph)
{
    if (!glyph || !*glyph) return -1;
    for (const GlyphId& g : kGlyphIds)
        if (std::strcmp(g.glyph, glyph) == 0) return v2::icons::Find(g.id);
    return -1;
}

// 中心 center・一辺 px（物理）で、atlas のアイコンを描く。表に無い・atlas が無いときは false（呼び出し側が従来の描き方へ）。
inline bool DrawIcon(ImDrawList* dl, const char* glyph, ImVec2 center, ImU32 col, float px)
{
    if (!On() || !dl) return false;
    const int idx = IconIndex(glyph);
    auto& atlas = v2::icons::Atlas::Get();
    if (idx < 0 || !atlas.Ready() || !atlas.Valid(idx)) return false;
    const int sz = v2::icons::NearestSize(px);
    atlas.Draw(dl, idx, sz, ImVec2(std::floor(center.x - 0.5f * static_cast<float>(sz) + 0.5f), std::floor(center.y - 0.5f * static_cast<float>(sz) + 0.5f)), col);
    return true;
}
// ID 直指定（グリフを介さない）。
inline bool DrawIconId(ImDrawList* dl, const char* id, ImVec2 center, ImU32 col, float px)
{
    if (!On() || !dl) return false;
    const int idx = v2::icons::Find(id);
    auto& atlas = v2::icons::Atlas::Get();
    if (idx < 0 || !atlas.Ready() || !atlas.Valid(idx)) return false;
    const int sz = v2::icons::NearestSize(px);
    atlas.Draw(dl, idx, sz, ImVec2(std::floor(center.x - 0.5f * static_cast<float>(sz) + 0.5f), std::floor(center.y - 0.5f * static_cast<float>(sz) + 0.5f)), col);
    return true;
}

// ---- 入力欄 ----
// 凹み（面 + 縁 + 内側の影）。ImGui のウィジェットを呼ぶ「前」に描く（文字が上に載る）。
inline void Well(ImDrawList* dl, ImVec2 mn, ImVec2 mx, float logicalRadius = 4.0f)
{
    paint::WellFrame(dl, R(mn, mx), PF(logicalRadius), PF(1.0f));
}
// ホバー（明るい縁）・フォーカス/編集中（2 段明るい縁）。ウィジェットの後に重ねる。
inline void WellOverlay(ImDrawList* dl, ImVec2 mn, ImVec2 mx, bool hovered, bool active, bool error = false, float logicalRadius = 4.0f)
{
    if (error) paint::StrokeRRect(dl, R(mn, mx), RC(logicalRadius), 1.0f, paint::StrokeAlign::Inside, U(tok::kBad));
    else if (active) paint::StrokeRRect(dl, R(mn, mx), RC(logicalRadius), 1.0f, paint::StrokeAlign::Inside, U(tok::kFocus));
    else if (hovered) paint::StrokeRRect(dl, R(mn, mx), RC(logicalRadius), 1.0f, paint::StrokeAlign::Inside, U(tok::kEdgeE1));
}
// ImGui の枠（面・縁）を消す。PopClear で戻す（色 4 つ）。
inline void PushClearFrame()
{
    const ImVec4 clear(0, 0, 0, 0);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, clear);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, clear);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, clear);
    ImGui::PushStyleColor(ImGuiCol_Border, clear);
}
inline void PopClearFrame() { ImGui::PopStyleColor(4); }

// ImGui のコンボ・ボタン等の「いま描いた項目」の矩形でホバー補間（0..1）。
inline float Hover01(ImGuiID id, bool hovered) { return v2::motion::Animate(id, hovered ? 1.0f : 0.0f, tok::kMsHover); }
inline float Press01(ImGuiID id, bool held) { return v2::motion::Animate(id + 1u, held ? 1.0f : 0.0f, tok::kMsPress); }

} // namespace dx12e::ui::v2e
