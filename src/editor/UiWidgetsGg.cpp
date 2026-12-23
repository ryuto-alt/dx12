// Graphite Gauge の新しい部品の本体（W2-A9 / GG-5。宣言は UiWidgets.h（と UiWidgetsGg.h）の「W2-A1: GG の新しい部品」の節、仕様は GG §4.2 / 4.4 / 4.5 / 4.8 / 4.9 / 4.14 / 4.17 / 5.3）。
//   UiWidgets.cpp（A9b / A10 が同時に触る）と分けた別 TU。
//   ★旧テーマ（th::Spec::gg == nullptr）では、どの部品も今の ImGui の素の描画をそのまま呼ぶ（旧 UI のビット一致）。
//   ★寸法は gg::GgLayout / GgDeco、時間と曲線は ui::anim::dur（motion トークン）から読む。C++ に数値を書かない（論理 px の既定の組み立てだけは Px を通す）。
#include "editor/UiWidgets.h"
#include "editor/UiWidgetsGg.h"
#include "editor/UiTokens.h"
#include "editor/UiMotion.h"
#include "editor/UiV2Editor.h"
#include "editor/ThemeGraphite.gen.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui_internal.h>
#pragma warning(pop)

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

namespace dx12e::ui
{

namespace th = dx12e::theme;

namespace
{
ImU32 Col(const ImVec4& c) { return ImGui::GetColorU32(c); }
ImU32 ColA(const ImVec4& c, float a) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * std::clamp(a, 0.0f, 1.0f))); }
const th::gg::GgSpec* Gg() { return th::CurrentSpec().gg; }
const th::Palette& Pal() { return th::CurrentSpec().pal; }
float Lx(int logical) { return Px(static_cast<float>(logical)); }   // gg の論理 px（int）→ 物理 px
// 旧テーマ（Graphite 以外）の従来値。Graphite は gg のトークンから引くので、これは旧テーマの見た目を変えないためだけに残す
constexpr float kLegacyTooltipW = 360.0f;
constexpr float kLegacyConfirmBtnW = 120.0f;
} // namespace

