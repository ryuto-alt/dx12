#include "gui/uiv2/UiV2Gallery.h"

#include <imgui.h>

#include <algorithm>
#include <format>
#include <string>
#include <chrono>
#include <cmath>
#include <cstdio>

#include "core/Logger.h"
#include "editor/EditorTheme.h"
#include "gui/UiClock.h"
#include "gui/uiv2/GraphiteTokensV2.h"
#include "gui/uiv2/UiShapes.h"
#include "gui/uiv2/UiV2Icons.h"
#include "gui/uiv2/UiV2Motion.h"
#include "gui/uiv2/UiV2Renderer.h"

namespace dx12e::ui::v2
{
namespace
{
using tok::Rgba;
using paint::Cap;
using paint::StrokeAlign;

double g_cpuMs = 0.0;

struct Env
{
    ImDrawList* dl = nullptr;
    ImVec2 o{};   // 窓の内容の左上（物理 px）
};

float P(float logical) { return theme::Px(logical); }
float PF(float logical) { return theme::PxF(logical); }
ImU32 U(Rgba c) { return tok::ToImU32(c); }

Rgba Mix(Rgba a, Rgba b, float t)
{
    auto ch = [&](int sh) { return static_cast<uint32_t>(static_cast<float>((a >> sh) & 0xFF) * (1 - t) + static_cast<float>((b >> sh) & 0xFF) * t + 0.5f) & 0xFF; };
    return (ch(24) << 24) | (ch(16) << 16) | (ch(8) << 8) | ch(0);
}

paint::Rect LR(const Env& e, float x, float y, float w, float h)
{
    const float x0 = e.o.x + P(x), y0 = e.o.y + P(y);
    return {x0, y0, x0 + P(w), y0 + P(h)};
}
ImVec2 LP(const Env& e, float x, float y) { return ImVec2(e.o.x + P(x), e.o.y + P(y)); }
paint::Corners RC(float r) { return paint::Corners::All(PF(r)); }

void Txt(const Env& e, float x, float y, Rgba col, const char* s) { e.dl->AddText(LP(e, x, y), U(col), s); }
void TxtR(const Env& e, float xRight, float y, Rgba col, const char* s)
{
    const ImVec2 sz = ImGui::CalcTextSize(s);
    e.dl->AddText(ImVec2(e.o.x + P(xRight) - sz.x, e.o.y + P(y)), U(col), s);
}
void TxtC(const Env& e, paint::Rect r, Rgba col, const char* s, float dy = 0.0f)
{
    const ImVec2 sz = ImGui::CalcTextSize(s);
    e.dl->AddText(ImVec2(std::floor(0.5f * (r.x0 + r.x1) - 0.5f * sz.x + 0.5f), std::floor(0.5f * (r.y0 + r.y1) - 0.5f * sz.y + 0.5f + dy)), U(col), s);
}

void Icon(const Env& e, const char* name, int size, paint::Rect r, Rgba col, float dy = 0.0f)
{
    const int idx = icons::Find(name);
    const float cx = 0.5f * (r.x0 + r.x1), cy = 0.5f * (r.y0 + r.y1) + dy;
    icons::Atlas::Get().Draw(e.dl, idx, size, ImVec2(cx - 0.5f * static_cast<float>(size), cy - 0.5f * static_cast<float>(size)), U(col));
}

// ---- 部品 ----
enum St { Normal, Hover, Pressed, Focus, Disabled, Selected };
enum Var { Std, Primary, Ghost, Danger, IconBtn, Play };

void FocusRing(const Env& e, paint::Rect r, float radius)
{
    const float g = PF(2.0f), t = PF(2.0f);
    const paint::Rect o{r.x0 - g - t, r.y0 - g - t, r.x1 + g + t, r.y1 + g + t};
    paint::StrokeRRect(e.dl, o, paint::Corners::All(PF(radius) + g + t), t, StrokeAlign::Inside, U(tok::kFocus));
}

void Button(const Env& e, paint::Rect r, const char* label, const char* icon, Var v, St st)
{
    const float rad = 6.0f;
    Rgba face = 0;
    Rgba txt = tok::kT1;
    switch (v)
    {
    case Std:
    case Danger:
        face = st == Hover ? 0x393833FF : st == Pressed ? 0x262522FF : st == Disabled ? 0x242321FF : st == Selected ? tok::kS4 : tok::kS3;
        if (v == Danger) txt = tok::kBadText;
        if (v == Danger && st == Selected) face = Mix(tok::kS3, 0xEC5480FF, 0.14f);
        break;
    case Primary:
        face = st == Hover ? tok::kPrimaryHover : st == Pressed ? tok::kPrimaryActive : st == Disabled ? 0x242321FF : st == Selected ? tok::kPrimaryActive : tok::kPrimary;
        txt = tok::kPrimaryFg;
        break;
    case Ghost:
        face = st == Hover ? tok::kS3 : (st == Pressed || st == Selected) ? tok::kS4 : 0;
        break;
    case IconBtn:
        face = st == Hover ? tok::kS3 : (st == Pressed || st == Selected) ? tok::kS4 : 0;
        break;
    case Play:
        face = st == Hover ? tok::kAccHover : st == Pressed ? Mix(tok::kAcc, 0x000000FF, 0.18f) : st == Disabled ? tok::kS3 : tok::kAcc;
        txt = tok::kOnAcc;
        break;
    }
    if (st == Disabled) txt = tok::kTDis;
    if (face) paint::FillRRect(e.dl, r, RC(rad), U(face));
    if ((v == Std || v == Danger) && st != Pressed && st != Disabled) paint::RaisedFrame(e.dl, r, PF(rad), PF(1.0f));
    if (st == Pressed && v != Ghost && v != IconBtn)
    {
        paint::InnerShadow(e.dl, r, RC(rad), 0.0f, PF(1.0f), PF(2.0f), U(0x00000080));
        paint::StrokeRRect(e.dl, r, RC(rad), 1.0f, StrokeAlign::Inside, U(0x00000040));
    }
    if (v == Danger && st == Selected) paint::StrokeRRect(e.dl, r, RC(rad), 1.0f, StrokeAlign::Inside, U(tok::kBadEdge));
    const float dy = st == Pressed ? 1.0f : 0.0f;
    if (icon && (v == IconBtn || v == Play)) Icon(e, icon, 20, r, txt, dy);
    else if (label) TxtC(e, r, txt, label, dy);
    if (st == Focus) FocusRing(e, r, rad);
}

void Field(const Env& e, paint::Rect r, const char* text, St st, bool error)
{
    paint::WellFrame(e.dl, r, PF(tok::kRadiusS), PF(1.0f));
    if (st == Hover) paint::StrokeRRect(e.dl, r, RC(4), 1.0f, StrokeAlign::Inside, U(tok::kEdgeE1));
    if (st == Focus) paint::StrokeRRect(e.dl, r, RC(4), 1.0f, StrokeAlign::Inside, U(tok::kFocus));
    if (error) paint::StrokeRRect(e.dl, r, RC(4), 1.0f, StrokeAlign::Inside, U(tok::kBad));
    if (st == Disabled) paint::FillRRect(e.dl, r, RC(4), U(0x242321FF));
    const Rgba c = st == Disabled ? tok::kTDis : (text[0] == '\0' ? tok::kT4 : tok::kT1);
    e.dl->AddText(ImVec2(r.x0 + P(10), std::floor(0.5f * (r.y0 + r.y1) - 0.5f * ImGui::GetFontSize() + 0.5f)), U(c), text);
    if (st == Focus) paint::VLine(e.dl, r.x0 + P(10) + ImGui::CalcTextSize(text).x + P(2), r.y0 + P(8), r.y1 - P(8), U(tok::kT1));
}

void NumField(const Env& e, paint::Rect r, Rgba axis, const char* axisName, const char* val, const char* unit, bool focus = false, float scrub = -1.0f)
{
    paint::WellFrame(e.dl, r, PF(tok::kRadiusS), PF(1.0f));
    if (focus) paint::StrokeRRect(e.dl, r, RC(4), 1.0f, StrokeAlign::Inside, U(tok::kFocus));
    if (axisName)
    {
        paint::FillRRect(e.dl, paint::Rect{r.x0, r.y0 + 1, r.x0 + PF(3), r.y1 - 1}, paint::Corners{PF(2), 0, 0, PF(2)}, U(axis));
        e.dl->AddText(ImVec2(r.x0 + P(9), std::floor(0.5f * (r.y0 + r.y1) - 0.5f * ImGui::GetFontSize() + 0.5f)), U(axis), axisName);
    }
    const ImVec2 vs = ImGui::CalcTextSize(val), us = unit[0] ? ImGui::CalcTextSize(unit) : ImVec2(0, 0);
    const float right = r.x1 - P(8);
    const float ty = std::floor(0.5f * (r.y0 + r.y1) - 0.5f * vs.y + 0.5f);
    if (unit[0]) e.dl->AddText(ImVec2(right - us.x, ty), U(tok::kT4), unit);
    e.dl->AddText(ImVec2(right - us.x - (unit[0] ? P(4) : 0) - vs.x, ty), U(tok::kT1), val);
    if (scrub >= 0.0f) paint::FillRRect(e.dl, paint::Rect{r.x0 + P(4), r.y1 - PF(4), r.x0 + P(4) + (r.x1 - r.x0 - P(8)) * scrub, r.y1 - PF(1)}, paint::Corners::All(PF(1)), U(tok::kT1));
}

void Slider(const Env& e, float x, float y, float w, float t, St st)
{
    const float cy = e.o.y + P(y), x0 = e.o.x + P(x), x1 = x0 + P(w);
    paint::FillRRect(e.dl, paint::Rect{x0, cy - PF(2), x1, cy + PF(2)}, paint::Corners::All(PF(2)), U(tok::kS4));
    const float tx = x0 + (x1 - x0) * t;
    paint::FillRRect(e.dl, paint::Rect{x0, cy - PF(2), tx, cy + PF(2)}, paint::Corners::All(PF(2)), U(tok::kT2));
    const float r = PF(st == Pressed ? 9.0f : 8.0f);
    paint::Shadow(e.dl, paint::Rect{tx - r, cy - r, tx + r, cy + r}, paint::Corners::All(r), 0, PF(1), PF(2), 0, U(0x00000099));
    paint::Circle(e.dl, tx, cy, r, U(tok::kPrimary));
    if (st == Focus) paint::Ring(e.dl, tx, cy, r + PF(3), PF(2), U(tok::kFocus));
}

void Check(const Env& e, float x, float y, bool on, bool mixed, St st)
{
    const paint::Rect r = LR(e, x, y, 18, 18);
    const bool dis = st == Disabled;
    if (on || mixed)
    {
        paint::FillRRect(e.dl, r, RC(4), U(dis ? 0x4A4843FF : 0xE6E2DAFF));
        if (mixed) paint::FillRRect(e.dl, paint::Rect{r.x0 + P(4), r.y0 + P(8), r.x1 - P(4), r.y0 + P(10)}, paint::Corners::All(PF(1)), U(tok::kPrimaryFg));
        else Icon(e, "check", 16, r, tok::kPrimaryFg);
    }
    else
    {
        paint::StrokeRRect(e.dl, r, RC(4), PF(1.5f), StrokeAlign::Inside, U(dis ? 0x4A4843FF : (st == Hover ? 0xB4AFA6FF : 0x8A867CFF)));
    }
    if (st == Focus) FocusRing(e, r, 4);
}

void Radio(const Env& e, float x, float y, bool on, St st)
{
    const paint::Rect r = LR(e, x, y, 18, 18);
    const float cx = 0.5f * (r.x0 + r.x1), cy = 0.5f * (r.y0 + r.y1);
    const bool dis = st == Disabled;
    paint::Ring(e.dl, cx, cy, PF(8.25f), PF(1.5f), U(dis ? 0x4A4843FF : (st == Hover ? 0xB4AFA6FF : 0x8A867CFF)));
    if (on) { paint::Ring(e.dl, cx, cy, PF(8.25f), PF(1.5f), U(dis ? 0x4A4843FF : 0xE6E2DAFF)); paint::Circle(e.dl, cx, cy, PF(4), U(dis ? 0x4A4843FF : 0xE6E2DAFF)); }
    if (st == Focus) paint::Ring(e.dl, cx, cy, PF(12), PF(2), U(tok::kFocus));
}

void Switch(const Env& e, float x, float y, float on01, St st)   // on01 = 0..1（補間値）
{
    const paint::Rect r = LR(e, x, y, 38, 22);
    const bool dis = st == Disabled;
    const Rgba off = dis ? 0x2C2B28FF : tok::kS4, onc = dis ? 0x4A4843FF : 0xE6E2DAFF;
    paint::FillRRect(e.dl, r, RC(11), U(Mix(off, onc, on01)));
    const float kr = PF(8);
    const float cx = r.x0 + PF(11) + (PF(27) - PF(11)) * on01;
    const float cy = 0.5f * (r.y0 + r.y1);
    paint::Circle(e.dl, cx, cy, kr, U(Mix(dis ? 0x6B675FFF : tok::kT2, tok::kPrimaryFg, on01)));
    if (st == Focus) FocusRing(e, r, 11);
}

void Chip(const Env& e, float x, float y, const char* s, Rgba fg, Rgba bg, Rgba edge, float* wOut = nullptr)
{
    const float w = ImGui::CalcTextSize(s).x / std::max(theme::Scale(), 0.01f) + 20.0f;
    const paint::Rect r = LR(e, x, y, w, 24);
    paint::FillRRect(e.dl, r, RC(4), U(bg));
    if (edge) paint::StrokeRRect(e.dl, r, RC(4), 1.0f, StrokeAlign::Inside, U(edge));
    TxtC(e, r, fg, s);
    if (wOut) *wOut = w;
}

void Panel(const Env& e, float x, float y, float w, float h, const char* title)
{
    paint::FillRRect(e.dl, LR(e, x, y, w, h), RC(8), U(tok::kS1));
    paint::StrokeRRect(e.dl, LR(e, x, y, w, h), RC(8), 1.0f, StrokeAlign::Inside, U(tok::kLineHair));
    paint::TopHighlight(e.dl, LR(e, x + 1, y + 1, w - 2, h - 2), RC(7), 1.0f, U(tok::kLineHi));
    Txt(e, x + 14, y + 8, tok::kT3, title);
}

void Sparkline(const Env& e, float x, float y, float w, float h, float seed, bool over)
{
    float px = 0, py = 0;
    for (int i = 0; i <= 36; ++i)
    {
        const float t = static_cast<float>(i) / 36.0f;
        const float v = 0.5f + 0.28f * std::sin(t * 9.0f + seed) + 0.14f * std::sin(t * 23.0f + seed * 2.0f);
        const float cx = e.o.x + P(x) + P(w) * t, cy = e.o.y + P(y) + P(h) * (1.0f - v);
        if (i > 0) paint::Line(e.dl, px, py, cx, cy, PF(1.5f), Cap::Round, U(over ? tok::kWarn : tok::kT2));
        else paint::HLine(e.dl, e.o.x + P(x), e.o.x + P(x + w), e.o.y + P(y + h * 0.45f), U(tok::kT4));   // 予算線
        px = cx; py = cy;
        if (i == 36) paint::Circle(e.dl, cx, cy, PF(2.2f), U(over ? tok::kWarn : tok::kT1));
    }
}

void Cells(const Env& e, float x, float y, int on, int limit, int total)
{
    for (int i = 0; i < total; ++i)
    {
        const float cx = e.o.x + P(x) + static_cast<float>(i) * (P(tok::kCellW) + P(tok::kCellGap));
        Rgba c = i < on ? tok::kCellOn : tok::kCellOff;
        if (i < on && i >= limit) c = tok::kWarn;
        paint::FillRRect(e.dl, paint::Rect{cx, e.o.y + P(y), cx + P(tok::kCellW), e.o.y + P(y + tok::kCellH)}, paint::Corners::All(PF(1)), U(c));
    }
    const float lx = e.o.x + P(x) + static_cast<float>(limit) * (P(tok::kCellW) + P(tok::kCellGap)) - P(tok::kCellGap) * 0.5f - PF(1);
    paint::FillRRect(e.dl, paint::Rect{lx, e.o.y + P(y - 3), lx + PF(2), e.o.y + P(y + 13)}, paint::Corners{}, U(tok::kT1));
}

void Dial(const Env& e, float cx, float cy, float R, float v01)
{
    const float X = e.o.x + P(cx), Y = e.o.y + P(cy);
    const float kDeg = 3.14159265f / 180.0f;
    const float a0 = 135.0f * kDeg, sweep = tok::kDialSweepDeg * kDeg;
    for (int k = 0; k <= tok::kDialTicks; ++k)
    {
        const float a = a0 + sweep * static_cast<float>(k) / static_cast<float>(tok::kDialTicks);
        const float len = (k % 10 == 0) ? 9.0f : (k % 5 == 0 ? 6.5f : 4.0f);
        const float ro = PF(R), ri = PF(R - len);
        paint::Line(e.dl, X + std::cos(a) * ri, Y + std::sin(a) * ri, X + std::cos(a) * ro, Y + std::sin(a) * ro, PF(1.0f), Cap::Flat, U(k % 10 == 0 ? tok::kT3 : 0x6B675FFF));
    }
    paint::Arc(e.dl, X, Y, PF(R - 16), a0, a0 + sweep * v01, PF(3), Cap::Round, U(tok::kAcc));
    const float na = a0 + sweep * v01;
    paint::Line(e.dl, X, Y, X + std::cos(na) * PF(R - 20), Y + std::sin(na) * PF(R - 20), PF(2), Cap::Round, U(tok::kAcc));
    paint::Circle(e.dl, X, Y, PF(3.5f), U(tok::kAcc));
}

// ---- 列 1: ボタン・入力欄・数値・スライダー・操作できる部品 ----
void Column1(const Env& e, float x)
{
    Panel(e, x, 0, 440, 330, "ボタン");
    const char* heads[6] = {"通常", "ホバー", "押下", "フォーカス", "無効", "選択"};
    const St sts[6] = {Normal, Hover, Pressed, Focus, Disabled, Selected};
    for (int c = 0; c < 6; ++c) TxtC(e, LR(e, x + 78 + c * 59, 30, 56, 20), tok::kT3, heads[c]);
    struct Row { const char* name; Var v; const char* label; const char* icon; };
    const Row rows[6] = {{"標準", Std, "保存", nullptr}, {"主", Primary, "適用", nullptr}, {"ゴースト", Ghost, "戻す", nullptr},
                         {"危険", Danger, "削除", nullptr}, {"アイコン", IconBtn, nullptr, "sliders"}, {"Play", Play, nullptr, "play"}};
    for (int r = 0; r < 6; ++r)
    {
        const float y = 58 + static_cast<float>(r) * 44;
        Txt(e, x + 14, y + 6, tok::kT3, rows[r].name);
        for (int c = 0; c < 6; ++c)
        {
            const bool sq = rows[r].v == IconBtn || rows[r].v == Play;
            const float bw = sq ? 32.0f : 52.0f;
            Button(e, LR(e, x + 78 + static_cast<float>(c) * 59 + (56 - bw) * 0.5f, y, bw, sq ? 32.0f : 30.0f), rows[r].label, rows[r].icon, rows[r].v,
                   (rows[r].v == Play && sts[c] == Selected) ? Selected : sts[c]);
        }
    }

    Panel(e, x, 344, 440, 104, "入力欄");
    const char* fh[5] = {"通常", "ホバー", "フォーカス", "エラー", "無効"};
    const St fs[5] = {Normal, Hover, Focus, Normal, Disabled};
    const char* ft[5] = {"Cube", "Cube", "Cube", "", "Cube"};
    for (int c = 0; c < 5; ++c)
    {
        const float fx = x + 14 + static_cast<float>(c) * 84;
        Txt(e, fx, 368, tok::kT3, fh[c]);
        Field(e, LR(e, fx, 388, 78, 30), ft[c], fs[c], c == 3);
    }
    Txt(e, x + 14 + 3 * 84, 420, tok::kBadText, "名前が必要");

    Panel(e, x, 462, 440, 112, "数値フィールド");
    NumField(e, LR(e, x + 14, 490, 126, 30), tok::kAxisX, "X", "3.20", "m");
    NumField(e, LR(e, x + 150, 490, 126, 30), tok::kAxisY, "Y", "1.00", "kg", true);
    NumField(e, LR(e, x + 286, 490, 126, 30), tok::kAxisZ, "Z", "0.45", "kg", false, 0.45f);
    NumField(e, LR(e, x + 14, 530, 126, 30), 0, nullptr, "0.60", "");
    NumField(e, LR(e, x + 150, 530, 126, 30), tok::kAxisX, "X", "-12.50", "°");

    Panel(e, x, 588, 440, 90, "スライダー");
    Slider(e, x + 24, 640, 110, 0.35f, Normal);
    Slider(e, x + 168, 640, 110, 0.55f, Focus);
    Slider(e, x + 312, 640, 100, 0.70f, Pressed);

    // 操作できる部品（実際の入力を受け、補間ストアで状態が動く）
    Panel(e, x, 692, 440, 110, "操作（補間: ホバー 90ms / 押下 60ms / スイッチ 120ms）");
    {
        ImGui::SetCursorScreenPos(LP(e, x + 14, 724));
        ImGui::PushID("uiv2.gallery.btn");
        ImGui::InvisibleButton("##b", ImVec2(P(120), P(34)));
        const bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
        const ImGuiID id = ImGui::GetItemID();
        const float th = motion::Animate(id, hov ? 1.0f : 0.0f, tok::kMsHover);
        const float tp = motion::Animate(id + 1, act ? 1.0f : 0.0f, tok::kMsPress);
        const paint::Rect r = LR(e, x + 14, 724, 120, 34);
        const Rgba face = Mix(Mix(tok::kS3, 0x393833FF, th), 0x262522FF, tp);
        paint::FillRRect(e.dl, r, RC(6), U(face));
        if (tp < 0.5f) paint::RaisedFrame(e.dl, r, PF(6), PF(1));
        else paint::InnerShadow(e.dl, r, RC(6), 0, PF(1), PF(2), U(0x00000080));
        TxtC(e, r, tok::kT1, "ホバーしてね", tp);
        ImGui::PopID();

        ImGui::SetCursorScreenPos(LP(e, x + 160, 728));
        ImGui::PushID("uiv2.gallery.sw");
        static bool on = true;
        ImGui::InvisibleButton("##s", ImVec2(P(38), P(22)));
        if (ImGui::IsItemClicked()) on = !on;
        const float to = motion::Animate(ImGui::GetItemID(), on ? 1.0f : 0.0f, tok::kMsTab);
        Switch(e, x + 160, 728, to, ImGui::IsItemHovered() ? Hover : Normal);
        ImGui::PopID();
        Txt(e, x + 208, 728, tok::kT3, on ? "オン" : "オフ");

        ImGui::SetCursorScreenPos(LP(e, x + 14, 768));
        ImGui::PushID("uiv2.gallery.sl");
        static float v = 0.4f;
        const float sw = P(380);
        ImGui::InvisibleButton("##sl", ImVec2(sw, P(24)));
        if (ImGui::IsItemActive()) v = std::min(1.0f, std::max(0.0f, (ImGui::GetIO().MousePos.x - ImGui::GetItemRectMin().x) / sw));
        const float vv = motion::Follow(ImGui::GetItemID(), v, 60.0f);
        Slider(e, x + 14, 780, 380, vv, ImGui::IsItemActive() ? Pressed : Normal);
        ImGui::PopID();
    }
}

// ---- 列 2: チェック / タブ / チップ / カード / 表 ----
void Column2(const Env& e, float x)
{
    Panel(e, x, 0, 440, 190, "チェック / ラジオ / スイッチ");
    const char* hs[6] = {"オフ", "ホバー", "フォーカス", "オン", "混在", "無効"};
    for (int c = 0; c < 6; ++c) TxtC(e, LR(e, x + 78 + c * 58, 28, 56, 18), tok::kT3, hs[c]);
    const St st[6] = {Normal, Hover, Focus, Normal, Normal, Disabled};
    Txt(e, x + 14, 60, tok::kT3, "チェック"); Txt(e, x + 14, 100, tok::kT3, "ラジオ"); Txt(e, x + 14, 140, tok::kT3, "スイッチ");
    for (int c = 0; c < 6; ++c)
    {
        const float cx = x + 78 + static_cast<float>(c) * 58 + 19;
        Check(e, cx, 58, c == 3, c == 4, st[c]);
        if (c != 4) Radio(e, cx, 98, c == 3, st[c]);
        if (c != 4) Switch(e, cx - 10, 136, c == 3 ? 1.0f : 0.0f, st[c]);
    }

    Panel(e, x, 204, 440, 120, "タブ / セグメント");
    const char* tabs[4] = {"01 通常", "02 ホバー", "03 選択", "04 フォーカス"};
    float tx = x + 14;
    for (int i = 0; i < 4; ++i)
    {
        const float w = ImGui::CalcTextSize(tabs[i]).x / std::max(theme::Scale(), 0.01f) + 28.0f;
        const paint::Rect r = LR(e, tx, 232, w, 38);
        paint::FillRRect(e.dl, r, paint::Corners{}, U(i == 2 ? tok::kS1 : (i == 1 ? tok::kS3 : tok::kS2)));
        TxtC(e, r, i == 2 ? tok::kT1 : tok::kT3, tabs[i]);
        if (i == 2) paint::FillRRect(e.dl, paint::Rect{r.x0, r.y0, r.x1, r.y0 + PF(2)}, paint::Corners{}, U(tok::kT1));
        if (i == 3) paint::StrokeRRect(e.dl, r, paint::Corners{}, PF(2), StrokeAlign::Inside, U(tok::kFocus));
        tx += w + 2.0f;
    }
    const paint::Rect seg = LR(e, x + 14, 280, 170, 30);
    paint::FillRRect(e.dl, seg, RC(6), U(tok::kS2));
    const char* sg[3] = {"CPU", "GPU", "Lua"};
    for (int i = 0; i < 3; ++i)
    {
        const paint::Rect r = LR(e, x + 17 + static_cast<float>(i) * 55, 283, 54, 24);
        if (i == 0) { paint::FillRRect(e.dl, r, RC(4), U(tok::kS4)); paint::StrokeRRect(e.dl, r, RC(4), 1.0f, StrokeAlign::Inside, U(tok::kLineStrong)); }
        TxtC(e, r, i == 0 ? tok::kT1 : tok::kT3, sg[i]);
    }

    Panel(e, x, 338, 440, 74, "チップ / タグ");
    float cx = x + 14;
    float w = 0;
    struct C { const char* s; Rgba fg, bg, edge; };
    const C chips[6] = {{"標準", tok::kT2, tok::kS3, 0}, {"情報", tok::kInfo, tok::kInfoBg, 0}, {"成功", tok::kOk, tok::kOkBg, 0},
                        {"警告", tok::kWarn, tok::kWarnBg, 0}, {"エラー", tok::kBadText, tok::kBadBg, tok::kBadEdge}, {"実行中", tok::kOnAcc, tok::kAcc, 0}};
    for (const C& c : chips) { Chip(e, cx, 372, c.s, c.fg, c.bg, c.edge, &w); cx += w + 6.0f; }

    Panel(e, x, 426, 440, 190, "カード");
    const char* cn[4] = {"FPS", "TPS", "2D", "空"};
    const St cs[4] = {Normal, Hover, Selected, Disabled};
    for (int i = 0; i < 4; ++i)
    {
        const float cxx = x + 14 + static_cast<float>(i) * 106;
        const paint::Rect r = LR(e, cxx, 456, 100, 144);
        paint::FillRRect(e.dl, r, RC(6), U(cs[i] == Hover ? tok::kS2 : (cs[i] == Selected ? tok::kSel : tok::kS1)));
        paint::StrokeRRect(e.dl, r, RC(6), 1.0f, StrokeAlign::Inside, U(cs[i] == Hover ? tok::kEdgeE1 : (cs[i] == Selected ? tok::kFocus : tok::kLineHair)));
        const paint::Rect im = LR(e, cxx + 1, 457, 98, 74);
        paint::FillRRect(e.dl, im, paint::Corners{PF(5), PF(5), 0, 0}, U(Mix(tok::kS3, i == 0 ? tok::kInfo : (i == 1 ? tok::kOk : tok::kWarn), cs[i] == Disabled ? 0.0f : 0.16f)));
        Icon(e, i == 0 ? "cube" : (i == 1 ? "globe" : (i == 2 ? "layers" : "image")), 32, im, cs[i] == Disabled ? tok::kTDis : tok::kT2);
        Txt(e, cxx + 10, 538, cs[i] == Disabled ? tok::kTDis : tok::kT1, cn[i]);
        Txt(e, cxx + 10, 560, tok::kT4, i == 2 ? "2D" : "3D");
        if (cs[i] == Selected)   // 選択のトンボ（四隅の黄）
        {
            const float L = PF(8), t = PF(2);
            const float xs[2] = {r.x0, r.x1}, ys[2] = {r.y0, r.y1};
            for (int a = 0; a < 2; ++a) for (int b = 0; b < 2; ++b)
            {
                const float sx = a ? -1.0f : 1.0f, sy = b ? -1.0f : 1.0f;
                paint::Line(e.dl, xs[a], ys[b], xs[a] + sx * L, ys[b], t, Cap::Flat, U(tok::kAcc));
                paint::Line(e.dl, xs[a], ys[b], xs[a], ys[b] + sy * L, t, Cap::Flat, U(tok::kAcc));
            }
        }
    }

    Panel(e, x, 630, 440, 172, "表の行");
    const char* names[4] = {"Culling", "InstanceUpload", "ShadowSetup", "LightBinning"};
    const char* ms[4] = {"0.96", "0.72", "0.58", "0.42"};
    paint::FillRRect(e.dl, LR(e, x + 8, 658, 424, 26), paint::Corners{}, U(tok::kS2));
    Txt(e, x + 18, 662, tok::kT3, "名前"); TxtR(e, x + 330, 662, tok::kT3, "自己 ms"); TxtR(e, x + 424, 662, tok::kT3, "状態");
    for (int i = 0; i < 4; ++i)
    {
        const float y = 686 + static_cast<float>(i) * 26;
        if (i == 3) paint::FillRRect(e.dl, LR(e, x + 8, y, 424, 26), paint::Corners{}, U(tok::kSel));
        else if (i % 2 == 1) paint::FillRRect(e.dl, LR(e, x + 8, y, 424, 26), paint::Corners{}, U(tok::kZebra));
        if (i == 3) paint::FillRRect(e.dl, LR(e, x + 8, y, 3, 26), paint::Corners{}, U(tok::kAcc));
        Txt(e, x + 18, y + 3, i == 3 ? tok::kT1 : tok::kT2, names[i]);
        TxtR(e, x + 330, y + 3, tok::kT1, ms[i]);
        TxtR(e, x + 424, y + 3, tok::kT3, i == 3 ? "選択" : (i == 1 ? "縞" : "通常"));
    }
}

// ---- 列 3: リスト行 / メニュー / ツールチップ / トースト ----
void Column3(const Env& e, float x)
{
    Panel(e, x, 0, 440, 210, "リスト行");
    struct Row { const char* ic; const char* name; const char* tag; St st; };
    const Row rows[6] = {{"cube", "Ground", "通常", Normal}, {"light", "Sun", "ホバー", Hover}, {"cube", "WatchBox", "選択", Selected},
                         {"camera", "Cam", "ドラッグ中", Pressed}, {"folder", "Props", "ドロップ先", Focus}, {"lock", "Terrain", "無効", Disabled}};
    for (int i = 0; i < 6; ++i)
    {
        const float y = 34 + static_cast<float>(i) * 28;
        const paint::Rect r = LR(e, x + 8, y, 424, 28);
        const Row& rw = rows[i];
        Rgba text = rw.st == Disabled ? tok::kTDis : tok::kT1;
        if (rw.st == Hover) paint::FillRRect(e.dl, r, paint::Corners{}, U(tok::kS3));
        if (rw.st == Selected) { paint::FillRRect(e.dl, r, paint::Corners{}, U(tok::kSel)); paint::FillRRect(e.dl, LR(e, x + 8, y, 3, 28), paint::Corners{}, U(tok::kAcc)); }
        if (rw.st == Pressed) { paint::Elevated(e.dl, r, PF(4), tok::kE1, PF(1) * 0.5f); paint::FillRRect(e.dl, r, RC(4), U(tok::kS4)); }
        if (rw.st == Focus) { paint::FillRRect(e.dl, r, paint::Corners{}, U(Mix(tok::kS1, 0xEDE9E1FF, 0.14f))); paint::StrokeRRect(e.dl, r, RC(3), PF(1.5f), StrokeAlign::Inside, U(Mix(tok::kS1, 0xEDE9E1FF, 0.6f))); }
        Icon(e, rw.ic, 20, LR(e, x + 14, y + 4, 20, 20), rw.st == Disabled ? tok::kTDis : tok::kT2);
        Txt(e, x + 42, y + 4, text, rw.name);
        TxtR(e, x + 424, y + 4, tok::kT4, rw.tag);
    }

    // メニュー（e1）
    Txt(e, x, 230, tok::kT3, "メニュー（e1: 影 2 層 + 1px の縁）");
    const paint::Rect menu = LR(e, x + 8, 256, 230, 214);
    paint::Elevated(e.dl, menu, PF(8), tok::kE1, PF(1));
    paint::FillRRect(e.dl, menu, RC(8), U(tok::kPopup));
    struct M { const char* ic; const char* s; const char* key; int st; };   // st: 0 通常 1 ホバー 2 チェック 3 無効 4 危険
    const M items[6] = {{"copy", "複製", "Ctrl+D", 0}, {"tag", "名前を変更", "F2", 1}, {"check", "グリッドを表示", "", 2}, {"file", "貼り付け", "Ctrl+V", 3}, {"plus", "追加", "›", 0}, {"trash", "削除", "Del", 4}};
    for (int i = 0; i < 6; ++i)
    {
        const float y = 266 + static_cast<float>(i) * 32;
        const paint::Rect r = LR(e, x + 14, y, 218, 30);
        const M& it = items[i];
        if (it.st == 1) paint::FillRRect(e.dl, r, RC(4), U(tok::kS3));
        const Rgba c = it.st == 3 ? tok::kTDis : (it.st == 4 ? tok::kBadText : tok::kT1);
        Icon(e, it.ic, 16, LR(e, x + 20, y + 7, 16, 16), it.st == 3 ? tok::kTDis : (it.st == 4 ? tok::kBad : tok::kT2));
        Txt(e, x + 46, y + 5, c, it.s);
        TxtR(e, x + 224, y + 5, it.st == 4 ? tok::kBadText : tok::kT4, it.key);
    }

    // ツールチップ（e1）
    Txt(e, x + 260, 230, tok::kT3, "ツールチップ");
    const paint::Rect tt = LR(e, x + 260, 262, 150, 32);
    paint::Elevated(e.dl, tt, PF(6), tok::kE1, PF(1));
    paint::FillRRect(e.dl, tt, RC(6), U(tok::kPopup));
    Txt(e, x + 270, 267, tok::kT1, "保存");
    const paint::Rect key = LR(e, x + 312, 267, 84, 22);
    paint::FillRRect(e.dl, key, RC(4), U(tok::kS1));
    paint::StrokeRRect(e.dl, key, RC(4), 1.0f, StrokeAlign::Inside, U(tok::kLineStrong));
    TxtC(e, key, tok::kT2, "Ctrl+S");

    // トースト（e2）
    Txt(e, x, 490, tok::kT3, "トースト（e2）");
    const paint::Rect t1 = LR(e, x + 8, 516, 424, 64);
    paint::Elevated(e.dl, t1, PF(8), tok::kE2, PF(1));
    paint::FillRRect(e.dl, t1, RC(8), U(tok::kPopup));
    paint::FillRRect(e.dl, paint::Rect{t1.x0, t1.y0 + PF(6), t1.x0 + PF(3), t1.y1 - PF(6)}, paint::Corners{}, U(tok::kOk));
    Icon(e, "check", 20, LR(e, x + 20, 530, 20, 20), tok::kOk);
    Txt(e, x + 52, 524, tok::kT1, "保存しました"); Txt(e, x + 52, 546, tok::kT3, "pbr_spheres.scene");
    const paint::Rect t2 = LR(e, x + 8, 596, 424, 90);
    paint::Elevated(e.dl, t2, PF(8), tok::kE2, PF(1));
    paint::FillRRect(e.dl, t2, RC(8), U(tok::kPopup));
    paint::FillRRect(e.dl, t2, RC(8), U(tok::kBadBg));
    paint::FillRRect(e.dl, paint::Rect{t2.x0, t2.y0 + PF(6), t2.x0 + PF(3), t2.y1 - PF(6)}, paint::Corners{}, U(tok::kBad));
    Icon(e, "error", 20, LR(e, x + 20, 610, 20, 20), tok::kBad);
    Txt(e, x + 52, 604, tok::kT1, "Lua エラー"); Txt(e, x + 52, 626, tok::kT3, "DbgTest.lua:6 nil value");
    Button(e, LR(e, x + 52, 650, 64, 28), "開く", nullptr, Ghost, Normal);
    Button(e, LR(e, x + 124, 650, 72, 28), "閉じる", nullptr, Ghost, Normal);

    // モーダル（e3）
    Txt(e, x, 704, tok::kT3, "モーダル（e3）");
    const paint::Rect md = LR(e, x + 8, 730, 300, 74);
    paint::Elevated(e.dl, md, PF(10), tok::kE3, PF(1));
    paint::FillRRect(e.dl, md, RC(10), U(tok::kPopup));
    Txt(e, x + 22, 740, tok::kT1, "シーンを保存しますか？");
    Button(e, LR(e, x + 22, 766, 70, 30), "保存", nullptr, Primary, Normal);
    Button(e, LR(e, x + 100, 766, 90, 30), "保存しない", nullptr, Std, Normal);
}

// ---- 列 4: 面の段 / 影 / 計器 / アイコン ----
void Column4(const Env& e, float x)
{
    Panel(e, x, 0, 440, 162, "面の段");
    struct S { const char* n; Rgba c; };
    const S tiers[12] = {{"groove", tok::kGroove}, {"s0", tok::kS0}, {"s1", tok::kS1}, {"s2", tok::kS2}, {"s3", tok::kS3}, {"s4", tok::kS4},
                         {"popup", tok::kPopup}, {"well", tok::kWell}, {"view", tok::kView}, {"sel", tok::kSel}, {"zebra", tok::kZebra}, {"code", tok::kCode}};
    for (int i = 0; i < 12; ++i)
    {
        const float sx = x + 14 + static_cast<float>(i % 6) * 68, sy = 34 + static_cast<float>(i / 6) * 60;
        const paint::Rect r = LR(e, sx, sy, 64, 52);
        paint::FillRRect(e.dl, r, RC(4), U(tiers[i].c));
        paint::StrokeRRect(e.dl, r, RC(4), 1.0f, StrokeAlign::Inside, U(tok::kLineStrong));
        Txt(e, sx + 6, sy + 28, tok::kT2, tiers[i].n);
    }

    Panel(e, x, 176, 440, 130, "影（e1 / e2 / e3）");
    const tok::Elevation* el[3] = {&tok::kE1, &tok::kE2, &tok::kE3};
    const char* en[3] = {"e1", "e2", "e3"};
    for (int i = 0; i < 3; ++i)
    {
        const paint::Rect r = LR(e, x + 40 + static_cast<float>(i) * 130, 204, 80, 50);
        paint::Elevated(e.dl, r, PF(8), *el[i], PF(0.4f));
        paint::FillRRect(e.dl, r, RC(8), U(tok::kPopup));
        TxtC(e, r, tok::kT2, en[i]);
    }

    Panel(e, x, 320, 440, 214, "計器");
    Cells(e, x + 16, 352, 5, 10, 12);
    Cells(e, x + 108, 352, 9, 10, 12);
    Cells(e, x + 200, 352, 12, 8, 12);
    Sparkline(e, x + 300, 344, 120, 28, 0.0f, false);
    Sparkline(e, x + 16, 386, 120, 28, 2.0f, false);
    Sparkline(e, x + 156, 386, 120, 28, 4.5f, true);
    Dial(e, x + 360, 466, 52, 0.62f);
    Txt(e, x + 14, 418, tok::kT3, "270° の文字盤");   // 目盛り（半径 44 の文字盤の上端は y=442）に重ならない位置
    Dial(e, x + 90, 488, 44, 0.30f);
    Dial(e, x + 220, 488, 44, 0.86f);
    Txt(e, x + 336, 508, tok::kT1, "062");

    Panel(e, x, 548, 440, 254, "アイコン（73 個 / 20px。右下は 16 / 20 / 24 / 32）");
    const int n = icons::Count();
    for (int i = 0; i < n; ++i)
    {
        const float ix = x + 16 + static_cast<float>(i % 15) * 28, iy = 580 + static_cast<float>(i / 15) * 28;
        icons::Atlas::Get().Draw(e.dl, i, 20, LP(e, ix, iy), U(tok::kT2));
    }
    const int pick = icons::Find("gauge");
    float sx = x + 290;
    for (int s : icons::kSizes)
    {
        icons::Atlas::Get().Draw(e.dl, pick, s, LP(e, sx, 750), U(tok::kT1));
        sx += static_cast<float>(s) + 8.0f;
    }
    Txt(e, x + 16, 764, tok::kT4, "16 / 20 / 24 / 32 px");
    paint::HLine(e.dl, e.o.x + P(x + 16), e.o.x + P(x + 424), e.o.y + P(744), U(tok::kLineHair));
}

} // namespace

double GalleryCpuMs() { return g_cpuMs; }

void DrawGallery(bool* open)
{
    if (!open || !*open) return;
    const auto t0 = std::chrono::steady_clock::now();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + P(8), vp->Pos.y + P(8)), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(vp->Size.x - P(16), vp->Size.y - P(16)), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(U(tok::kS0)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    const ImGuiWindowFlags fl = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize;
    if (ImGui::Begin("UI v2 ギャラリー（開発用）###UiV2Gallery", open, fl))
    {
        Env e;
        e.dl = ImGui::GetWindowDrawList();
        e.o = ImGui::GetCursorScreenPos();
        e.o.x += P(8);
        e.o.y += P(8);   // GetCursorScreenPos はスクロール済みの位置
        // ヘッダ（計測）
        const RendererStats& st = Renderer::Get().Stats();
        const std::string buf = (st.gpuMs >= 0.0)
            ? std::format("図形 {} / バッチ {} / GPU {:.3f} ms / CPU(記録) {:.3f} ms / CPU(ギャラリー) {:.3f} ms", st.shapes, st.batches, st.gpuMs, st.cpuRecordMs, g_cpuMs)
            : std::format("図形 {} / バッチ {} / CPU(記録) {:.3f} ms / CPU(ギャラリー) {:.3f} ms", st.shapes, st.batches, st.cpuRecordMs, g_cpuMs);
        e.dl->AddText(ImVec2(e.o.x + P(16), e.o.y + P(0)), U(tok::kT3), buf.c_str());
        Env body = e;
        body.o.y += P(26);
        for (int c = 0; c < 4; ++c)
        {
            const float colX = 0.0f + static_cast<float>(c) * 456.0f;
            switch (c)
            {
            case 0: Column1(body, colX); break;
            case 1: Column2(body, colX); break;
            case 2: Column3(body, colX); break;
            default: Column4(body, colX); break;
            }
        }
        ImGui::SetCursorScreenPos(ImVec2(e.o.x, e.o.y + P(26 + 820)));
        ImGui::Dummy(ImVec2(P(4 * 456 + 16), P(8)));

        static int s_frames = 0;
        if (++s_frames % 180 == 1)
            Logger::Info("UI v2 ギャラリー: {}", buf);
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    g_cpuMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

} // namespace dx12e::ui::v2
