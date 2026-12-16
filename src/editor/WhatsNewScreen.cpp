#include "editor/WhatsNewScreen.h"

#include <algorithm>
#include <cfloat>
#include <cstdio>

#include <imgui.h>

#include "core/Version.h"
#include "editor/EditorIcons.h"
#include "editor/EditorTheme.h"
#include "editor/LauncherGg.h"
#include "editor/ThemeGraphite.gen.h"
#include "editor/UiMotion.h"
#include "editor/UiWidgets.h"
#include "editor/UiV2Editor.h"
#include "gui/UiClock.h"
#include "gui/uiv2/UiV2LargeIcons.h"

namespace dx12e::whatsnew
{
namespace
{
namespace th = dx12e::theme;
namespace v2e = ::dx12e::ui::v2e;

// UI v2（R2）: 注目カードの分野 → 自作の大アイコン ID（assets/editor/icons_v2/icons_v2.json の whatsnew.*）。
const char* LargeAreaIcon(const std::string& a)
{
    if (a == "lighting" || a == "render" || a == "world") return "whatsnew.graphics";
    if (a == "editor")  return "whatsnew.editor";
    if (a == "script")  return "whatsnew.scripting";
    if (a == "perf" || a == "physics") return "whatsnew.performance";
    if (a == "docs")    return "whatsnew.docs";
    return "whatsnew.new_feature";
}

// Graphite Gauge（GG §6.2 / §5）のとき true。旧テーマの描画は従来のまま。
inline bool GG() { return th::CurrentVariant() == th::Variant::Graphite; }
// 旧テーマの「光の色」（ネオンの青）。Graphite は黄を予算の外に使わないので無彩色の文字色へ寄せる（LauncherScreen.cpp と同じ規則）。
inline const ImVec4& Hue()   { return GG() ? th::TextMid : th::Accent; }
inline const ImVec4& HueHi() { return GG() ? th::Text    : th::AccentHover; }
// 角丸。Graphite は gg.deco.roundButton（3px）、旧テーマは従来の論理 px。
inline float Rd(float legacyLogical)
{
    const th::Spec& sp = th::CurrentSpec();
    return sp.gg ? ui::PxF(sp.gg->deco.roundButton) : ui::Px(legacyLogical);
}

EnterDebug g_enterDbg;

float P(float v) { return ui::Px(v); }
ImU32 U(const ImVec4& c, float a = 1.0f) { ImVec4 v = c; v.w *= a; return ImGui::ColorConvertFloat4ToU32(v); }
ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t)
{
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}
ImFont* FBody() { return th::g_fonts.body ? th::g_fonts.body : ImGui::GetFont(); }
ImFont* FBold() { return th::g_fonts.bold ? th::g_fonts.bold : FBody(); }
ImFont* FMono() { return th::g_fonts.mono ? th::g_fonts.mono : FBody(); }

float TextW(ImFont* f, float px, const char* s) { return f->CalcTextSizeA(P(px), FLT_MAX, 0.0f, s).x; }
float TextH(ImFont* f, float px, float wrap, const char* s) { return f->CalcTextSizeA(P(px), FLT_MAX, wrap, s).y; }
// 折り返し付きで描いて、使った高さを返す。
float Wrapped(ImDrawList* dl, ImFont* f, float px, ImVec2 pos, ImU32 col, const char* s, float wrap)
{
    dl->AddText(f, P(px), pos, col, s, nullptr, wrap);
    return TextH(f, px, wrap, s);
}

const char* AreaIcon(const std::string& a)
{
    if (a == "lighting") return ICON_T_SUN;
    if (a == "editor")   return ICON_T_MONITOR;
    if (a == "physics")  return ICON_T_PHYSICS;
    if (a == "world")    return ICON_SPARKLES;
    if (a == "render")   return ICON_T_MATERIAL;
    if (a == "audio")    return ICON_T_AUDIO;
    if (a == "ai")       return ICON_T_BRAIN;
    if (a == "script")   return ICON_T_SCRIPT;
    if (a == "mcp")      return ICON_TERMINAL;
    if (a == "perf")     return ICON_GAUGE;
    return ICON_ROCKET;
}
ImVec4 AreaTint(const std::string& a)
{
    if (a == "lighting") return th::TypeLight;
    if (a == "editor")   return HueHi();
    if (a == "physics")  return th::TypePhysics;
    if (a == "world")    return th::TypeScript;
    if (a == "render")   return th::TypeLight;
    if (a == "audio")    return th::TypeAudio;
    if (a == "ai")       return th::TypeScript;
    if (a == "script")   return th::TypeScript;
    if (a == "mcp")      return HueHi();
    if (a == "perf")     return th::Good;
    return th::TextMid;
}
ImVec4 KindTint(relnotes::Kind k)
{
    switch (k)
    {
    case relnotes::Kind::Feature:     return HueHi();   // 新機能 = アクセント
    case relnotes::Kind::Improvement: return th::Good;          // 改善 = 緑
    default:                          return th::Warn;          // 修正 = 琥珀
    }
}

// 文字の大きさ（論理 px。描くときに P() を通す）。本文はエディタ標準（16）以上に揃える。
// （このフォントは em が小さく、ImGui の既定 16 で描いても見かけは 12px 相当。そのぶん大きめに取る）
constexpr float kPillPx = 16.0f;     // バッジ（種類・件数）・分野名
constexpr float kPillH  = 30.0f;
constexpr float kBodyPx = 20.0f;     // 本文・項目の題
constexpr float kDescPx = 19.0f;     // 説明文
constexpr float kMetaPx = 17.0f;     // 日付・件数・補足・注記
constexpr float kCardTitlePx = 21.0f;
constexpr float kHeadingPx = 30.0f;  // 画面の見出し
constexpr int   kMinCardChars = 28;  // 2 列のカード 1 枚が本文をこの字数ぶん取れないときは 1 列に落とす

// 色つきの小さなラベル（角丸の薄い面 + 文字）。幅を返す。
float Pill(ImDrawList* dl, ImVec2 pos, const char* label, const ImVec4& tint)
{
    const float px = kPillPx;
    const float w = TextW(FBold(), px, label) + P(18.0f);
    const float h = P(kPillH);
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), U(tint, 0.16f), P(12.0f));
    dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), U(tint, 0.34f), P(12.0f), 0, 1.0f);
    dl->AddText(FBold(), P(px), ImVec2(pos.x + P(9.0f), pos.y + (h - P(px)) * 0.5f - P(0.5f)), U(Mix(tint, th::Text, 0.5f)), label);
    return w;
}

