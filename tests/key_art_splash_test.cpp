// 配布ゲームのキーアート起動スプラッシュの純ロジックのテスト。
//   core/KeyArtSplashLogic.h（遅いときだけ出す状態遷移・画像ヘッダ・窓の大きさ）/ core/SplashGame.h（splash.json の新しいキー）/
//   editor/StartupSplashSettings.h（ビルド設定窓の読み書き。既存のキーを保つ）。窓は出さない。
#include "core/KeyArtSplashLogic.h"
#include "core/SplashGame.h"
#include "editor/StartupSplashSettings.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace ka = dx12e::keyart;
namespace sp = dx12e::splash;

namespace
{
int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)
using Act = ka::ShowGate::Action;

void Test_GateFastBoot()
{
    ka::ShowGate g;
    g.Configure(500, 1000);
    CHECK(g.Tick(100) == Act::None);
    CHECK(g.OnFinish(300));                 // 速い起動: 一度も出さずに終わり。呼び出し側が callback を今すぐ呼ぶ
    CHECK(g.NeverShown() && !g.Shown());
    CHECK(g.Tick(600) == Act::None);        // 以後は何も出さない・callback も二度と返さない
    CHECK(g.Tick(5000) == Act::None);
    CHECK(!g.OnFinish(700));                // 二重の Finish は無視
}

void Test_GateSlowBoot()
{
    ka::ShowGate g;
    g.Configure(500, 1000);
    CHECK(g.Tick(499) == Act::None);
    CHECK(g.NextWakeMs(499) > 0.5 && g.NextWakeMs(499) < 1.5);
    CHECK(g.Tick(500) == Act::Show);        // 遅い起動: showAfterMs で出る
    CHECK(g.Shown() && g.ShownMs() == 500);
    CHECK(g.Tick(501) == Act::None);        // Show は 1 回だけ
    CHECK(g.NextWakeMs(600) < 0.0);         // Finish が来るまでは待つだけ
    CHECK(!g.OnFinish(900));                // 出している間の Finish は callback をまだ呼ばせない
    CHECK(g.Tick(1000) == Act::None);       // minShowMs（500 + 1000 = 1500）を守る
    CHECK(g.Tick(1499) == Act::None);
    CHECK(g.NextWakeMs(1200) > 299.0 && g.NextWakeMs(1200) <= 300.0);
    CHECK(g.Tick(1500) == Act::FireCallback);
    CHECK(g.Tick(1501) == Act::None);       // callback は 1 回だけ
    CHECK(g.Tick(99999) == Act::None);
    CHECK(g.CallbackFired() && !g.NeverShown());
}

void Test_GateFinishAfterMinShow()
{
    ka::ShowGate g;
    g.Configure(500, 1000);
    CHECK(g.Tick(500) == Act::Show);
    CHECK(!g.OnFinish(3000));               // 十分に見せたあとに Finish: すぐ callback
    CHECK(g.Tick(3000) == Act::FireCallback);
    CHECK(g.Tick(3001) == Act::None);
}

void Test_GateEdges()
{
    {   // showAfterMs = 0: すぐ出す（一度も出さない扱いにしない）
        ka::ShowGate g;
        g.Configure(0, 300);
        CHECK(!g.OnFinish(0));
        CHECK(g.Tick(0) == Act::Show);
        CHECK(g.Tick(299) == Act::None);
        CHECK(g.Tick(300) == Act::FireCallback);
    }
    {   // showAfterMs の境界: ちょうど showAfterMs の Finish は「間に合わなかった」側（出す）
        ka::ShowGate g;
        g.Configure(500, 200);
        CHECK(!g.OnFinish(500));
        CHECK(g.Tick(520) == Act::Show);
        CHECK(g.Tick(719) == Act::None);
        CHECK(g.Tick(720) == Act::FireCallback);
    }
    {   // 1ms 手前なら出さない
        ka::ShowGate g;
        g.Configure(500, 200);
        CHECK(g.OnFinish(499.9));
    }
    {   // minShowMs = 0: 出した直後に Finish が来れば、次の判定ですぐ callback
        ka::ShowGate g;
        g.Configure(100, 0);
        CHECK(g.Tick(100) == Act::Show);
        CHECK(!g.OnFinish(100));
        CHECK(g.Tick(100) == Act::FireCallback);
    }
    {   // 範囲の丸め
        ka::ShowGate g;
        g.Configure(-5, 99999);
        CHECK(g.ShowAfterMs() == 0 && g.MinShowMs() == 5000);
        CHECK(ka::ClampTimingMs(-1) == 0 && ka::ClampTimingMs(5001) == 5000 && ka::ClampTimingMs(1234) == 1234);
    }
}

