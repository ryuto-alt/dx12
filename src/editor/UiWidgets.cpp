#include "editor/UiWidgets.h"
#include "editor/UiTokens.h"
#include "editor/UiMotion.h"
#include "editor/UiV2Editor.h"          // UI v2（R1）。ui.v2 OFF のときは v2e::On() が false で、どの分岐も通らない
#include "editor/EditorChromeLogic.h"
#include "editor/ThemeGraphite.gen.h"   // GgLayout の寸法（progressH 等）だけ読む

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui_internal.h>
#pragma warning(pop)

#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace dx12e::ui
{

namespace th = dx12e::theme;

namespace
{

ImU32 Col(const ImVec4& c) { return ImGui::GetColorU32(c); }
// alpha を掛けた色（装飾のフェード用）
ImU32 ColA(const ImVec4& c, float a)
{
    return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * std::min(1.0f, std::max(0.0f, a))));
}
ImVec4 Lerp4(const ImVec4& a, const ImVec4& b, float t)
{
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}
const ImVec4 kWhite = tok::White();
const ImVec4 kClear = ImVec4();

// 黄（accent）の縁・光を引く入口。名前を Needle で始め、UiTokenLint が数える「黄の線」の入口をここへ一本化する
// （deco::NeedleBar と同じ流儀。本体は数えない。Graphite は deco::Needle* からだけ黄の線を引く）。
void NeedleRect(ImDrawList* dl, ImVec2 mn, ImVec2 mx, ImU32 col, float rounding, float thickness)
{
    dl->AddRect(mn, mx, col, rounding, 0, thickness);
}
void NeedleGlow(ImDrawList* dl, ImVec2 mn, ImVec2 mx, float rounding, const ImVec4& col, float strength)
{
    deco::Glow(dl, mn, mx, rounding, col, strength);
}

// これから出す入力部品の枠矩形（項目の右に文字ラベルが付く場合、GetItemRect はラベルまで含むので、
// 枠だけの矩形は出す前にカーソルと幅から求めておく）。
struct FrameRect
{
    ImVec2 mn, mx;
    static FrameRect Peek()
    {
        FrameRect f;
        f.mn = ImGui::GetCursorScreenPos();
        f.mx = ImVec2(f.mn.x + ImGui::CalcItemWidth(), f.mn.y + ImGui::GetFrameHeight());
        return f;
    }
};

// 直前の項目の枠を、状態に応じた色でなぞる。ホバー = 明るい枠 / アクティブ = アクセント枠。
// deco:: の遷移（イージング）+ グロー + 面のうっすらした色味で「ネオン・エッジ」らしさを出す。
// id = 遷移状態のキー（0 なら直前の項目の ID）。BeginCombo のようにポップアップを開くと直前の項目が変わる部品は明示する。
void OutlineRect(ImVec2 mn, ImVec2 mx, bool hovered, bool active, float rounding, ImGuiID id = 0)
{
    if (id == 0) id = ImGui::GetItemID();
    const th::Deco& d = th::CurrentDeco();
    const float h = deco::Ease(id, 0, hovered ? 1.0f : 0.0f);
    const float a = deco::Ease(id, 1, active ? 1.0f : 0.0f);
    if (h <= 0.004f && a <= 0.004f) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float b1 = Px(1.0f);
    // 面: ホバー/アクティブでアクセントをうっすら足す（発光しているように見せる）
    if (d.hoverTint > 0.0f)
        dl->AddRectFilled(ImVec2(mn.x + b1, mn.y + b1), ImVec2(mx.x - b1, mx.y - b1),
                          ColA(th::Accent, d.hoverTint * std::max(h * 0.7f, a * 1.3f)), std::max(0.0f, rounding - b1));
    // 枠: ホバー（案ごとの色）→ アクティブ（アクセント）
    ImVec4 hoverEdge = th::InputBorderHover;
    if (th::CurrentVariant() == th::Variant::Default) hoverEdge = th::WithAlpha(th::Accent, 0.50f);
    if (th::CurrentVariant() == th::Variant::B) hoverEdge = th::WithAlpha(tok::V(tok::K::VariantBEdge), 0.32f);
    if (h > 0.004f && a < 0.999f)
        dl->AddRect(mn, mx, ColA(hoverEdge, h * (1.0f - a * 0.5f)), rounding, 0, b1);
    if (a > 0.004f)
    {
        NeedleRect(dl, mn, mx, ColA(th::Accent, a), rounding, b1);
        NeedleGlow(dl, mn, mx, rounding, th::Accent, a);
    }
}

// スライダー描画の共通処理。ImGui のスライダーは「溝 → つまみ → 値の文字」の順に描くので、
// つまみ(塗り)が文字に重なってしまう。値の文字だけをチャンネル 1（上）、溝と塗りをチャンネル 0（下）に
// 分けて描き、順序を「溝 → 塗り → 文字」に入れ替える。
// ※ テーブルの中でも安全: テーブルは自前の DrawSplitter を持ち、ここは別インスタンスを使う。
struct FillSlider
{
    ImDrawList*        dl = nullptr;
    ImDrawListSplitter sp;
    FrameRect          fr;

    void Begin()
    {
        fr = FrameRect::Peek();
        dl = ImGui::GetWindowDrawList();
        sp.Split(dl, 2);
        sp.SetCurrentChannel(dl, 1);
        const ImVec4 clear = kClear;
        ImGui::PushStyleColor(ImGuiCol_FrameBg,        clear);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, clear);
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive,  clear);
        ImGui::PushStyleColor(ImGuiCol_SliderGrab,       clear);
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, clear);
        ImGui::PushStyleColor(ImGuiCol_Border,           clear);
        PushMono();
    }

    // t = 0..1 の塗り率。Begin 〜 スライダー呼び出し 〜 End の順。valueText = 表示中の値の文字列
    // （つまみの縦線が文字に重なるときは線を描かない）。
    void End(float t, const char* valueText)
    {
        const float textW = valueText ? ImGui::CalcTextSize(valueText).x : 0.0f;   // まだ等幅フォントの間に測る
        PopMono();
        ImGui::PopStyleColor(6);

        const ImVec2 mn = fr.mn;
        const ImVec2 mx = fr.mx;
        const bool hov = ImGui::IsItemHovered();
        const bool act = ImGui::IsItemActive();
        const float r  = ImGui::GetStyle().FrameRounding;

        if (v2e::On())
        {
            // A+: スライダー型は凹みの中を値の位置まで S4 で塗る（黄は使わない）。値の文字は上のチャンネル。
            sp.SetCurrentChannel(dl, 0);
            v2e::Well(dl, mn, mx);
            const float tt = std::min(1.0f, std::max(0.0f, t));
            const float px1 = v2e::PF(1.0f);
            const float fxx = (mn.x + px1) + ((mx.x - px1) - (mn.x + px1)) * tt;
            if (fxx - (mn.x + px1) >= px1)
            {
                const float rr = v2e::PF(3.0f);
                v2e::paint::FillRRect(dl, v2e::paint::Rect{mn.x + px1, mn.y + px1, fxx, mx.y - px1},
                                      v2e::paint::Corners{rr, tt >= 0.999f ? rr : 0.0f, tt >= 0.999f ? rr : 0.0f, rr}, v2e::U(act ? 0x45433EFF : v2e::tok::kS4));
            }
            sp.Merge(dl);
            v2e::WellOverlay(dl, mn, mx, hov, act);
            if (hov || act) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            return;
        }

        sp.SetCurrentChannel(dl, 0);
        // 溝（入力欄と同じ凹み）
        dl->AddRectFilled(mn, mx, Col(act ? th::InputBgActive : hov ? th::InputBgHover : th::InputBg), r);
        t = std::min(1.0f, std::max(0.0f, t));
        const float b1px = Px(1.0f);
        const float x0 = mn.x + b1px, x1 = mx.x - b1px;
        const float fx = x0 + (x1 - x0) * t;
        if (fx - x0 >= b1px)
        {
            // 案ごとの塗り: 既定（ネオン）= 先端に向かって濃くなるグラデ（ネオンの尾を引く）/ B = 上が明るいガラスの帯 / C = 無彩色の淡い帯 + 先端のシグナル
            const ImVec2 f0(x0, mn.y + b1px), f1(fx, mx.y - b1px);
            const float rr = std::max(0.0f, r - b1px);
            const ImDrawFlags fl = t >= 0.999f ? ImDrawFlags_RoundCornersAll : ImDrawFlags_RoundCornersLeft;
            const th::Variant v = th::CurrentVariant();
            const float boost = act ? 1.35f : 1.0f;
            if (v == th::Variant::Default)
            {
                // 丸みを保つため、まず薄い面（角丸）→ 先端寄りをグラデで重ねる（右端は角を丸めない矩形）
                dl->AddRectFilled(f0, f1, ColA(th::Accent, 0.13f * boost), rr, fl);
                const float gx0 = std::max(f0.x, f1.x - (f1.x - f0.x) * 0.75f);
                if (f1.x - gx0 > 1.0f)
                    dl->AddRectFilledMultiColor(ImVec2(gx0, f0.y), f1, ColA(th::Accent, 0.0f), ColA(th::Accent, 0.36f * boost),
                                                ColA(th::Accent, 0.36f * boost), ColA(th::Accent, 0.0f));
            }
            else if (v == th::Variant::B)
            {
                dl->AddRectFilled(f0, f1, ColA(th::Accent, 0.26f * boost), rr, fl);
                dl->AddRectFilledMultiColor(f0, ImVec2(f1.x, f0.y + (f1.y - f0.y) * 0.55f), ColA(kWhite, 0.10f), ColA(kWhite, 0.10f),
                                            ColA(kWhite, 0.0f), ColA(kWhite, 0.0f));
            }
            else
            {
                dl->AddRectFilled(f0, f1, ColA(kWhite, 0.11f * boost), rr, fl);
            }
        }
        // つまみ = 塗りの先端の細い縦線。値の文字に重なるときは描かない（読みやすさ優先）。
        {
            const float gx = std::min(x1 - b1px, std::max(x0 + b1px, fx));
            const float cx = (mn.x + mx.x) * 0.5f;
            const bool overText = std::fabs(gx - cx) < textW * 0.5f + Px(4.0f);
            if (!overText || act)
            {
                const ImVec4& tipCol = act ? th::AccentHover : th::Accent;
                dl->AddRectFilled(ImVec2(gx - b1px, mn.y + Px(3.0f)), ImVec2(gx + b1px, mx.y - Px(3.0f)),
                                  Col(tipCol), Px(1.0f));
                if ((fx - x0) >= b1px)
                    NeedleGlow(dl, ImVec2(gx - b1px, mn.y + Px(3.0f)), ImVec2(gx + b1px, mx.y - Px(3.0f)), Px(1.0f), th::Accent,
                               act ? 0.9f : 0.45f);
            }
        }
        sp.Merge(dl);

        OutlineRect(mn, mx, hov, act, r);
        if (hov || act) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
};

float FracFloat(float v, float mn, float mx, ImGuiSliderFlags flags)
{
    if (!(mx > mn)) return 0.0f;
    if ((flags & ImGuiSliderFlags_Logarithmic) && mn > 0.0f && v > 0.0f)
        return std::log(v / mn) / std::log(mx / mn);
    return (v - mn) / (mx - mn);
}

} // namespace

// ---------------------------------------------------------------------------
// フォント
// ---------------------------------------------------------------------------
void PushBold() { ImGui::PushFont(th::g_fonts.bold, 0.0f); }
void PopBold()  { ImGui::PopFont(); }
void PushMono() { ImGui::PushFont(th::g_fonts.mono, 0.0f); }
void PopMono()  { ImGui::PopFont(); }

// ---------------------------------------------------------------------------
// アイコン
// ---------------------------------------------------------------------------
void Icon(const char* glyph, const ImVec4& color)
{
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextUnformatted(glyph);
    ImGui::PopStyleColor();
}

void DrawIconCentered(ImDrawList* dl, const char* glyph, ImVec2 center, ImU32 col, float px)
{
    ImFont* font = ImGui::GetFont();
    if (px <= 0.0f) px = ImGui::GetFontSize();
    if (v2e::DrawIcon(dl, glyph, center, col, px)) return;   // UI v2: A+ のアトラス（グリフ → ID の表）
    ImVec2 pos;
    bool placed = false;
    if (font)
    {
        unsigned int cp = 0;
        ImTextCharFromUtf8(&cp, glyph, nullptr);
        ImFontBaked* baked = font->GetFontBaked(px);
        const ImFontGlyph* g = baked ? baked->FindGlyph(static_cast<ImWchar>(cp)) : nullptr;
        if (g && g->Visible)
        {
            // グリフの実際の外形の中心を中心へ合わせる（ペン位置基準の縦横ずれを吸収）
            pos = ImVec2(center.x - (g->X0 + g->X1) * 0.5f, center.y - (g->Y0 + g->Y1) * 0.5f);
            placed = true;
        }
    }
    if (!placed)
    {
        const ImVec2 ts = ImGui::CalcTextSize(glyph);
        pos = ImVec2(center.x - ts.x * 0.5f, center.y - ts.y * 0.5f);
    }
    pos.x = std::floor(pos.x + 0.5f);
    pos.y = std::floor(pos.y + 0.5f);
    dl->AddText(font, px, pos, col, glyph);
}

