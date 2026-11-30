// 配布ゲームの起動画面（core/SplashGame.h。W2-GR1）の純ロジックのテスト。
//   アクセント色の解析と読みやすさの検査 / assets/splash.json の読み取り / 題名の整形 / 進捗の計画（配布ゲームが通る段階だけ・単調・合計 1）/
//   文言に「エディタ」を出さないこと。窓・描画は --splash-game-selftest（SplashPreview.cpp）が通す。
#include "core/SplashGame.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <set>
#include <string>

namespace sp = dx12e::splash;

namespace
{
int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)

void Test_HexColor()
{
    std::uint32_t v = 0xDEADBEEF;
    CHECK(sp::ParseHexColor("#F0C23B", v) && v == 0xF0C23B);
    CHECK(sp::ParseHexColor("f0c23b", v) && v == 0xF0C23B);
    CHECK(sp::ParseHexColor("#000000", v) && v == 0);
    v = 0x123456;
    CHECK(!sp::ParseHexColor("", v) && v == 0x123456);          // 失敗では値を触らない
    CHECK(!sp::ParseHexColor("#12345", v));
    CHECK(!sp::ParseHexColor("#1234567", v));
    CHECK(!sp::ParseHexColor("#GGGGGG", v));
    CHECK(!sp::ParseHexColor("##123456", v));
    CHECK(v == 0x123456);
}

void Test_Contrast()
{
    // 起動画面の既定の黄は読める。地に近い暗い色・真っ黒は読めない。白は読める
    CHECK(sp::AccentIsReadable(0xF0C23B));
    CHECK(sp::AccentIsReadable(0xFFFFFF));
    CHECK(sp::AccentIsReadable(0x2F8CFF));
    CHECK(!sp::AccentIsReadable(0x000000));
    CHECK(!sp::AccentIsReadable(0x131312));
    CHECK(!sp::AccentIsReadable(0x222120));
    CHECK(!sp::AccentIsReadable(0x1A3A5C));
    // 地そのものとのコントラストは 1
    CHECK(std::fabs(sp::ContrastAgainstBg(sp::kGameSplashBg) - 1.0) < 1e-9);
    // 単調: 明るいほどコントラストが高い
    CHECK(sp::ContrastAgainstBg(0x808080) < sp::ContrastAgainstBg(0xC0C0C0));
}

void Test_Json()
{
    {
        sp::GameSplashConfig c;
        c.title = "from-manifest";
        sp::ApplyGameSplashJson("{\"title\":\"My Game\",\"version\":\"v0.9\",\"accent\":\"#33CCFF\"}", c);
        CHECK(c.title == "My Game");
        CHECK(c.version == "v0.9");
        CHECK(c.hasAccent && c.accentRgb == 0x33CCFF);
    }
    {   // 空文字では manifest の題名を上書きしない / 読みにくい色は採らない
        sp::GameSplashConfig c;
        c.title = "from-manifest";
        sp::ApplyGameSplashJson("{ \"title\" : \"\", \"accent\": \"#101010\" }", c);
        CHECK(c.title == "from-manifest");
        CHECK(!c.hasAccent);
    }
    {   // 空白・改行を挟んだ書き方
        sp::GameSplashConfig c;
        sp::ApplyGameSplashJson("{\n  \"accent\"\n  :\n  \"#FF8800\"\n}", c);
        CHECK(c.hasAccent && c.accentRgb == 0xFF8800);
    }
    {   // 壊れた JSON・型違い・閉じていない文字列は何も変えない
        sp::GameSplashConfig c;
        c.title = "keep";
        sp::ApplyGameSplashJson("not json", c);
        sp::ApplyGameSplashJson("{\"title\": 12, \"accent\": 5}", c);
        sp::ApplyGameSplashJson("{\"title\": \"unterminated", c);
        sp::ApplyGameSplashJson("{\"accent\":\"#zzzzzz\"}", c);
        CHECK(c.title == "keep");
        CHECK(!c.hasAccent);
    }
    {   // エスケープ
        sp::GameSplashConfig c;
        sp::ApplyGameSplashJson("{\"title\":\"a\\\"b\\\\c\"}", c);
        CHECK(c.title == "a\"b\\c");
    }
    {   // UTF-8 のまま
        sp::GameSplashConfig c;
        sp::ApplyGameSplashJson("{\"title\":\"\xE3\x81\xA6\xE3\x82\xB9\xE3\x83\x88\"}", c);   // てスト
        CHECK(c.title == "\xE3\x81\xA6\xE3\x82\xB9\xE3\x83\x88");
    }
}