void Test_Fade()
{
    CHECK(ka::FadeInAlpha(-5) == 0 && ka::FadeInAlpha(0) == 0);
    CHECK(ka::FadeInAlpha(75) == 128 || ka::FadeInAlpha(75) == 127);
    CHECK(ka::FadeInAlpha(150) == 255 && ka::FadeInAlpha(9999) == 255);
    CHECK(ka::FadeOutAlpha(0) == 255);
    CHECK(ka::FadeOutAlpha(125) == 128 || ka::FadeOutAlpha(125) == 127);
    CHECK(ka::FadeOutAlpha(250) == 0 && ka::FadeOutAlpha(1000) == 0);
    CHECK(ka::kFadeInMs == 150 && ka::kFadeOutMs == 250);
}

std::vector<std::uint8_t> FakePng(std::uint32_t w, std::uint32_t h)
{
    std::vector<std::uint8_t> b = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 13, 'I', 'H', 'D', 'R' };
    for (std::uint32_t v : { w, h })
        for (int s = 24; s >= 0; s -= 8) b.push_back(static_cast<std::uint8_t>((v >> s) & 0xFF));
    b.insert(b.end(), { 8, 6, 0, 0, 0 });
    return b;
}

std::vector<std::uint8_t> FakeJpeg(int w, int h)
{
    std::vector<std::uint8_t> b = { 0xFF, 0xD8, 0xFF, 0xE0, 0, 4, 'J', 'F',            // SOI + APP0（長さ 4: 2 バイトの中身）
                                    0xFF, 0xDB, 0, 3, 0,                                  // DQT（長さ 3）
                                    0xFF, 0xC0, 0, 11, 8, static_cast<std::uint8_t>(h >> 8), static_cast<std::uint8_t>(h & 0xFF),
                                    static_cast<std::uint8_t>(w >> 8), static_cast<std::uint8_t>(w & 0xFF), 1, 1, 0x11, 0 };
    return b;
}

void Test_Probe()
{
    int w = 0, h = 0;
    const auto png = FakePng(1280, 720);
    CHECK(ka::ProbeImageSize(png.data(), png.size(), w, h) && w == 1280 && h == 720);
    const auto jpg = FakeJpeg(1920, 1080);
    CHECK(ka::ProbeImageSize(jpg.data(), jpg.size(), w, h) && w == 1920 && h == 1080);
    CHECK(!ka::ProbeImageSize(png.data(), 10, w, h));                       // 切れている
    const std::vector<std::uint8_t> junk = { 'G', 'I', 'F', '8', '9', 'a', 0, 0, 0, 0, 0, 0 };
    CHECK(!ka::ProbeImageSize(junk.data(), junk.size(), w, h));
    CHECK(!ka::ProbeImageSize(nullptr, 0, w, h));
    const auto zero = FakePng(0, 10);
    CHECK(!ka::ProbeImageSize(zero.data(), zero.size(), w, h));

    const char* why = "";
    CHECK(ka::ImageWithinLimits(png.data(), png.size(), w, h, &why));
    const auto big = FakePng(4097, 100);
    CHECK(!ka::ImageWithinLimits(big.data(), big.size(), w, h, &why) && std::string(why) == "too-large-pixels" && w == 4097);
    const auto edge = FakePng(4096, 4096);
    CHECK(ka::ImageWithinLimits(edge.data(), edge.size(), w, h, &why));         // ちょうど 4096 は可
    std::vector<std::uint8_t> heavy = png;
    heavy.resize(ka::kMaxImageBytes + 1, 0);
    CHECK(!ka::ImageWithinLimits(heavy.data(), heavy.size(), w, h, &why) && std::string(why) == "too-large-bytes");
    heavy.resize(ka::kMaxImageBytes);
    CHECK(ka::ImageWithinLimits(heavy.data(), heavy.size(), w, h, &why));       // ちょうど 8MB は可
    CHECK(!ka::ImageWithinLimits(png.data(), 0, w, h, &why) && std::string(why) == "empty");
}