namespace
{
// ツールバー等のフラットなアイコンボタンの面。
//   既定（ネオン）= ホバーでアクセントがにじむ / アクティブは面 + 下辺のネオンライン（にじみ付き）
//   B = ガラスの丸い面（上が明るい）+ 光の縁 / C = 面を塗らず、下辺のシグナルラインだけ（ホバーは平たい Bg3）
void ToolButtonFace(ImDrawList* dl, ImVec2 mn, ImVec2 mx, bool active, bool hov, bool held, const ImVec4& face, ImGuiID id)
{
    if (v2e::On())
    {
        // A+: ゴースト / アイコンボタン。ホバー S3、押下・選択 S4（選択は 1px の縁つき）。拡大縮小はしない。
        const float hv = v2e::Hover01(id, hov);
        const float r = v2e::PF(6.0f);
        const v2e::tok::Rgba fcol = (held || active) ? v2e::tok::kS4 : v2e::tok::kS3;
        const float k = (active || held) ? 1.0f : hv;
        if (k > 0.004f)
            v2e::paint::FillRRect(dl, v2e::R(mn, mx), v2e::paint::Corners::All(r), v2e::UA(fcol, k));
        if (active) v2e::paint::StrokeRRect(dl, v2e::R(mn, mx), v2e::paint::Corners::All(r), 1.0f, v2e::paint::StrokeAlign::Inside, v2e::U(v2e::tok::kLineStrong));
        return;
    }
    const th::Deco& d = th::CurrentDeco();
    const th::Variant v = th::CurrentVariant();
    const float h = deco::Ease(id, 0, hov ? 1.0f : 0.0f);
    // 選択中のツールは slot 3（Graphite では kToolUnderline = 160ms。押下の kPress/kRelease とは別）。旧テーマは slot 1 のまま
    const float a = deco::Ease(id, v == th::Variant::Graphite ? 3 : 1, active ? 1.0f : 0.0f);
    const float rr = Px(v == th::Variant::B ? 6.0f : v == th::Variant::C ? 2.0f : 4.0f);
    const float b1 = Px(1.0f);
    if (v == th::Variant::Graphite)
    {
        // 面は bg3（ホバー）/ bg4（押下）。選択中は下線（ホストが 1 本でスライドさせる場合は描かない。ToolbarPanel）
        if (held) dl->AddRectFilled(mn, mx, Col(th::Bg4), rr);
        else if (h > 0.004f) dl->AddRectFilled(mn, mx, ColA(th::Bg3, h), rr);
        if (a > 0.004f && !ui::anim::ToolUnderlineHosted())
            deco::NeedleBar(dl, ImVec2(mn.x + Px(4.0f), mx.y - th::AccentPx()), ImVec2(mx.x - Px(4.0f), mx.y), ColA(face, a));
        return;
    }
    if (v == th::Variant::C)
    {
        if (held) dl->AddRectFilled(mn, mx, Col(th::Bg4), rr);
        else if (h > 0.004f) dl->AddRectFilled(mn, mx, ColA(th::Bg3, h), rr);
        if (a > 0.004f)
            dl->AddRectFilled(ImVec2(mn.x + Px(4.0f), mx.y - Px(2.0f)), ImVec2(mx.x - Px(4.0f), mx.y), ColA(face, a), 0.0f);
        return;
    }
    if (v == th::Variant::B)
    {
        // ガラスの面: ホバー = 白 6% + 縁 / アクティブ = アクセントの帯（上が明るい）+ 光の縁
        if (held) dl->AddRectFilled(mn, mx, Col(th::Bg4), rr);
        else if (h > 0.004f)
        {
            dl->AddRectFilled(mn, mx, ColA(kWhite, 0.06f * h), rr);
            dl->AddRect(mn, mx, ColA(kWhite, 0.10f * h), rr, 0, b1);
        }
        if (a > 0.004f)
        {
            dl->AddRectFilled(mn, mx, ColA(face, (held ? 0.30f : 0.22f) * a), rr);
            dl->AddRectFilledMultiColor(ImVec2(mn.x + rr * 0.5f, mn.y + b1), ImVec2(mx.x - rr * 0.5f, mn.y + (mx.y - mn.y) * 0.5f),
                                        ColA(kWhite, 0.13f * a), ColA(kWhite, 0.13f * a), ColA(kWhite, 0.0f), ColA(kWhite, 0.0f));
            dl->AddRect(mn, mx, ColA(face, 0.55f * a), rr, 0, b1);
        }
        return;
    }
    // 既定: ネオン・エッジ
    if (held) dl->AddRectFilled(mn, mx, Col(th::Bg4), rr);
    else if (h > 0.004f)
    {
        dl->AddRectFilled(mn, mx, ColA(th::Bg3, h), rr);
        dl->AddRectFilled(mn, mx, ColA(th::Accent, d.hoverTint * h), rr);
    }
    if (a > 0.004f)
    {
        dl->AddRectFilled(mn, mx, ColA(face, (held ? 0.26f : 0.18f) * a), rr);
        // 下辺のネオンライン + 上へにじむ光
        const float lx0 = mn.x + Px(5.0f), lx1 = mx.x - Px(5.0f);
        dl->AddRectFilledMultiColor(ImVec2(lx0, mx.y - Px(9.0f)), ImVec2(lx1, mx.y - Px(2.0f)),
                                    ColA(face, 0.0f), ColA(face, 0.0f), ColA(face, 0.30f * a), ColA(face, 0.30f * a));
        dl->AddRectFilled(ImVec2(lx0, mx.y - Px(2.0f)), ImVec2(lx1, mx.y), ColA(face, a), Px(1.0f));
    }
}
} // namespace

bool IconButton(const char* id, const char* glyph, const char* tooltip, bool active,
                const ImVec4* tint, float sizePx, float iconPx, const ImVec4* activeFace)
{
    if (sizePx <= 0.0f) sizePx = Px(th::size::kToolbarBtn);   // 0 以下 = 既定（論理 28px を倍率換算）
    const ImVec4& face = activeFace ? *activeFace : th::Accent;
    ImGui::PushID(id);
    const bool clicked = ImGui::InvisibleButton("##ib", ImVec2(sizePx, sizePx));
    const bool hov  = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const ImGuiID bid = ImGui::GetItemID();
    const ImVec2 mn = ImGui::GetItemRectMin();
    const ImVec2 mx = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ToolButtonFace(dl, mn, mx, active, hov, held, face, bid);

    ImVec4 ic = tint ? *tint : (active ? (activeFace ? *activeFace : (v2e::On() ? th::Text : th::AccentHover)) : hov ? th::Text : th::TextDim);
    if (tint && !active && !hov) ic = th::Mul(*tint, 0.88f);
    DrawIconCentered(dl, glyph, ImVec2((mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f), Col(ic),
                     iconPx > 0.0f ? iconPx : Px(th::size::kIconPx + 2.0f));

    if (tooltip && *tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        ImGui::SetTooltip("%s", tooltip);
    ImGui::PopID();
    return clicked;
}

bool IconDropdownButton(const char* id, const char* glyph, const char* tooltip, bool active, float sizePx)
{
    if (sizePx <= 0.0f) sizePx = Px(th::size::kToolbarBtn);
    const float w = sizePx + Px(14.0f);
    ImGui::PushID(id);
    const bool clicked = ImGui::InvisibleButton("##idb", ImVec2(w, sizePx));
    const bool hov  = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const ImGuiID bid = ImGui::GetItemID();
    const ImVec2 mn = ImGui::GetItemRectMin();
    const ImVec2 mx = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ToolButtonFace(dl, mn, mx, active, hov, held, th::Accent, bid);
    const ImVec4& ic = active ? (v2e::On() ? th::Text : th::AccentHover) : (hov ? th::Text : th::TextDim);
    const float cy = (mn.y + mx.y) * 0.5f;
    DrawIconCentered(dl, glyph, ImVec2(mn.x + sizePx * 0.5f, cy), Col(ic), Px(th::size::kIconPx + 2.0f));
    DrawIconCentered(dl, ICON_CHEVRON_DOWN, ImVec2(mx.x - Px(9.0f), cy), Col(ic), Px(13.0f));
    if (tooltip && *tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        ImGui::SetTooltip("%s", tooltip);
    ImGui::PopID();
    return clicked;
}

float LabelDropdownButtonWidth(const char* label, const char* value, float sizePx)
{
    if (sizePx <= 0.0f) sizePx = Px(th::size::kToolbarBtn);
    const bool hasLabel = label && *label;
    const bool hasValue = value && *value;
    const float pad = Px(8.0f);
    float textW = hasLabel ? ImGui::CalcTextSize(label).x : 0.0f;
    float valueW = 0.0f;
    if (hasValue) { PushMono(); valueW = ImGui::CalcTextSize(value).x; PopMono(); }
    const float iconW = sizePx * 0.5f + Px(6.0f);
    return pad + iconW + (hasLabel ? Px(4.0f) + textW : 0.0f) + (hasValue ? Px(6.0f) + valueW : 0.0f) + Px(3.0f) + Px(13.0f) + Px(3.0f);
}

void SameLineWrap(float nextW, float gapPx)
{
    const float gap = gapPx >= 0.0f ? gapPx : ImGui::GetStyle().ItemSpacing.x;
    const ImVec2 last = ImGui::GetItemRectMax();
    const float rightEdge = ImGui::GetWindowPos().x + ImGui::GetContentRegionMax().x;
    if (last.x + gap + nextW <= rightEdge + 0.5f) ImGui::SameLine(0.0f, gap);
    // 収まらないときは何もしない（次の項目が次の行の左端に出る）
}

float ButtonWidth(const char* label)
{
    return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0f;
}

float CheckboxWidth(const char* label)
{
    const char* labelEnd = ImGui::FindRenderedTextEnd(label);
    const float box = Px(v2e::On() ? 18.0f : th::size::kCheckBox);
    const float tw = labelEnd > label ? ImGui::CalcTextSize(label, labelEnd, true).x : 0.0f;
    return box + (labelEnd > label ? ImGui::GetStyle().ItemInnerSpacing.x + Px(2.0f) + tw : 0.0f);
}

bool LabelDropdownButton(const char* id, const char* glyph, const char* label, const char* tooltip, bool active,
                         float sizePx, const char* value)
{
    if (sizePx <= 0.0f) sizePx = Px(th::size::kToolbarBtn);
    const bool hasLabel = label && *label;
    const bool hasValue = value && *value;
    const float pad = Px(8.0f);
    float textW = hasLabel ? ImGui::CalcTextSize(label).x : 0.0f;
    const float iconW = sizePx * 0.5f + Px(6.0f);
    const float w = LabelDropdownButtonWidth(label, value, sizePx);
    ImGui::PushID(id);
    const bool clicked = ImGui::InvisibleButton("##ldb", ImVec2(w, sizePx));
    const bool hov  = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const ImGuiID bid = ImGui::GetItemID();
    const ImVec2 mn = ImGui::GetItemRectMin();
    const ImVec2 mx = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ToolButtonFace(dl, mn, mx, active, hov, held, th::Accent, bid);
    const ImVec4& ic = active ? (v2e::On() ? th::Text : th::AccentHover) : (hov ? th::Text : th::TextDim);
    const float cy = (mn.y + mx.y) * 0.5f;
    float x = mn.x + pad;
    DrawIconCentered(dl, glyph, ImVec2(x + iconW * 0.5f - Px(3.0f), cy), Col(ic), Px(th::size::kIconPx + 1.0f));
    x += iconW;
    if (hasLabel)
    {
        x += Px(4.0f) - Px(6.0f);
        dl->AddText(ImVec2(x, std::floor(cy - ImGui::GetTextLineHeight() * 0.5f + 0.5f)), Col(active ? th::Text : th::TextMid), label);
        x += textW;
    }
    if (hasValue)
    {
        x += Px(6.0f);
        PushMono();
        dl->AddText(ImVec2(x, std::floor(cy - ImGui::GetTextLineHeight() * 0.5f + 0.5f)), Col(active ? (v2e::On() ? th::Text : th::AccentHover) : th::TextDim), value);
        PopMono();
    }
    DrawIconCentered(dl, ICON_CHEVRON_DOWN, ImVec2(mx.x - Px(9.5f), cy), Col(ic), Px(13.0f));
    if (tooltip && *tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        ImGui::SetTooltip("%s", tooltip);
    ImGui::PopID();
    return clicked;
}

bool Chip(const char* id, const char* label, bool selected, float widthPx)
{
    const float h = Px(22.0f);
    const float w = widthPx > 0.0f ? widthPx : ImGui::CalcTextSize(label).x + Px(14.0f);
    ImGui::PushID(id);
    const bool clicked = ImGui::InvisibleButton("##chip", ImVec2(w, h));
    const bool hov  = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float hv = deco::Ease(ImGui::GetItemID(), 0, hov ? 1.0f : 0.0f);
    const float r = Px(3.0f);
    if (v2e::On())
    {
        const v2e::tok::Rgba face = selected ? v2e::tok::kS4 : (held ? v2e::tok::kS4 : v2e::Mix(v2e::tok::kS3, 0x393833FF, hv));
        v2e::paint::FillRRect(dl, v2e::R(mn, mx), v2e::RC(4.0f), v2e::U(face));
        if (selected) v2e::paint::StrokeRRect(dl, v2e::R(mn, mx), v2e::RC(4.0f), 1.0f, v2e::paint::StrokeAlign::Inside, v2e::U(v2e::tok::kLineStrong));
        const ImVec2 ts2 = ImGui::CalcTextSize(label);
        dl->AddText(ImVec2(std::floor((mn.x + mx.x - ts2.x) * 0.5f + 0.5f), std::floor((mn.y + mx.y - ts2.y) * 0.5f + 0.5f)),
                    Col(selected || hov ? th::Text : th::TextDim), label);
        ImGui::PopID();
        return clicked;
    }
    if (selected)
    {
        dl->AddRectFilled(mn, mx, Col(th::WithAlpha(th::Accent, held ? 0.34f : 0.24f)), r);
        NeedleRect(dl, mn, mx, Col(th::WithAlpha(th::AccentHover, 0.75f)), r, Px(1.0f));
    }
    else
    {
        dl->AddRectFilled(mn, mx, Col(held ? th::Bg4 : Lerp4(th::Bg3, th::Bg4, hv)), r);
        if (hv > 0.004f) dl->AddRect(mn, mx, ColA(th::InputBorderHover, hv), r, 0, Px(1.0f));
    }
    const ImVec2 ts = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(std::floor((mn.x + mx.x - ts.x) * 0.5f + 0.5f), std::floor((mn.y + mx.y - ts.y) * 0.5f + 0.5f)),
                Col(selected ? th::Text : (hov ? th::Text : th::TextMid)), label);
    ImGui::PopID();
    return clicked;
}

// ---------------------------------------------------------------------------
// ボタン
// ---------------------------------------------------------------------------
namespace v2
{
bool Button(const char* label, const ImVec2& size)
{
    if (!v2e::On()) return ImGui::Button(label, size);
    const bool r = ImGui::Button(label, size);
    const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    v2e::paint::RaisedFrame(dl, v2e::R(mn, mx), v2e::PF(6.0f), v2e::PF(1.0f));
    if (ImGui::IsItemFocused() && !ImGui::IsItemActive() && ImGui::GetIO().NavVisible)
        v2e::paint::StrokeRRect(dl, v2e::R(mn, mx), v2e::RC(6.0f), 2.0f, v2e::paint::StrokeAlign::Outside, v2e::U(v2e::tok::kFocus));
    return r;
}
} // namespace v2

bool PrimaryButton(const char* label, const ImVec2& size)
{
    if (v2e::On())
    {
        // A+: 主ボタン = 明るい面（primary）+ 暗い文字。凸の縁と上辺ハイライトは形の層。
        ImGui::PushStyleColor(ImGuiCol_Button,        v2e::v2::V4(v2e::tok::kPrimary));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, v2e::v2::V4(v2e::tok::kPrimaryHover));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,  v2e::v2::V4(v2e::tok::kPrimaryActive));
        ImGui::PushStyleColor(ImGuiCol_Text,          v2e::v2::V4(v2e::tok::kPrimaryFg));
        const bool r = ImGui::Button(label, size);
        ImGui::PopStyleColor(4);
        v2e::paint::RaisedFrame(ImGui::GetWindowDrawList(), v2e::R(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()), v2e::PF(6.0f), v2e::PF(1.0f));
        return r;
    }
    // Graphite: 黄で塗らない（GG §1.4。黄の予算）。面 primaryBtn + 1px 縁 primaryBtnEdge + 文字 t1
    const th::gg::GgChrome* gc = th::CurrentSpec().gg ? &th::CurrentSpec().gg->chrome : nullptr;
    ImGui::PushStyleColor(ImGuiCol_Button,        gc ? gc->primaryBtn       : th::Accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, gc ? gc->primaryBtnHover  : th::AccentHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  gc ? gc->primaryBtnActive : th::AccentPressed);
    ImGui::PushStyleColor(ImGuiCol_Text,          gc ? th::Text             : th::OnAccent);
    ImGui::PushStyleColor(ImGuiCol_Border,        gc ? gc->primaryBtnEdge   : tok::V(tok::K::Clear));
    const bool r = ImGui::Button(label, size);
    ImGui::PopStyleColor(5);
    {
        // 既定 = ホバー/押下でネオンのにじみ / B = 上が明るいガラスの艶 + 光の縁 / C = 平たいシグナル塗り（装飾なし）
        const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float rr = ImGui::GetStyle().FrameRounding;
        const ImGuiID bid = ImGui::GetItemID();
        const float hov = deco::Ease(bid, 0, ImGui::IsItemHovered() ? 1.0f : 0.0f);
        if (th::CurrentVariant() == th::Variant::Default)
            NeedleGlow(dl, mn, mx, rr, th::Accent, 0.35f + 0.65f * hov);
        else if (th::CurrentVariant() == th::Variant::B)
        {
            dl->AddRectFilledMultiColor(ImVec2(mn.x + rr * 0.5f, mn.y + Px(1.0f)), ImVec2(mx.x - rr * 0.5f, mn.y + (mx.y - mn.y) * 0.55f),
                                        ColA(kWhite, 0.20f), ColA(kWhite, 0.20f), ColA(kWhite, 0.0f), ColA(kWhite, 0.0f));
            dl->AddRect(mn, mx, ColA(kWhite, 0.16f + 0.10f * hov), rr, 0, Px(1.0f));
        }
    }
    return r;
}

bool DangerButton(const char* label, const ImVec2& size)
{
    if (v2e::On())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, v2e::v2::V4(v2e::tok::kBadText));
        const bool r = ImGui::Button(label, size);
        ImGui::PopStyleColor();
        v2e::paint::RaisedFrame(ImGui::GetWindowDrawList(), v2e::R(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()), v2e::PF(6.0f), v2e::PF(1.0f));
        return r;
    }
    ImGui::PushStyleColor(ImGuiCol_Button,        th::WithAlpha(th::Bad, 0.10f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, th::WithAlpha(th::Bad, 0.22f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  th::WithAlpha(th::Bad, 0.34f));
    ImGui::PushStyleColor(ImGuiCol_Text,          th::Bad);
    ImGui::PushStyleColor(ImGuiCol_Border,        th::WithAlpha(th::Bad, 0.70f));
    const bool r = ImGui::Button(label, size);
    ImGui::PopStyleColor(5);
    return r;
}

// ---------------------------------------------------------------------------
// 入力
// ---------------------------------------------------------------------------
void OutlineLastItem()
{
    OutlineRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                ImGui::IsItemHovered(), ImGui::IsItemActive(), ImGui::GetStyle().FrameRounding);
}