void Test_Title()
{
    CHECK(sp::NormalizeGameTitle("") == sp::kDefaultGameTitle);
    CHECK(sp::NormalizeGameTitle("  \r\n") == sp::kDefaultGameTitle);
    CHECK(sp::NormalizeGameTitle("Hello  ") == "Hello");
    // 長すぎる題名は UTF-8 の途中で切らない（3 バイト文字 40 個 = 120 バイト → 80 バイト以下の境界）
    std::string jp;
    for (int i = 0; i < 40; ++i) jp += "\xE3\x81\x82";   // あ
    const std::string cut = sp::NormalizeGameTitle(jp);
    CHECK(cut.size() <= 80 && cut.size() % 3 == 0 && !cut.empty());
    CHECK(sp::NormalizeGameTitle(std::string(200, 'x')).size() == 80);
}

void Test_Plan()
{
    const auto plan = sp::GameStartupPlan();
    double sum = 0.0;
    int prev = -1;
    std::set<sp::Stage> seen;
    for (const auto& w : plan)
    {
        sum += w.weight;
        CHECK(static_cast<int>(w.stage) > prev);   // 列挙の順（Application の実行順）に単調
        prev = static_cast<int>(w.stage);
        CHECK(w.weight > 0.0 && w.creepTau > 0.0);
        seen.insert(w.stage);
        // 配布ゲームが通らない段階（更新確認・サムネイル・プロジェクトを開く）は含めない
        CHECK(w.stage != sp::Stage::UpdateCheck && w.stage != sp::Stage::Thumbnails);
        CHECK(static_cast<int>(w.stage) < static_cast<int>(sp::Stage::ProjectCreate));
    }
    CHECK(std::fabs(sum - 1.0) < 1e-9);
    // Application が配布ゲームで SetStage する段階はすべて計画にある（無いと文言も進捗も動かない）
    const sp::Stage called[] = { sp::Stage::Window, sp::Stage::Graphics, sp::Stage::Audio, sp::Stage::Physics, sp::Stage::Shaders, sp::Stage::Assets,
                                 sp::Stage::Scripts, sp::Stage::ShadowMap, sp::Stage::EditorUi, sp::Stage::Renderer, sp::Stage::EnvMap, sp::Stage::Finalize };
    for (sp::Stage s : called) CHECK(seen.count(s) == 1);
    // 初回起動の実測では PSO 群を作る Scripts と Renderer が支配的
    double heavy = 0.0;
    for (const auto& w : plan) if (w.stage == sp::Stage::Scripts || w.stage == sp::Stage::Renderer) heavy += w.weight;
    CHECK(heavy >= 0.6);
}

void Test_Progress()
{
    // 計画どおりに段階を進めると、全体進捗は単調で上限（kMaxProgress）を超えない。Renderer の中の実測（SetSub）でも後退しない
    sp::ProgressTracker t;
    t.Configure(sp::GameStartupPlan());
    double now = 0.0, last = 0.0;
    const sp::Stage seq[] = { sp::Stage::Window, sp::Stage::Graphics, sp::Stage::Audio, sp::Stage::Physics, sp::Stage::Shaders, sp::Stage::Assets,
                              sp::Stage::Scripts, sp::Stage::ShadowMap, sp::Stage::EditorUi, sp::Stage::Renderer, sp::Stage::EnvMap, sp::Stage::Finalize };
    for (sp::Stage s : seq)
    {
        CHECK(t.Begin(s, now));
        if (s == sp::Stage::Renderer)
            for (double f : { 0.15, 0.55, 0.8 })
            {
                t.SetSub(f);
                const double v = t.Value(now);
                CHECK(v >= last - 1e-12);
                last = v;
            }
        now += 1.0;
        const double v = t.Value(now);
        CHECK(v >= last - 1e-12 && v <= sp::ProgressTracker::kMaxProgress + 1e-12);
        last = v;
    }
    CHECK(last > 0.5);
}

void Test_Labels()
{
    // ゲームの文言・工程名に「エディタ」を出さない（Application が空の文言で SetStage したとき、ゲームは GameStageLabelUtf8 を先に使う）
    for (const auto& w : sp::GameStartupPlan())
    {
        const std::string game = sp::GameStageLabelUtf8(w.stage);
        const std::string label = game.empty() ? std::string(sp::StageLabelUtf8(w.stage)) : game;
        CHECK(!label.empty());
        CHECK(label.find("エディタ") == std::string::npos);
        CHECK(label.find("サムネイル") == std::string::npos);
    }
    for (int i = 0; i < 5; ++i)
    {
        const std::wstring n = sp::GameStepName(i);
        CHECK(!n.empty());
        CHECK(n.find(L"エディタ") == std::wstring::npos);
    }
    CHECK(std::wcslen(sp::GameStepName(5)) == 0 && std::wcslen(sp::GameStepName(-1)) == 0);
    CHECK(std::wstring(sp::GameStepName(4)) == L"ゲーム");
}
} // namespace

int main()
{
    Test_HexColor();
    Test_Contrast();
    Test_Json();
    Test_Title();
    Test_Plan();
    Test_Progress();
    Test_Labels();
    if (g_fail) { std::printf("splash_game_test: %d failure(s)\n", g_fail); return 1; }
    std::printf("splash_game_test: OK\n");
    return 0;
}