// ===========================================================================
// §4.2 記入線 / §4.4 軸札
// ===========================================================================
namespace deco
{

void InkLine(ImDrawList* dl, ImVec2 a, float w, State s, bool error)
{
    const th::gg::GgSpec* g = Gg();
    if (!g || !dl || w <= 0.0f) return;
    const float hair = th::HairPx();
    const float thick2 = std::max(hair, th::AccentPx());   // 2px（DPI で整数）
    if (error)
    {
        dl->AddRectFilled(ImVec2(a.x, a.y - thick2), ImVec2(a.x + w, a.y), Col(Pal().bad));
        return;
    }
    if (s == State::Active || s == State::Focus)
    {
        // 編集中の記入線 = 黄 2px（予算 05）
        NeedleBar(dl, ImVec2(a.x, a.y - thick2), ImVec2(a.x + w, a.y), Col(Pal().accent));
        return;
    }
    if (s == State::Disabled) return;
    const ImVec4& c = (s == State::Hover) ? g->chrome.inLineHover : g->chrome.inLine;
    if (s == State::Mixed)
    {
        // 混在 = 破線の記入線（warnBarDash と同じ刻み）
        const float dash = Lx(g->deco.warnBarDashLen), gap = Lx(g->deco.warnBarDashGap);
        for (float x = a.x; x < a.x + w; x += dash + gap)
            dl->AddRectFilled(ImVec2(x, a.y - hair), ImVec2(std::min(x + dash, a.x + w), a.y), Col(c));
        return;
    }
    dl->AddRectFilled(ImVec2(a.x, a.y - hair), ImVec2(a.x + w, a.y), Col(c));
}

void AxisTag(ImDrawList* dl, ImVec2 mn, ImVec2 mx, int axis, bool drag)
{
    const th::gg::GgSpec* g = Gg();
    if (!g || !dl) return;
    if (v2e::On())
    {
        // A+: 左端に軸色の 3px の帯 + 軸名（軸色）。ドラッグ中は面に軸色を薄く。
        const v2e::tok::Rgba ac = axis == 0 ? v2e::tok::kAxisX : axis == 1 ? v2e::tok::kAxisY : axis == 2 ? v2e::tok::kAxisZ : v2e::tok::kT3;
        const float w = Lx(g->layout.axisTagW);
        const float px = v2e::PF(1.0f);
        if (drag) v2e::paint::FillRRect(dl, v2e::paint::Rect{mn.x + px, mn.y + px, mn.x + w, mx.y - px}, v2e::paint::Corners{v2e::PF(3.0f), 0, 0, v2e::PF(3.0f)}, v2e::UA(ac, 0.18f));
        v2e::paint::FillRRect(dl, v2e::paint::Rect{mn.x + px, mn.y + px, mn.x + v2e::PF(3.0f) + px, mx.y - px},
                              v2e::paint::Corners{v2e::PF(2.0f), 0, 0, v2e::PF(2.0f)}, v2e::U(ac));
        static const char kN[4][2] = { "X", "Y", "Z", "W" };
        const char* t = kN[axis < 0 ? 0 : (axis > 3 ? 3 : axis)];
        const ImVec2 ts = ImGui::CalcTextSize(t);
        dl->AddText(ImVec2(std::floor(mn.x + v2e::PF(3.0f) + (w - v2e::PF(3.0f) - ts.x) * 0.5f + 0.5f + v2e::PF(2.0f)), std::floor((mn.y + mx.y - ts.y) * 0.5f + 0.5f)), v2e::U(ac), t);
        return;
    }
    const ImVec4& c = axis == 0 ? g->axis.x : axis == 1 ? g->axis.y : axis == 2 ? g->axis.z : Pal().textDim;
    const float w = Lx(g->layout.axisTagW);
    const float bar = std::max(th::HairPx(), th::AccentPx());
    const float r = ImGui::GetStyle().FrameRounding;
    if (drag) dl->AddRectFilled(mn, ImVec2(mn.x + w, mx.y), ColA(c, g->deco.scaleMajorAlpha), r, ImDrawFlags_RoundCornersLeft);
    dl->AddRectFilled(mn, ImVec2(mn.x + bar, mx.y), Col(c), r, ImDrawFlags_RoundCornersLeft);
    static const char kNames[4][2] = { "X", "Y", "Z", "W" };
    const char* t = kNames[axis < 0 ? 0 : (axis > 3 ? 3 : axis)];
    PushBold();
    const ImVec2 ts = ImGui::CalcTextSize(t);
    const float tx = std::floor(mn.x + bar + (w - bar - ts.x) * 0.5f + 0.5f);
    const float ty = std::floor((mn.y + mx.y - ts.y) * 0.5f + 0.5f);
    dl->AddText(ImVec2(tx, ty), Col(c), t);
    PopBold();
}

} // namespace deco