// UI v2: 入力欄の凹み（面 + 縁 + 内側の影）を ImGui のウィジェットの前に敷き、ImGui 側の枠は消す。後から hover / 編集中の縁を重ねる。
struct V2Field
{
    ImDrawList* dl = nullptr;
    FrameRect   fr;
    bool        on = false;
    void Begin()
    {
        on = v2e::On();
        if (!on) return;
        fr = FrameRect::Peek();
        dl = ImGui::GetWindowDrawList();
        v2e::Well(dl, fr.mn, fr.mx);
        v2e::PushClearFrame();
    }
    // ウィジェット直後（「直前の項目」が入力欄のとき）に呼ぶ。
    void End(bool editing = false)
    {
        if (!on) return;
        v2e::PopClearFrame();
        v2e::WellOverlay(dl, fr.mn, fr.mx, ImGui::IsItemHovered(), ImGui::IsItemActive() || editing);
    }
};

bool DragFloat(const char* id, float* v, float speed, float mn, float mx, const char* fmt,
               ImGuiSliderFlags flags)
{
    if (v2e::On())
    {
        V2Field f; f.Begin();
        PushMono();
        const bool ch = ImGui::DragFloat(id, v, speed, mn, mx, fmt, flags);
        PopMono();
        f.End();
        if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        return ch;
    }
    const FrameRect fr = FrameRect::Peek();
    PushMono();
    const bool ch = ImGui::DragFloat(id, v, speed, mn, mx, fmt, flags);
    PopMono();
    OutlineRect(fr.mn, fr.mx, ImGui::IsItemHovered(), ImGui::IsItemActive(), ImGui::GetStyle().FrameRounding);
    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    return ch;
}

bool DragInt(const char* id, int* v, float speed, int mn, int mx, const char* fmt, ImGuiSliderFlags flags)
{
    if (v2e::On())
    {
        V2Field f; f.Begin();
        PushMono();
        const bool ch = ImGui::DragInt(id, v, speed, mn, mx, fmt, flags);
        PopMono();
        f.End();
        if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        return ch;
    }
    const FrameRect fr = FrameRect::Peek();
    PushMono();
    const bool ch = ImGui::DragInt(id, v, speed, mn, mx, fmt, flags);
    PopMono();
    OutlineRect(fr.mn, fr.mx, ImGui::IsItemHovered(), ImGui::IsItemActive(), ImGui::GetStyle().FrameRounding);
    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    return ch;
}

bool SliderFloat(const char* id, float* v, float mn, float mx, const char* fmt, ImGuiSliderFlags flags)
{
    FillSlider fs;
    fs.Begin();
    const bool ch = ImGui::SliderFloat(id, v, mn, mx, fmt, flags);
    char txt[64];
    std::snprintf(txt, sizeof(txt), fmt ? fmt : "%.3f", static_cast<double>(*v));
    fs.End(FracFloat(*v, mn, mx, flags), txt);
    return ch;
}

bool SliderInt(const char* id, int* v, int mn, int mx, const char* fmt, ImGuiSliderFlags flags)
{
    FillSlider fs;
    fs.Begin();
    const bool ch = ImGui::SliderInt(id, v, mn, mx, fmt, flags);
    char txt[64];
    std::snprintf(txt, sizeof(txt), fmt ? fmt : "%d", *v);
    fs.End(FracFloat(static_cast<float>(*v), static_cast<float>(mn), static_cast<float>(mx), flags), txt);
    return ch;
}

bool Checkbox(const char* label, bool* v)
{
    const ImGuiStyle& st = ImGui::GetStyle();
    const char* labelEnd = ImGui::FindRenderedTextEnd(label);
    const bool hasLabel = labelEnd > label;
    const float box    = Px(v2e::On() ? 18.0f : th::size::kCheckBox);
    const float frameH = ImGui::GetFrameHeight();
    const ImVec2 labelSz = hasLabel ? ImGui::CalcTextSize(label, labelEnd, true) : ImVec2(0, 0);
    const ImVec2 total(box + (hasLabel ? st.ItemInnerSpacing.x + Px(2.0f) + labelSz.x : 0.0f), frameH);

    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(label, total);
    if (pressed) *v = !*v;
    const bool hov  = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const bool focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 b0(p.x, p.y + (frameH - box) * 0.5f);
    const ImVec2 b1(b0.x + box, b0.y + box);
    const float r = Px(2.0f);
    if (v2e::On())
    {
        const v2e::paint::Rect br = v2e::R(b0, b1);
        if (*v)
        {
            v2e::paint::FillRRect(dl, br, v2e::RC(4.0f), v2e::U(held ? v2e::tok::kPrimaryActive : hov ? v2e::tok::kPrimaryHover : 0xE6E2DAFF));
            v2e::DrawIconId(dl, "check", ImVec2((b0.x + b1.x) * 0.5f, (b0.y + b1.y) * 0.5f), v2e::U(v2e::tok::kPrimaryFg), Px(16.0f));
        }
        else
            v2e::paint::StrokeRRect(dl, br, v2e::RC(4.0f), v2e::PF(1.5f), v2e::paint::StrokeAlign::Inside, v2e::U(hov ? 0xB4AFA6FF : 0x8A867CFF));
        if (focused)
        {
            const float g = v2e::PF(2.0f), t = v2e::PF(2.0f);
            v2e::paint::StrokeRRect(dl, v2e::paint::Rect{br.x0 - g - t, br.y0 - g - t, br.x1 + g + t, br.y1 + g + t},
                                    v2e::paint::Corners::All(v2e::PF(4.0f) + g + t), t, v2e::paint::StrokeAlign::Inside, v2e::U(v2e::tok::kFocus));
        }
        if (hasLabel)
        {
            const float ty = p.y + (frameH - ImGui::GetTextLineHeight()) * 0.5f;
            dl->AddText(ImVec2(b1.x + st.ItemInnerSpacing.x + Px(2.0f), std::floor(ty + 0.5f)), Col(th::Text), label, labelEnd);
        }
        return pressed;
    }
    if (*v)
    {
        // Graphite: 黄で塗らない。bg4 の面 + controlEdge の縁 + t1 の ✓（GG §4 チェック）
        const bool gg = th::CurrentSpec().gg != nullptr;
        const ImVec4& fill = gg ? th::Bg4 : held ? th::AccentPressed : hov ? th::AccentHover : th::Accent;
        dl->AddRectFilled(b0, b1, Col(fill), r);
        if (gg) dl->AddRect(b0, b1, Col(th::CurrentSpec().gg->chrome.controlEdge), r, 0, Px(1.0f));
        {
            // B = 上が明るいガラスの艶 + 光の縁 / 既定 = ホバー・フォーカスでネオンのにじみ / C = 装飾なし（平たいシグナル塗り）
            if (th::CurrentVariant() == th::Variant::B)
            {
                dl->AddRectFilledMultiColor(ImVec2(b0.x + Px(1.5f), b0.y + Px(1.0f)), ImVec2(b1.x - Px(1.5f), b0.y + box * 0.5f),
                                            ColA(kWhite, 0.24f), ColA(kWhite, 0.24f), ColA(kWhite, 0.0f), ColA(kWhite, 0.0f));
                dl->AddRect(b0, b1, ColA(kWhite, 0.20f), r, 0, Px(1.0f));
            }
            else if (th::CurrentVariant() == th::Variant::Default)
                NeedleGlow(dl, b0, b1, r, th::Accent, 0.30f + 0.70f * deco::Ease(ImGui::GetItemID(), 0, hov ? 1.0f : 0.0f));
        }
        // ✓（太さ 2px の折れ線。フォントに頼らないので大きさが常に箱に対して一定。既定は白 / C は暗色）
        const ImU32 white = Col(th::CurrentSpec().gg ? th::Text : th::OnAccent);
        const ImVec2 a(b0.x + box * 0.24f, b0.y + box * 0.52f);
        const ImVec2 m(b0.x + box * 0.43f, b0.y + box * 0.71f);
        const ImVec2 e(b0.x + box * 0.77f, b0.y + box * 0.30f);
        dl->AddPolyline(std::array<ImVec2, 3>{a, m, e}.data(), 3, white, ImDrawFlags_None, Px(2.0f));
    }
    else
    {
        dl->AddRectFilled(b0, b1, Col(held ? th::InputBgActive : hov ? th::InputBgHover : th::InputBg), r);
        dl->AddRect(b0, b1, Col(hov ? th::InputBorderHover : th::InputBorder), r, 0, Px(1.0f));
        if (hov)
        {
            const th::Deco& dd = th::CurrentDeco();
            if (dd.hoverTint > 0.0f) dl->AddRectFilled(b0, b1, ColA(th::Accent, dd.hoverTint), r);
            if (th::CurrentVariant() == th::Variant::Default) NeedleRect(dl, b0, b1, ColA(th::Accent, 0.5f), r, Px(1.0f));
            if (th::CurrentVariant() == th::Variant::B) dl->AddRect(b0, b1, ColA(tok::V(tok::K::VariantBEdge), 0.32f), r, 0, Px(1.0f));
        }
    }
    if (focused)
        NeedleRect(dl, ImVec2(b0.x - Px(2.0f), b0.y - Px(2.0f)), ImVec2(b1.x + Px(2.0f), b1.y + Px(2.0f)), Col(th::Accent), r + Px(1.0f), Px(1.0f));

    if (hasLabel)
    {
        const float ty = p.y + (frameH - ImGui::GetTextLineHeight()) * 0.5f;
        dl->AddText(ImVec2(b1.x + st.ItemInnerSpacing.x + Px(2.0f), std::floor(ty + 0.5f)),
                    Col(th::Text), label, labelEnd);
    }
    return pressed;
}

