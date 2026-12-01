// ランチャーと更新内容の画面の Graphite 化（W2-A11）の純ロジック。ヘッダオンリーの editor/LauncherGg.h だけを検査する（GPU・ImGui 不要）。
//   ・図番 UN-x.y.z と「UN-x.y.z で作成」（読めない版は空 = 欄ごと出さない。BUG-34）
//   ・画素版マークの矩形（DPI 1.0 / 1.5 / 2.0 で論理 16px × DPI。ランチャーの窓の左上から論理 16 / 12）
//   ・更新内容のカードの入場（stagger の間隔 = popupIn の時間・i 番目は i × 間隔から始まる・Reduce Motion は全部即時）
//   ・ニュースの未読・サムネイルを書く条件・選択タイルのトンボ（腕 9px の L 字 4 つ）・ダウンロードの数値の文言
//   ・ソースの検査: LauncherScreen.cpp が ProgressBar を 1 つも描かない / WhatsNewScreen.cpp に BeginPopupModal を直書きしない
#include "editor/LauncherGg.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#ifndef UI_LINT_ROOT
#error UI_LINT_ROOT must be defined
#endif

namespace
{
int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)
#define CHECKF(cond, ...) do { if (!(cond)) { std::printf("FAIL %s:%d  ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); ++g_fail; } } while (0)

namespace lg = dx12e::launchergg;
bool Near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

void TestFigNo()
{
    CHECK(lg::FigNo("3.0.1") == "UN-3.0.1");
    CHECK(lg::FigNo("v3.0.1") == "UN-3.0.1");
    CHECK(lg::FigNo("3.0.0-pre") == "UN-3.0.0");      // 接尾辞は図番に入れない
    CHECK(lg::FigNo("0.1.0") == "UN-0.1.0");
    CHECK(lg::FigNo("10.20.300") == "UN-10.20.300");
    CHECK(lg::FigNo("").empty());
    CHECK(lg::FigNo("abc").empty());
    CHECK(lg::FigNo("1.2").empty());                   // 3 つ組でなければ欄ごと出さない
    CHECK(lg::FigNo("1.x.3").empty());
    CHECK(lg::FigNo("1234567.0.0").empty());           // 桁あふれ
    CHECK(lg::CreatedWith("3.0.1") == "UN-3.0.1 で作成");
    CHECK(lg::CreatedWith("").empty());
    CHECK(lg::CreatedWith("zzz").empty());
    // 旧形式の「v0.1.0 で作成」にならない
    CHECK(lg::CreatedWith("0.1.0").find("UN-") == 0);
    CHECK(lg::CreatedWith("0.1.0").find("v0.1.0") == std::string::npos);
}

void TestLogoRect()
{
    for (const float dpi : { 1.0f, 1.5f, 2.0f })
    {
        const lg::RectF r = lg::LogoRect(0.0f, 0.0f, dpi);
        CHECKF(Near(r.w(), 16.0f * dpi) && Near(r.h(), 16.0f * dpi), "dpi %.1f: %.3f x %.3f", dpi, r.w(), r.h());
        CHECKF(Near(r.x0, 16.0f * dpi) && Near(r.y0, 12.0f * dpi), "dpi %.1f: 位置 %.3f, %.3f", dpi, r.x0, r.y0);
        // 窓の原点が動けば同じだけ動く
        const lg::RectF o = lg::LogoRect(100.0f, -20.0f, dpi);
        CHECK(Near(o.x0 - r.x0, 100.0f) && Near(o.y0 - r.y0, -20.0f));
        // 上端の帯（論理 40px）の中に収まる
        CHECK(r.y0 >= 0.0f && r.y1 <= 40.0f * dpi);
    }
    CHECK(lg::kLogoLogicalPx == 16.0f);
}

void TestStagger()
{
    using namespace dx12e::ui;
    CHECK(lg::StaggerStepMs() == motion_tokens::kPopupIn.ms);    // トークン由来（C++ に数値を書かない）
    CHECK(lg::CardEnterMs() == motion_tokens::kPopupIn.ms);
    CHECK(lg::StaggerStepMs() > 0.0f);
    const float step = lg::StaggerStepMs();
    for (int i = 0; i < 6; ++i)
    {
        CHECK(Near(lg::CardStartMs(i, false), static_cast<float>(i) * step));
        CHECK(lg::CardStartMs(i, true) == 0.0f);                   // Reduce Motion は全部即時
        CHECK(lg::CardEnterT(i, 1.0e6f, false) == 1.0f);            // 十分たてば出きる
        CHECK(lg::CardEnterT(i, 0.0f, true) == 1.0f);               // Reduce Motion は最初の 1 フレームから出きっている
    }
    // カード 0 は時計 0 から動き、カード 1 は step まで待つ
    CHECK(lg::CardEnterT(0, 0.0f, false) == 0.0f);
    CHECK(lg::CardEnterT(1, 0.0f, false) == 0.0f);
    CHECK(lg::CardEnterT(1, step, false) == 0.0f);
    CHECK(lg::CardEnterT(0, step * 0.5f, false) > 0.0f);
    CHECK(Near(lg::CardEnterT(0, step * 0.5f, false), 0.5f * step / lg::CardEnterMs()));
    // 時計が同じなら、後ろのカードほど進みが小さい（順に入る）
    const float clk = step * 1.25f;
    CHECK(lg::CardEnterT(0, clk, false) > lg::CardEnterT(1, clk, false));
    CHECK(lg::CardEnterT(1, clk, false) > lg::CardEnterT(2, clk, false));
    CHECK(lg::CardEnterT(2, clk, false) == 0.0f);
    CHECK(Near(lg::CardRisePxLogical(), 2.0f));                     // popupIn の +2px
}