// ===========================================================================
// §4.4 数値ドラッグ
// ===========================================================================
bool DragFloat3(const char* id, float v[3], float speed, float mn, float mx, const char* fmt, const char* unit, uint8_t mixedMask)
{
    const th::gg::GgSpec* g = Gg();
    if (!g) return ImGui::DragFloat3(id, v, speed, mn, mx, fmt);   // 旧テーマ: 素の ImGui

    ImGui::PushID(id);
    const ImGuiStyle& st = ImGui::GetStyle();
    const float tagW = Lx(g->layout.axisTagW);
    const float w = (ImGui::CalcItemWidth() - st.ItemInnerSpacing.x * 2.0f) / 3.0f;
    char f[64];
    std::snprintf(f, sizeof(f), "%s%s%s", fmt ? fmt : "%.3f", unit && *unit ? " " : "", unit ? unit : "");
    bool changed = false;
    for (int i = 0; i < 3; ++i)
    {
        if (i) ImGui::SameLine(0.0f, st.ItemInnerSpacing.x);
        ImGui::PushID(i);
        ImGui::SetNextItemWidth(std::max(w, tagW * 2.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(st.FramePadding.x + tagW, st.FramePadding.y));
        const bool mixed = (mixedMask >> i) & 1u;
        changed |= DragFloat("##v", &v[i], speed, mn, mx, mixed ? "\xe2\x80\x94" : f);   // 混在の軸は「—」
        ImGui::PopStyleVar();
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        deco::AxisTag(ImGui::GetWindowDrawList(), a, b, i, ImGui::IsItemActive());
        if (mixed) deco::InkLine(ImGui::GetWindowDrawList(), ImVec2(a.x + tagW, b.y), b.x - a.x - tagW, State::Mixed, false);
        ImGui::PopID();
    }
    ImGui::PopID();
    return changed;
}

bool DragFloat3(const char* id, float v[3], float speed, const char* unit, uint8_t mixedMask)
{
    return DragFloat3(id, v, speed, 0.0f, 0.0f, "%.3f", unit, mixedMask);
}

// ===========================================================================
// §4.5 ドロップダウン（検索つき）
// ===========================================================================
bool ComboSearch(const char* id, int* idx, const char* const items[], int n, int threshold)
{
    if (!Gg()) return Combo(id, idx, items, n);   // 旧テーマ: 今の ui::Combo（検索欄は出さない）
    const char* preview = (idx && *idx >= 0 && *idx < n) ? items[*idx] : "";
    if (!BeginCombo(id, preview)) return false;
    bool picked = false;
    static char s_filter[64];
    const bool search = n >= threshold;
    if (search)
    {
        if (ImGui::IsWindowAppearing()) { s_filter[0] = '\0'; ImGui::SetKeyboardFocusHere(); }
        ImGui::SetNextItemWidth(-FLT_MIN);
        InputTextWithHint("##cs_filter", "\xe6\xa4\x9c\xe7\xb4\xa2", s_filter, sizeof(s_filter));   // 検索
    }
    for (int i = 0; i < n; ++i)
    {
        if (search && s_filter[0])
        {
            // 大文字小文字を区別しない部分一致
            std::string a = items[i], b = s_filter;
            std::transform(a.begin(), a.end(), a.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            std::transform(b.begin(), b.end(), b.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (a.find(b) == std::string::npos) continue;
        }
        const bool sel = idx && *idx == i;
        if (ImGui::Selectable(items[i], sel))
        {
            if (idx) *idx = i;
            picked = true;
        }
        if (sel) ImGui::SetItemDefaultFocus();
    }
    EndCombo();
    return picked;
}

// ===========================================================================
// §4.8 表
// ===========================================================================
namespace
{
std::vector<int>& TableStyleStack() { static std::vector<int> s; return s; }   // Push した色の数（旧テーマは 0）
} // namespace

void PushTableStyle()
{
    const th::gg::GgSpec* g = Gg();
    if (!g) { TableStyleStack().push_back(0); return; }
    const th::Palette& p = Pal();
    ImGui::PushStyleColor(ImGuiCol_TableHeaderBg, p.bg2);
    ImGui::PushStyleColor(ImGuiCol_TableBorderLight, p.tableBorderLight);
    ImGui::PushStyleColor(ImGuiCol_TableBorderStrong, g->chrome.grooveHl);
    ImGui::PushStyleColor(ImGuiCol_TableRowBgAlt, p.tableRowAlt);
    TableStyleStack().push_back(4);
}

void PopTableStyle()
{
    auto& s = TableStyleStack();
    if (s.empty()) return;
    const int n = s.back();
    s.pop_back();
    if (n > 0) ImGui::PopStyleColor(n);
}

// ===========================================================================
// §4.9 スクロールバーの目印
// ===========================================================================
void ScrollMarks(const ScrollMark* marks, int n, float contentH)
{
    const th::gg::GgSpec* g = Gg();
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (!g || !win || !win->ScrollbarY || !marks || n <= 0 || contentH <= 0.0f) return;
    const ImRect track = ImGui::GetWindowScrollbarRect(win, ImGuiAxis_Y);
    const float mw = Lx(g->layout.scrollMarkW), mh = std::max(1.0f, Lx(g->layout.scrollMarkH));
    const float minGap = Lx(g->layout.scrollMarkMinGap);
    const th::Palette& p = Pal();
    auto rank = [](const ScrollMark& m) { return m.s == Status::Bad ? 3 : m.s == Status::Warn ? 2 : m.selected ? 1 : 0; };

    struct Placed { float y; int rank; Status s; bool sel; };
    std::vector<Placed> pl;
    const int cap = 64 * 4;
    for (int i = 0; i < n && i < cap; ++i)
        pl.push_back({ track.Min.y + std::clamp(marks[i].y01, 0.0f, 1.0f) * track.GetHeight(), rank(marks[i]), marks[i].s, marks[i].selected });
    std::sort(pl.begin(), pl.end(), [](const Placed& a, const Placed& b) { return a.y < b.y; });
    // 2px 未満に近い印は 1 つにまとめ、強い方を描く。1 本の溝に最大 64 個
    std::vector<Placed> out;
    for (const Placed& m : pl)
    {
        if (!out.empty() && m.y - out.back().y < minGap) { if (m.rank > out.back().rank) out.back() = m; continue; }
        out.push_back(m);
    }
    if (out.size() > 64) out.resize(64);
    ImDrawList* dl = win->DrawList;
    dl->PushClipRect(win->Rect().Min, win->Rect().Max, false);
    for (const Placed& m : out)
    {
        const ImVec4& c = m.s == Status::Bad ? p.bad : m.s == Status::Warn ? p.warn : m.sel ? p.text : th::CurrentSpec().ext.info;
        const float x = track.Min.x - mw;
        dl->AddRectFilled(ImVec2(x, std::floor(m.y)), ImVec2(x + mw, std::floor(m.y) + mh), Col(c));
    }
    dl->PopClipRect();
}

// ===========================================================================
// §4.14 ツールチップ
// ===========================================================================
static ImVec2 s_tipLastSize(0.0f, 0.0f);   // 直近のリッチツールチップの大きさ（画面端での折り返しに使う）

void RichTooltip(const TooltipDesc& d)
{
    const th::gg::GgSpec* g = Gg();
    const th::Palette& p = Pal();
    if (g)
    {
        ImGui::PushStyleColor(ImGuiCol_PopupBg, p.popupBg);
        ImGui::PushStyleColor(ImGuiCol_Border, p.borderStrong);
        // GG §4.14: カーソルから 8px（論理）離す。ImGui 既定の置き方（約 16px）を使わない。
        // API で位置を指定すると ImGui の画面内への収めが効かないので、前フレームの大きさで反対側へ折り返し、作業領域へ収める。
        const ImVec2 mp = ImGui::GetIO().MousePos;
        ImVec2 wmin = ImGui::GetMainViewport()->WorkPos;
        ImVec2 wmax(wmin.x + ImGui::GetMainViewport()->WorkSize.x, wmin.y + ImGui::GetMainViewport()->WorkSize.y);
        if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
            for (const ImGuiPlatformMonitor& m : ImGui::GetPlatformIO().Monitors)
                if (mp.x >= m.MainPos.x && mp.y >= m.MainPos.y && mp.x < m.MainPos.x + m.MainSize.x && mp.y < m.MainPos.y + m.MainSize.y)
                {
                    wmin = m.WorkPos;
                    wmax = ImVec2(m.WorkPos.x + m.WorkSize.x, m.WorkPos.y + m.WorkSize.y);
                    break;
                }
        const ImVec2 s_lastSize = s_tipLastSize;
        const float off = Px(8.0f);
        ImVec2 pos(mp.x + off, mp.y + off);
        if (pos.x + s_lastSize.x > wmax.x) pos.x = mp.x - off - s_lastSize.x;
        if (pos.y + s_lastSize.y > wmax.y) pos.y = mp.y - off - s_lastSize.y;
        pos.x = (std::max)(wmin.x, pos.x);
        pos.y = (std::max)(wmin.y, pos.y);
        ImGui::SetNextWindowPos(pos);
    }
    if (ImGui::BeginTooltip())
    {
        ImGui::PushTextWrapPos(g ? Lx(g->layout.tooltipMaxW) : Px(kLegacyTooltipW));
        if (d.title) { PushBold(); ImGui::TextUnformatted(d.title); PopBold(); }
        if (d.body)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, p.textDim);
            ImGui::TextUnformatted(d.body);
            ImGui::PopStyleColor();
        }
        if (d.path)
        {
            PushMono();
            ImGui::PushStyleColor(ImGuiCol_Text, p.textFaint);
            ImGui::TextUnformatted(d.path);
            ImGui::PopStyleColor();
            PopMono();
        }
        if (d.defaultVal || d.range || d.current)
        {
            PushMono();
            ImGui::PushStyleColor(ImGuiCol_Text, p.textFaint);
            std::string line;
            auto add = [&](const char* k, const char* v) { if (!v) return; if (!line.empty()) line += "  \xc2\xb7  "; line += k; line += " "; line += v; };
            add("\xe6\x97\xa2\xe5\xae\x9a", d.defaultVal);   // 既定
            add("\xe7\xaf\x84\xe5\x9b\xb2", d.range);        // 範囲
            add("\xe7\x8f\xbe\xe5\x9c\xa8", d.current);      // 現在
            ImGui::TextUnformatted(line.c_str());
            ImGui::PopStyleColor();
            PopMono();
        }
        ImGui::PopTextWrapPos();
        s_tipLastSize = ImGui::GetWindowSize();   // 次フレームの折り返し判定用
        ImGui::EndTooltip();
    }
    if (g)
    {
        ImGui::PopStyleColor(2);
    }
}

// ===========================================================================
// §5.3 暗幕 / §4.17 モーダル
// ===========================================================================
namespace
{
struct ScrimState
{
    ImGuiID active = 0;     // いま暗幕を出している（閉じた後のフェード中も含む）モーダルの ID（= popupId）
    ImGuiID popupId = 0;    // IsPopupOpen に渡す ID
    bool    palette = false;
    float   factor = 0.0f;  // 0..1（1 = トークンの最大）
};
ScrimState g_scrim;
bool g_modalCalled = false;   // このフレームに BeginModal（Graphite）が窓を開いたか
ImVec4 g_dimSaved;            // ImGui の暗幕の元の色（BeginModal のフレームだけ透明にするため）
struct PlayFrameRect { bool valid = false; ImVec2 mn{}, mx{}; bool paused = false; };
PlayFrameRect g_playFrameRect;   // 暗幕の上に再生枠を描き直す矩形（EditorLayer が毎フレーム更新）

// 暗幕の窓を 1 枚描く。overlay が null のとき（閉じた後のフェード）は main viewport に全面で描き、表示順の調整はしない。
bool DrawScrim(ImGuiWindow* overlay, float factor, bool palette)
{
    const th::gg::GgSpec* g = Gg();
    if (!g || factor <= 0.0f) return false;
    ImGuiViewport* vp = overlay ? overlay->Viewport : ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::SetNextWindowViewport(vp->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##ScrimPlayFrame", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                 ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoDocking);
    const ImVec4& base = palette ? g->chrome.scrimPalette : g->chrome.scrimModal;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y),
                      ImGui::ColorConvertFloat4ToU32(ImVec4(base.x, base.y, base.z, base.w * std::clamp(factor, 0.0f, 1.0f))));
    if (g_playFrameRect.valid)   // 再生枠は暗幕より上（暗くしない）
        deco::PlayFrame(dl, g_playFrameRect.mn, g_playFrameRect.mx, g_playFrameRect.paused);
    ImGuiWindow* scrim = ImGui::GetCurrentWindow();
    ImGui::End();
    ImGui::PopStyleVar(2);
    if (overlay) ImGui::BringWindowToDisplayBehind(scrim, overlay);   // 毎フレーム。ポップアップと同じ表示層
    return true;
}
} // namespace

