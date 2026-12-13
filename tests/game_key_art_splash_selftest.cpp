// キーアート起動スプラッシュのモジュール（core/GameKeyArtSplash.cpp。Win32 + WIC だけに依存）の実スレッド検査。
//   窓は作らない（KeyArtConfig::noShow）。専用スレッドの WIC デコード・状態遷移・callback の呼び出し元と回数・最低表示時間を確かめる。
//   プレビュー PNG の描画（RenderToPng。実窓と同じ描画関数）も通す。エンジン本体・GPU は使わない。
#include "core/GameKeyArtSplash.h"
#include "core/KeyArtSplashLogic.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace ka = dx12e::keyart;

namespace
{
int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)

double ProcessAgeMs()
{
    FILETIME c, e, k, u, now;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    GetSystemTimeAsFileTime(&now);
    auto v = [](FILETIME f) { return static_cast<double>((static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime); };
    return (v(now) - v(c)) * 1e-4;
}

// 640x360 のグラデーション。四隅は透明（形抜きの PNG）
std::vector<std::uint8_t> MakePng(int w, int h)
{
    std::vector<std::uint8_t> px(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            std::uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 4];
            const bool corner = (x < 20 && y < 20) || (x >= w - 20 && y < 20);
            p[0] = static_cast<std::uint8_t>(60 + 120 * x / w);
            p[1] = static_cast<std::uint8_t>(40 + 150 * y / h);
            p[2] = 200;
            p[3] = corner ? 0 : 255;
            if (corner) p[0] = p[1] = p[2] = 0;
        }
    std::vector<std::uint8_t> png;
    if (!ka::EncodePngBgra(px, w, h, png)) png.clear();
    return png;
}

void WaitInactive(int ms = 2000)
{
    for (int i = 0; i < ms / 5 && ka::IsActive(); ++i) Sleep(5);
}

ka::KeyArtConfig Cfg(int showAfterMs, int minShowMs)
{
    ka::KeyArtConfig c;
    c.title = L"Test";
    c.showAfterMs = showAfterMs;
    c.minShowMs = minShowMs;
    c.noShow = true;
    return c;
}

void Test_Fast()
{
    // 速い起動: showAfterMs より前に Finish → 一度も出さず、callback はその場で（呼んだスレッドで）1 回
    const auto png = MakePng(640, 360);
    CHECK(!png.empty());
    ka::KeyArtConfig cfg = Cfg(static_cast<int>(ProcessAgeMs()) + 4000, 1000);
    CHECK(ka::Start(cfg, png));
    std::atomic<int> calls{ 0 };
    const DWORD tid = GetCurrentThreadId();
    DWORD cbTid = 0;
    ka::Finish([&] { ++calls; cbTid = GetCurrentThreadId(); });
    CHECK(calls == 1 && cbTid == tid);
    CHECK(!ka::WasShown());
    WaitInactive();
    CHECK(!ka::IsActive());
    for (int i = 0; i < 20; ++i) { ka::PumpMainThread(); Sleep(5); }
    CHECK(calls == 1);                 // 二度と呼ばない
    CHECK(!ka::WasShown() && ka::FirstShownProcessMs() < 0.0);
    ka::Shutdown();
}

void Test_Slow()
{
    // 遅い起動: 出す → Finish が来ても minShowMs は見せる → PumpMainThread（メインスレッド）で callback が 1 回だけ
    const auto png = MakePng(640, 360);
    const double startAge = ProcessAgeMs();
    ka::KeyArtConfig cfg = Cfg(static_cast<int>(startAge) + 120, 400);
    CHECK(ka::Start(cfg, png));
    Sleep(300);                                       // showAfterMs を過ぎる（メインスレッドの重い初期化の模擬）
    CHECK(ka::WasShown());
    const double shownAt = ka::FirstShownProcessMs();
    CHECK(shownAt >= startAge + 100.0);
    std::atomic<int> calls{ 0 };
    DWORD cbTid = 0;
    double cbAge = -1.0;
    const DWORD tid = GetCurrentThreadId();
    ka::Finish([&] { ++calls; cbTid = GetCurrentThreadId(); cbAge = ProcessAgeMs(); });
    CHECK(calls == 0);                                // Finish の中では呼ばない（非ブロッキング）
    for (int i = 0; i < 20; ++i) { ka::PumpMainThread(); Sleep(5); }
    CHECK(calls == 0 || ProcessAgeMs() - shownAt >= 400.0);   // 最低表示のあいだは呼ばない
    for (int i = 0; i < 600 && calls == 0; ++i) { ka::PumpMainThread(); Sleep(5); }
    CHECK(calls == 1);
    CHECK(cbTid == tid);
    CHECK(cbAge - shownAt >= 395.0);                  // minShowMs を守った
    for (int i = 0; i < 100; ++i) { ka::PumpMainThread(); Sleep(5); }
    CHECK(calls == 1);
    WaitInactive();
    CHECK(!ka::IsActive());
    ka::Shutdown();
}

