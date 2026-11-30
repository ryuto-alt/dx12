// W2-A10 / RM-W2A3: ui::GaugeTicker（GG §4.19 生存ティック）と、進捗の置き換えの検査。窓も GPU も無しの ImGui コンテキストで描く。
//   gauge_ticker_event_driven: 時計（ImGui の時刻）を 10 秒進めても描く目盛りの位置・絵が変わらず、
//                              eventCount を 1 増やすと 1 目盛り進む（時間では回さない）
//   lint: src/editor と src/core に ImGui::ProgressBar の直接の呼び出しが 0 件。
//         進捗の部品（ProgressBar / ProgressGauge / GaugeSpinner / GaugeTicker）の呼び出しの行に GetTime() / clock:: が無い
//
// 実行: ctest --output-on-failure -R GaugeTicker

#include "editor/UiMotion.h"
#include "editor/UiWidgets.h"
#include "gui/UiClock.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>
#include <imgui_internal.h>
#pragma warning(pop)

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

using namespace dx12e;
namespace fs = std::filesystem;

namespace
{
int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)
#define CHECKF(cond, ...) do { if (!(cond)) { std::printf("FAIL %s:%d  ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); ++g_fail; } } while (0)

void AckTextures()
{
    for (ImTextureData* tex : ImGui::GetPlatformIO().Textures)
    {
        if (tex->Status == ImTextureStatus_WantCreate) { tex->SetTexID(static_cast<ImTextureID>(1)); tex->SetStatus(ImTextureStatus_OK); }
        else if (tex->Status == ImTextureStatus_WantUpdates) tex->SetStatus(ImTextureStatus_OK);
        else if (tex->Status == ImTextureStatus_WantDestroy && tex->UnusedFrames > 0) { tex->SetTexID(ImTextureID_Invalid); tex->SetStatus(ImTextureStatus_Destroyed); }
    }
}

struct Probe { int shown = 0; uint32_t drawHash = 0; };

// 1 フレーム描く。dt = このフレームで進める秒。ticker の目盛り（StepToward の shown）と、描いた頂点の位置のハッシュを返す。
Probe Frame(uint32_t events, float dt)
{
    ImGuiIO& io = ImGui::GetIO();
    io.DeltaTime = dt;
    io.DisplaySize = ImVec2(400, 300);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(400, 300));
    ImGui::Begin("t", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking);
    ui::GaugeTicker("##tick", events, 20.0f, 1.0);   // 経過秒は呼び出し側が渡す（固定）
    Probe p;
    p.shown = ui::anim::StepToward(ImGui::GetID("##tick"), static_cast<int>(events), ui::anim::dur::kProgressStep.ms, 12).shown;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    uint32_t h = 2166136261u;
    // 輪と針だけを見る（x < 30 = 窓の左端の 20px の輪。右の経過秒の文字は含めない。10 秒止まれば文字が「応答待ち」に変わるのは仕様）
    for (int i = 0; i < dl->VtxBuffer.Size; ++i)
    {
        const ImDrawVert& v = dl->VtxBuffer[i];
        if (v.pos.x >= 30.0f) continue;
        const float xy[2] = { v.pos.x, v.pos.y };
        const unsigned char* b = reinterpret_cast<const unsigned char*>(xy);
        for (size_t k = 0; k < sizeof(xy); ++k) { h ^= b[k]; h *= 16777619u; }
    }
    p.drawHash = h;
    ImGui::End();
    ImGui::Render();
    AckTextures();
    return p;
}

void TestEventDriven()
{
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.Fonts->AddFontDefault();
    io.IniFilename = nullptr;
    ui::anim::Reset();
    ui::anim::SetReduceMotionOverride(0);
    ui::anim::SetBackground(false);
    ui::anim::SetVirtualInput(false);
    ui::clock::SetDeterministic(false);   // 実時間（ImGui の時刻）。送りは時間で進む設定のまま検査する

    Probe a = Frame(3, 1.0f / 60.0f);                  // 初回は行き先そのまま
    CHECK(a.shown == 3);
    Probe b = Frame(4, 1.0f / 60.0f);                  // 出来事 1 件 → 1 目盛り
    CHECKF(b.shown == 4, "shown=%d", b.shown);
    CHECK(b.drawHash != a.drawHash);

    const double t0 = ImGui::GetTime();
    Probe c = Frame(4, 10.0f);                         // 時計を 10 秒進める（出来事なし）
    CHECK(ImGui::GetTime() - t0 >= 9.9);
    CHECK(c.shown == 4);
    CHECK(c.drawHash == b.drawHash);                   // 描く絵（針の位置）は同じ
    Probe c2 = Frame(4, 10.0f);
    CHECK(c2.shown == 4 && c2.drawHash == b.drawHash);

    Probe d = Frame(5, 1.0f / 60.0f);                  // 出来事を 1 増やすと 1 目盛り
    CHECKF(d.shown == 5, "shown=%d", d.shown);
    CHECK(d.drawHash != c2.drawHash);

    ui::anim::Reset();
    ImGui::DestroyContext(ctx);
}

// ---- lint ----
void ScanDir(const fs::path& dir, int& directProgressBar, int& timeDriven)
{
    std::error_code ec;
    if (!fs::exists(dir, ec)) { CHECKF(false, "dir not found: %s", dir.string().c_str()); return; }
    for (const auto& e : fs::recursive_directory_iterator(dir))
    {
        if (!e.is_regular_file()) continue;
        const std::string ext = e.path().extension().string();
        if (ext != ".cpp" && ext != ".h" && ext != ".inc") continue;
        std::ifstream f(e.path(), std::ios::binary);
        std::string line;
        int ln = 0;
        while (std::getline(f, line))
        {
            ++ln;
            const size_t cm = line.find("//");
            const std::string code = cm == std::string::npos ? line : line.substr(0, cm);
            if (code.find("ImGui::ProgressBar(") != std::string::npos)
            {
                ++directProgressBar;
                std::printf("ImGui::ProgressBar: %s:%d\n", e.path().string().c_str(), ln);
            }
            // 部品の呼び出し（DrawGaugeSpinner のような前置きの付く名前は数えない。そちらの経過秒は文字にしか使わない）
            const auto calls = [&](const char* name) {
                for (size_t q = code.find(name); q != std::string::npos; q = code.find(name, q + 1))
                    if (q == 0 || !(std::isalnum(static_cast<unsigned char>(code[q - 1])) || code[q - 1] == '_')) return true;
                return false;
            };
            const bool part = calls("ProgressBar(") || calls("ProgressGauge(") || calls("GaugeSpinner(") || calls("GaugeTicker(");
            if (part && (code.find("GetTime()") != std::string::npos || code.find("clock::") != std::string::npos))
            {
                ++timeDriven;
                std::printf("time-driven progress: %s:%d\n", e.path().string().c_str(), ln);
            }
        }
    }
}

void TestLint()
{
    const fs::path root = fs::path(UI_LINT_ROOT) / "src";
    int direct = 0, timeDriven = 0;
    ScanDir(root / "editor", direct, timeDriven);
    ScanDir(root / "core", direct, timeDriven);
    CHECKF(direct == 0, "ImGui::ProgressBar の直接の呼び出し: %d 件", direct);
    CHECKF(timeDriven == 0, "時刻で進捗の絵を決めている箇所: %d 件", timeDriven);
}
} // namespace

int main()
{
    TestEventDriven();
    TestLint();
    if (g_fail != 0) { std::printf("GaugeTickerTests: %d failure(s)\n", g_fail); return 1; }
    std::printf("GaugeTickerTests: OK\n");
    return 0;
}