void SetPlayFrameForScrim(bool valid, ImVec2 mn, ImVec2 mx, bool paused)
{
    g_playFrameRect = { valid, mn, mx, paused };
}

bool BeginOverlayScrim(const char* overlayWindowName, float scrimAlpha)
{
    ImGuiWindow* overlay = ImGui::FindWindowByName(overlayWindowName);
    if (!overlay || !overlay->Active) return false;
    const bool palette = std::strstr(overlayWindowName, "CommandPalette") != nullptr;
    return DrawScrim(overlay, scrimAlpha, palette);
}

void EndOverlayScrim()
{
    // 暗幕の窓は BeginOverlayScrim の中で閉じている（GG §5.3 の実装例と同じ）。対にするための何もしない口。
}

float ModalScrimFactor() { return g_scrim.factor; }

void ModalScrimTick()
{
    static const ImGuiID kScrimKey = ImHashStr("##uiModalScrim");
    // ImGui 自身の暗幕は EndFrame で描かれる。BeginModal が暗幕を持つフレームだけ透明にし、持たない（素の BeginPopupModal の）フレームは元の色へ戻す。
    {
        ImVec4& dim = ImGui::GetStyle().Colors[ImGuiCol_ModalWindowDimBg];
        if (Gg() && g_modalCalled)
        {
            if (dim.w != 0.0f) { g_dimSaved = dim; dim = ImVec4(); }
        }
        else if (dim.w == 0.0f && g_dimSaved.w > 0.0f)
        {
            dim = g_dimSaved;
        }
        g_modalCalled = false;
    }
    if (!Gg() || g_scrim.active == 0) return;
    if (ImGui::IsPopupOpen(g_scrim.popupId, ImGuiPopupFlags_None)) return;   // 開いている間は BeginModal が駆動する
    const float f = anim::Animate(kScrimKey, 0.0f, anim::dur::kPaletteOut);
    g_scrim.factor = f;
    if (f > 0.0f) DrawScrim(nullptr, f, g_scrim.palette);   // 閉じた後の paletteOut（90ms）で 0 へ
    else g_scrim.active = 0;
}

