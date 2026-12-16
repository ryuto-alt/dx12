#include "editor/panels/ProfilerPanel.h"

#include "editor/EditorContext.h"
#include "editor/UiType.h"
#include "editor/UiV2Editor.h"
#include "editor/UiWidgets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>
#include <string>
#include <vector>

namespace dx12e
{
namespace profiler
{
Stats Compute(const float* frameMs, int n, float budgetMs)
{
    Stats s;
    std::vector<float> v;
    v.reserve(static_cast<size_t>(std::max(n, 0)));
    for (int i = 0; i < n; ++i) if (frameMs[i] > 0.0f) v.push_back(frameMs[i]);
    s.count = static_cast<int>(v.size());
    if (v.empty()) return s;
    double sum = 0.0;
    int within = 0;
    for (float f : v) { sum += f; if (f <= budgetMs) ++within; else ++s.over; }
    s.avg = static_cast<float>(sum / static_cast<double>(v.size()));
    s.within = static_cast<float>(within) / static_cast<float>(v.size());
    std::sort(v.begin(), v.end());
    auto pct = [&](float p) {
        const size_t i = static_cast<size_t>(std::min<double>(static_cast<double>(v.size() - 1), std::floor(p * static_cast<double>(v.size() - 1) + 0.5)));
        return v[i];
    };
    s.p95 = pct(0.95f);
    s.p99 = pct(0.99f);
    s.worst = v.back();
    s.low1Fps = s.p99 > 0.0f ? 1000.0f / s.p99 : 0.0f;
    return s;
}
} // namespace profiler

namespace
{
namespace v2e = ::dx12e::ui::v2e;
namespace tok = ::dx12e::ui::v2e::tok;

constexpr float kBudgetMs = 16.6f;
constexpr float kOverMs = kBudgetMs * 1.1f;   // 予算を 1 割超えたら「超過」（VSync の揺れで毎フレームが橙にならないように）
constexpr u32 kMaxFrames = 240;

float P(float l) { return v2e::PF(l); }
ImU32 U(tok::Rgba c) { return v2e::U(c); }
ImU32 UA(tok::Rgba c, float a) { return v2e::UA(c, a); }

const char* const kCpuNames[CpuScopeCount] = {
    "Update", "BuildList", "ListSort", "ShadowRec", "MainRec", "EditorUi", "Picking", "Gizmo", "Lights", "Prepass", "ImGui", "Mcp", "RtFeed", "RtBuild",
};
const char* const kGpuNames[PerfGpuGroupCount] = {
    "\xe5\xbd\xb1", "\xe3\x83\x97\xe3\x83\xaa\xe3\x83\x91\xe3\x82\xb9", "\xe3\x83\xa9\xe3\x82\xa4\xe3\x83\x86\xe3\x82\xa3\xe3\x83\xb3\xe3\x82\xb0 + RT",
    "\xe3\x83\xa1\xe3\x82\xa4\xe3\x83\xb3", "\xe3\x83\x9d\xe3\x82\xb9\xe3\x83\x88", "UI",
};
const tok::Rgba kGpuCols[PerfGpuGroupCount] = {tok::kInfo, tok::kOk, tok::kWarn, tok::kBad, tok::kT1, tok::kT4};

struct State
{
    PerfViewFrame frames[kMaxFrames];
    u32 n = 0;
    u64 firstNo = 0;
    int pinned = -1;   // 押して固定したフレーム（-1 = 最新 / ホバー）
};
State& S() { static State s; return s; }

void Mono(ImDrawList* dl, ImVec2 p, tok::Rgba c, const std::string& s)
{
    ui::PushMono();
    dl->AddText(p, U(c), s.c_str());
    ui::PopMono();
}
float MonoW(const std::string& s)
{
    ui::PushMono();
    const float w = ImGui::CalcTextSize(s.c_str()).x;
    ui::PopMono();
    return w;
}
std::string Ms(float v) { return std::format("{:.2f}", static_cast<double>(v)); }
} // namespace

void RenderProfilerPanel(EditorContext& ctx)
{
    if (!ctx.showProfiler) return;
    ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 want(std::min(vp->Size.x - P(80.0f), P(1500.0f)), std::min(vp->Size.y - P(80.0f), P(900.0f)));
    ImGui::SetNextWindowSize(want, ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    const bool open = ImGui::Begin("\xe3\x83\x97\xe3\x83\xad\xe3\x83\x95\xe3\x82\xa1\xe3\x82\xa4\xe3\x83\xa9###Profiler", &ctx.showProfiler,
                                   ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    if (!open) { ImGui::End(); return; }

    v2e::MarkFloatingTool();
    State& st = S();
    st.n = ctx.perfHistory ? ctx.perfHistory(st.frames, kMaxFrames, &st.firstNo) : 0;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    // タイトルバーの下から描く（余白 0 なのでカーソルの位置 = 内容の左上）
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const ImVec2 size(ImGui::GetWindowSize().x, ImGui::GetWindowPos().y + ImGui::GetWindowSize().y - o.y);
    const float lineH = ImGui::GetTextLineHeight();
    dl->AddRectFilled(o, ImVec2(o.x + size.x, o.y + size.y), U(tok::kS1));

    if (st.n == 0)
    {
        dl->AddText(ImVec2(o.x + P(28.0f), o.y + P(60.0f)), U(tok::kT3), "\xe8\xa8\x88\xe6\xb8\xac\xe5\x80\xa4\xe3\x81\x8c\xe3\x81\x82\xe3\x82\x8a\xe3\x81\xbe\xe3\x81\x9b\xe3\x82\x93\xe3\x80\x82");
        ImGui::End();
        return;
    }

    std::vector<float> ft(st.n);
    for (u32 i = 0; i < st.n; ++i) ft[i] = st.frames[i].frameMs;
    const profiler::Stats stats = profiler::Compute(ft.data(), static_cast<int>(st.n), kOverMs);

    // ---- 選択フレーム ----
    const float padX = P(28.0f);
    const float chartTop = o.y + P(74.0f);
    const float chartH = P(250.0f);
    const float axisW = P(52.0f);
    const float cx0 = o.x + padX + axisW, cx1 = o.x + size.x - padX;
    const float slot = (cx1 - cx0) / static_cast<float>(kMaxFrames);
    // 右詰め（新しいフレームが右）。足りない分は左が空く。
    const float chartLeft = cx1 - slot * static_cast<float>(st.n);

    int sel = st.pinned >= 0 && st.pinned < static_cast<int>(st.n) ? st.pinned : static_cast<int>(st.n) - 1;
    const ImVec2 mouse = ImGui::GetMousePos();
    const bool overChart = ImGui::IsWindowHovered() && mouse.x >= chartLeft && mouse.x < cx1 && mouse.y >= chartTop && mouse.y <= chartTop + chartH;
    if (overChart)
    {
        const int hv = std::clamp(static_cast<int>((mouse.x - chartLeft) / slot), 0, static_cast<int>(st.n) - 1);
        sel = hv;
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) st.pinned = (st.pinned == hv) ? -1 : hv;
    }
    const PerfViewFrame& sf = st.frames[sel];

    // 見出し行
    {
        ImVec2 p(o.x + padX, o.y + P(22.0f));
        ui::PushBold();
        dl->AddText(p, U(tok::kT1), "\xe3\x83\x95\xe3\x83\xac\xe3\x83\xbc\xe3\x83\xa0\xe6\x99\x82\xe9\x96\x93");
        const float hw = ImGui::CalcTextSize("\xe3\x83\x95\xe3\x83\xac\xe3\x83\xbc\xe3\x83\xa0\xe6\x99\x82\xe9\x96\x93").x;
        ui::PopBold();
        p.x += hw + P(22.0f);
        auto kv = [&](const char* k, const std::string& v) {
            dl->AddText(p, U(tok::kT3), k);
            p.x += ImGui::CalcTextSize(k).x + P(8.0f);
            Mono(dl, p, tok::kT1, v);
            p.x += MonoW(v) + P(6.0f);
            dl->AddText(p, U(tok::kT3), "ms");
            p.x += ImGui::CalcTextSize("ms").x + P(24.0f);
        };
        dl->AddText(p, U(tok::kT3), "\xe9\x81\xb8\xe6\x8a\x9e");
        p.x += ImGui::CalcTextSize("\xe9\x81\xb8\xe6\x8a\x9e").x + P(8.0f);
        const std::string no = std::format("#{}", st.firstNo + static_cast<u64>(sel));
        Mono(dl, p, tok::kT1, no);
        p.x += MonoW(no) + P(24.0f);
        kv("\xe3\x83\x95\xe3\x83\xac\xe3\x83\xbc\xe3\x83\xa0", Ms(sf.frameMs));
        kv("CPU", Ms(sf.workMs));
        kv("GPU", Ms(sf.gpuTotalMs));
        // 右端: 予算・超過
        const std::string over = std::format("{}", stats.over);
        const std::string tot = std::format("/ {}", stats.count);
        const float rw = ImGui::CalcTextSize("\xe8\xb6\x85\xe9\x81\x8e").x + MonoW(over) + MonoW(tot) + P(70.0f);
        float rx = o.x + size.x - padX - rw;
        dl->AddRectFilled(ImVec2(rx, p.y + lineH * 0.5f - P(4.0f)), ImVec2(rx + P(8.0f), p.y + lineH * 0.5f + P(4.0f)), U(tok::kWarn), P(2.0f));
        rx += P(16.0f);
        dl->AddText(ImVec2(rx, p.y), U(tok::kT3), "\xe8\xb6\x85\xe9\x81\x8e");
        rx += ImGui::CalcTextSize("\xe8\xb6\x85\xe9\x81\x8e").x + P(8.0f);
        Mono(dl, ImVec2(rx, p.y), tok::kT1, over);
        rx += MonoW(over) + P(8.0f);
        Mono(dl, ImVec2(rx, p.y), tok::kT3, tot);
        // 予算
        const std::string bud = std::format("\xe4\xba\x88\xe7\xae\x97 {:.1f} ms", static_cast<double>(kBudgetMs));
        const float bw = ImGui::CalcTextSize(bud.c_str()).x + P(30.0f);
        const float bx = o.x + size.x - padX - rw - bw - P(24.0f);
        dl->AddLine(ImVec2(bx, p.y + lineH * 0.5f), ImVec2(bx + P(20.0f), p.y + lineH * 0.5f), U(tok::kT2), 1.0f);
        dl->AddText(ImVec2(bx + P(28.0f), p.y), U(tok::kT3), bud.c_str());
    }

    // ---- 棒グラフ ----
    float yMax = 33.3f;
    for (u32 i = 0; i < st.n; ++i) yMax = std::max(yMax, ft[i]);
    yMax = std::ceil(yMax / 8.3f) * 8.3f;
    const auto yOf = [&](float ms) { return chartTop + chartH - std::min(ms, yMax) / yMax * chartH; };
    for (int g = 0; g <= 4; ++g)
    {
        const float v = yMax * static_cast<float>(g) / 4.0f;
        const float y = std::floor(yOf(v)) + 0.5f;
        if (g > 0) dl->AddLine(ImVec2(cx0, y), ImVec2(cx1, y), UA(tok::kLineHair, 0.8f), 1.0f);
        const std::string lab = std::format("{:g}", std::round(static_cast<double>(v) * 10.0) / 10.0);
        const float lw = MonoW(lab);
        Mono(dl, ImVec2(cx0 - P(10.0f) - lw, y - lineH * 0.5f), tok::kT3, lab);
    }
    dl->AddLine(ImVec2(cx0, std::floor(chartTop + chartH) + 0.5f), ImVec2(cx1, std::floor(chartTop + chartH) + 0.5f), U(tok::kLineStrong), 1.0f);
    const float barW = std::max(1.0f, slot - std::max(1.0f, std::floor(slot * 0.25f)));
    for (u32 i = 0; i < st.n; ++i)
    {
        const float x = chartLeft + slot * static_cast<float>(i);
        const float f = ft[i];
        if (f <= 0.0f) continue;
        const bool isSel = static_cast<int>(i) == sel;
        const tok::Rgba c = isSel ? tok::kT1 : (f > kOverMs ? tok::kWarn : tok::kLineRing);
        dl->AddRectFilled(ImVec2(x, yOf(f)), ImVec2(x + barW, chartTop + chartH), U(c));
    }
    {
        const float y = std::floor(yOf(kBudgetMs)) + 0.5f;
        dl->AddLine(ImVec2(cx0, y), ImVec2(cx1, y), U(tok::kT2), 1.0f);
    }
    // 軸（フレーム番号）
    for (u32 i = 0; i < st.n; i += 30)
    {
        const std::string lab = std::format("#{}", st.firstNo + static_cast<u64>(i));
        Mono(dl, ImVec2(chartLeft + slot * static_cast<float>(i), chartTop + chartH + P(8.0f)), tok::kT3, lab);
    }
    if (overChart || st.pinned >= 0)
    {
        const float x = chartLeft + slot * static_cast<float>(sel);
        const std::string lab = std::format("{:.2f} ms", static_cast<double>(ft[static_cast<size_t>(sel)]));
        const float lw = MonoW(lab);
        Mono(dl, ImVec2(std::clamp(x - lw * 0.5f, cx0, cx1 - lw), chartTop - lineH - P(2.0f)), tok::kT1, lab);
    }

    // ---- 下段: 左 = CPU ブロック表 / 右 = GPU パス + 予算ゲージ ----
    const float lowTop = chartTop + chartH + P(46.0f);
    const float rightW = P(560.0f);
    const float lowBottom = o.y + size.y;
    dl->AddLine(ImVec2(o.x, lowTop), ImVec2(o.x + size.x, lowTop), U(tok::kLineHair), 1.0f);
    const float splitX = o.x + size.x - rightW;
    dl->AddLine(ImVec2(splitX, lowTop), ImVec2(splitX, lowBottom), U(tok::kLineHair), 1.0f);

    // CPU 表
    {
        const float x0 = o.x + padX, x1 = splitX - padX;
        float y = lowTop + P(16.0f);
        const float colSelf = x1 - P(250.0f), colBar = x1 - P(150.0f);
        dl->AddText(ImVec2(x0, y), U(tok::kT3), "CPU \xe3\x83\x96\xe3\x83\xad\xe3\x83\x83\xe3\x82\xaf");
        {
            const char* h = "\xe6\x99\x82\xe9\x96\x93 ms";
            dl->AddText(ImVec2(colSelf, y), U(tok::kT3), h);
            dl->AddText(ImVec2(colBar, y), U(tok::kT3), "\xe5\x89\xb2\xe5\x90\x88");
        }
        y += lineH + P(12.0f);
        dl->AddLine(ImVec2(x0, y), ImVec2(x1, y), U(tok::kLineHair), 1.0f);
        const float rowH = P(36.0f);
        // 大きい順
        std::vector<u32> order;
        for (u32 k = 0; k < CpuScopeCount; ++k) order.push_back(k);
        std::sort(order.begin(), order.end(), [&](u32 a, u32 b) { return sf.cpuMs[a] > sf.cpuMs[b]; });
        const float total = std::max(sf.workMs, 0.001f);
        for (u32 k : order)
        {
            if (y + rowH > lowBottom - P(8.0f)) break;
            const float v = sf.cpuMs[k];
            ui::PushMono();
            dl->AddText(ImVec2(x0, y + (rowH - ImGui::GetTextLineHeight()) * 0.5f), U(v > 0.0f ? tok::kT1 : tok::kT3), kCpuNames[k]);
            ui::PopMono();
            const std::string ms = Ms(v);
            Mono(dl, ImVec2(colSelf + P(70.0f) - MonoW(ms), y + (rowH - lineH) * 0.5f), tok::kT1, ms);
            const float frac = std::clamp(v / total, 0.0f, 1.0f);
            const float bx0 = colBar, bx1 = colBar + P(70.0f);
            dl->AddRectFilled(ImVec2(bx0, y + rowH * 0.5f - P(2.0f)), ImVec2(bx1, y + rowH * 0.5f + P(2.0f)), U(tok::kS3), P(2.0f));
            if (frac > 0.0f) dl->AddRectFilled(ImVec2(bx0, y + rowH * 0.5f - P(2.0f)), ImVec2(bx0 + (bx1 - bx0) * frac, y + rowH * 0.5f + P(2.0f)), U(tok::kT2), P(2.0f));
            const std::string pc = std::format("{:.1f}%", static_cast<double>(frac * 100.0f));
            Mono(dl, ImVec2(x1 - MonoW(pc), y + (rowH - lineH) * 0.5f), tok::kT2, pc);
            y += rowH;
            dl->AddLine(ImVec2(x0, y), ImVec2(x1, y), UA(tok::kLineHair, 0.6f), 1.0f);
        }
    }

    // GPU パス
    {
        const float x0 = splitX + padX, x1 = o.x + size.x - padX;
        float y = lowTop + P(16.0f);
        ui::PushBold();
        dl->AddText(ImVec2(x0, y), U(tok::kT1), "GPU \xe3\x83\x91\xe3\x82\xb9");
        ui::PopBold();
        const std::string gt = Ms(sf.gpuTotalMs);
        Mono(dl, ImVec2(x1 - MonoW(gt) - P(26.0f), y), tok::kT1, gt);
        dl->AddText(ImVec2(x1 - P(20.0f), y), U(tok::kT3), "ms");
        y += lineH + P(14.0f);
        float sum = 0.0f;
        for (u32 g = 0; g < PerfGpuGroupCount; ++g) sum += sf.gpu[g];
        const float denom = std::max(sum, 0.0001f);
        {
            float bx = x0;
            const float bh = P(22.0f);
            dl->AddRectFilled(ImVec2(x0, y), ImVec2(x1, y + bh), U(tok::kS3), P(3.0f));
            for (u32 g = 0; g < PerfGpuGroupCount; ++g)
            {
                const float w = (x1 - x0) * sf.gpu[g] / denom;
                if (w < 1.0f) continue;
                dl->AddRectFilled(ImVec2(bx, y), ImVec2(bx + w - P(1.0f), y + bh), U(kGpuCols[g]));
                bx += w;
            }
            y += bh + P(14.0f);
        }
        for (u32 g = 0; g < PerfGpuGroupCount; ++g)
        {
            dl->AddRectFilled(ImVec2(x0, y + lineH * 0.5f - P(6.0f)), ImVec2(x0 + P(12.0f), y + lineH * 0.5f + P(6.0f)), U(kGpuCols[g]), P(2.0f));
            dl->AddText(ImVec2(x0 + P(26.0f), y), U(tok::kT1), kGpuNames[g]);
            const std::string ms = Ms(sf.gpu[g]);
            Mono(dl, ImVec2(x1 - P(100.0f) - MonoW(ms) + P(40.0f), y), tok::kT1, ms);
            const std::string pc = std::format("{:.1f}%", static_cast<double>(sf.gpu[g] / denom * 100.0f));
            Mono(dl, ImVec2(x1 - MonoW(pc), y), tok::kT3, pc);
            y += lineH + P(8.0f);
        }
        y += P(8.0f);
        dl->AddLine(ImVec2(splitX, y), ImVec2(o.x + size.x, y), U(tok::kLineHair), 1.0f);
        y += P(16.0f);
        ui::PushBold();
        dl->AddText(ImVec2(x0, y), U(tok::kT1), "\xe3\x83\x95\xe3\x83\xac\xe3\x83\xbc\xe3\x83\xa0\xe4\xba\x88\xe7\xae\x97");
        ui::PopBold();
        y += lineH + P(10.0f);

        // ゲージ
        const float r = std::min(P(96.0f), std::max(P(40.0f), (lowBottom - y - P(24.0f)) * 0.5f));
        const ImVec2 c(x0 + r + P(8.0f), y + r + P(6.0f));
        constexpr float kPi = 3.14159265f;
        const float a0 = 0.75f * kPi, a1 = 2.25f * kPi;
        dl->PathArcTo(c, r, a0, a1, 48);
        dl->PathStroke(U(tok::kS4), 0, P(7.0f));
        const float pct = std::clamp(stats.within, 0.0f, 1.0f);
        if (pct > 0.0f)
        {
            dl->PathArcTo(c, r, a0, a0 + (a1 - a0) * pct, 48);
            dl->PathStroke(U(tok::kAcc), 0, P(7.0f));
        }
        for (int t = 0; t <= 20; ++t)
        {
            const float a = a0 + (a1 - a0) * static_cast<float>(t) / 20.0f;
            const float r0 = r + P(9.0f), r1 = r + P(9.0f) + ((t % 5 == 0) ? P(7.0f) : P(4.0f));
            dl->AddLine(ImVec2(c.x + std::cos(a) * r0, c.y + std::sin(a) * r0), ImVec2(c.x + std::cos(a) * r1, c.y + std::sin(a) * r1), UA(tok::kT3, 0.6f), 1.0f);
        }
        const float na = a0 + (a1 - a0) * pct;
        dl->AddLine(c, ImVec2(c.x + std::cos(na) * (r - P(10.0f)), c.y + std::sin(na) * (r - P(10.0f))), U(tok::kAcc), P(2.0f));
        dl->AddCircleFilled(c, P(5.0f), U(tok::kAcc));
        {
            const std::string pv = std::format("{}", static_cast<int>(pct * 100.0f + 0.5f));
            ui::type::Push(ui::type::Role::H1);
            const float tw = ImGui::CalcTextSize(pv.c_str()).x;
            dl->AddText(ImVec2(c.x - tw * 0.5f - P(6.0f), c.y + r * 0.35f), U(tok::kT1), pv.c_str());
            ui::type::Pop();
            dl->AddText(ImVec2(c.x + tw * 0.5f, c.y + r * 0.35f + P(8.0f)), U(tok::kT3), "%");
        }
        // 統計
        const float sx = c.x + r + P(40.0f);
        const struct { const char* k; float v; bool fps; } rows[] = {
            {"\xe5\xb9\xb3\xe5\x9d\x87", stats.avg, false}, {"p95", stats.p95, false}, {"p99", stats.p99, false},
            {"\xe6\x9c\x80\xe6\x82\xaa", stats.worst, false}, {"1% \xe4\xbd\x8e fps", stats.low1Fps, true},
        };
        float ry = y + P(2.0f);
        for (const auto& rw : rows)
        {
            dl->AddText(ImVec2(sx, ry), U(tok::kT3), rw.k);
            const std::string v = rw.fps ? std::format("{:.1f}", static_cast<double>(rw.v)) : Ms(rw.v);
            Mono(dl, ImVec2(x1 - (rw.fps ? 0.0f : P(26.0f)) - MonoW(v), ry), tok::kT1, v);
            if (!rw.fps) dl->AddText(ImVec2(x1 - P(20.0f), ry), U(tok::kT3), "ms");
            ry += lineH + P(8.0f);
        }
    }

    ImGui::End();
}

} // namespace dx12e