void TestUnreadAndThumbnail()
{
    CHECK(lg::NewsUnread("", "3.0.1"));
    CHECK(lg::NewsUnread("3.0.0", "3.0.1"));
    CHECK(!lg::NewsUnread("3.0.1", "3.0.1"));
    CHECK(!lg::NewsUnread("", ""));
    CHECK(std::string(lg::UnreadLabel()) == "● 未読");

    // BUG-34: 空の新規シーンの絵でサムネイルを上書きしない
    CHECK(!lg::ShouldWriteThumbnail(0, false));    // エンティティが 0 個
    CHECK(!lg::ShouldWriteThumbnail(0, true));
    CHECK(!lg::ShouldWriteThumbnail(12, true));    // 新規シーンのテンプレートのまま
    CHECK(lg::ShouldWriteThumbnail(12, false));    // 触ったシーン
    CHECK(lg::ShouldWriteThumbnail(1, false));
}

void TestTrim()
{
    lg::TrimCorner c[4];
    lg::MakeTileTrim(100.0f, 200.0f, 300.0f, 360.0f, 9.0f, 3.0f, 1.0f, c);
    // 4 隅 × (横 + 縦) = 8 本。腕は 9px・太さ 1px。矩形の外へ 3px
    for (int i = 0; i < 4; ++i)
    {
        CHECKF(Near(c[i].h.x1 - c[i].h.x0, 9.0f) && Near(c[i].h.y1 - c[i].h.y0, 1.0f), "隅 %d の横の腕", i);
        CHECKF(Near(c[i].v.x1 - c[i].v.x0, 1.0f) && Near(c[i].v.y1 - c[i].v.y0, 9.0f), "隅 %d の縦の腕", i);
    }
    CHECK(Near(c[0].h.x0, 97.0f) && Near(c[0].h.y0, 197.0f));    // 左上
    CHECK(Near(c[1].h.x1, 303.0f) && Near(c[1].h.y0, 197.0f));   // 右上
    CHECK(Near(c[2].h.x1, 303.0f) && Near(c[2].h.y1, 363.0f));   // 右下
    CHECK(Near(c[3].h.x0, 97.0f) && Near(c[3].h.y1, 363.0f));    // 左下
}

void TestDownloadText()
{
    CHECK(lg::FormatDownload(1.31 * 1024 * 1024 * 1024, 2.10 * 1024 * 1024 * 1024, 100.0) == "1.31 / 2.10 GB · 残り 約 2 分");
    CHECK(lg::FormatDownload(512.0 * 1024 * 1024, 0.0, -1.0) == "512.00 MB");
    CHECK(lg::FormatDownload(1.0 * 1024 * 1024, 4.0 * 1024 * 1024, 30.0) == "1.00 / 4.00 MB · 残り 1 分未満");
    // 数値だけ（バーを意味する文字を含めない）
    const std::string t = lg::FormatDownload(1.0e9, 2.0e9, 60.0);
    CHECK(t.find('%') == std::string::npos && t.find("█") == std::string::npos);
}

std::string ReadAll(const std::string& rel)
{
    std::ifstream f(std::string(UI_LINT_ROOT) + "/" + rel, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

void TestSources()
{
    const std::string launcher = ReadAll("src/editor/LauncherScreen.cpp");
    const std::string whatsnew = ReadAll("src/editor/WhatsNewScreen.cpp");
    CHECK(!launcher.empty() && !whatsnew.empty());
    // 進捗は数値だけ（ProgressBar を描かない。進捗の指針はステータスバーに一本化）
    CHECK(launcher.find("ProgressBar") == std::string::npos);
    // 黄の帯は YellowBars の 1 か所だけ（NeedleBar の呼び出し箇所は予算で埋まっているので足さない。tests/editor_chrome_test が固定）。
    // 線を引く呼び出し（AddLine / AddRect 等）に accent を渡さない数は ui_token_lint_test が棚（0 件）で固定している
    CHECK(launcher.find("YellowBars(") != std::string::npos);
    CHECK(launcher.find("deco::NeedleBar(") == std::string::npos);
    // 旧テーマの描画は GG() で分岐している
    CHECK(launcher.find("GG()") != std::string::npos);
    // BeginPopupModal を直書きしない（モーダルの入口は ui::BeginModal / ConfirmModal）
    CHECK(whatsnew.find("BeginPopupModal") == std::string::npos);
    // BUG-34: 作成時の版を kEngineVersion で記録し、旧形式の「v…で作成」を作らない
    CHECK(launcher.find("info.engineVersion = kEngineVersion") != std::string::npos);
    CHECK(launcher.find("\" で作成\"") == std::string::npos);
}
} // namespace

int main()
{
    TestFigNo();
    TestLogoRect();
    TestStagger();
    TestUnreadAndThumbnail();
    TestTrim();
    TestDownloadText();
    TestSources();
    if (g_fail == 0) std::printf("launcher_graphite_test: ALL PASS\n");
    return g_fail == 0 ? 0 : 1;
}