bool BeginCombo(const char* id, const char* preview, ImGuiComboFlags flags)
{
    if (flags & ImGuiComboFlags_NoPreview)
        return ImGui::BeginCombo(id, preview ? preview : "", flags);   // 矢印だけの形はそのまま

    ImDrawList* dl = ImGui::GetWindowDrawList();   // 親窓の DrawList（BeginCombo が開くとポップアップ側へ切り替わる）
    const ImGuiStyle& st = ImGui::GetStyle();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::CalcItemWidth();
    const float h = ImGui::GetFrameHeight();

    // 枠・背景は ImGui に描かせ、プレビュー文字と右の chevron は自前で描く（標準の矢印ボタンは巨大な三角のため）
    const ImGuiID comboId = ImGui::GetID(id);   // 開くと「直前の項目」がポップアップ側へ変わるので、遷移状態のキーは先に取る
    const bool v2 = v2e::On();
    if (v2) { v2e::Well(dl, p, ImVec2(p.x + w, p.y + h)); v2e::PushClearFrame(); }
    const bool open = ImGui::BeginCombo(id, "", flags | ImGuiComboFlags_NoArrowButton);
    if (v2) v2e::PopClearFrame();
    const bool hov = !open && ImGui::IsItemHovered();

    const float chevW = Px(24.0f);
    const ImVec4 clip(p.x, p.y, p.x + w - chevW, p.y + h);
    if (preview && *preview)
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                    ImVec2(p.x + st.FramePadding.x, p.y + st.FramePadding.y), Col(th::Text),
                    preview, nullptr, 0.0f, &clip);
    DrawIconCentered(dl, ICON_CHEVRON_DOWN, ImVec2(p.x + w - Px(13.0f), p.y + h * 0.5f),
                     Col(open || hov ? th::Text : th::TextDim), Px(v2 ? 16.0f : 14.0f));
    if (v2) v2e::WellOverlay(dl, p, ImVec2(p.x + w, p.y + h), hov, open);
    else OutlineRect(p, ImVec2(p.x + w, p.y + h), hov, open, st.FrameRounding, comboId);
    return open;
}

bool Combo(const char* id, int* idx, const char* const items[], int count, int /*popupMaxItems*/)
{
    const char* preview = (*idx >= 0 && *idx < count) ? items[*idx] : "";
    bool changed = false;
    if (BeginCombo(id, preview))
    {
        for (int i = 0; i < count; ++i)
        {
            const bool sel = (i == *idx);
            if (ImGui::Selectable(items[i], sel))
            {
                *idx = i;
                changed = true;
            }
            if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return changed;
}

bool Combo(const char* id, int* idx, const char* itemsSeparatedByZeros, int popupMaxItems)
{
    std::vector<const char*> v;
    for (const char* p = itemsSeparatedByZeros; p && *p; p += std::strlen(p) + 1)
        v.push_back(p);
    return Combo(id, idx, v.data(), static_cast<int>(v.size()), popupMaxItems);
}

bool InputText(const char* id, char* buf, size_t size, ImGuiInputTextFlags flags)
{
    if (v2e::On())
    {
        V2Field f; f.Begin();
        const bool ch = ImGui::InputText(id, buf, size, flags);
        f.End();
        return ch;
    }
    const FrameRect fr = FrameRect::Peek();
    const bool ch = ImGui::InputText(id, buf, size, flags);
    OutlineRect(fr.mn, fr.mx, ImGui::IsItemHovered(), ImGui::IsItemActive(), ImGui::GetStyle().FrameRounding);
    return ch;
}

bool InputTextWithHint(const char* id, const char* hint, char* buf, size_t size, ImGuiInputTextFlags flags)
{
    if (v2e::On())
    {
        V2Field f; f.Begin();
        const bool ch = ImGui::InputTextWithHint(id, hint, buf, size, flags);
        f.End();
        return ch;
    }
    const FrameRect fr = FrameRect::Peek();
    const bool ch = ImGui::InputTextWithHint(id, hint, buf, size, flags);
    OutlineRect(fr.mn, fr.mx, ImGui::IsItemHovered(), ImGui::IsItemActive(), ImGui::GetStyle().FrameRounding);
    return ch;
}

bool ColorEdit3(const char* id, float* col, ImGuiColorEditFlags flags)
{
    const bool ch = ImGui::ColorEdit3(id, col, flags);
    if (flags & ImGuiColorEditFlags_NoInputs) OutlineLastItem();
    return ch;
}

bool ColorEdit4(const char* id, float* col, ImGuiColorEditFlags flags)
{
    const bool ch = ImGui::ColorEdit4(id, col, flags);
    if (flags & ImGuiColorEditFlags_NoInputs) OutlineLastItem();
    return ch;
}

bool SearchField(const char* id, char* buf, size_t size, const char* hint)
{
    const float padX = Px(v2e::On() ? 34.0f : 26.0f);
    V2Field v2f; v2f.Begin();
    const FrameRect fr = FrameRect::Peek();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padX, ImGui::GetStyle().FramePadding.y));
    const bool ch = ImGui::InputTextWithHint(id, hint, buf, size);
    ImGui::PopStyleVar();
    const ImVec2 mn = fr.mn;
    const ImVec2 mx = fr.mx;
    const bool hov = ImGui::IsItemHovered();
    const bool act = ImGui::IsItemActive();
    if (v2f.on) v2f.End();
    else OutlineRect(mn, mx, hov, act, ImGui::GetStyle().FrameRounding);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cy = (mn.y + mx.y) * 0.5f;
    DrawIconCentered(dl, ICON_SEARCH, ImVec2(mn.x + Px(13.0f), cy), Col(act ? th::Text : th::TextDim), Px(15.0f));

    bool cleared = false;
    if (buf[0] != '\0')
    {
        const ImVec2 c(mx.x - Px(13.0f), cy);
        const float hit = Px(9.0f);
        const bool overX = ImGui::IsMouseHoveringRect(ImVec2(c.x - hit, c.y - hit), ImVec2(c.x + hit, c.y + hit));
        DrawIconCentered(dl, ICON_CLOSE, c, Col(overX ? th::Text : th::TextFaint), Px(14.0f));
        if (overX && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            buf[0] = '\0';
            cleared = true;
        }
    }
    return ch || cleared;
}

// ---------------------------------------------------------------------------
// 見出し
// ---------------------------------------------------------------------------
bool SectionHeader(const char* label, const char* glyph, const ImVec4* tint, ImGuiTreeNodeFlags flags)
{
    if (v2e::On())
    {
        // A+: 部品見出し。面は塗らず（パネルの面のまま）、上辺に 1px の線、左に開閉の矢印、太字のラベル。ホバーで S2。
        const float hh = Px(v2e::v2::Metrics().headerH);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Px(8.0f), (hh - ImGui::GetFontSize()) * 0.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        const ImVec4 clear{};
        ImGui::PushStyleColor(ImGuiCol_Header, clear);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, clear);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, clear);
        ImGui::PushStyleColor(ImGuiCol_Text, clear);
        const bool open = ImGui::CollapsingHeader(label, flags | ImGuiTreeNodeFlags_AllowOverlap);
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(2);
        const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
        const float cy = (mn.y + mx.y) * 0.5f;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float hv = v2e::Hover01(ImGui::GetItemID(), ImGui::IsItemHovered());
        if (hv > 0.004f) v2e::paint::FillRRect(dl, v2e::R(mn, mx), v2e::paint::Corners{}, v2e::UA(v2e::tok::kS2, hv));
        v2e::paint::HLine(dl, mn.x, mx.x, mn.y, v2e::U(v2e::tok::kLineHair));
        float x = mn.x + Px(8.0f);
        // 開閉 160ms（kMsCollapse）: 矢印を右 → 下へクロスフェード。中身の高さは ImGui が即時に決めるので、アニメするのは矢印だけ。
        const float ok = v2e::v2::motion::Animate(ImGui::GetItemID() ^ 0x5EC7u, open ? 1.0f : 0.0f, v2e::tok::kMsCollapse);
        v2e::DrawIconId(dl, "chev-right", ImVec2(x + Px(8.0f), cy), ColA(th::TextDim, 1.0f - ok), Px(16.0f));
        v2e::DrawIconId(dl, "chev-down", ImVec2(x + Px(8.0f), cy), ColA(th::TextDim, ok), Px(16.0f));
        x += Px(28.0f);
        if (glyph && *glyph)
        {
            DrawIconCentered(dl, glyph, ImVec2(x + Px(8.0f), cy), Col(th::TextMid), Px(16.0f));
            x += Px(26.0f);
        }
        PushBold();
        const char* end = ImGui::FindRenderedTextEnd(label);
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(x, std::floor(cy - ImGui::GetTextLineHeight() * 0.5f + 0.5f)), Col(th::Text), label, end);
        PopBold();
        return open;
    }
    const float h = Px(th::size::kHeaderH);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Px(8.0f), (h - ImGui::GetFontSize()) * 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);   // 帯は面で見せる（枠線なし）
    ImGui::PushStyleColor(ImGuiCol_Header,        th::Bg2);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, th::Bg3);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive,  th::Bg4);
    ImGui::PushStyleColor(ImGuiCol_Text,          tok::V(tok::K::Clear));   // ImGui 標準の矢印と文字は隠して自前で描く
    const bool open = ImGui::CollapsingHeader(label, flags | ImGuiTreeNodeFlags_AllowOverlap);
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(2);

    const ImVec2 mn = ImGui::GetItemRectMin();
    const ImVec2 mx = ImGui::GetItemRectMax();
    const float cy = (mn.y + mx.y) * 0.5f;
    ImDrawList* dl = ImGui::GetWindowDrawList();

    float x = mn.x + Px(8.0f);
    DrawIconCentered(dl, open ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT, ImVec2(x + Px(7.0f), cy),
                     Col(th::TextDim), Px(14.0f));
    x += Px(21.0f);
    if (glyph && *glyph)
    {
        DrawIconCentered(dl, glyph, ImVec2(x + Px(8.0f), cy), Col(tint ? *tint : th::TextDim), Px(16.0f));
        x += Px(25.0f);
    }
    PushBold();
    const char* end = ImGui::FindRenderedTextEnd(label);
    const float ty = std::floor(cy - ImGui::GetTextLineHeight() * 0.5f + 0.5f);
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(x, ty), Col(th::Text), label, end);
    PopBold();
    {
        // 見出しの「光のアクセント」: 既定 = 左端の小さなネオン片（開いている時だけ点灯）/ B = 上端の光のヘアライン /
        // C = 左端のシグナル片（開いている時）
        const th::HeaderStyle hs = th::CurrentDeco().headerStyle;
        if (hs == th::HeaderStyle::GlowTick)
        {
            const ImVec2 t0(mn.x, cy - Px(6.0f)), t1(mn.x + Px(2.0f), cy + Px(6.0f));
            dl->AddRectFilled(t0, t1, ColA(th::AccentHover, open ? 1.0f : 0.35f), Px(1.0f));
            if (open) NeedleGlow(dl, t0, t1, Px(1.0f), th::Accent, 0.8f);
        }
        else if (hs == th::HeaderStyle::Glass)
        {
            const float mid = (mn.x + mx.x) * 0.5f;
            const float y = mn.y;
            dl->AddRectFilledMultiColor(ImVec2(mn.x + Px(4.0f), y), ImVec2(mid, y + Px(1.0f)),
                                        ColA(kWhite, 0.0f), ColA(kWhite, 0.16f), ColA(kWhite, 0.16f), ColA(kWhite, 0.0f));
            dl->AddRectFilledMultiColor(ImVec2(mid, y), ImVec2(mx.x - Px(4.0f), y + Px(1.0f)),
                                        ColA(kWhite, 0.16f), ColA(kWhite, 0.0f), ColA(kWhite, 0.0f), ColA(kWhite, 0.16f));
        }
        else if (hs == th::HeaderStyle::SignalTick && open)
        {
            dl->AddRectFilled(ImVec2(mn.x, cy - Px(7.0f)), ImVec2(mn.x + Px(2.0f), cy + Px(7.0f)), Col(th::Accent), 0.0f);
        }
    }
    return open;
}