void Test_Layout()
{
    int w = 0, h = 0, x = 0, y = 0;
    // 原寸（100%）で作業領域の 70% に収まる
    ka::ComputeKeyArtSize(1280, 720, 1.0, 1920, 1040, 0.7, w, h);
    CHECK(w == 1280 && h == 720);
    ka::CenterOnWorkArea(0, 0, 1920, 1040, w, h, x, y);
    CHECK(x == 320 && y == 160);
    // 150% の倍率は原寸 × 1.5 = 1920x1080 → 70% に収まるよう縮める（縦横比は保つ）
    ka::ComputeKeyArtSize(1280, 720, 1.5, 1920, 1040, 0.7, w, h);
    CHECK(h <= 728 && w <= 1344);
    CHECK(std::abs(static_cast<double>(w) / h - 1280.0 / 720.0) < 0.01);
    // 小さい画像は拡大しない（100% では原寸）
    ka::ComputeKeyArtSize(400, 300, 1.0, 1920, 1080, 0.7, w, h);
    CHECK(w == 400 && h == 300);
    // 小さい作業領域でも 1 以上
    ka::ComputeKeyArtSize(4000, 4000, 2.0, 100, 100, 0.7, w, h);
    CHECK(w >= 1 && h >= 1 && w <= 70 && h <= 70);
    // 副モニタが負の座標でも主モニタの中央（作業領域の左上が原点でない場合）
    ka::CenterOnWorkArea(0, 40, 1920, 1080, 1000, 600, x, y);
    CHECK(x == 460 && y == 40 + 220);
    CHECK(ka::ProgressBarHeightPx(720, 1.0) == 6 && ka::ProgressBarHeightPx(200, 1.0) == 3 && ka::ProgressBarHeightPx(4000, 1.0) == 8);
}