void Test_FinishBeforeShow_ButAfterShowAfter()
{
    // Finish が showAfterMs を過ぎてから来たら、出す（最低表示を守ってから callback）
    const auto png = MakePng(320, 180);
    const double startAge = ProcessAgeMs();
    ka::KeyArtConfig cfg = Cfg(static_cast<int>(startAge) + 50, 150);
    CHECK(ka::Start(cfg, png));
    Sleep(120);
    std::atomic<int> calls{ 0 };
    ka::Finish([&] { ++calls; });
    for (int i = 0; i < 600 && calls == 0; ++i) { ka::PumpMainThread(); Sleep(5); }
    CHECK(calls == 1 && ka::WasShown());
    WaitInactive();
    ka::Shutdown();
}

void Test_BadImage()
{
    // 読めない画像: 出さずに、callback はちょうど 1 回（Finish の中か、そのあとの Pump）
    std::vector<std::uint8_t> junk(2048, 0x5A);
    ka::KeyArtConfig cfg = Cfg(10, 100);
    CHECK(ka::Start(cfg, junk));
    Sleep(150);                                       // デコード失敗が先に確定する
    std::atomic<int> calls{ 0 };
    ka::Finish([&] { ++calls; });
    for (int i = 0; i < 50; ++i) { ka::PumpMainThread(); Sleep(5); }
    CHECK(calls == 1);
    CHECK(!ka::WasShown());
    ka::Shutdown();

    // Finish が先に来てから失敗が確定する経路も 1 回
    ka::KeyArtConfig cfg2 = Cfg(10, 100);
    CHECK(ka::Start(cfg2, junk));
    std::atomic<int> calls2{ 0 };
    ka::Finish([&] { ++calls2; });
    for (int i = 0; i < 100; ++i) { ka::PumpMainThread(); Sleep(5); }
    CHECK(calls2 == 1);
    ka::Shutdown();
}

void Test_NotStarted()
{
    // Start していない / 終了済みの Finish は callback を即呼ぶ
    ka::Shutdown();
    int calls = 0;
    ka::Finish([&] { ++calls; });
    CHECK(calls == 1);
}

void Test_RenderPng(const std::filesystem::path& out)
{
    const auto png = MakePng(1280, 720);
    ka::KeyArtConfig cfg = Cfg(500, 1000);
    cfg.hasAccent = true;
    cfg.accentRgb = 0xF0C23B;
    std::string err;
    const std::wstring p = (out / "keyart_preview.png").wstring();
    CHECK(ka::RenderToPng(cfg, png, 0.45f, 1.0, 1920, 1040, p, &err));
    std::error_code ec;
    CHECK(std::filesystem::file_size(p, ec) > 1000);
    // 書いた PNG は 1280x720（原寸 100%・作業領域の 70% に収まる）
    std::vector<std::uint8_t> bytes(static_cast<size_t>(std::filesystem::file_size(p, ec)));
    FILE* f = nullptr;
    if (_wfopen_s(&f, p.c_str(), L"rb") == 0 && f) { std::fread(bytes.data(), 1, bytes.size(), f); std::fclose(f); }
    int w = 0, h = 0;
    CHECK(ka::ProbeImageSize(bytes.data(), bytes.size(), w, h) && w == 1280 && h == 720);
    // 縮める場合（150% で作業領域が狭い）
    CHECK(ka::RenderToPng(cfg, png, 1.0f, 1.5, 1920, 1040, (out / "keyart_preview_scaled.png").wstring(), &err));
    // 壊れた画像は失敗を返す
    std::vector<std::uint8_t> junk(100, 1);
    CHECK(!ka::RenderToPng(cfg, junk, 0.0f, 1.0, 1920, 1040, (out / "x.png").wstring(), &err));
}
} // namespace

int main(int argc, char** argv)
{
    std::filesystem::path out = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::temp_directory_path() / "keyart_selftest";
    std::error_code ec;
    std::filesystem::create_directories(out, ec);
    Test_Fast();                              // 最初に走らせる（プロセスが若いうちに showAfterMs の前で Finish）
    Test_Slow();
    Test_FinishBeforeShow_ButAfterShowAfter();
    Test_BadImage();
    Test_NotStarted();
    Test_RenderPng(out);
    if (g_fail == 0) std::printf("OK: game key art splash selftest passed\n");
    return g_fail == 0 ? 0 : 1;
}