bool CollapsingHeader(const char* label, ImGuiTreeNodeFlags flags)
{
    // 旧テーマは素の ImGui のまま（見た目を変えない。O2 が承認したのはグリッドの差分だけ）。Graphite だけ GG の見出しにする
    if (!th::CurrentSpec().gg && !v2e::On()) return ImGui::CollapsingHeader(label, flags);
    return SectionHeader(label, nullptr, nullptr, flags);
}

bool HeaderMenuButton()
{
    const ImVec2 mn = ImGui::GetItemRectMin();
    const ImVec2 mx = ImGui::GetItemRectMax();
    const float s = Px(22.0f);
    const ImVec2 pos(mx.x - s - Px(4.0f), mn.y + ((mx.y - mn.y) - s) * 0.5f);
    const ImVec2 save = ImGui::GetCursorScreenPos();

    ImGui::SetCursorScreenPos(pos);
    ImGui::SetNextItemAllowOverlap();
    const bool clicked = ImGui::InvisibleButton("##hdrmenu", ImVec2(s, s));
    const bool hov  = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (held || hov)
        dl->AddRectFilled(pos, ImVec2(pos.x + s, pos.y + s), Col(held ? th::Bg4 : th::Bg3), Px(3.0f));
    DrawIconCentered(dl, ICON_ELLIPSIS, ImVec2(pos.x + s * 0.5f, pos.y + s * 0.5f),
                     Col(hov ? th::Text : th::TextFaint), Px(16.0f));
    if (hov) ImGui::SetTooltip("コンポーネントのメニュー");
    ImGui::SetCursorScreenPos(save);
    return clicked;
}

// ---------------------------------------------------------------------------
// メニュー
// ---------------------------------------------------------------------------
bool MenuItem(const char* icon, const char* label, const char* shortcut, bool selected, bool enabled)
{
    return ImGui::MenuItemEx(label, icon, shortcut, selected, enabled);
}

bool MenuItem(const char* icon, const char* label, const char* shortcut, bool* selected, bool enabled)
{
    if (ImGui::MenuItemEx(label, icon, shortcut, selected ? *selected : false, enabled))
    {
        if (selected) *selected = !*selected;
        return true;
    }
    return false;
}

void PushMenuStyle()
{
    const ImGuiStyle& st = ImGui::GetStyle();
    // UI v2（A+）: 行 32px（文字高 + 余白）、窓の内側 6px。
    const float rowGap = v2e::On() ? std::max(Px(6.0f), Px(32.0f) - ImGui::GetTextLineHeight()) : Px(9.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(st.ItemSpacing.x, rowGap));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(6.0f), Px(6.0f)));
}

void PopMenuStyle()
{
    ImGui::PopStyleVar(2);
}

// ===========================================================================
// deco:: — テーマ・バリアントの共通装飾ヘルパ（宣言と方針は UiWidgets.h）
// ===========================================================================
namespace deco
{

namespace
{
// (id, slot) → 0..1。ImGui のウィンドウ単位のストレージではなくグローバルに持つ（ポップアップの開閉で窓が変わっても続く）。
ImGuiStorage& EaseStore() { static ImGuiStorage s; return s; }
} // namespace

float Ease(ImGuiID id, int slot, float target)
{
    if (th::CurrentVariant() == th::Variant::Graphite)
    {
        // Graphite Gauge: motion トークンの曲線と時間（UiMotion.h）。slot 0=hover 1=press/active 2=focus 3=選択中のツール（下線 kToolUnderline）
        namespace anim = ui::anim;
        const ImGuiID key = ImHashData(&slot, sizeof(slot), id);
        const bool rising = target > 0.5f;
        const anim::dur::D d = anim::DecoSlotDur(slot, rising);
        return anim::Animate(key, target, d);
    }
    const float tau = th::CurrentDeco().easeSec;
    if (tau <= 0.0f) return target;
    ImGuiStorage& st = EaseStore();
    const ImGuiID key = ImHashData(&slot, sizeof(slot), id);
    float v = st.GetFloat(key, 0.0f);
    const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
    v += (target - v) * (1.0f - std::exp(-dt / tau));      // 1 次遅れ（ease-out 相当）
    if (std::fabs(target - v) < 0.003f) v = target;
    st.SetFloat(key, v);
    return v;
}

void Glow(ImDrawList* dl, ImVec2 mn, ImVec2 mx, float rounding, const ImVec4& col, float strength)
{
    const float s = strength * th::CurrentDeco().glow;
    if (s <= 0.01f || !dl) return;
    const float px = PxF(1.0f);
    const int steps = 5;
    // 窓のクリップより外（テーブルのセル境界・入力欄の余白）にも出すため、窓全体へ広げて描く
    ImGuiWindow* w = ImGui::GetCurrentWindowRead();
    const bool widen = (w != nullptr);
    if (widen) dl->PushClipRect(w->Pos, ImVec2(w->Pos.x + w->Size.x, w->Pos.y + w->Size.y), false);
    for (int i = 1; i <= steps; ++i)
    {
        const float t = static_cast<float>(i) / static_cast<float>(steps + 1);
        const float a = s * 0.30f * (1.0f - t) * (1.0f - t);
        const float d = px * static_cast<float>(i);
        dl->AddRect(ImVec2(mn.x - d, mn.y - d), ImVec2(mx.x + d, mx.y + d), ColA(col, a), rounding + d, 0, px);
    }
    if (widen) dl->PopClipRect();
}

void RowFace(ImDrawList* dl, ImVec2 mn, ImVec2 mx, bool selected, bool hovered, bool held)
{
    const th::RowStyle rs = th::CurrentDeco().rowStyle;
    const float b1 = Px(1.0f);
    if (rs == th::RowStyle::NeonBar)
    {
        // 選択 = 左から右へ薄れる面 + 左 2px のネオンバー + バーの右ににじむ光 / ホバー = アクセントがうっすら乗る
        if (selected || held)
        {
            const float k = held ? 1.45f : hovered ? 1.2f : 1.0f;
            dl->AddRectFilledMultiColor(mn, mx, ColA(th::Accent, 0.30f * k), ColA(th::Accent, 0.08f * k),
                                        ColA(th::Accent, 0.08f * k), ColA(th::Accent, 0.30f * k));
            dl->AddRectFilledMultiColor(ImVec2(mn.x + Px(2.0f), mn.y), ImVec2(mn.x + Px(16.0f), mx.y),
                                        ColA(th::AccentHover, 0.30f), ColA(th::AccentHover, 0.0f),
                                        ColA(th::AccentHover, 0.0f), ColA(th::AccentHover, 0.30f));
            dl->AddRectFilled(mn, ImVec2(mn.x + Px(2.0f), mx.y), ImGui::GetColorU32(th::AccentHover));
        }
        else if (hovered)
        {
            dl->AddRectFilled(mn, mx, ColA(th::Bg3, 0.85f));
            dl->AddRectFilledMultiColor(mn, mx, ColA(th::Accent, 0.10f), ColA(th::Accent, 0.0f), ColA(th::Accent, 0.0f), ColA(th::Accent, 0.10f));
            dl->AddRectFilled(mn, ImVec2(mn.x + b1, mx.y), ColA(th::Accent, 0.55f));
        }
    }
    else if (rs == th::RowStyle::GlassPill)
    {
        // 行の中に浮かぶガラスの丸い面（左右 4px・上下 1px 内側）
        const ImVec2 a(mn.x + Px(4.0f), mn.y + b1), b(mx.x - Px(4.0f), mx.y - b1);
        const float r = Px(5.0f);
        if (selected || held)
        {
            dl->AddRectFilled(a, b, ColA(th::Accent, held ? 0.34f : hovered ? 0.30f : 0.25f), r);
            dl->AddRectFilledMultiColor(ImVec2(a.x + r * 0.6f, a.y + b1), ImVec2(b.x - r * 0.6f, a.y + (b.y - a.y) * 0.5f),
                                        ColA(kWhite, 0.10f), ColA(kWhite, 0.10f), ColA(kWhite, 0.0f), ColA(kWhite, 0.0f));
            NeedleRect(dl, a, b, ColA(th::AccentHover, 0.42f), r, b1);
        }
        else if (hovered)
        {
            dl->AddRectFilled(a, b, ColA(kWhite, 0.055f), r);
            dl->AddRect(a, b, ColA(kWhite, 0.09f), r, 0, b1);
        }
    }
    else   // SignalBar
    {
        // 面は無彩色。選択は左端の 3px シグナルバーだけが色を持つ
        if (held)          dl->AddRectFilled(mn, mx, ImGui::GetColorU32(th::SelectionActive));
        else if (selected) dl->AddRectFilled(mn, mx, ImGui::GetColorU32(hovered ? th::SelectionActive : th::Selection));
        else if (hovered)  dl->AddRectFilled(mn, mx, ImGui::GetColorU32(th::SelectionHover));
        if (selected)
            dl->AddRectFilled(mn, ImVec2(mn.x + Px(3.0f), mx.y), ImGui::GetColorU32(th::Accent));
    }
}

void CardSelected(ImDrawList* dl, ImVec2 mn, ImVec2 mx, float rounding)
{
    const th::Variant v = th::CurrentVariant();
    if (v == th::Variant::Default)
    {
        NeedleRect(dl, mn, mx, ImGui::GetColorU32(th::AccentHover), rounding, Px(1.0f));
        NeedleGlow(dl, mn, mx, rounding, th::Accent, 1.0f);
    }
    else if (v == th::Variant::B)
    {
        NeedleRect(dl, mn, mx, ColA(th::AccentHover, 0.85f), rounding, Px(1.0f));
        dl->AddRect(ImVec2(mn.x + Px(1.0f), mn.y + Px(1.0f)), ImVec2(mx.x - Px(1.0f), mx.y - Px(1.0f)), ColA(kWhite, 0.10f),
                    std::max(0.0f, rounding - Px(1.0f)), 0, Px(1.0f));
        NeedleGlow(dl, mn, mx, rounding, th::Accent, 0.7f);
    }
    else
        NeedleRect(dl, mn, mx, ImGui::GetColorU32(th::Accent), rounding, Px(2.0f));
}

void NeedleBar(ImDrawList* dl, ImVec2 mn, ImVec2 mx, ImU32 col)
{
    auto snap = [](float v) { return std::floor(v + 0.5f); };
    dl->AddRectFilled(ImVec2(snap(mn.x), snap(mn.y)), ImVec2(snap(mx.x), snap(mx.y)), col, 0.0f);
}

void ScaleRuler(ImDrawList* dl, ImVec2 mn, ImVec2 mx)
{
    const th::Spec& sp = th::CurrentSpec();
    if (!sp.gg) return;
    if (v2e::On()) return;   // A+: タイトルバーの目盛りは無い
    const th::gg::GgDeco& d = sp.gg->deco;
    std::vector<chrome::RulerTick> ticks;
    chrome::RulerTicks(mn.x, mx.x, th::Scale(), d.scaleMinorStep, d.scaleMajorStep, ticks);
    const float hair = std::max(1.0f, std::floor(th::HairPx() + 0.5f));
    const float minorH = std::floor(Px(static_cast<float>(d.scaleMinorH)) + 0.5f);
    const float majorH = std::floor(Px(static_cast<float>(d.scaleMajorH)) + 0.5f);
    const float yb = std::floor(mx.y + 0.5f);
    const ImU32 cMinor = Col(sp.gg->chrome.tickMinor), cMajor = Col(sp.gg->chrome.tickMajor);
    dl->PushClipRect(mn, mx, false);   // 呼び出し側の窓の InnerClipRect（メニューバーの下）と交差させない
    for (const chrome::RulerTick& t : ticks)
        dl->AddRectFilled(ImVec2(t.x, yb - (t.major ? majorH : minorH)), ImVec2(t.x + hair, yb), t.major ? cMajor : cMinor);
    dl->PopClipRect();
}

void Caliper(ImDrawList* dl, float x0, float x1, float yBottom, bool focused)
{
    const th::Spec& sp = th::CurrentSpec();
    if (!sp.gg) return;
    const th::gg::GgDeco& d = sp.gg->deco;
    const chrome::CaliperGeom g = chrome::CaliperGeometry(x0, x1, yBottom, Px(static_cast<float>(d.scaleMajorH)), th::AccentPx(),
                                                          Px(static_cast<float>(d.caliperJawW)), Px(static_cast<float>(d.caliperJawH)));
    if (!g.valid) return;
    const ImU32 col = Col(focused ? th::Accent : th::NeedleDim);
    for (const chrome::PxRect& r : { g.line, g.jawL, g.jawR })
        NeedleBar(dl, ImVec2(r.x0, r.y0), ImVec2(r.x1, r.y1), col);
}

void PlayFrame(ImDrawList* dl, ImVec2 mn, ImVec2 mx, bool paused)
{
    if (!dl || !(mx.x - mn.x > 0.0f) || !(mx.y - mn.y > 0.0f)) return;
    const th::Spec& sp = th::CurrentSpec();
    const float K = std::max(1.0f, std::floor(th::KeylinePx() + 0.5f));
    const float F = std::max(1.0f, std::floor(th::PlayFramePx() + 0.5f));
    const ImU32 cFrame = sp.gg ? Col(sp.gg->chrome.playFrame) : Col(th::Accent);
    const ImU32 cKey   = sp.gg ? Col(sp.gg->chrome.playKeyline) : ColA(th::Bg0, 0.85f);
    const float x0 = std::floor(mn.x + 0.5f), y0 = std::floor(mn.y + 0.5f);
    const float x1 = std::floor(mx.x + 0.5f), y1 = std::floor(mx.y + 0.5f);
    const float dashOn = std::max(2.0f, std::floor(Px(10.0f) + 0.5f)), dashOff = std::max(2.0f, std::floor(Px(6.0f) + 0.5f));
    // 線分 [a, b) を、破線なら dashOn / dashOff で刻んで太さ t の帯として塗る（horizontal=true なら x 方向）
    auto bar = [&](float a, float b, float other, float t, bool horizontal, ImU32 col, bool dashed) {
        if (!(b > a)) return;
        for (float p = a; p < b; p += dashed ? (dashOn + dashOff) : (b - a))
        {
            const float e = dashed ? std::min(p + dashOn, b) : b;
            if (horizontal) dl->AddRectFilled(ImVec2(p, other), ImVec2(e, other + t), col);
            else            dl->AddRectFilled(ImVec2(other, p), ImVec2(other + t, e), col);
        }
    };
    // 1 つの閉じた枠（外形は [x0, y0]-[x1, y1] を inset だけ内へ、太さ t）
    auto ring = [&](float inset, float t, ImU32 col, bool dashed) {
        const float ax0 = x0 + inset, ay0 = y0 + inset, ax1 = x1 - inset, ay1 = y1 - inset;
        if (!(ax1 - ax0 > 2.0f * t) || !(ay1 - ay0 > 2.0f * t)) return;
        bar(ax0, ax1, ay0, t, true, col, dashed);
        bar(ax0, ax1, ay1 - t, t, true, col, dashed);
        bar(ay0 + t, ay1 - t, ax0, t, false, col, dashed);
        bar(ay0 + t, ay1 - t, ax1 - t, t, false, col, dashed);
    };
    ring(0.0f, K, cKey, false);          // 外側の暗い縁
    ring(K + F, K, cKey, false);         // 内側の暗い縁（ゲームの絵との境）
    ring(K, F, cFrame, paused);          // 黄（一時停止は破線。隙間は外側・内側の縁の間が空く）
}

void SelectionBar(ImDrawList* dl, ImVec2 mn, ImVec2 mx)
{
    if (th::CurrentVariant() == th::Variant::B)
    {
        dl->AddRectFilled(mn, ImVec2(mn.x + Px(2.0f), mx.y), ImGui::GetColorU32(th::Accent));
        return;
    }
    if (th::CurrentVariant() == th::Variant::Default)
    {
        dl->AddRectFilledMultiColor(ImVec2(mn.x + Px(2.0f), mn.y), ImVec2(mn.x + Px(14.0f), mx.y),
                                    ColA(th::AccentHover, 0.30f), ColA(th::AccentHover, 0.0f),
                                    ColA(th::AccentHover, 0.0f), ColA(th::AccentHover, 0.30f));
        dl->AddRectFilled(mn, ImVec2(mn.x + Px(2.0f), mx.y), ImGui::GetColorU32(th::AccentHover));
        return;
    }
    dl->AddRectFilled(mn, ImVec2(mn.x + Px(3.0f), mx.y), ImGui::GetColorU32(th::Accent));
}

namespace
{
// 影: 対象矩形の外側へ多重の細い枠（外ほど薄い）を重ねる疑似ブラー。矩形の内側には一切描かない
// （窓の描画後に足すので、内側へ食い込むと中身の上に乗ってしまう）。下側だけ少し厚く落とす。
void LayeredShadow(ImDrawList* dl, ImVec2 mn, ImVec2 mx, float rounding, float strength, ImVec2 clipMin, ImVec2 clipMax)
{
    if (strength <= 0.01f) return;
    dl->PushClipRect(clipMin, clipMax, false);
    const float px = PxF(1.0f);
    const int n = static_cast<int>(std::round(14.0f * std::max(1.0f, th::Scale())));
    for (int i = 1; i <= n; ++i)
    {
        const float t = static_cast<float>(i) / static_cast<float>(n + 1);
        const float a = 0.34f * strength * std::pow(1.0f - t, 2.3f);
        const float d = px * static_cast<float>(i) * (14.0f / static_cast<float>(n));
        dl->AddRect(ImVec2(mn.x - d, mn.y - d * 0.55f), ImVec2(mx.x + d, mx.y + d * 1.35f),
                    tok::U(tok::K::Black, static_cast<int>(a * 255.0f)), rounding + d, 0, px * 1.3f);
    }
    dl->PopClipRect();
}

// 上端の光のヘアライン（中央が最も明るく左右へ消える）。
void TopHairline(ImDrawList* dl, float x0, float x1, float y, const ImVec4& col, float a)
{
    const float mid = (x0 + x1) * 0.5f;
    const float h = PxF(1.0f);
    dl->AddRectFilledMultiColor(ImVec2(x0, y), ImVec2(mid, y + h), ColA(col, 0.0f), ColA(col, a), ColA(col, a), ColA(col, 0.0f));
    dl->AddRectFilledMultiColor(ImVec2(mid, y), ImVec2(x1, y + h), ColA(col, a), ColA(col, 0.0f), ColA(col, 0.0f), ColA(col, a));
}

// 黄の光のヘアライン（NeedleRect / NeedleGlow と同じ入口。UiTokenLint は Needle* を黄の線として数えない）
void NeedleHair(ImDrawList* dl, float x0, float x1, float y, const ImVec4& col, float a) { TopHairline(dl, x0, x1, y, col, a); }

bool StartsWith(const char* s, const char* prefix) { return std::strncmp(s, prefix, std::strlen(prefix)) == 0; }
} // namespace

void EdgeLine(ImDrawList* dl, ImVec2 a, ImVec2 b, const ImVec4& col, float alpha)
{
    if (!dl || alpha <= 0.004f) return;
    const float px = PxF(1.0f);
    const ImVec2 mid((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    if (std::fabs(b.x - a.x) >= std::fabs(b.y - a.y))
    {
        const float y = a.y;
        dl->AddRectFilledMultiColor(ImVec2(a.x, y), ImVec2(mid.x, y + px), ColA(col, 0.0f), ColA(col, alpha), ColA(col, alpha), ColA(col, 0.0f));
        dl->AddRectFilledMultiColor(ImVec2(mid.x, y), ImVec2(b.x, y + px), ColA(col, alpha), ColA(col, 0.0f), ColA(col, 0.0f), ColA(col, alpha));
    }
    else
    {
        const float x = a.x;
        dl->AddRectFilledMultiColor(ImVec2(x, a.y), ImVec2(x + px, mid.y), ColA(col, 0.0f), ColA(col, 0.0f), ColA(col, alpha), ColA(col, alpha));
        dl->AddRectFilledMultiColor(ImVec2(x, mid.y), ImVec2(x + px, b.y), ColA(col, alpha), ColA(col, alpha), ColA(col, 0.0f), ColA(col, 0.0f));
    }
}

void Halo(ImDrawList* dl, ImVec2 center, float radius, const ImVec4& col, float strength)
{
    const float s = strength * th::CurrentDeco().glow;
    if (!dl || s <= 0.01f || radius <= 0.5f) return;
    const int steps = 6;
    for (int i = steps; i >= 1; --i)
    {
        const float t = static_cast<float>(i) / static_cast<float>(steps);   // 外側ほど大きい
        const float a = s * 0.22f * (1.0f - t) * (1.0f - t) + s * 0.03f;
        dl->AddCircleFilled(center, radius * t, ColA(col, a), 24);
    }
}

void FloatingCard(ImDrawList* dl, ImVec2 mn, ImVec2 mx, float rounding, const ImVec4& face, float alpha)
{
    auto colAlpha = [&](const ImVec4& c, float a) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * a)); };
    const th::Deco& d = th::CurrentDeco();
    const float r = std::max(rounding, Px(th::CurrentVariant() == th::Variant::B ? 8.0f : th::CurrentVariant() == th::Variant::Default ? 5.0f : 3.0f));
    if (d.layeredShadow)
    {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        LayeredShadow(dl, mn, mx, r, d.shadowStrength * alpha, vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y));
    }
    dl->AddRectFilled(mn, mx, colAlpha(face, alpha), r);
    if (th::CurrentVariant() == th::Variant::B)
    {
        dl->AddRectFilledMultiColor(ImVec2(mn.x + r * 0.5f, mn.y + Px(1.0f)), ImVec2(mx.x - r * 0.5f, mn.y + (mx.y - mn.y) * 0.5f),
                                    ColA(kWhite, 0.07f * alpha), ColA(kWhite, 0.07f * alpha), ColA(kWhite, 0.0f), ColA(kWhite, 0.0f));
        dl->AddRect(mn, mx, ColA(kWhite, 0.13f * alpha), r, 0, Px(1.0f));
        TopHairline(dl, mn.x + r, mx.x - r, mn.y, kWhite, 0.30f * alpha);
    }
    else
        dl->AddRect(mn, mx, colAlpha(th::BorderStrong, alpha), r, 0, Px(1.0f));
}