std::string GithubTag(const State& s) { return "v" + s.to; }

} // namespace

void Setup(State& s, const std::string& from, const std::string& to, bool manual)
{
    s.from = from;
    s.to = to;
    s.manual = manual;
    s.releases = manual ? relnotes::History(relnotes::All(), to) : relnotes::Range(relnotes::All(), from, to);
    s.expanded.assign(s.releases.size(), 0);
    if (!s.expanded.empty()) s.expanded[0] = 1;      // 新しい版だけ開く
    s.enterClockSec = -1.0;                          // 次の Draw で入場の時計を今に置く（開くたびにカードが入り直す）
}

EnterDebug DebugEnter() { return g_enterDbg; }

std::string TitleText(const State& s)
{
    int f[3];
    const bool upgraded = !s.manual && relnotes::ParseVersion(s.from, f) && relnotes::CompareVersions(s.from, s.to) < 0;
    if (upgraded) return "v" + s.from + " \xE2\x86\x92 v" + s.to + " に更新しました";
    return "v" + s.to + " の更新内容";
}

Action Draw(State& s)
{
    Action act = Action::None;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    const ImVec2 ws = ImGui::GetWindowSize();
    const float pad = P(26.0f);
    const float contentW = ws.x - pad * 2.0f;
    const relnotes::Release* top = s.releases.empty() ? nullptr : s.releases.front();

    // 注目カードの入場（Graphite）。時計は最初の Draw から。Reduce Motion は即時（入場の進み = 1）
    const bool isGg = GG();
    const bool reduceMotion = ui::anim::ReduceMotion();
    if (s.enterClockSec < 0.0) s.enterClockSec = ui::clock::Now();
    const float clockMs = static_cast<float>((ui::clock::Now() - s.enterClockSec) * 1000.0);
    int cardIdx = 0;
    g_enterDbg = EnterDebug{};
    g_enterDbg.graphite = isGg;
    g_enterDbg.reduceMotion = reduceMotion;
    g_enterDbg.clockMs = clockMs;
    g_enterDbg.stepMs = launchergg::StaggerStepMs();

    // ================= 見出し =================
    float hy = wp.y + P(24.0f);
    {
        int f[3];
        const bool upgraded = !s.manual && relnotes::ParseVersion(s.from, f) && relnotes::CompareVersions(s.from, s.to) < 0;
        const float px = kHeadingPx;
        float x = wp.x + pad;
        const float lineH = P(px) + P(4.0f);
        auto seg = [&](const char* t, const ImVec4& c) {
            dl->AddText(FBold(), P(px), ImVec2(x, hy), U(c), t);
            x += TextW(FBold(), px, t);
        };
        const std::string vTo = "v" + s.to;
        if (upgraded)
        {
            const std::string vFrom = "v" + s.from;
            seg(vFrom.c_str(), th::TextDim);
            x += P(12.0f);
            ui::DrawIconCentered(dl, ICON_ARROW_RIGHT, ImVec2(x + P(9.0f), hy + P(px) * 0.5f + P(1.0f)), U(th::TextDim), P(20.0f));
            x += P(32.0f);
            seg(vTo.c_str(), HueHi());
            x += P(10.0f);
            seg("に更新しました", th::Text);
        }
        else
        {
            seg(vTo.c_str(), HueHi());
            x += P(10.0f);
            seg("の更新内容", th::Text);
        }
        hy += lineH + P(6.0f);
        if (top)
        {
            char line[512];
            std::snprintf(line, sizeof(line), "%s  ・  %s", top->date.c_str(), top->headline.c_str());
            hy += Wrapped(dl, FBody(), kBodyPx, ImVec2(wp.x + pad, hy), U(th::TextMid), line, contentW) + P(4.0f);
        }
        if (!s.manual && s.releases.size() > 1)
        {
            char note[160];
            std::snprintf(note, sizeof(note), "間の %d つの版の更新内容をまとめて表示しています（版ごとに開閉できます）。", static_cast<int>(s.releases.size()));
            hy += Wrapped(dl, FBody(), kMetaPx, ImVec2(wp.x + pad, hy), U(th::TextMid), note, contentW) + P(2.0f);
        }
        hy += P(14.0f);
        if (isGg) dl->AddRectFilled(ImVec2(wp.x + pad, hy), ImVec2(wp.x + ws.x - pad, hy + th::HairPx()), U(th::Border));   // Graphite: 光の線にせず 1px の溝
        else ui::deco::EdgeLine(dl, ImVec2(wp.x + pad, hy), ImVec2(wp.x + ws.x - pad, hy), Hue(), 0.55f);
        hy += P(1.0f);
    }

    // ================= 本文（スクロール） =================
    const float footerH = P(74.0f);
    ImGui::SetCursorScreenPos(ImVec2(wp.x, hy));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, P(8.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4());
    const float bodyH = (wp.y + ws.y) - hy - footerH;
    if (ImGui::BeginChild("##whatsnew_body", ImVec2(ws.x, bodyH), ImGuiChildFlags_None, ImGuiWindowFlags_NoNavInputs))
    {
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        const ImVec2 base0 = ImGui::GetCursorScreenPos();
        const float x0 = base0.x + pad;
        const float w = ws.x - pad * 2.0f - P(6.0f);        // スクロールバーぶんの余白
        float y = base0.y + P(16.0f);
        const bool multi = s.releases.size() > 1;

        for (size_t ri = 0; ri < s.releases.size(); ++ri)
        {
            const relnotes::Release& r = *s.releases[ri];
            ImGui::PushID(static_cast<int>(ri));
            bool open = s.expanded[ri] != 0;

            // ---- 版の見出し行（複数の版のときだけ。単独は画面の見出しが担う）----
            if (multi)
            {
                const float rh = P(58.0f);
                const ImVec2 a(x0, y), b(x0 + w, y + rh);
                ImGui::SetCursorScreenPos(a);
                const bool clicked = ImGui::InvisibleButton("##rel", ImVec2(w, rh));
                const bool hov = ImGui::IsItemHovered();
                if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                if (clicked) { s.expanded[ri] = open ? 0 : 1; open = !open; }
                const float h = ui::deco::Ease(ImGui::GetItemID(), 0, hov ? 1.0f : 0.0f);
                cdl->AddRectFilled(a, b, U(Mix(th::Bg2, th::Bg3, h)), Rd(6.0f));
                cdl->AddRect(a, b, U(Mix(th::Border, HueHi(), h * 0.6f)), Rd(6.0f), 0, 1.0f);
                ui::DrawIconCentered(cdl, open ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT, ImVec2(a.x + P(20.0f), a.y + rh * 0.5f), U(th::TextMid), P(16.0f));
                const std::string v = "v" + r.version;
                const float vw = TextW(FBold(), kCardTitlePx, v.c_str());
                cdl->AddText(FBold(), P(kCardTitlePx), ImVec2(a.x + P(40.0f), a.y + (rh - P(kCardTitlePx)) * 0.5f - P(1.0f)), U(ri == 0 ? HueHi() : th::Text), v.c_str());
                cdl->AddText(FMono(), P(kMetaPx), ImVec2(a.x + P(40.0f) + vw + P(12.0f), a.y + (rh - P(kMetaPx)) * 0.5f), U(th::TextMid), r.date.c_str());
                // 件数のラベル（右寄せ）。幅が足りなければ見出し文を優先して省く。
                float rx = b.x - P(12.0f);
                const relnotes::Kind ks[] = { relnotes::Kind::Fix, relnotes::Kind::Improvement, relnotes::Kind::Feature };
                for (relnotes::Kind k : ks)
                {
                    const int n = relnotes::CountKind(r, k);
                    if (n == 0) continue;
                    char lab[48];
                    std::snprintf(lab, sizeof(lab), "%s %d", relnotes::KindLabel(k), n);
                    const float pw = TextW(FBold(), kPillPx, lab) + P(18.0f);
                    rx -= pw;
                    Pill(cdl, ImVec2(rx, a.y + (rh - P(kPillH)) * 0.5f), lab, KindTint(k));
                    rx -= P(6.0f);
                }
                // 見出し文（残り幅に収める。収まらなければ省略記号）
                const float hx = a.x + P(40.0f) + vw + P(12.0f) + TextW(FMono(), kMetaPx, r.date.c_str()) + P(16.0f);
                const float availW = rx - hx - P(6.0f);
                if (availW > P(60.0f))
                {
                    std::string t = r.headline;
                    if (TextW(FBody(), kDescPx, t.c_str()) > availW)
                    {
                        // 省略記号は ASCII の「...」で描く（このフォントに「…」の字が無く、何も出ずに切れて見えた）。
                        // 「...」を付けても収まるところまで削ってから付ける。
                        while (t.size() > 3 && TextW(FBody(), kDescPx, (t + "...").c_str()) > availW)
                        {
                            size_t cut = t.size() - 1;
                            while (cut > 0 && (static_cast<unsigned char>(t[cut]) & 0xC0) == 0x80) --cut;   // UTF-8 の先頭バイトまで戻す
                            t.resize(cut);
                        }
                        t += "...";
                    }
                    cdl->AddText(FBody(), P(kDescPx), ImVec2(hx, a.y + (rh - P(kDescPx)) * 0.5f - P(0.5f)), U(th::TextMid), t.c_str());
                }
                y += rh + P(12.0f);
            }

            if (open)
            {
                // ---- 注目カード（2 列）----
                const float gap = P(12.0f);
                const float cpadPre = P(16.0f);
                // 幅が狭くて 2 列だとカード本文が kMinCardChars 字に満たないときは 1 列
                std::string probe;
                for (int k = 0; k < kMinCardChars; ++k) probe += "\xE3\x81\x82";   // あ
                const bool twoCol = ((w - gap) * 0.5f - cpadPre * 2.0f) >= TextW(FBody(), kDescPx, probe.c_str());
                const size_t cols = twoCol ? 2 : 1;
                const float cw = twoCol ? (w - gap) * 0.5f : w;
                const float cpad = P(16.0f);
                const float iconD = P(40.0f);
                const float textX = cpad + iconD + P(12.0f);
                const float titleW = cw - textX - cpad;
                const float bodyW = cw - cpad * 2.0f;
                for (size_t i = 0; i < r.highlights.size(); i += cols)
                {
                    float rowH = 0.0f;
                    float hs[2] = { 0, 0 };
                    for (size_t c = 0; c < cols && i + c < r.highlights.size(); ++c)
                    {
                        const relnotes::Highlight& hl = r.highlights[i + c];
                        const float head = std::max(iconD, P(21.0f) + P(4.0f) + TextH(FBold(), kCardTitlePx, titleW, hl.title.c_str()));
                        hs[c] = cpad + head + P(10.0f) + TextH(FBody(), kDescPx, bodyW, hl.body.c_str()) + cpad;
                        rowH = std::max(rowH, hs[c]);
                    }
                    for (size_t c = 0; c < cols && i + c < r.highlights.size(); ++c)
                    {
                        const relnotes::Highlight& hl = r.highlights[i + c];
                        const ImVec2 a(x0 + static_cast<float>(c) * (cw + gap), y);
                        const ImVec2 b(a.x + cw, y + rowH);
                        ImGui::PushID(static_cast<int>(i + c));
                        ImGui::SetCursorScreenPos(a);
                        ImGui::InvisibleButton("##card", ImVec2(cw, rowH));
                        const bool hov = ImGui::IsItemHovered();
                        const float h = ui::deco::Ease(ImGui::GetItemID(), 0, hov ? 1.0f : 0.0f);
                        const ImVec4 tint = AreaTint(hl.area);
                        const int vtx0 = cdl->VtxBuffer.Size;   // このカードの頂点の始まり（入場の +2px 用）
                        if (v2e::On())
                        {
                            // UI v2（A+）: 面 S1→S2 + 1px の線（分野の色は縁に使わない）
                            namespace t2 = ::dx12e::ui::v2::tok;
                            cdl->AddRectFilled(a, b, v2e::UA(v2e::Mix(t2::kS1, t2::kS2, h), 1.0f), v2e::PF(6.0f));
                            v2e::paint::StrokeRRect(cdl, v2e::R(a, b), v2e::RC(6.0f), v2e::PF(1.0f), v2e::paint::StrokeAlign::Inside,
                                                    v2e::UA(h > 0.5f ? t2::kLineRing : t2::kLineStrong, 1.0f));
                        }
                        else
                        {
                        cdl->AddRectFilled(a, b, U(Mix(th::Bg2, th::Bg3, h * 0.7f)), Rd(8.0f));
                        cdl->AddRect(a, b, U(Mix(th::Border, tint, 0.25f + 0.45f * h)), Rd(8.0f), 0, 1.0f);
                        }
                        // アイコン（分野の色のうすい円）
                        const ImVec2 ic(a.x + cpad + iconD * 0.5f, a.y + cpad + iconD * 0.5f);
                        if (v2e::On())
                        {
                            // UI v2（A+）: 自作の大アイコン（whatsnew.*）。色の円は敷かない
                            if (!ui::v2::icons::DrawLarge(cdl, LargeAreaIcon(hl.area), ic, iconD))
                                ui::DrawIconCentered(cdl, AreaIcon(hl.area), ic, U(th::TextMid), P(20.0f));
                        }
                        else
                        {
                        cdl->AddCircleFilled(ic, iconD * 0.5f, U(tint, 0.16f), 32);
                        cdl->AddCircle(ic, iconD * 0.5f, U(tint, 0.38f), 32, 1.0f);
                        ui::DrawIconCentered(cdl, AreaIcon(hl.area), ic, U(Mix(tint, th::Text, 0.25f)), P(20.0f));
                        }
                        // 分野名 + 題
                        cdl->AddText(FBody(), P(kPillPx), ImVec2(a.x + textX, a.y + cpad - P(1.0f)), U(Mix(tint, th::Text, 0.45f)), relnotes::AreaLabel(hl.area));
                        const float th_ = Wrapped(cdl, FBold(), kCardTitlePx, ImVec2(a.x + textX, a.y + cpad + P(21.0f)), U(th::Text), hl.title.c_str(), titleW);
                        const float head = std::max(iconD, P(21.0f) + P(4.0f) + th_);
                        Wrapped(cdl, FBody(), kDescPx, ImVec2(a.x + cpad, a.y + cpad + head + P(10.0f)), U(th::TextMid), hl.body.c_str(), bodyW);
                        if (!hl.detail.empty())
                        {
                            ui::DrawIconCentered(cdl, ICON_INFO, ImVec2(b.x - P(16.0f), b.y - P(16.0f)), U(th::TextDim, 0.7f + 0.3f * h), P(14.0f));
                            if (hov)
                            {
                                ImGui::BeginTooltip();
                                ImGui::PushTextWrapPos(P(420.0f));
                                ImGui::TextUnformatted(hl.detail.c_str());
                                ImGui::PopTextWrapPos();
                                ImGui::EndTooltip();
                            }
                        }
                        if (isGg)
                        {
                            // 入場（popupIn: 器ごとのフェード + 2px）。i 番目は stagger の間隔でずらして始める。Reduce Motion は即時。
                            // フェードは、地（popup の bg1）を重ねて薄めて表す（カードの描画を一つずつ α にしない）。
                            const float t = launchergg::CardEnterT(cardIdx, clockMs, reduceMotion);
                            const float e = ui::anim::Ease(ui::anim::dur::kPopupIn.curve, t);
                            if (e < 1.0f)
                            {
                                cdl->AddRectFilled(a, b, U(th::Bg1, 1.0f - e), Rd(8.0f));
                                const float rise = ui::PxF(launchergg::CardRisePxLogical()) * (1.0f - e);
                                for (int v = vtx0; v < cdl->VtxBuffer.Size; ++v) cdl->VtxBuffer[v].pos.y += rise;
                            }
                            g_enterDbg.cardT.push_back(t);
                        }
                        ++cardIdx;
                        ImGui::PopID();
                    }
                    y += rowH + gap;
                }

                // ---- 種類別の一覧 ----
                const relnotes::Kind kinds[] = { relnotes::Kind::Feature, relnotes::Kind::Improvement, relnotes::Kind::Fix };
                for (relnotes::Kind k : kinds)
                {
                    const int n = relnotes::CountKind(r, k);
                    if (n == 0) continue;
                    y += P(10.0f);
                    const ImVec4 tint = KindTint(k);
                    const float pw = Pill(cdl, ImVec2(x0, y), relnotes::KindLabel(k), tint);
                    char cnt[24];
                    std::snprintf(cnt, sizeof(cnt), "%d 件", n);
                    cdl->AddText(FBody(), P(kMetaPx), ImVec2(x0 + pw + P(10.0f), y + (P(kPillH) - P(kMetaPx)) * 0.5f - P(0.5f)), U(th::TextMid), cnt);
                    y += P(kPillH) + P(10.0f);
                    const float tx = x0 + P(22.0f);
                    const float tw = w - P(22.0f);
                    for (const relnotes::Item& it : r.items)
                    {
                        if (it.kind != k) continue;
                        const float th1 = TextH(FBody(), kBodyPx, tw, it.title.c_str());
                        cdl->AddCircleFilled(ImVec2(x0 + P(8.0f), y + P(kBodyPx) * 0.55f), P(2.8f), U(tint, 0.9f), 10);
                        cdl->AddText(FBody(), P(kBodyPx), ImVec2(tx, y), U(th::Text), it.title.c_str(), nullptr, tw);
                        y += th1;
                        if (!it.body.empty())
                        {
                            y += P(3.0f);
                            y += Wrapped(cdl, FBody(), kDescPx, ImVec2(tx, y), U(th::TextMid), it.body.c_str(), tw);
                        }
                        y += P(11.0f);
                    }
                }
            }
            y += P(multi ? 14.0f : 6.0f);
            ImGui::PopID();
        }

        // スクロール量の確定（描いた総高さを 1 つのダミーで申告する）
        ImGui::SetCursorScreenPos(base0);
        ImGui::Dummy(ImVec2(ws.x - P(2.0f), (y - base0.y) + P(8.0f)));
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    // ================= フッタ =================
    const float fy = wp.y + ws.y - footerH;
    dl->AddLine(ImVec2(wp.x, fy), ImVec2(wp.x + ws.x, fy), U(th::Border), 1.0f);
    const float btnH = P(38.0f);
    ImGui::SetCursorScreenPos(ImVec2(wp.x + pad, fy + (footerH - btnH) * 0.5f));
    {
        const std::string label = std::string(ICON_EXTERNAL "  GitHub で全文を見る（") + GithubTag(s) + "）";
        if (ui::v2::Button(label.c_str(), ImVec2(0.0f, btnH))) act = Action::OpenGithub;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("既定のブラウザでリリースページを開きます");
    }
    ImGui::SetCursorScreenPos(ImVec2(wp.x + ws.x - pad - P(130.0f), fy + (footerH - btnH) * 0.5f));
    if (ui::PrimaryButton("閉じる", ImVec2(P(130.0f), btnH))) act = Action::Close;

    // Esc で閉じる（ImGui のモーダルは既定では Esc で閉じない）
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        act = Action::Close;
    return act;
}

} // namespace dx12e::whatsnew
