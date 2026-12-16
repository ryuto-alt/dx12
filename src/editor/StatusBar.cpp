#include "editor/StatusBar.h"
#include "gui/UiVersionText.h"
#include "editor/EditorChromeLogic.h"
#include "editor/EditorContext.h"
#include "editor/EditorTheme.h"
#include "editor/ThemeGraphite.gen.h"   // GgLayout / GgChrome の寸法と色だけ読む
#include "editor/UiMotion.h"
#include "editor/UiWidgets.h"
#include "editor/UiV2Editor.h"
#include "core/GameClock.h"
#include "core/Version.h"
#include "core/mcp/FleetGuard.h"        // QueryVideoMemoryMB
#include "ecs/components/GridPlane.h"
#include "ecs/components/NameTag.h"
#include <entt/entt.hpp>
#include "gui/UiClock.h"
#include "renderer/Camera.h"
#include "scene/Scene.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui_internal.h>
#pragma warning(pop)

#include <dxgi1_4.h>
#include <wrl/client.h>
#include <psapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace dx12e::status
{
namespace th = dx12e::theme;
namespace v2e = dx12e::ui::v2e;

namespace
{
ID3D12Device* g_device = nullptr;

struct Probe
{
    double nextAt = -1e18;
    double vramUsedMB = -1.0, vramBudgetMB = -1.0;
    double memMB = -1.0;
    std::string gpuName;
    bool gpuTried = false;
};
Probe g_probe;

std::string WideToUtf8(const wchar_t* w)
{
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    s.pop_back();
    return s;
}

// 1 秒に 1 回だけ OS に問い合わせる（毎フレーム DXGI を触らない）。
void RefreshProbe()
{
    const double now = ui::clock::Now();
    if (now < g_probe.nextAt) return;
    g_probe.nextAt = now + 1.0;
    if (g_device)
    {
        double u = -1.0, b = -1.0;
        if (fleet::QueryVideoMemoryMB(g_device, u, b)) { g_probe.vramUsedMB = u; g_probe.vramBudgetMB = b; }
        if (!g_probe.gpuTried)
        {
            g_probe.gpuTried = true;
            Microsoft::WRL::ComPtr<IDXGIFactory4> f;
            Microsoft::WRL::ComPtr<IDXGIAdapter1> a;
            if (SUCCEEDED(::CreateDXGIFactory1(IID_PPV_ARGS(&f))) &&
                SUCCEEDED(f->EnumAdapterByLuid(g_device->GetAdapterLuid(), IID_PPV_ARGS(&a))))
            {
                DXGI_ADAPTER_DESC1 d{};
                if (SUCCEEDED(a->GetDesc1(&d))) g_probe.gpuName = chrome::ShortGpuName(WideToUtf8(d.Description));
            }
        }
    }
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
        g_probe.memMB = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
}

// 右の帯の 1 項目（ラベル + 値 + 任意でミニゲージ）。
struct Seg
{
    const char* label = "";
    std::string value;
    int         cells = -1;       // ミニゲージの塗り数（-1 = ゲージ無し）
    int         spark = 0;        // UI v2: スパークライン（1 = FPS / 2 = ms の履歴）
    int         level = 0;        // 0 通常 / 1 警告 / 2 危険
    int         priority = 0;     // 小さいほど先に落とす
    bool        button = false;   // カメラ速度のボタン
    bool        git = false;      // Git の状態（押すと Git 窓を開く）
    float       w = 0.0f;
};

constexpr int kGaugeCells = 8;

// UI v2: ステータスバーのスパークライン用の履歴（直近 約 4 秒。毎フレーム 1 点）。
constexpr int kSparkN = 64;
float g_fpsHist[kSparkN] = {};
float g_msHist[kSparkN] = {};
int   g_histHead = 0, g_histCount = 0;
void PushHist(float fps, float ms)
{
    g_fpsHist[g_histHead] = fps; g_msHist[g_histHead] = ms;
    g_histHead = (g_histHead + 1) % kSparkN;
    if (g_histCount < kSparkN) ++g_histCount;
}
// 古い順に n 点（i = 0 が最古）。
float HistAt(const float* h, int i)
{
    const int start = (g_histHead - g_histCount + kSparkN) % kSparkN;
    return h[(start + i) % kSparkN];
}
} // namespace

void SetDevice(ID3D12Device* device) { if (device) g_device = device; }

float GraphiteHeightPx()
{
    if (v2e::On()) return ui::Px(v2e::v2::Metrics().statusBarH);   // UI v2: 標準 38 / 詰め 34
    const th::Spec& sp = th::CurrentSpec();
    return ui::Px(static_cast<float>(sp.gg ? sp.gg->layout.statusBarH : 22));
}

void CameraQuickPopupBody(Camera* camera, entt::registry& reg)
{
    ImGui::TextDisabled("カメラ");
    f32 speed = camera->GetMoveSpeed();
    ImGui::SetNextItemWidth(ui::Px(200.0f));
    // 対数目盛り: 遅い側(1〜10)を細かく、速い側(〜200)をざっくり動かせる
    if (ui::SliderFloat("移動速度", &speed, 0.2f, 200.0f, "%.1f m/s",
                        ImGuiSliderFlags_Logarithmic))
        camera->SetMoveSpeed(speed);

    struct Preset { const char* label; f32 speed; };
    static const Preset presets[] = {
        {"精密 1",  1.0f}, {"標準 5",  5.0f}, {"広域 20", 20.0f}, {"最速 80", 80.0f}};
    for (int i = 0; i < 4; ++i)
    {
        if (i > 0) ImGui::SameLine();
        if (ImGui::SmallButton(presets[i].label)) camera->SetMoveSpeed(presets[i].speed);
    }

    f32 sens = camera->GetMouseSensitivity();
    ImGui::SetNextItemWidth(ui::Px(200.0f));
    if (ui::SliderFloat("マウス感度", &sens, 0.0005f, 0.02f, "%.4f"))
        camera->SetMouseSensitivity(sens);

    // グリッド床の表示/非表示。UI やライティングを見るとき邪魔になるので手元に置く。
    ImGui::Separator();
    for (auto [e, gp] : reg.view<GridPlane>().each())
    {
        ui::Checkbox("グリッドを表示", &gp.enabled);
        break;   // グリッドは1枚だけ
    }
}

void RenderGraphite(const Input& in)
{
    const th::Spec& sp = th::CurrentSpec();
    if (!sp.gg || !in.ctx || !in.scene || !in.camera || !in.clock) return;
    const th::gg::GgSpec& gg = *sp.gg;
    EditorContext& ctx = *in.ctx;
    auto& reg = in.scene->GetRegistry();
    const bool det = ui::clock::Deterministic();
    if (!det) RefreshProbe();
    const bool v2 = v2e::On();
    const int nCells = v2 ? v2e::tok::kCellsDefault : kGaugeCells;
    if (v2 && !det && in.clock->GetFPS() > 0.0f) PushHist(in.clock->GetFPS(), 1000.0f / in.clock->GetFPS());

    const float H = GraphiteHeightPx();
    const ImGuiViewport* mainVp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(mainVp->Pos.x, mainVp->Pos.y + mainVp->Size.y - H), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(mainVp->Size.x, H), ImGuiCond_Always);
    ImGui::SetNextWindowViewport(mainVp->ID);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, th::Bg0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ui::Px(12.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ui::Px(8.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));   // 既定の最小サイズ（32）が 22px の帯を太らせない
    ImGui::Begin("##StatusBar", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoDocking   | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoNav       | ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoBringToFrontOnFocus);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    const float ww = ImGui::GetWindowSize().x;
    const float lineH = ImGui::GetTextLineHeight();
    const float textY = std::floor(wp.y + (H - lineH) * 0.5f);
    const ImU32 cText = ImGui::GetColorU32(th::Text), cDim = ImGui::GetColorU32(th::TextDim), cFaint = ImGui::GetColorU32(th::TextFaint);
    const float grooveH = ui::Px(12.0f);
    auto groove = [&](float gx)
    {
        const float y0 = std::floor(wp.y + (H - grooveH) * 0.5f);
        dl->AddRectFilled(ImVec2(std::floor(gx), y0), ImVec2(std::floor(gx) + th::HairPx(), y0 + grooveH), ImGui::GetColorU32(th::Border));
    };

    // ---- 左 ----
    const chrome::RunState rs = !in.isPlaying ? chrome::RunState::Edit
                              : (ctx.paused ? chrome::RunState::Paused : chrome::RunState::Play);
    float x = wp.x + ui::Px(12.0f);
    if (v2)
    {
        // A+: 状態の点（編集中 = 薄い点 / 再生中 = 黄 / 一時停止 = 橙）。左の棒は使わない。
        const v2e::tok::Rgba dc = rs == chrome::RunState::Play ? v2e::tok::kAcc : rs == chrome::RunState::Paused ? v2e::tok::kWarn : v2e::tok::kT3;
        v2e::paint::Circle(dl, x + ui::PxF(4.0f), wp.y + H * 0.5f, ui::PxF(3.5f), v2e::U(dc));
        x += ui::Px(14.0f);
    }
    else if (rs != chrome::RunState::Edit)
    {
        // 予算 09: 状態表示の左 2px（一時停止は破線 4/2）。再生中だけ出る＝編集中の黄には数えない。
        const float y0 = wp.y + ui::Px(4.0f), y1 = wp.y + H - ui::Px(4.0f);
        const ImU32 yc = ImGui::GetColorU32(th::Accent);
        if (rs == chrome::RunState::Play)
            ui::deco::NeedleBar(dl, ImVec2(x, y0), ImVec2(x + th::AccentPx(), y1), yc);
        else
        {
            const float dash = ui::Px(4.0f), gap = ui::Px(2.0f);
            for (float y = y0; y < y1; y += dash + gap)
                ui::deco::NeedleBar(dl, ImVec2(x, y), ImVec2(x + th::AccentPx(), (std::min)(y + dash, y1)), yc);
        }
        x += th::AccentPx() + ui::Px(6.0f);
    }
    const char* stateText = chrome::StateLabel(rs);
    dl->AddText(ImVec2(x, textY), rs == chrome::RunState::Edit ? cDim : cText, stateText);
    x += ImGui::CalcTextSize(stateText).x + ui::Px(10.0f);
    groove(x);
    x += ui::Px(10.0f);

    // 状態の次: 主ジョブの細型進捗（黄の指針）／「準備完了」
    const bool job = ctx.buildRunning || ctx.sceneLoadProgress >= 0.0f;
    if (job)
    {
        const float t = ctx.buildRunning ? ctx.buildFraction : ctx.sceneLoadProgress;
        const char* what = ctx.buildRunning ? "ビルド中" : "読み込み中";
        dl->AddText(ImVec2(x, textY), cText, what);
        x += ImGui::CalcTextSize(what).x + ui::Px(8.0f);
        const float barH = ui::Px(static_cast<float>(gg.layout.progressNeedleH - 2));
        ImGui::SetCursorScreenPos(ImVec2(x, std::floor(wp.y + (H - barH) * 0.5f)));
        ui::ProgressBar("##statusJob", t, ImVec2(ui::Px(120.0f), 0.0f), ui::ProgressState::Running, ui::ProgressRole::StatusJob);
        x += ui::Px(120.0f) + ui::Px(8.0f);
        char pct[16];
        std::snprintf(pct, sizeof(pct), "%3.0f%%", std::clamp(t, 0.0f, 1.0f) * 100.0f);
        ui::PushMono();
        dl->AddText(ImVec2(x, textY), cDim, pct);
        x += ImGui::CalcTextSize(pct).x + ui::Px(10.0f);
        ui::PopMono();
    }
    else
    {
        dl->AddText(ImVec2(x, textY), cFaint, "準備完了");
        x += ImGui::CalcTextSize("準備完了").x + ui::Px(10.0f);
    }
    const float leftEnd = x;

    // ---- 右（右端から詰める。収まらない項目は優先度の低い順に落とす）----
    size_t objCount = 0;
    for (auto [e, tag] : reg.view<const NameTag>().each())
    {
        (void)tag;
        if (!reg.all_of<GridPlane>(e)) ++objCount;
    }
    std::vector<Seg> segs;
    char buf[64];
    auto fmt = [&](const char* f, double v) { std::snprintf(buf, sizeof(buf), f, v); return std::string(buf); };
    const float fps = in.clock->GetFPS();
    {
        Seg s; s.label = "FPS"; s.priority = 8;
        s.value = det ? "—" : fmt("%.0f", fps);
        s.cells = det ? 0 : chrome::GaugeCells(fps, 144.0f, nCells);
        s.spark = v2 ? 1 : 0;
        segs.push_back(s);
    }
    {
        const float ms = fps > 0.0f ? 1000.0f / fps : 0.0f;
        Seg s; s.label = "ms"; s.priority = 5;
        s.value = det ? "—" : fmt("%.1f", ms);
        s.cells = det ? 0 : chrome::GaugeCells(ms, 33.3f, nCells);
        s.spark = v2 ? 2 : 0;
        s.level = det ? 0 : (ms > 33.3f ? 2 : (ms > 16.7f ? 1 : 0));
        segs.push_back(s);
    }
    {
        Seg s; s.label = "VRAM"; s.priority = 6;
        const float r = det ? -1.0f : chrome::VramRatio(g_probe.vramUsedMB, g_probe.vramBudgetMB);
        s.value = r < 0.0f ? "—" : fmt("%.1f GB", g_probe.vramUsedMB / 1024.0);
        s.cells = r < 0.0f ? 0 : chrome::GaugeCells(r, 1.0f, nCells);
        s.level = r < 0.0f ? 0 : chrome::VramLevel(r);
        segs.push_back(s);
    }
    {
        Seg s; s.label = "MEM"; s.priority = 3;
        s.value = (det || g_probe.memMB < 0.0) ? "—" : fmt("%.1f GB", g_probe.memMB / 1024.0);
        segs.push_back(s);
    }
    { Seg s; s.label = "obj"; s.priority = 4; s.value = fmt("%.0f", static_cast<double>(objCount)); segs.push_back(s); }
    { Seg s; s.label = "draws"; s.priority = 2; s.value = det ? "—" : fmt("%.0f", static_cast<double>(ctx.statDraws)); segs.push_back(s); }
    { Seg s; s.label = "culled"; s.priority = 1; s.value = det ? "—" : fmt("%.0f", static_cast<double>(ctx.statCulled)); segs.push_back(s); }
    {
        Seg s; s.label = "カメラ速度"; s.priority = 9; s.button = true;
        s.value = fmt("%.1f", in.camera->GetMoveSpeed());
        segs.push_back(s);
    }
    {
        Seg s; s.label = "DX12"; s.priority = 3;
        s.value = (det || g_probe.gpuName.empty()) ? std::string() : g_probe.gpuName;
        segs.push_back(s);
    }
    { Seg s; s.label = ""; s.priority = 7; s.value = chrome::DrawingNumber(ui::DisplayDrawingVersion()); segs.push_back(s); }
    if (!ctx.gitBar.text.empty())
    {
        // 段階 2 / 2-F: ブランチ・未コミット数・先行/遅れ。スナップショット由来の文字列だけで、描画のたびに git は起動しない
        Seg s; s.label = ""; s.priority = 10; s.git = true; s.value = ctx.gitBar.text;
        if (!ctx.gitBar.extra.empty()) s.value += "  " + ctx.gitBar.extra;   // CI の状態・競合の予報（GitHub / Git チーム窓が調べた分）
        s.level = (ctx.gitBar.level == 2 || ctx.gitBar.extraLevel == 2) ? 2 : 0;
        segs.insert(segs.begin(), s);
    }

    const float cellW = ui::Px(v2 ? v2e::tok::kCellW + v2e::tok::kCellGap : 5.0f), cellH = ui::Px(v2 ? v2e::tok::kCellH : 6.0f);
    const float sparkW = ui::Px(56.0f);
    const float gapIn = ui::Px(6.0f), gapSeg = ui::Px(20.0f);
    ui::PushMono();
    for (Seg& s : segs)
    {
        float w = 0.0f;
        if (*s.label) w += ImGui::CalcTextSize(s.label).x + (s.value.empty() ? 0.0f : gapIn);
        w += ImGui::CalcTextSize(s.value.c_str()).x;
        if (s.cells >= 0) w += gapIn + cellW * static_cast<float>(nCells);
        if (s.spark) w += gapIn + sparkW;
        if (s.button) w += ImGui::GetStyle().FramePadding.x * 2.0f;
        s.w = w;
    }
    ui::PopMono();
    const float rightEdge = wp.x + ww - ui::Px(12.0f);
    const float minLeft = leftEnd + ui::Px(180.0f);   // 選択名に最低限残す幅
    auto totalW = [&](const std::vector<bool>& flags)
    {
        float t = 0.0f; int n = 0;
        for (size_t i = 0; i < segs.size(); ++i) if (flags[i]) { t += segs[i].w; ++n; }
        return t + (n > 1 ? gapSeg * static_cast<float>(n - 1) : 0.0f);
    };
    std::vector<bool> on(segs.size(), true);
    while (rightEdge - totalW(on) < minLeft)
    {
        int drop = -1;
        for (size_t i = 0; i < segs.size(); ++i)
            if (on[i] && (drop < 0 || segs[i].priority < segs[static_cast<size_t>(drop)].priority)) drop = static_cast<int>(i);
        if (drop < 0) break;
        on[static_cast<size_t>(drop)] = false;
    }
    float rx = rightEdge - totalW(on);
    const float rightStart = rx;
    bool first = true;
    for (size_t i = 0; i < segs.size(); ++i)
    {
        if (!on[i]) continue;
        const Seg& s = segs[i];
        if (!first) groove(rx - gapSeg * 0.5f);
        first = false;
        float cx = rx;
        ui::PushMono();
        if (s.button)
        {
            ImGui::SetCursorScreenPos(ImVec2(cx, std::floor(wp.y + (H - (lineH + ui::Px(2.0f))) * 0.5f)));
            char lbl[96];
            std::snprintf(lbl, sizeof(lbl), "%s %s##camQuick", s.label, s.value.c_str());
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4());
            ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4());
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ui::Px(8.0f, 1.0f));
            const bool clicked = ui::v2::Button(lbl);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(3);
            if (clicked) ImGui::OpenPopup("##CamQuickSettings");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("カメラの移動速度（右ドラッグ中にホイールでも変えられます）");
        }
        else
        {
            if (*s.label)
            {
                dl->AddText(ImVec2(cx, textY), cFaint, s.label);
                cx += ImGui::CalcTextSize(s.label).x + (s.value.empty() ? 0.0f : gapIn);
            }
            const ImVec4& vc = s.level == 2 ? th::BadText : (s.level == 1 ? th::WarnText : th::Text);
            dl->AddText(ImVec2(cx, textY), s.level ? ImGui::GetColorU32(vc) : cDim, s.value.c_str());
            cx += ImGui::CalcTextSize(s.value.c_str()).x;
            if (s.git)
            {
                ImGui::SetCursorScreenPos(ImVec2(rx, wp.y));
                ImGui::InvisibleButton("##gitBadge", ImVec2((std::max)(1.0f, cx - rx), H));
                if (ImGui::IsItemClicked()) ctx.showVersionControl = true;
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", ctx.gitBar.tip.c_str());
            }
            if (s.cells >= 0)
            {
                cx += gapIn;
                const float by = std::floor(wp.y + (H - cellH) * 0.5f);
                if (v2)
                {
                    // A+: 12 セルの分割バー（4px + 2px のすき間、高さ 10）。予算線（太い 1 本）。超過のセルは橙。
                    const int limit = s.priority == 8 ? nCells : (s.priority == 5 ? nCells / 2 : (nCells * 5) / 6);
                    const float cw = ui::PxF(v2e::tok::kCellW), cg = ui::PxF(v2e::tok::kCellGap), ch = cellH;
                    const float by2 = std::floor(wp.y + (H - ch) * 0.5f);
                    for (int c = 0; c < nCells; ++c)
                    {
                        v2e::tok::Rgba col = c < s.cells ? v2e::tok::kCellOn : v2e::tok::kCellOff;
                        if (c < s.cells && s.label[0] == 'm' && c >= limit) col = v2e::tok::kWarn;
                        if (c < s.cells && s.label[0] == 'V' && c >= limit) col = v2e::tok::kWarn;
                        const float x0c = cx + (cw + cg) * static_cast<float>(c);
                        v2e::paint::FillRRect(dl, v2e::paint::Rect{x0c, by2, x0c + cw, by2 + ch}, v2e::paint::Corners::All(ui::PxF(1.0f)), v2e::U(col));
                    }
                    if (s.label[0] != 'F')
                    {
                        const float lx = cx + (cw + cg) * static_cast<float>(limit) - cg * 0.5f - ui::PxF(1.0f);
                        v2e::paint::FillRRect(dl, v2e::paint::Rect{lx, by2 - ui::PxF(3.0f), lx + ui::PxF(2.0f), by2 + ch + ui::PxF(3.0f)}, v2e::paint::Corners{}, v2e::U(v2e::tok::kT1));
                    }
                    cx += (cw + cg) * static_cast<float>(nCells);
                }
                else
                {
                    const ImU32 off = ImGui::GetColorU32(gg.chrome.tickMajor);
                    const ImU32 fill = ImGui::GetColorU32(s.level == 2 ? th::BadText : (s.level == 1 ? th::WarnText : th::Text));
                    for (int c = 0; c < kGaugeCells; ++c)
                    {
                        const float cx0 = std::floor(cx + cellW * static_cast<float>(c));
                        dl->AddRectFilled(ImVec2(cx0, by), ImVec2(cx0 + (std::max)(1.0f, cellW - th::HairPx() - 1.0f), by + cellH), c < s.cells ? fill : off);
                    }
                }
            }
            if (s.spark && g_histCount > 1)
            {
                // A+: 直近の履歴の折れ線（1.5px・終点の点・予算線）。FPS は 60 / ms は 16.7 を予算線にする。
                cx += gapIn;
                const float* hist = s.spark == 1 ? g_fpsHist : g_msHist;
                const float top = s.spark == 1 ? 144.0f : 33.3f, budget = s.spark == 1 ? 60.0f : 16.7f;
                const float sy0 = wp.y + ui::Px(4.0f), sy1 = wp.y + H - ui::Px(4.0f);
                auto Y = [&](float v) { return sy1 - (sy1 - sy0) * std::clamp(v / top, 0.0f, 1.0f); };
                v2e::paint::HLine(dl, cx, cx + sparkW, Y(budget), v2e::U(v2e::tok::kT4));
                float px = 0, py = 0;
                const bool over = s.level >= 1;
                for (int hi = 0; hi < g_histCount; ++hi)
                {
                    const float sx = cx + sparkW * static_cast<float>(hi) / static_cast<float>(kSparkN - 1);
                    const float sy = Y(HistAt(hist, hi));
                    if (hi > 0) v2e::paint::Line(dl, px, py, sx, sy, ui::PxF(1.5f), v2e::paint::Cap::Round, v2e::U(over ? v2e::tok::kWarn : v2e::tok::kT2));
                    px = sx; py = sy;
                }
                v2e::paint::Circle(dl, px, py, ui::PxF(2.2f), v2e::U(over ? v2e::tok::kWarn : v2e::tok::kT1));
                cx += sparkW;
            }
        }
        ui::PopMono();
        rx += s.w + gapSeg;
    }

    // ---- 左の続き: 選択名（右の帯との間に収まる分だけ）----
    {
        const float maxX = rightStart - ui::Px(12.0f);
        if (maxX > x + ui::Px(24.0f))
        {
            dl->PushClipRect(ImVec2(x, wp.y), ImVec2(maxX, wp.y + H), true);
            if (ctx.HasSelection() && reg.valid(ctx.selectedEntity) && reg.all_of<NameTag>(ctx.selectedEntity))
            {
                std::string name = reg.get<NameTag>(ctx.selectedEntity).name;
                if (ctx.selectedEntities.size() > 1) name += "  +" + std::to_string(ctx.selectedEntities.size() - 1) + " 件";
                dl->AddText(ImVec2(x, textY), cDim, name.c_str());
            }
            else
                dl->AddText(ImVec2(x, textY), cFaint, "選択なし");
            dl->PopClipRect();
        }
    }

    if (ImGui::BeginPopup("##CamQuickSettings"))
    {
        CameraQuickPopupBody(in.camera, reg);
        ImGui::EndPopup();
    }

    ImGui::End();
    ImGui::PopStyleVar(5);
    ImGui::PopStyleColor();
}

} // namespace dx12e::status