bool BeginModal(const char* id, ImGuiWindowFlags flags, ModalKind kind)
{
    const th::gg::GgSpec* g = Gg();
    if (!g) return ImGui::BeginPopupModal(id, nullptr, flags);   // 旧テーマ: 素の ImGui

    static const ImGuiID kScrimKey = ImHashStr("##uiModalScrim");
    const ImGuiID mid = ImGui::GetID(id);
    const bool open = ImGui::IsPopupOpen(id);
    float factor = g_scrim.factor;
    if (open)
    {
        // 開いている間だけここが暗幕を駆動する（閉じた後は ModalScrimTick が paletteOut で 0 まで落とす）
        g_scrim.active = mid;
        g_scrim.popupId = mid;
        g_scrim.palette = (kind == ModalKind::Palette);
        factor = anim::Animate(kScrimKey, 1.0f, anim::dur::kScrimIn);
        g_scrim.factor = factor;
    }

    int pushedVars = 0, pushedCols = 0;
    if (kind == ModalKind::Dialog)
    {
        const th::gg::GgLayout& L = g->layout;
        ImGuiViewport* vp = ImGui::GetMainViewport();
        // UI v2（見本 modal.png）: 幅 560〜760、上から画面高の 16%、余白は左右 26・上下 22、角は 10。
        const bool v2m = v2e::On();
        const float topY = v2m ? vp->Pos.y + vp->Size.y * 0.16f : vp->Pos.y + Lx(L.modalTop);
        ImGui::SetNextWindowPos(ImVec2(vp->GetCenter().x, topY), ImGuiCond_Appearing, ImVec2(0.5f, 0.0f));
        ImGui::SetNextWindowSizeConstraints(ImVec2(v2m ? v2e::PF(560.0f) : Lx(L.modalMinW), 0.0f), ImVec2(v2m ? v2e::PF(760.0f) : Lx(L.modalMaxW), FLT_MAX));
        // ★動きの状態はモーダルごとに持つ。共用すると、閉じているモーダルの呼び出しが毎フレーム 0 へ引き戻し、
        //   開いたモーダルは不透明度 0 のまま（ImGui は窓ごと描かない）入力だけを止める。
        // ★開いている間は 0 にしない。不透明度 0 の窓は ImGui が中身を飛ばすので、開いた最初のフレームの初期フォーカスが効かない。
        const float in = anim::Animate(ImHashStr("##uiModalIn", 0, mid), open ? 1.0f : 0.0f, anim::dur::kPaletteIn);
        const float a = std::max(in, 1.0f / 255.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, th::HairPx());
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * a);
        pushedVars = 2;
        if (v2m)
        {
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(v2e::PF(26.0f), v2e::PF(22.0f)));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, v2e::PF(v2e::tok::kRadiusFloating));
            pushedVars += 2;
        }
        ImGui::PushStyleColor(ImGuiCol_PopupBg, Pal().popupBg);
        ImGui::PushStyleColor(ImGuiCol_Border, Pal().borderStrong);
        pushedCols = 2;
    }
    const bool shown = ImGui::BeginPopupModal(id, nullptr, flags);
    if (pushedCols) ImGui::PopStyleColor(pushedCols);
    if (pushedVars) ImGui::PopStyleVar(pushedVars);

    if (shown) g_modalCalled = true;
    if (shown) DrawScrim(ImGui::GetCurrentWindow(), factor, kind == ModalKind::Palette);
    return shown;
}