void Test_Json()
{
    sp::GameSplashConfig c;
    CHECK(c.showAfterMs == 500 && c.minShowMs == 1000 && c.progressBar && c.image.empty());   // 既定
    sp::ApplyGameSplashJson(R"({"title":"T","image":"splash/splash.png","showAfterMs":300,"minShowMs":1500,"progressBar":false})", c);
    CHECK(c.image == "splash/splash.png" && c.showAfterMs == 300 && c.minShowMs == 1500 && !c.progressBar && c.title == "T");

    sp::GameSplashConfig d;   // 範囲外は端へ丸める
    sp::ApplyGameSplashJson(R"({"showAfterMs": -20, "minShowMs": 99999})", d);
    CHECK(d.showAfterMs == 0 && d.minShowMs == 5000);

    sp::GameSplashConfig e;   // 型違いは既定のまま
    sp::ApplyGameSplashJson(R"({"image": 5, "showAfterMs": "300", "minShowMs": true, "progressBar": "no"})", e);
    CHECK(e.image.empty() && e.showAfterMs == 500 && e.minShowMs == 1000 && e.progressBar);

    sp::GameSplashConfig f;   // 危ない image のパスは無視
    for (const char* bad : { R"({"image":"../x.png"})", R"({"image":"/abs/x.png"})", R"({"image":"C:/x.png"})", R"({"image":"a\\b.png"})",
                             R"({"image":"splash/x.gif"})", R"({"image":""})", R"({"image":"a//b.png"})", R"({"image":"noext"})" })
    {
        sp::GameSplashConfig t;
        sp::ApplyGameSplashJson(bad, t);
        CHECK(t.image.empty());
    }
    sp::ApplyGameSplashJson(R"({"image":"splash/Key Art.JPG"})", f);
    CHECK(f.image == "splash/Key Art.JPG");

    sp::GameSplashConfig g;   // 数値の書き方（小数・指数・空白・改行）と壊れた JSON
    sp::ApplyGameSplashJson("{\n  \"showAfterMs\" :\n 750.4 ,\n \"minShowMs\":2e2 }", g);
    CHECK(g.showAfterMs == 750 && g.minShowMs == 200);
    sp::GameSplashConfig h;
    sp::ApplyGameSplashJson("{\"showAfterMs\": 12abc, \"progressBar\": truex}", h);
    CHECK(h.showAfterMs == 500 && h.progressBar);
    sp::GameSplashConfig k;
    sp::ApplyGameSplashJson("not json at all", k);
    CHECK(k.showAfterMs == 500 && k.image.empty());
    sp::GameSplashConfig m;   // 末尾の閉じ括弧の直前でも読める
    sp::ApplyGameSplashJson(R"({"progressBar":false})", m);
    CHECK(!m.progressBar);
}

std::string Slurp(const std::filesystem::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void Test_Settings()
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "dx12e_splash_settings_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    // 無ければ既定
    auto s0 = sp::LoadStartupSplashSettings(dir);
    CHECK(s0.image.empty() && s0.showAfterMs == 500 && s0.minShowMs == 1000 && s0.progressBar && !s0.readOnly);

    // 既存のキー（title / version / accent）を保って書く
    { std::ofstream f(dir / "splash.json", std::ios::binary); f << R"({"title":"日本語の題名","version":"1.2","accent":"#F0C23B"})"; }
    sp::StartupSplashSettings s;
    s.image = "splash/splash.png";
    s.showAfterMs = 250;
    s.minShowMs = 800;
    s.progressBar = false;
    CHECK(sp::SaveStartupSplashSettings(dir, s).ok);
    const std::string text = Slurp(dir / "splash.json");
    CHECK(text.find("日本語の題名") != std::string::npos && text.find("#F0C23B") != std::string::npos && text.find("\"version\"") != std::string::npos);
    sp::GameSplashConfig cfg;
    sp::ApplyGameSplashJson(text, cfg);
    CHECK(cfg.title == "日本語の題名" && cfg.hasAccent && cfg.accentRgb == 0xF0C23B);
    CHECK(cfg.image == "splash/splash.png" && cfg.showAfterMs == 250 && cfg.minShowMs == 800 && !cfg.progressBar);
    CHECK(sp::LoadStartupSplashSettings(dir) == s);

    // 画像を「なし」に戻すと image キーを消す（他は保つ）
    s.image.clear();
    CHECK(sp::SaveStartupSplashSettings(dir, s).ok);
    const std::string text2 = Slurp(dir / "splash.json");
    CHECK(text2.find("\"image\"") == std::string::npos && text2.find("日本語の題名") != std::string::npos);

    // 範囲外は丸めて書く
    s.showAfterMs = 99999;
    s.minShowMs = -3;
    CHECK(sp::SaveStartupSplashSettings(dir, s).ok);
    const auto r = sp::LoadStartupSplashSettings(dir);
    CHECK(r.showAfterMs == 5000 && r.minShowMs == 0);

    // 壊れた JSON は読み取り専用扱いで、上書きしない
    { std::ofstream f(dir / "splash.json", std::ios::binary); f << "{ broken"; }
    CHECK(sp::LoadStartupSplashSettings(dir).readOnly);
    CHECK(!sp::SaveStartupSplashSettings(dir, s).ok);
    CHECK(Slurp(dir / "splash.json") == "{ broken");

    fs::remove_all(dir, ec);
}
} // namespace

int main()
{
    Test_GateFastBoot();
    Test_GateSlowBoot();
    Test_GateFinishAfterMinShow();
    Test_GateEdges();
    Test_Fade();
    Test_Probe();
    Test_Layout();
    Test_Json();
    Test_Settings();
    if (g_fail == 0) std::printf("OK: key art splash tests passed\n");
    return g_fail == 0 ? 0 : 1;
}