namespace
{
// UI v2（A+）: 窓の外側から足す装飾。ドックの溝（groove）・浮くものの影（e1 / e2）・パネル上辺の 1px のハイライト。
void PaintChromeV2(ImGuiContext& g)
{
    ImGuiViewport* mvp = ImGui::GetMainViewport();
    const ImVec2 vpMin = mvp->Pos, vpMax(mvp->Pos.x + mvp->Size.x, mvp->Pos.y + mvp->Size.y);
    {
        // 溝の色。★3D の中央ノード（シーンの絵が出る所）は塗らない（背景リストは 3D の上に重なるので、全面を塗ると 3D が真っ黒になる）。
        ImDrawList* bg = ImGui::GetBackgroundDrawList(mvp);
        const ImU32 groove = v2e::U(v2e::tok::kGroove);
        const v2e::SceneRect& sr = v2e::SceneRectRef();
        if (sr.valid && sr.mx.x > sr.mn.x && sr.mx.y > sr.mn.y)
        {
            const float x0 = std::max(vpMin.x, sr.mn.x), y0 = std::max(vpMin.y, sr.mn.y);
            const float x1 = std::min(vpMax.x, sr.mx.x), y1 = std::min(vpMax.y, sr.mx.y);
            bg->AddRectFilled(vpMin, ImVec2(vpMax.x, y0), groove);                  // 上
            bg->AddRectFilled(ImVec2(vpMin.x, y1), vpMax, groove);                  // 下
            bg->AddRectFilled(ImVec2(vpMin.x, y0), ImVec2(x0, y1), groove);         // 左
            bg->AddRectFilled(ImVec2(x1, y0), ImVec2(vpMax.x, y1), groove);         // 右
        }
        else
            bg->AddRectFilled(vpMin, vpMax, groove);
    }
    for (ImGuiWindow* w : g.Windows)
    {
        if (!w->Active || w->Hidden || w->SkipItems || w->IsFallbackWindow) continue;
        if ((w->Flags & ImGuiWindowFlags_ChildWindow) && !w->DockIsActive) continue;
        if (w->Viewport != mvp) continue;
        ImDrawList* dl = w->DrawList;
        if (!dl) continue;
        const ImVec2 mn = w->Pos, mx(w->Pos.x + w->Size.x, w->Pos.y + w->Size.y);
        if (w->Flags & (ImGuiWindowFlags_Popup | ImGuiWindowFlags_Tooltip))
        {
            const bool tip = (w->Flags & ImGuiWindowFlags_Tooltip) != 0;
            dl->PushClipRect(vpMin, vpMax, false);
            const bool modal = (w->Flags & ImGuiWindowFlags_Modal) != 0;   // R3: モーダルは e3（深い影）+ 半径 10
            v2e::paint::Elevated(dl, v2e::R(mn, mx), tip ? v2e::PF(6.0f) : (modal ? v2e::PF(v2e::tok::kRadiusFloating) : g.Style.PopupRounding),
                                 modal ? v2e::tok::kE3 : v2e::tok::kE1, th::Scale());
            dl->PopClipRect();
            continue;
        }
        if (StartsWith(w->Name, "##StatusBar"))
        {
            v2e::paint::HLine(dl, mn.x, mx.x, mn.y, v2e::U(v2e::tok::kLineHair));
            continue;
        }
        if (StartsWith(w->Name, "##")) continue;
        if (w->Flags & ImGuiWindowFlags_NoBackground) continue;
        if (w->Size.x >= mvp->Size.x * 0.95f && w->Size.y >= mvp->Size.y * 0.90f) continue;
        if (w->DockIsActive)
        {
            // パネル上辺の 1px の明るい縁（タブ帯の下）
            dl->PushClipRect(mn, mx, false);
            v2e::paint::HLine(dl, mn.x, mx.x, mn.y, v2e::U(v2e::tok::kLineHi2));
            dl->PopClipRect();
        }
        else
        {
            dl->PushClipRect(vpMin, vpMax, false);
            v2e::paint::Elevated(dl, v2e::R(mn, mx), w->WindowRounding, v2e::tok::kE2, th::Scale());
            dl->PopClipRect();
        }
    }

    // ---- ドックのタブ: 番号（01〜07、等幅・弱い色）+ ラベル。メインのドック（##DockHost）だけ。----
    // EditorLayer が DockSpace の間だけ文字色を透明にしてあるので、ImGui のラベルは見えない。ここで自前の文字を載せる。
    // 選択中のタブの上線は ImGui が描く（フォーカス中のドックだけ。TabDimmedSelectedOverline は透明）。
    {
        std::vector<ImGuiTabBar*> done;
        for (ImGuiWindow* w : g.Windows)
        {
            if (!w->Active || !w->DockIsActive || !w->DockNode || !w->DockNode->TabBar || !w->DockNode->HostWindow) continue;
            ImGuiDockNode* node = w->DockNode;
            ImGuiTabBar* tb = node->TabBar;
            if (!StartsWith(node->HostWindow->Name, "##DockHost")) continue;
            if (std::find(done.begin(), done.end(), tb) != done.end()) continue;
            done.push_back(tb);
            const bool nodeFocused = g.NavWindow && g.NavWindow->RootWindow && g.NavWindow->RootWindow->DockNode == node;
            ImDrawList* hdl = node->HostWindow->DrawList;
            hdl->PushClipRect(tb->BarRect.Min, tb->BarRect.Max, true);
            const float ov = std::max(1.0f, g.Style.TabBarOverlineSize);
            const float cy = std::floor((tb->BarRect.Min.y + ov + tb->BarRect.Max.y) * 0.5f + 0.5f);
            for (int i = 0; i < tb->Tabs.Size; ++i)
            {
                const ImGuiTabItem& tab = tb->Tabs[i];
                if (!tab.Window) continue;
                const float x0 = tb->BarRect.Min.x + tab.Offset - tb->ScrollingAnim;
                const bool sel = tb->SelectedTabId == tab.ID;
                const char* name = tab.Window->Name;
                const char* end = ImGui::FindRenderedTextEnd(name);
                // ImGui が描いたラベルを面で覆ってから自前の文字を載せる（上線は帯の上端 ov の内側に残す）。
                {
                    const ImVec2 tmn(x0 + PxF(1.0f), tb->BarRect.Min.y + ov), tmx(x0 + tab.Width - PxF(1.0f), tb->BarRect.Max.y);
                    const bool hovTab = ImGui::IsMouseHoveringRect(tmn, tmx, false) && !sel;
                    hdl->AddRectFilled(tmn, tmx, v2e::U(sel ? v2e::tok::kS1 : (hovTab ? v2e::tok::kS3 : v2e::tok::kS2)));
                }
                const int no = v2e::TabNumberFor(name);
                float x = x0 + PxF(18.0f);
                if (no > 0)
                {
                    const std::string nbStr = std::format("{:02}", no);
                    const char* nb = nbStr.c_str();
                    PushMono();
                    const float nh = ImGui::GetTextLineHeight();
                    hdl->AddText(ImVec2(x, std::floor(cy - nh * 0.5f + 0.5f)), v2e::U(sel ? v2e::tok::kT3 : v2e::tok::kT4), nb);
                    PopMono();
                    x += PxF(28.0f);
                }
                if (sel) PushBold();
                hdl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(x, std::floor(cy - ImGui::GetTextLineHeight() * 0.5f + 0.5f)),
                             v2e::U(sel ? (nodeFocused ? v2e::tok::kT1 : v2e::tok::kT2) : v2e::tok::kT3), name, end);
                if (sel) PopBold();
            }
            hdl->PopClipRect();
        }
    }
}
} // namespace