void ConfirmHeader(const char* title, bool destructive)
{
    const th::gg::GgSpec* g = Gg();
    if (!g) return;   // 旧テーマは足さない（ビット一致）
    const th::Extra& ex = th::CurrentSpec().ext;
    // 題（破壊的は warn の △ を前に置く: 形と色を一致）
    PushBold();
    if (destructive) { ImGui::TextColored(ex.warnText, "\xe2\x96\xb3"); ImGui::SameLine(); }
    ImGui::TextUnformatted(title ? title : "");
    PopBold();
    if (v2e::On())
    {
        // UI v2: 題の下に主尺は引かない（見本 modal.png）。余白だけ。
        ImGui::Dummy(ImVec2(1.0f, v2e::PF(8.0f)));
        return;
    }
    // 題の下の主尺（gauge.tickMinor / tickMajor）
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float minorStep = Lx(g->deco.scaleMinorStep), majorStep = Lx(g->deco.scaleMajorStep);
    const float hair = th::HairPx();
    const float gap = ImGui::GetStyle().ItemSpacing.y;   // 主尺の上下の余白（スタイルの行間 = gg の itemSpacingY）
    for (float x = 0.0f; x < w; x += minorStep)
    {
        const bool major = std::fmod(x + 0.5f, majorStep) < minorStep * 0.5f;
        const float h = Lx(major ? g->deco.scaleMajorH : g->deco.scaleMinorH);
        dl->AddRectFilled(ImVec2(a.x + std::floor(x), a.y + gap), ImVec2(a.x + std::floor(x) + hair, a.y + gap + h),
                          Col(major ? g->chrome.tickMajor : g->chrome.tickMinor));
    }
    ImGui::Dummy(ImVec2(w, gap + Lx(g->deco.scaleMajorH) + gap));
}

