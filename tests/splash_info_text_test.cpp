// 起動画面の表題欄・版情報の文言（core/SplashInfoText.h。ヘッダオンリー・GPU 不要）。
#include <cstdio>
#include <string>

#include "core/SplashInfoText.h"

namespace sp = dx12e::splash;

static int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(cond)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

int main()
{
    CHECK(sp::DrawingNumberFromVersion(L"3.0.0") == L"UN-3.0.0");
    CHECK(sp::DrawingNumberFromVersion(L"v3.0.0-pre") == L"UN-3.0.0");
    CHECK(sp::DrawingNumberFromVersion(L"V2.6.1+build5") == L"UN-2.6.1");
    CHECK(sp::DrawingNumberFromVersion(L"3.1") == L"UN-3.1.0");
    CHECK(sp::DrawingNumberFromVersion(L"10.20.30") == L"UN-10.20.30");
    CHECK(sp::DrawingNumberFromVersion(L"") == L"UN-0.0.0");
    CHECK(sp::DrawingNumberFromVersion(L"abc") == L"UN-0.0.0");

    // NVIDIA: 32.0.15.8142 -> 581.42 / 31.0.15.5123 -> 551.23
    CHECK(sp::FormatDriverVersion(0x10DE, 32, 0, 15, 8142) == L"581.42");
    CHECK(sp::FormatDriverVersion(0x10DE, 31, 0, 15, 5123) == L"551.23");
    CHECK(sp::FormatDriverVersion(0x10DE, 32, 0, 15, 6094) == L"560.94");
    CHECK(sp::FormatDriverVersion(0x1002, 31, 0, 21, 1001) == L"31.0.21.1001");   // AMD は生
    CHECK(sp::FormatDriverVersion(0x8086, 0, 0, 0, 0) == L"unknown");

    CHECK(sp::FormatGpuLine(L"NVIDIA GeForce RTX 5060", 8ull << 30, L"581.42") == L"NVIDIA GeForce RTX 5060 · 8 GB · Driver 581.42");
    CHECK(sp::FormatGpuLine(L"Microsoft Basic Render Driver", 0, L"10.0.1.2") == L"Microsoft Basic Render Driver · Driver 10.0.1.2");
    CHECK(sp::FormatGpuLine(L"WARP", 0, L"—") == L"WARP · Driver —");   // WARP の行（GaugeSurface::GpuInfoLine）
    CHECK(sp::FormatGpuLine(L"", 0, L"") == L"GPU · Driver unknown");

    std::printf("SplashInfoTextTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