void PaintChrome()
{
    ImGuiContext* gp = ImGui::GetCurrentContext();
    if (!gp) return;
    ImGuiContext& g = *gp;
    if (v2e::On()) { PaintChromeV2(g); return; }
    const th::Deco& d = th::CurrentDeco();
    const th::Variant v = th::CurrentVariant();
    const float rounding = g.Style.WindowRounding;

    for (ImGuiWindow* w : g.Windows)
    {
        if (!w->Active || w->Hidden || w->SkipItems || w->IsFallbackWindow) continue;
        // ★ドック窓は ImGui 内部で ChildWindow フラグが付く（ドックのホスト窓の子として描かれる）。本物の子窓だけ除く。
        if ((w->Flags & ImGuiWindowFlags_ChildWindow) && !w->DockIsActive) continue;
        const ImVec2 mn = w->Pos;
        const ImVec2 mx(w->Pos.x + w->Size.x, w->Pos.y + w->Size.y);
        ImDrawList* dl = w->DrawList;
        if (!dl) continue;
        const ImGuiViewport* vp = w->Viewport ? w->Viewport : ImGui::GetMainViewport();
        const ImVec2 vpMin = vp->Pos, vpMax(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y);

        // --- ポップアップ / メニュー / パレット / ツールチップ: 影 + 光の縁 ---
        if (w->Flags & (ImGuiWindowFlags_Popup | ImGuiWindowFlags_Tooltip))
        {
            if (w->Flags & ImGuiWindowFlags_Tooltip)
            {
                if (d.layeredShadow) LayeredShadow(dl, mn, mx, g.Style.PopupRounding, d.shadowStrength * 0.6f, vpMin, vpMax);
                continue;
            }
            if (d.layeredShadow) LayeredShadow(dl, mn, mx, g.Style.PopupRounding, d.shadowStrength, vpMin, vpMax);
            dl->PushClipRect(mn, mx, false);
            if (d.rimAlpha > 0.0f)
            {
                const float b1 = PxF(1.0f);
                dl->AddRect(ImVec2(mn.x + b1, mn.y + b1), ImVec2(mx.x - b1, mx.y - b1), ColA(kWhite, d.rimAlpha * 0.55f),
                            std::max(0.0f, g.Style.PopupRounding - b1), 0, b1);
                dl->AddRectFilledMultiColor(ImVec2(mn.x + g.Style.PopupRounding * 0.5f, mn.y + b1),
                                            ImVec2(mx.x - g.Style.PopupRounding * 0.5f, mn.y + Px(28.0f)),
                                            ColA(kWhite, 0.045f), ColA(kWhite, 0.045f), ColA(kWhite, 0.0f), ColA(kWhite, 0.0f));
                TopHairline(dl, mn.x + g.Style.PopupRounding, mx.x - g.Style.PopupRounding, mn.y, kWhite, 0.34f);
            }
            else if (v == th::Variant::Default)
            {
                // 縁に沿ってごく淡いネオンの内側線 + 案 B から借りた白い光の縁（浮遊物だけ）
                const float b1 = PxF(1.0f);
                NeedleRect(dl, ImVec2(mn.x + b1, mn.y + b1), ImVec2(mx.x - b1, mx.y - b1), ColA(th::Accent, 0.10f),
                           std::max(0.0f, g.Style.PopupRounding - b1), b1);
                if (d.popupRim > 0.0f)
                    dl->AddRect(ImVec2(mn.x + b1 * 2.0f, mn.y + b1 * 2.0f), ImVec2(mx.x - b1 * 2.0f, mx.y - b1 * 2.0f), ColA(kWhite, d.popupRim * 0.5f),
                                std::max(0.0f, g.Style.PopupRounding - b1 * 2.0f), 0, b1);
                NeedleHair(dl, mn.x + g.Style.PopupRounding, mx.x - g.Style.PopupRounding, mn.y, th::AccentHover, 0.55f);
            }
            dl->PopClipRect();
            continue;
        }

        // --- ツールバー: 下端の光の線（A）---
        if (StartsWith(w->Name, "##Toolbar"))
        {
            if (d.toolbarLine)
            {
                dl->PushClipRect(mn, mx, false);
                NeedleHair(dl, mn.x, mx.x, mx.y - PxF(1.0f), th::AccentHover, 0.60f);
                dl->PopClipRect();
            }
            continue;
        }

        // --- ステータスバー: 上端の線（A = 左から消えていくネオン線）---
        if (StartsWith(w->Name, "##StatusBar"))
        {
            if (d.statusTopLine)
            {
                dl->PushClipRect(mn, mx, false);
                dl->AddRectFilledMultiColor(ImVec2(mn.x, mn.y), ImVec2(mn.x + (mx.x - mn.x) * 0.55f, mn.y + PxF(1.0f)),
                                            ColA(th::Accent, 0.60f), ColA(th::Accent, 0.0f), ColA(th::Accent, 0.0f), ColA(th::Accent, 0.60f));
                dl->PopClipRect();
            }
            continue;
        }

        // --- パネル（ドック窓 / フローティングのツール窓）---
        if (w->Flags & ImGuiWindowFlags_NoBackground) continue;
        if (StartsWith(w->Name, "##")) continue;
        if (w->Size.x >= vp->Size.x * 0.95f && w->Size.y >= vp->Size.y * 0.90f) continue;   // 全画面（ランチャー等）
        const bool focused = g.NavWindow && (g.NavWindow == w || g.NavWindow->RootWindow == w) && !g.NavWindowingTarget;

        // ガラスの背後の光（B）: 窓面が半透明なので、ドック窓の背後（背景リスト）に敷いたグラデが透けて見える。
        // フローティング窓には敷かない（背後の 3D ビューがそのまま透けるほうが「ガラス」らしい）。
        if (d.backdropTop.w > 0.0f && w->DockIsActive)
        {
            const float ins = std::max(1.0f, rounding * 0.3f);
            ImDrawList* bg = ImGui::GetBackgroundDrawList(const_cast<ImGuiViewport*>(vp));
            bg->AddRectFilledMultiColor(ImVec2(mn.x + ins, mn.y + ins), ImVec2(mx.x - ins, mx.y - ins),
                                        ColA(d.backdropTop, 1.0f), ColA(d.backdropTop, 1.0f),
                                        ColA(d.backdropBottom, 1.0f), ColA(d.backdropBottom, 1.0f));
        }

        dl->PushClipRect(mn, mx, false);
        const float px = PxF(1.0f);
        if (d.panelSheen)
        {
            const float hh = std::min(w->Size.y, Px(150.0f));
            dl->AddRectFilledMultiColor(mn, ImVec2(mx.x, mn.y + hh), ColA(kWhite, 0.040f), ColA(kWhite, 0.040f),
                                        ColA(kWhite, 0.0f), ColA(kWhite, 0.0f));
        }
        if (d.rimAlpha > 0.0f)
            dl->AddRect(ImVec2(mn.x + px * 0.5f, mn.y + px * 0.5f), ImVec2(mx.x - px * 0.5f, mx.y - px * 0.5f),
                        ColA(kWhite, d.rimAlpha * (focused ? 0.95f : 0.62f)), rounding, 0, px);
        if (d.panelTopLine)
            TopHairline(dl, mn.x + rounding, mx.x - rounding, mn.y, kWhite, focused ? 0.38f : 0.24f);
        if (d.panelFocusEdge && focused)
        {
            // フォーカス中のパネルだけ、縁に沿って細いネオンのエッジライト（1px + 内側へ薄れる 4px）
            NeedleRect(dl, ImVec2(mn.x + px * 0.5f, mn.y + px * 0.5f), ImVec2(mx.x - px * 0.5f, mx.y - px * 0.5f),
                       ColA(th::Accent, 0.55f), rounding, px);
            for (int i = 1; i <= 4; ++i)
            {
                const float t = static_cast<float>(i) / 5.0f;
                const float o = px * (static_cast<float>(i) + 0.5f);
                NeedleRect(dl, ImVec2(mn.x + o, mn.y + o), ImVec2(mx.x - o, mx.y - o), ColA(th::Accent, 0.14f * (1.0f - t) * (1.0f - t) * 2.2f),
                           rounding, px);
            }
            NeedleHair(dl, mn.x, mx.x, mn.y, th::AccentHover, 0.85f);
        }
        dl->PopClipRect();

        // --- 選択タブの光（タブ帯はドックのホスト窓が描く。そこへ足す）---
        if (w->DockNode && w->DockNode->TabBar && w->DockNode->HostWindow && w->DockIsActive && w->DockTabIsVisible
            && (v == th::Variant::Default || v == th::Variant::B))
        {
            ImGuiTabBar* tb = w->DockNode->TabBar;
            if (tb->SelectedTabId == w->TabId)
            {
                ImGuiTabItem* tab = ImGui::TabBarFindTabByID(tb, w->TabId);
                if (tab)
                {
                    ImDrawList* hdl = w->DockNode->HostWindow->DrawList;
                    const float tx0 = tb->BarRect.Min.x + tab->Offset - tb->ScrollingAnim;
                    const float tx1 = tx0 + tab->Width;
                    const float ty = tb->BarRect.Min.y;
                    hdl->PushClipRect(tb->BarRect.Min, tb->BarRect.Max, true);
                    const ImVec4& lc = (v == th::Variant::Default) ? th::Accent : kWhite;
                    const float a = (v == th::Variant::Default) ? 0.24f : 0.07f;
                    const float ov = std::max(px, g.Style.TabBarOverlineSize);
                    hdl->AddRectFilledMultiColor(ImVec2(tx0, ty + ov), ImVec2(tx1, ty + ov + Px(10.0f)),
                                                 ColA(lc, a), ColA(lc, a), ColA(lc, 0.0f), ColA(lc, 0.0f));
                    hdl->PopClipRect();
                }
            }
        }
    }
}

} // namespace deco