void ConfirmFooterHint()
{
    if (!Gg()) return;
    ImGui::PushStyleColor(ImGuiCol_Text, Pal().textFaint);
    ImGui::TextUnformatted("Esc \xe3\x82\xad\xe3\x83\xa3\xe3\x83\xb3\xe3\x82\xbb\xe3\x83\xab  \xc2\xb7  Tab \xe7\xa7\xbb\xe5\x8b\x95");
    ImGui::PopStyleColor();
}

void ConfirmSafeFocus()
{
    if (!Gg()) return;
    ImGui::SetItemDefaultFocus();
    ImGui::SetNavCursorVisible(true);
}

ConfirmResult ConfirmModal(const char* id, const ConfirmDesc& d)
{
    ConfirmResult res = ConfirmResult::None;
    const th::gg::GgSpec* g = Gg();
    const th::Palette& p = Pal();
    if (!g)
    {
        // 旧テーマ: 素の BeginPopupModal の窓に、本文 + 淡い補足 + 破壊 / 取り消しの 2 ボタン（従来の確認ダイアログそのまま。題・主尺・案内は足さない）
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!BeginModal(id, ImGuiWindowFlags_AlwaysAutoResize)) return res;
        if (d.body) ImGui::TextUnformatted(d.body);
        if (d.sideEffect) ImGui::TextDisabled("%s", d.sideEffect);
        ImGui::Spacing();
        const ImVec2 btn = Px(kLegacyConfirmBtnW, 0.0f);
        const char* confirmLabel = d.confirmLabel ? d.confirmLabel : "OK";
        const bool confirm = d.destructive ? DangerButton(confirmLabel, btn) : ui::v2::Button(confirmLabel, btn);
        ImGui::SameLine();
        const bool cancel = ui::v2::Button("\xe3\x82\xad\xe3\x83\xa3\xe3\x83\xb3\xe3\x82\xbb\xe3\x83\xab", btn) || ImGui::IsKeyPressed(ImGuiKey_Escape);
        if (confirm) res = ConfirmResult::Confirm;
        else if (cancel) res = ConfirmResult::Cancel;
        if (res != ConfirmResult::None) ImGui::CloseCurrentPopup();
        EndModal();
        return res;
    }
    if (!BeginModal(id, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return res;

    if (v2e::On())
    {
        // UI v2（見本 modal.png）: 題 → 本文（T2）→ 足もと（左に補足 T3、右に 副 → 主のボタン。幅 96・高 40）。区切り線・Esc の案内は無し。
        ConfirmHeader(d.title, d.destructive);
        if (d.body)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, v2e::v2::V4(v2e::tok::kT2));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
            ImGui::TextUnformatted(d.body);
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
        }
        ImGui::Dummy(ImVec2(1.0f, v2e::PF(14.0f)));
        const float bw = v2e::PF(96.0f), bh = v2e::PF(40.0f);
        const float rowY = ImGui::GetCursorPosY();
        if (d.sideEffect)
        {
            ImGui::SetCursorPosY(rowY + (bh - ImGui::GetTextLineHeight()) * 0.5f);
            ImGui::PushStyleColor(ImGuiCol_Text, v2e::v2::V4(v2e::tok::kT3));
            ImGui::TextUnformatted(d.sideEffect);
            ImGui::PopStyleColor();
        }
        const float right = ImGui::GetContentRegionMax().x;
        ImGui::SetCursorPos(ImVec2(right - bw * 2.0f - ImGui::GetStyle().ItemSpacing.x, rowY));
        const bool cancel2 = ui::v2::Button("\xe3\x82\xad\xe3\x83\xa3\xe3\x83\xb3\xe3\x82\xbb\xe3\x83\xab", ImVec2(bw, bh));
        if (d.destructive) ConfirmSafeFocus();
        ImGui::SameLine();
        const char* cl2 = d.confirmLabel ? d.confirmLabel : "OK";
        const bool ok2 = d.destructive ? DangerButton(cl2, ImVec2(bw, bh)) : PrimaryButton(cl2, ImVec2(bw, bh));
        if (!d.destructive) ImGui::SetItemDefaultFocus();
        if (cancel2 || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) res = ConfirmResult::Cancel;
        else if (ok2) res = ConfirmResult::Confirm;
        if (res != ConfirmResult::None) ImGui::CloseCurrentPopup();
        EndModal();
        return res;
    }

    ConfirmHeader(d.title, d.destructive);
    if (d.body)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, p.textMid);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + Lx(g->layout.modalMinW) - ImGui::GetStyle().WindowPadding.x * 2.0f);
        ImGui::TextUnformatted(d.body);
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }
    if (d.sideEffect)
    {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, p.textDim);
        ImGui::TextUnformatted(d.sideEffect);
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();
    ImGui::Separator();

    // 足もと: 左にキーの案内、右にボタン（副 → 主 / 破壊的の順）。破壊的は安全側（キャンセル）に初期フォーカス
    ImGui::PushStyleColor(ImGuiCol_Text, p.textFaint);
    ImGui::TextUnformatted("Esc \xe3\x82\xad\xe3\x83\xa3\xe3\x83\xb3\xe3\x82\xbb\xe3\x83\xab  \xc2\xb7  Tab \xe7\xa7\xbb\xe5\x8b\x95");
    ImGui::PopStyleColor();
    ImGui::SameLine();
    const float btnW = Lx(g->layout.modalMinW) / 4.0f;   // 下の 2 つのボタンで幅の半分
    const float right = ImGui::GetContentRegionMax().x;
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), right - btnW * 2.0f - ImGui::GetStyle().ItemSpacing.x));
    const bool cancel = ui::v2::Button("\xe3\x82\xad\xe3\x83\xa3\xe3\x83\xb3\xe3\x82\xbb\xe3\x83\xab", ImVec2(btnW, 0.0f));   // キャンセル
    if (d.destructive) ConfirmSafeFocus();
    ImGui::SameLine();
    const char* confirmLabel = d.confirmLabel ? d.confirmLabel : "OK";
    const bool confirm = d.destructive ? DangerButton(confirmLabel, ImVec2(btnW, 0.0f)) : PrimaryButton(confirmLabel, ImVec2(btnW, 0.0f));
    if (!d.destructive) ImGui::SetItemDefaultFocus();
    if (cancel || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) res = ConfirmResult::Cancel;
    else if (confirm) res = ConfirmResult::Confirm;
    if (res != ConfirmResult::None) ImGui::CloseCurrentPopup();
    EndModal();
    return res;
}

} // namespace dx12e::ui