// ===========================================================================
// ゲージ型の進捗・生存ティック（W1-A5）
// ===========================================================================
namespace
{
constexpr th::gg::GgLayout kGgLayout{};
constexpr th::gg::GgDeco   kGgDeco{};
constexpr float kPi = 3.14159265358979f;
constexpr int kTickSteps = motion_tokens::kSteppedSteps;   // 生存ティックの 1 周（12 刻み）
constexpr double kStallSec = 10.0;   // 出来事がこれだけ無ければ「応答待ち」（GG 仕様 §4.20）
constexpr int kGaugeCells = 24;      // ProgressGauge の 1 周の刻み（15°）
constexpr float kGaugeTipPx = 3.0f;  // ProgressGauge の先端の指針の長さ（論理 px）
} // namespace

void ProgressBar(const char* id, float t01, ImVec2 size, ProgressState state, ProgressRole role)
{
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return;
    const bool thin = role == ProgressRole::StatusJob;
    const float needleH = Px(static_cast<float>(thin ? kGgLayout.progressNeedleH - 2 : kGgLayout.progressNeedleH));
    const float grooveH = Px(static_cast<float>(thin ? kGgLayout.progressThinH : kGgLayout.progressH));
    const float w = size.x > 0.0f ? size.x : (std::max)(1.0f, ImGui::GetContentRegionAvail().x);
    const float h = size.y > 0.0f ? (std::max)(size.y, needleH) : needleH;
    const ImGuiID gid = win->GetID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImRect bb(p0, ImVec2(p0.x + w, p0.y + h));
    ImGui::ItemSize(bb);
    if (!ImGui::ItemAdd(bb, gid)) return;

    const float t = std::isfinite(t01) ? std::clamp(t01, 0.0f, 1.0f) : 0.0f;
    const float stepPx = Px(static_cast<float>(kGgDeco.progressStep));
    const int cells = (std::max)(1, static_cast<int>(std::ceil(w / stepPx - 1e-4f)));
    int target = state == ProgressState::Done || t >= 1.0f ? cells : static_cast<int>(std::floor(t * w / stepPx + 1e-4f));
    target = (std::min)(target, cells);
    const int shown = anim::StepToward(gid, target, anim::dur::kProgressStep.ms).shown;

    ImDrawList* dl = win->DrawList;
    const float gy0 = std::floor(p0.y + (h - grooveH) * 0.5f);
    const float gy1 = gy0 + grooveH;
    dl->AddRectFilled(ImVec2(p0.x, gy0), ImVec2(p0.x + w, gy1), Col(th::Bg3), 0.0f);

    const float gap = th::HairPx();
    const ImU32 fillCol = Col(th::TextDim);   // t3
    for (int i = 0; i < shown; ++i)
    {
        const float x0 = p0.x + static_cast<float>(i) * stepPx;
        const float x1 = (std::min)(p0.x + w, x0 + stepPx - gap);
        if (x1 > x0) dl->AddRectFilled(ImVec2(x0, gy0), ImVec2(x1, gy1), fillCol, 0.0f);
    }

    // 先端の指針: Done = 消す / Failed = 異常の止め線 / Paused = t3 / Running = t1。黄は StatusJob の Running だけ。
    const float tipX = p0.x + (std::min)(static_cast<float>(shown) * stepPx, w);
    const float ny0 = p0.y + (h - needleH) * 0.5f;
    const float nw = th::AccentPx();
    // 終端に着いたら readoutHold（600ms）保持してから、progressDoneFade で指針を消す。
    const ImGuiID tipId = ImHashStr("##tip", 0, gid);
    const bool atEnd = state == ProgressState::Done && shown >= target;
    const double heldSec = anim::StepToward(tipId, atEnd ? 1 : 0, 0.0f).sinceChangeSec;
    const bool fadeOut = atEnd && heldSec * 1000.0 >= static_cast<double>(anim::dur::kReadoutHoldMs);
    // 消えるときだけ曲線で落とす。Running に戻る（行き先 1）ときは即時（半透明の黄を出さない）。
    const float nAlpha = anim::Animate(ImHashStr("##tipA", 0, gid), fadeOut ? 0.0f : 1.0f, fadeOut ? anim::dur::kProgressDoneFade.ms : 0.0f, anim::dur::kProgressDoneFade.curve);
    if (state == ProgressState::Failed)
    {
        const float bw = Px(static_cast<float>(kGgDeco.badBarW));
        const float x1 = (std::clamp)(tipX + bw * 0.5f, p0.x + (std::min)(bw, w), p0.x + w), x0 = (std::max)(x1 - bw, p0.x);
        dl->AddRectFilled(ImVec2(x0, ny0), ImVec2(x1, ny0 + needleH), Col(th::Bad), 0.0f);
    }
    else if (nAlpha > 0.004f)
    {
        const float x1 = (std::clamp)(tipX + nw * 0.5f, p0.x + (std::min)(nw, w), p0.x + w), x0 = (std::max)(x1 - nw, p0.x);
        const ImVec2 mn(x0, ny0), mx(x1, ny0 + needleH);
        if (role == ProgressRole::StatusJob && state == ProgressState::Running)
            deco::NeedleBar(dl, mn, mx, ColA(th::Accent, nAlpha));
        else
            deco::NeedleBar(dl, mn, mx, ColA(state == ProgressState::Paused ? th::TextDim : th::Text, nAlpha));
    }
}

void ProgressGauge(const char* id, float t01, const char* label, float pxLogical)
{
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return;
    const float d = Px(pxLogical);
    const ImGuiID gid = win->GetID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool hasLabel = label && *label;
    const float gapX = hasLabel ? Px(8.0f) : 0.0f;
    const float lw = hasLabel ? ImGui::CalcTextSize(label).x : 0.0f;
    const ImRect bb(p0, ImVec2(p0.x + d + gapX + lw, p0.y + (std::max)(d, ImGui::GetFrameHeight())));
    ImGui::ItemSize(bb);
    if (!ImGui::ItemAdd(bb, gid)) return;

    const float t = std::isfinite(t01) ? std::clamp(t01, 0.0f, 1.0f) : 0.0f;
    constexpr int kCells = kGaugeCells;   // 15° 刻み
    const int target = t >= 1.0f ? kCells : static_cast<int>(std::floor(t * kCells + 1e-4f));
    const int shown = anim::StepToward(gid, target, anim::dur::kProgressStep.ms).shown;
    ImDrawList* dl = win->DrawList;
    const ImVec2 c(p0.x + d * 0.5f, p0.y + bb.GetHeight() * 0.5f);
    const float thick = (std::max)(th::HairPx(), th::AccentPx());
    const float r = d * 0.5f - thick;
    dl->AddCircle(c, r, Col(th::Bg3), 48, thick);
    if (shown > 0)
    {
        const float a0 = -kPi * 0.5f;
        const float a1 = a0 + 2.0f * kPi * static_cast<float>((std::min)(shown, kCells)) / static_cast<float>(kCells);
        dl->PathArcTo(c, r, a0, a1, (std::max)(2, shown * 2));
        dl->PathStroke(Col(th::TextDim), ImDrawFlags_None, thick);
        const float in = r - Px(kGaugeTipPx);   // 先端の指針（t1）
        dl->AddLine(ImVec2(c.x + std::cos(a1) * in, c.y + std::sin(a1) * in),
                    ImVec2(c.x + std::cos(a1) * r, c.y + std::sin(a1) * r), Col(th::Text), thick);
    }
    char num[16];
    std::snprintf(num, sizeof(num), "%d", static_cast<int>(std::floor(t * 100.0f + 0.5f)));
    const float fs = Px(th::FontMonoOf());   // typography の mono（端数サイズを作らない）
    ImFont* numFont = th::g_fonts.mono ? th::g_fonts.mono : ImGui::GetFont();   // 数字は等幅（gaugeNum / gaugeReadout）
    const ImVec2 ts = numFont->CalcTextSizeA(fs, FLT_MAX, 0.0f, num);
    dl->AddText(numFont, fs, ImVec2(std::floor(c.x - ts.x * 0.5f), std::floor(c.y - ts.y * 0.5f)), Col(th::Text), num);
    if (hasLabel)
        dl->AddText(ImVec2(p0.x + d + gapX, p0.y + (bb.GetHeight() - ImGui::GetFontSize()) * 0.5f), Col(th::TextMid), label);
}

GaugeSpinnerInfo DrawGaugeSpinner(ImDrawList* dl, ImVec2 center, ImGuiID id, uint32_t eventCount, float pxLogical, double elapsedSec, double sinceEventSec)
{
    const int events = static_cast<int>((std::min)(eventCount, 0x7FFFFFu));
    const anim::StepInfo si = anim::StepToward(id, events, anim::dur::kProgressStep.ms, kTickSteps);
    GaugeSpinnerInfo info;
    info.laps = events / kTickSteps;
    // 経過秒・最後の出来事からの秒はジョブ側が渡す（>= 0）。渡されなければ状態の寿命から出す（ジョブの途中で開くと 0 から始まる）。
    info.sinceEventSec = sinceEventSec >= 0.0 ? sinceEventSec : si.sinceChangeSec;
    info.elapsedSec = elapsedSec >= 0.0 ? elapsedSec : si.sinceStartSec;
    info.stalled = events > 0 && info.sinceEventSec >= kStallSec;

    const int sz = pxLogical < 17.0f ? 14 : pxLogical < 26.0f ? 20 : pxLogical < 44.0f ? 32 : 56;
    const float r = Px(static_cast<float>(sz)) * 0.5f;
    const float hair = th::HairPx();
    // 12 刻みで 1 周したら即時に 0 へ戻る（shown % 12）。時間では回さない。
    const float ang = -kPi * 0.5f + static_cast<float>(si.shown % kTickSteps) * (2.0f * kPi / kTickSteps);
    const ImVec2 dir(std::cos(ang), std::sin(ang));
    if (sz <= 20)
    {
        dl->AddCircle(center, r - hair * 0.5f, Col(th::BorderStrong), 32, hair);
    }
    else
    {
        const float major = Px(sz == 32 ? 5.0f : 8.0f), minor = Px(sz == 32 ? 3.0f : 5.0f);
        for (int i = 0; i < kTickSteps; ++i)
        {
            const float a = -kPi * 0.5f + static_cast<float>(i) * (2.0f * kPi / kTickSteps);
            const bool isMajor = (i % 3) == 0;
            const float len = isMajor ? major : minor;
            const ImVec2 u(std::cos(a), std::sin(a));
            dl->AddLine(ImVec2(center.x + u.x * (r - len), center.y + u.y * (r - len)),
                        ImVec2(center.x + u.x * r, center.y + u.y * r), Col(isMajor ? th::TextDim : th::TextFaint), hair);
        }
    }
    const float needleLen = sz <= 20 ? r * 0.8f : r - Px(sz == 32 ? 5.0f : 8.0f) - Px(1.0f);
    const float needleW = th::AccentPx();   // 針の太さ（整数 px）。色は t1
    dl->AddLine(center, ImVec2(center.x + dir.x * needleLen, center.y + dir.y * needleLen), Col(th::Text), needleW);
    if (sz >= 32) dl->AddCircleFilled(center, Px(sz == 32 ? 2.5f : 3.5f), Col(th::Text), 16);
    return info;
}

void GaugeSpinner(const char* id, uint32_t eventCount, float pxLogical, bool showElapsed, double elapsedSec, double sinceEventSec)
{
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return;
    const ImGuiID gid = win->GetID(id);
    const float d = Px(pxLogical < 17.0f ? 14.0f : pxLogical < 26.0f ? 20.0f : pxLogical < 44.0f ? 32.0f : 56.0f);
    const float h = (std::max)(d, ImGui::GetFrameHeight());
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    // 文字は状態（経過秒）から決まるので、先に状態を進めて幅を測り、項目の矩形に文字ぶんを含める。
    const anim::StepInfo si = anim::StepToward(gid, static_cast<int>((std::min)(eventCount, 0x7FFFFFu)), anim::dur::kProgressStep.ms, kTickSteps);
    char txt[64] = "";
    float tw = 0.0f;
    if (showElapsed)
    {
        const int laps = static_cast<int>((std::min)(eventCount, 0x7FFFFFu)) / kTickSteps;
        const double el = elapsedSec >= 0.0 ? elapsedSec : si.sinceStartSec;
        const double se = sinceEventSec >= 0.0 ? sinceEventSec : si.sinceChangeSec;
        if (se >= kStallSec && eventCount > 0u) std::snprintf(txt, sizeof(txt), "応答待ち %d s", static_cast<int>(se));
        else if (laps > 0) std::snprintf(txt, sizeof(txt), "×%d  %d s", laps, static_cast<int>(el));
        else std::snprintf(txt, sizeof(txt), "%d s", static_cast<int>(el));
        tw = Px(8.0f) + ImGui::CalcTextSize(txt).x;
    }
    const ImRect bb(p0, ImVec2(p0.x + d + tw, p0.y + h));
    ImGui::ItemSize(bb);
    if (!ImGui::ItemAdd(bb, gid)) return;
    DrawGaugeSpinner(win->DrawList, ImVec2(p0.x + d * 0.5f, p0.y + h * 0.5f), gid, eventCount, pxLogical, elapsedSec, sinceEventSec);
    if (showElapsed)
        win->DrawList->AddText(ImVec2(p0.x + d + Px(8.0f), p0.y + (h - ImGui::GetFontSize()) * 0.5f), Col(th::TextDim), txt);
}

// GG §4.19。時刻では絵を決めない: 針は eventCount だけで動き（StepToward の目盛り数）、時計は経過秒の文字にしか使わない。
void GaugeTicker(const char* id, uint32_t eventCount, float pxLogical, double elapsedSec)
{
    GaugeSpinner(id, eventCount, pxLogical, true, elapsedSec);
}

} // namespace dx12e::ui
