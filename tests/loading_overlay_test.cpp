// LoadingOverlay / LoadingConfig（core/loading。設計書 §5）のテスト。
//   純ロジック: 進捗のイージング / loading.json の解析と検証 / キーフレーム / 150ms スキップ / クロスフェード / フレーム間隔の統計 / Lua 上書き。
//   描画: 窓なし（RenderPreviewFrames）で各様式を 1 枚ずつ描いて PNG を書く（一時フォルダ。終わりに消す）。
//   使い方: LoadingOverlayTests [--out <dir>（PNG をここへ書いて残す）] [--hw（ハードウェア GPU で測る。既定は WARP）]
//   A1 の測定（--stats）: 3 秒の疑似ロード + 呼び出しスレッドを CPU で塞いだまま、描画スレッドのフレーム間隔を出す。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "core/loading/LoadingConfig.h"
#include "core/loading/LoadingOverlay.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <chrono>
#include <fstream>
#include <functional>
#include <iterator>
#include <thread>
#include <string>

using namespace dx12e::loading;
namespace fs = std::filesystem;

static int g_failed = 0, g_checks = 0;
#define CHECK(cond)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) { std::printf("FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__); ++g_failed; } \
    } while (0)
#define CHECK_NEAR(a, b, eps) CHECK(std::fabs(static_cast<double>(a) - static_cast<double>(b)) <= (eps))

namespace
{

void TestEasing()
{
    for (int i = 0; i < 8; ++i)
    {
        const Ease e = static_cast<Ease>(i);
        CHECK_NEAR(EaseValue(e, 0.0f), 0.0f, 1e-5);
        CHECK_NEAR(EaseValue(e, 1.0f), 1.0f, 1e-4);
        CHECK(EaseFromName(EaseName(e)).has_value());
    }
    CHECK_NEAR(EaseValue(Ease::OutQuad, 0.5f), 0.75f, 1e-5);
    CHECK_NEAR(EaseValue(Ease::InOutQuad, 0.5f), 0.5f, 1e-5);
    CHECK(EaseValue(Ease::OutBack, 0.7f) > 1.0f);   // 行き過ぎる
    CHECK(!EaseFromName("nope").has_value());
}

void TestProgressEaser()
{
    ProgressEaser e(100.0f);
    float prev = 0.0f;
    double t = 1000.0;
    e.Update(t);
    // 目標が飛んでも、表示は単調に近づく（戻らない・目標を超えない）
    e.SetTarget(0.5f);
    for (int i = 0; i < 40; ++i)
    {
        t += 16.0;
        const float v = e.Update(t);
        CHECK(v >= prev);
        CHECK(v <= 0.5f + 1e-6f);
        prev = v;
    }
    CHECK(prev > 0.45f);
    // 目標を下げても表示は戻らない
    e.SetTarget(0.2f);
    t += 16.0;
    CHECK(e.Update(t) >= prev);
    // Finish で 1.0 に着く
    e.Finish();
    float v = 0.0f;
    for (int i = 0; i < 200 && v < 1.0f; ++i) { t += 16.0; v = e.Update(t); }
    CHECK(v >= 0.9999f);
    // 1 回の長いヒッチ（500ms）でも 1 を超えない
    ProgressEaser h(100.0f);
    h.Update(0.0);
    h.SetTarget(1.0f);
    CHECK(h.Update(500.0) <= 1.0f);
}

void TestShowGate()
{
    // 150ms 未満で終わるロードは一度も出さない
    ShowGate g;
    g.Begin(1000.0, 150, 0);
    CHECK(g.Poll(1050.0) == ShowGate::Action::Wait);
    g.End(1100.0);
    CHECK(g.Poll(1110.0) == ShowGate::Action::None);
    CHECK(!g.Shown());
    CHECK(!g.Active());
    // 150ms を超えたら出す（1 回だけ）
    ShowGate s;
    s.Begin(0.0, 150, 0);
    CHECK(s.Poll(149.0) == ShowGate::Action::Wait);
    CHECK(s.Poll(150.0) == ShowGate::Action::Show);
    CHECK(s.Poll(151.0) == ShowGate::Action::Wait);
    s.End(400.0);
    CHECK(s.Poll(401.0) == ShowGate::Action::Dismiss);
    CHECK(s.Poll(402.0) == ShowGate::Action::None);
    // 最短表示時間: 出してから 800ms は消さない
    ShowGate m;
    m.Begin(0.0, 150, 800);
    CHECK(m.Poll(200.0) == ShowGate::Action::Show);
    m.End(300.0);
    CHECK(m.Poll(500.0) == ShowGate::Action::Wait);
    CHECK_NEAR(m.MinShowRemaining(500.0), 500.0, 1e-6);
    CHECK(m.Poll(1000.0) == ShowGate::Action::Dismiss);
    // skipBelowMs = 0: すぐ出す
    ShowGate z;
    z.Begin(0.0, 0, 0);
    CHECK(z.Poll(0.0) == ShowGate::Action::Show);
}

void TestCrossfade()
{
    CrossfadeState c;
    CHECK_NEAR(c.Alpha(100.0, 250.0f), 1.0f, 1e-6);   // 最初のフレーム前は不透明のまま
    CHECK(!c.Revealing());
    c.MarkFirstFramePresented(1000.0);
    CHECK(c.Revealing());
    CHECK_NEAR(c.Alpha(1000.0, 250.0f), 1.0f, 1e-6);
    CHECK_NEAR(c.Alpha(1125.0, 250.0f), 0.5f, 1e-4);
    CHECK_NEAR(c.Alpha(1250.0, 250.0f), 0.0f, 1e-6);
    CHECK(c.Done(1250.0, 250.0f));
    CHECK(!c.Done(1100.0, 250.0f));
    c.MarkFirstFramePresented(5000.0);   // 2 回目は無視
    CHECK_NEAR(c.Alpha(1250.0, 250.0f), 0.0f, 1e-6);
}

void TestKeyframes()
{
    std::vector<Keyframe> k(3);
    k[0] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, Ease::Linear};
    k[1] = {1000.0f, 1.0f, 1.0f, 2.0f, 1.0f, 90.0f, Ease::OutQuad};
    k[2] = {2000.0f, 0.5f, 0.5f, 1.0f, 0.0f, 0.0f, Ease::Linear};
    KeyframeValue v = EvalKeyframes(k, 500.0f, false);
    CHECK_NEAR(v.x, 0.5f, 1e-5);
    CHECK_NEAR(v.rotationDeg, 45.0f, 1e-4);
    CHECK_NEAR(v.scale, 1.5f, 1e-5);
    v = EvalKeyframes(k, 1500.0f, false);   // OutQuad(0.5) = 0.75
    CHECK_NEAR(v.x, 1.0f + (0.5f - 1.0f) * 0.75f, 1e-5);
    CHECK_NEAR(v.opacity, 1.0f + (0.0f - 1.0f) * 0.0f, 1.0f);   // 範囲だけ確認
    v = EvalKeyframes(k, -50.0f, false);
    CHECK_NEAR(v.x, 0.0f, 1e-6);
    v = EvalKeyframes(k, 9999.0f, false);
    CHECK_NEAR(v.x, 0.5f, 1e-6);
    // ループ
    v = EvalKeyframes(k, 2500.0f, true);   // = 500ms
    CHECK_NEAR(v.x, 0.5f, 1e-5);
    // キー 0 個 = 静止 / 1 個 = その値
    v = EvalKeyframes({}, 100.0f, false);
    CHECK_NEAR(v.x, 0.5f, 1e-6);
    CHECK_NEAR(v.opacity, 1.0f, 1e-6);
    std::vector<Keyframe> one(1);
    one[0].x = 0.1f;
    CHECK_NEAR(EvalKeyframes(one, 123.0f, false).x, 0.1f, 1e-6);
}

void TestIntervalStats()
{
    std::vector<double> ok(120, 16.7);
    FrameIntervalStats s = SummarizeFrameIntervals(ok);
    CHECK(s.count == 120);
    CHECK_NEAR(s.p50Ms, 16.7, 1e-9);
    CHECK_NEAR(s.maxMs, 16.7, 1e-9);
    CHECK(s.PassesA1());
    ok.push_back(60.0);   // 1 回だけ 60ms
    s = SummarizeFrameIntervals(ok);
    CHECK_NEAR(s.maxMs, 60.0, 1e-9);
    CHECK(!s.PassesA1());   // 最大 50ms 超え
    std::vector<double> bad(100, 16.7);
    for (int i = 0; i < 5; ++i) bad[static_cast<size_t>(i)] = 30.0;   // 5% が 30ms → p99 > 20
    s = SummarizeFrameIntervals(bad);
    CHECK(s.p99Ms > 20.0);
    CHECK(!s.PassesA1());
    CHECK(SummarizeFrameIntervals({}).count == 0);
    CHECK(TipIndexAt(0, 4.0f, 100.0, 0) == -1);
    CHECK(TipIndexAt(3, 4.0f, 0.0, 0) == 0);
    CHECK(TipIndexAt(3, 4.0f, 4000.0, 0) == 1);
    CHECK(TipIndexAt(3, 4.0f, 12000.0, 0) == 0);
}

void TestConfigParse()
{
    // 既定
    ParseResult d = ParseLoadingJson("");
    CHECK(d.Ok());
    CHECK(d.config.style == LoadingStyle::Gauge);
    CHECK(d.config.skipBelowMs == 150);

    ParseResult r = ParseLoadingJson(R"({
        "style": "keyart", "images": ["ui/a.png", "ui/b.png"], "accent": "#FF8800", "caption": "第二章",
        "tips": ["ヒント1", "ヒント2"], "tipInterval": 3, "closeTransition": "Wipe", "openTransition": 5,
        "closeMs": 400, "openMs": 600, "minShowMs": 1200, "skipBelowMs": 100, "background": "#101010"
    })");
    CHECK(r.Ok());
    CHECK(r.config.style == LoadingStyle::KeyArt);
    CHECK(r.config.images.size() == 2);
    CHECK(r.config.hasAccent && r.config.accentRgb == 0xFF8800);
    CHECK(r.config.caption == "第二章");
    CHECK(r.config.tips.size() == 2);
    CHECK_NEAR(r.config.tipIntervalSec, 3.0f, 1e-6);
    CHECK(r.config.closeTransition == 1);
    CHECK(r.config.openTransition == 5);
    CHECK(r.config.minShowMs == 1200);
    CHECK(r.config.skipBelowMs == 100);
    CHECK(r.config.backgroundRgb == 0x101010);

    // 往復
    const std::string text = SerializeLoadingJson(r.config);
    ParseResult r2 = ParseLoadingJson(text);
    CHECK(r2.Ok());
    CHECK(r2.config == r.config);

    // custom
    ParseResult c = ParseLoadingJson(R"({"style":"custom","elements":[
        {"kind":"image","image":"ui/logo.png","width":0.3,"height":0.3,"keys":[{"t":0,"opacity":0},{"t":500,"opacity":1,"ease":"outCubic"}]},
        {"kind":"text","text":"{percent}%","height":0.05,"color":"#00FF00"},
        {"kind":"gauge","width":0.5,"height":0.01,"y":0.9}]})");
    CHECK(c.Ok());
    CHECK(c.config.elements.size() == 3);
    CHECK(c.config.elements[0].keys.size() == 2);
    CHECK(c.config.elements[0].keys[1].ease == Ease::OutCubic);
    CHECK(c.config.elements[1].kind == CustomElement::Kind::Text);
    CHECK(c.config.elements[1].colorRgb == 0x00FF00);
    ParseResult c2 = ParseLoadingJson(SerializeLoadingJson(c.config));
    CHECK(c2.Ok() && c2.config == c.config);

    // 検証: 致命
    CHECK(!ParseLoadingJson("{ not json").Ok());
    CHECK(!ParseLoadingJson("[1,2]").Ok());
    CHECK(!ParseLoadingJson(R"({"style":"neon"})").Ok());
    CHECK(!ParseLoadingJson(R"({"images":["../secret.png"]})").Ok());
    CHECK(!ParseLoadingJson(R"({"images":["C:/x.png"]})").Ok());
    CHECK(!ParseLoadingJson(R"({"style":"custom","elements":[{"kind":"image"}]})").Ok());   // 画像のパスが無い
    CHECK(!ParseLoadingJson(R"({"style":"custom","elements":[{"kind":"image","image":"a.png","keys":[{"t":500},{"t":100}]}]})").Ok());   // t が降順
    CHECK(!ParseLoadingJson(R"({"style":"custom","elements":[{"kind":"video"}]})").Ok());
    // 検証: 丸め・無視（警告）
    ParseResult w = ParseLoadingJson(R"({"minShowMs": 999999, "skipBelowMs": -5, "closeTransition": "Spin", "accent": "red", "tipInterval": 0})");
    CHECK(w.Ok());
    CHECK(w.config.minShowMs == 10000);
    CHECK(w.config.skipBelowMs == 0);
    CHECK(w.config.closeTransition == -1);
    CHECK(!w.config.hasAccent);
    CHECK_NEAR(w.config.tipIntervalSec, 0.5f, 1e-6);
    CHECK(w.warnings.size() >= 4);
    // 遷移の名前は 28 個すべてが往復する
    for (int i = 0; i < kTransitionKindCount; ++i)
    {
        const std::string n = TransitionKindName(i);
        CHECK(!n.empty());
        CHECK(TransitionKindFromName(n) == std::optional<int>(i));
    }
    CHECK(TransitionKindName(kTransitionKindCount)[0] == '\0');
    CHECK(TransitionKindFromName("fadeblack") == std::optional<int>(0));   // 大文字小文字を区別しない
}

// 配線の純ロジック（段 1: Application が使う LoadOptionStash / 閉じる遷移の決め方）
void TestWiringLogic()
{
    LoadOptionStash st;
    LoadOptions o;
    o.style = LoadingStyle::KeyArt;
    o.closeTransition = 5;
    st.Set("scenes/a.json", o);
    CHECK(st.HasFor("scenes/a.json"));
    CHECK(!st.HasFor("scenes/b.json"));
    CHECK(!st.Take("scenes/b.json").has_value());   // 別のシーンには渡さない
    CHECK(!st.HasFor("scenes/a.json"));             // しかも 1 回で捨てる（次の a にも漏れない）
    st.Set("scenes/a.json", o);
    auto t = st.Take("scenes/a.json");
    CHECK(t && t->style == std::optional<LoadingStyle>(LoadingStyle::KeyArt));
    CHECK(!st.Take("scenes/a.json").has_value());   // 2 回目は空
    st.Set("scenes/a.json", LoadOptions{});
    CHECK(!st.Take("scenes/a.json").has_value());   // 中身が空なら渡さない

    // 優先順: 表 > 明示の型 > loading.json > 既定
    CHECK(ResolveCloseTransition(0, std::optional<int>(7), 3, 1, 28) == 7);
    CHECK(ResolveCloseTransition(0, std::nullopt, 3, 1, 28) == 0);
    CHECK(ResolveCloseTransition(-1, std::nullopt, 3, 1, 28) == 3);
    CHECK(ResolveCloseTransition(-1, std::nullopt, -1, 1, 28) == 1);
    CHECK(ResolveCloseTransition(99, std::optional<int>(99), 99, 1, 28) == 1);   // 範囲外はすべて無視
    CHECK_NEAR(ResolveCloseSeconds(0.5f, 900, 1.0f), 0.5, 1e-6);
    CHECK_NEAR(ResolveCloseSeconds(0.0f, 900, 1.0f), 0.9, 1e-6);
    CHECK_NEAR(ResolveCloseSeconds(0.0f, 0, 1.0f), 1.0, 1e-6);
}

void TestLoadOptions()
{
    OptionMap m;
    m["loading"].str = "keyart";
    m["image"].str = "ui/chapter2.png";
    m["transition"].isNumber = true;
    m["transition"].number = 3;
    m["openTransition"].str = "Circle";
    m["tips"].isList = true;
    m["tips"].list = {"a", "b"};
    m["minShow"].isNumber = true;
    m["minShow"].number = 500;
    m["bogus"].str = "x";
    std::vector<std::string> warn;
    LoadOptions o = ParseLoadOptions(m, &warn);
    CHECK(o.style == std::optional<LoadingStyle>(LoadingStyle::KeyArt));
    CHECK(o.image == std::optional<std::string>("ui/chapter2.png"));
    CHECK(o.closeTransition == std::optional<int>(3));
    CHECK(o.openTransition == std::optional<int>(2));
    CHECK(o.tips && o.tips->size() == 2);
    CHECK(o.minShowMs == std::optional<int>(500));
    CHECK(warn.size() == 1);   // bogus だけ
    LoadingConfig base;
    base.tips = {"old"};
    base.images = {"x.png", "y.png"};
    const LoadingConfig eff = ApplyLoadOptions(base, o);
    CHECK(eff.style == LoadingStyle::KeyArt);
    CHECK(eff.images.size() == 1 && eff.images[0] == "ui/chapter2.png");
    CHECK(eff.tips.size() == 2);
    CHECK(eff.closeTransition == 3 && eff.openTransition == 2);
    CHECK(base.tips.size() == 1);   // 元は変えない
    // 不正な値は無視して警告
    OptionMap bad;
    bad["loading"].str = "neon";
    bad["image"].str = "../x.png";
    bad["transition"].isNumber = true;
    bad["transition"].number = 99;
    warn.clear();
    LoadOptions ob = ParseLoadOptions(bad, &warn);
    CHECK(ob.empty());
    CHECK(warn.size() == 3);
    // image だけ指定 = keyart になる。style 指定があればそれを優先
    LoadOptions only;
    only.image = "ui/c.png";
    CHECK(ApplyLoadOptions(LoadingConfig{}, only).style == LoadingStyle::KeyArt);
    only.style = LoadingStyle::Minimal;
    CHECK(ApplyLoadOptions(LoadingConfig{}, only).style == LoadingStyle::Minimal);
}

// 1 色の PNG ではなく本物の画像を作る（WIC が読める PNG をテスト内で作る）
std::vector<uint8_t> MakePng(int w, int h, uint32_t rgb)
{
    PreviewImage im;
    im.width = w; im.height = h;
    im.bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            uint8_t* p = &im.bgra[(static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4];
            const float g = static_cast<float>(x) / static_cast<float>(w);
            p[0] = static_cast<uint8_t>((rgb & 0xFF) * (0.4f + 0.6f * g));
            p[1] = static_cast<uint8_t>(((rgb >> 8) & 0xFF) * (0.4f + 0.6f * g));
            p[2] = static_cast<uint8_t>(((rgb >> 16) & 0xFF) * (0.4f + 0.6f * g));
            p[3] = 255;
        }
    const fs::path tmp = fs::temp_directory_path() / ("dx12e_ldg_png_" + std::to_string(GetCurrentProcessId()) + ".png");
    std::vector<uint8_t> out;
    if (WritePng(tmp.wstring(), im))
    {
        std::ifstream f(tmp, std::ios::binary);
        if (f) out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    std::error_code ec;
    fs::remove(tmp, ec);
    return out;
}

bool NotBlank(const PreviewImage& im, uint32_t* distinct = nullptr)
{
    // 先頭の画素と違う画素が 20 個以上ある（真っ黒・単色でない。minimal は小さな点だけなので割合ではなく個数）
    if (im.bgra.size() < 8) return false;
    size_t diff = 0;
    for (size_t i = 4; i + 3 < im.bgra.size(); i += 4)
        if (std::memcmp(&im.bgra[i], &im.bgra[0], 3) != 0) ++diff;
    if (distinct) *distinct = static_cast<uint32_t>(diff);
    return diff >= 20;
}

void TestRenderSmoke(const std::string& outDir, bool hw)
{
    const std::vector<uint8_t> png = MakePng(320, 180, 0x3060C0);
    CHECK(!png.empty());
    ImageLoader loader = [&](const std::string&) { return png; };

    struct Case { const char* name; LoadingConfig cfg; };
    std::vector<Case> cases;
    {
        LoadingConfig c;
        c.style = LoadingStyle::Gauge;
        c.caption = "LOADING";
        c.tips = {"ヒント: ジャンプ中にもう一度押すと二段ジャンプ"};
        cases.push_back({"gauge", c});
    }
    {
        LoadingConfig c;
        c.style = LoadingStyle::KeyArt;
        c.images = {"ui/key.png"};
        c.hasAccent = true;
        c.accentRgb = 0xFF9030;
        c.caption = "第二章 夜明け前";
        c.tips = {"ヒント: 宝箱は壊せる"};
        cases.push_back({"keyart", c});
    }
    {
        LoadingConfig c;
        c.style = LoadingStyle::Minimal;
        cases.push_back({"minimal", c});
    }
    {
        LoadingConfig c;
        c.style = LoadingStyle::Custom;
        c.images = {"ui/bg.png"};
        c.caption = "CUSTOM";
        CustomElement img;
        img.kind = CustomElement::Kind::Image;
        img.image = "ui/logo.png";
        img.width = 0.25f; img.height = 0.25f;
        img.keys = {{0.0f, 0.2f, 0.4f, 0.5f, 0.0f, 0.0f, Ease::OutCubic}, {600.0f, 0.5f, 0.4f, 1.0f, 1.0f, 360.0f, Ease::Linear}};
        CustomElement txt;
        txt.kind = CustomElement::Kind::Text;
        txt.text = "{percent}%";
        txt.height = 0.08f; txt.width = 0.3f;
        txt.keys = {{0.0f, 0.5f, 0.7f, 1.0f, 1.0f, 0.0f, Ease::Linear}};
        CustomElement gg;
        gg.kind = CustomElement::Kind::Gauge;
        gg.width = 0.6f; gg.height = 0.012f;
        gg.keys = {{0.0f, 0.5f, 0.9f, 1.0f, 1.0f, 0.0f, Ease::Linear}};
        c.elements = {img, txt, gg};
        cases.push_back({"custom", c});
    }
    for (const Case& cs : cases)
    {
        PreviewOptions po;
        po.width = 640; po.height = 360;
        po.durationMs = 900;
        po.intervalMs = 16;
        po.keepEvery = 20;
        po.useWarp = !hw;
        PreviewResult r = RenderPreviewFrames(cs.cfg, po, loader);
        if (!r.ok) std::printf("  [%s] 失敗: %s\n", cs.name, r.error.c_str());
        CHECK(r.ok);
        if (!r.ok) continue;
        CHECK(r.images.size() >= 2);
        CHECK(r.renderIntervals.count > 5);
        // 最後の 1 枚は真っ黒・単色でない。進捗が 1 に着いている
        CHECK(NotBlank(r.images.back()));
        CHECK_NEAR(r.images.back().progress, 1.0f, 1e-3);
        // 進捗は枚数を追って単調
        float prev = -1.0f;
        bool mono = true;
        for (const PreviewImage& im : r.images) { if (im.progress < prev) mono = false; prev = im.progress; }
        CHECK(mono);
        std::printf("  [%s] adapter=%s 枚数=%zu 描画間隔 p50=%.1f p99=%.1f max=%.1f ms\n", cs.name, r.adapter.c_str(), r.images.size(),
                    r.renderIntervals.p50Ms, r.renderIntervals.p99Ms, r.renderIntervals.maxMs);
        if (!outDir.empty())
        {
            const fs::path base = fs::path(outDir);
            std::error_code ec;
            fs::create_directories(base, ec);
            CHECK(WritePng((base / (std::string(cs.name) + "_last.png")).wstring(), r.images.back()));
            CHECK(WritePng((base / (std::string(cs.name) + "_mid.png")).wstring(), r.images[r.images.size() / 2]));
        }
    }
    // 不正な設定は描かずにエラー
    LoadingConfig bad;
    bad.images = {"../x.png"};
    PreviewResult br = RenderPreviewFrames(bad, PreviewOptions{});
    CHECK(!br.ok && !br.error.empty());
}

// SceneLoadPipeline に Attach した LoadingOverlay の流れ（ヘッドレス = gameWnd が null。窓は作らず、専用スレッドが窓なしの面へ描く）
void TestOverlayFlow()
{
    SceneLoadPipeline pipe;
    LoadingOverlay ov;
    LoadingConfig cfg;
    cfg.style = LoadingStyle::Minimal;
    cfg.skipBelowMs = 150;
    cfg.minShowMs = 0;
    ov.Attach(pipe, nullptr, OverlayRect{0, 0, 480, 270}, cfg);
    auto sleepMs = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
    auto waitFor = [&](const std::function<bool()>& pred, int timeoutMs) {
        const auto t0 = std::chrono::steady_clock::now();
        while (!pred())
        {
            if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(timeoutMs)) return false;
            sleepMs(5);
        }
        return true;
    };

    // 1) 50ms で終わるロード: 一度も出さない
    pipe.Progress().Reset();
    CHECK(pipe.Request(LoadRequest{"scenes/a.json", true, true}));
    pipe.AdvanceTo(LoadState::S1_Cover);
    sleepMs(50);
    pipe.AdvanceTo(LoadState::S6_Reveal);
    pipe.Progress().OnStageEnd(LoadStage::S6_Reveal);
    pipe.End(true);
    sleepMs(300);
    CHECK(!ov.IsShown());
    CHECK(ov.Stats().framesPresented == 0);
    CHECK(!ov.HasFailed());

    // 2) 700ms かかるロード: 出る → 終わったら消える（最初の Present 通知を待つ設定）
    ov.SetWaitForFirstPresent(true);
    pipe.Progress().Reset();
    CHECK(pipe.Request(LoadRequest{"scenes/b.json", true, true}));
    pipe.AdvanceTo(LoadState::S1_Cover);
    pipe.AdvanceTo(LoadState::S2_Prepare);
    CHECK(waitFor([&] { return ov.IsShown(); }, 2000));   // 150ms 後に出る
    for (int i = 0; i <= 10; ++i) { pipe.Progress().OnItem(LoadStage::S2_Prepare, "tex", static_cast<uint32_t>(i), 10); sleepMs(40); }
    pipe.AdvanceTo(LoadState::S6_Reveal);
    pipe.Progress().OnStageEnd(LoadStage::S6_Reveal);
    pipe.End(true);
    sleepMs(500);
    CHECK(ov.IsShown());   // 最初の Present の通知が来るまで消えない
    ov.NotifyFirstFramePresented();
    CHECK(waitFor([&] { return ov.IsFinished(); }, 3000));
    CHECK(!ov.IsShown());
    const OverlayStats st = ov.Stats();
    CHECK(st.shownEver);
    CHECK(st.framesPresented > 10);
    CHECK(!st.deviceLost);
    std::printf("  [flow] frames=%llu p50=%.1f max=%.1f ms presenter=%s\n", static_cast<unsigned long long>(st.framesPresented), st.presentIntervals.p50Ms,
                st.presentIntervals.maxMs, st.presenterName.c_str());

    // 3) 上書き: 次のロード 1 回だけ keyart / 遷移を変える
    LoadOptions opt;
    opt.style = LoadingStyle::KeyArt;
    opt.closeTransition = 7;
    ov.SetNextLoadOptions(opt);
    ov.SetWaitForFirstPresent(false);
    pipe.Progress().Reset();
    CHECK(pipe.Request(LoadRequest{"scenes/c.json", true, true}));
    CHECK(ov.CloseTransition(0) == 7);
    pipe.End(true);
    sleepMs(100);
    pipe.Progress().Reset();
    CHECK(pipe.Request(LoadRequest{"scenes/d.json", true, true}));
    CHECK(ov.CloseTransition(0) == 0);   // 上書きは 1 回だけ
    CHECK(ov.OpenMs(300) == 300);
    pipe.End(true);
    ov.Detach();
}

// A1: 3 秒の疑似ロード + 呼び出しスレッド（メイン相当）を CPU で塞いだまま、描画スレッドのフレーム間隔を測る
void MeasureStats(bool hw, const std::string& outDir)
{
    std::printf("A1 測定（3 秒の疑似ロード、呼び出しスレッドは CPU 100%% で塞ぐ。%s）\n", hw ? "ハードウェア GPU" : "WARP");
    const std::vector<uint8_t> png = MakePng(640, 360, 0x204080);
    ImageLoader loader = [&](const std::string&) { return png; };
    const char* names[] = {"gauge", "keyart", "minimal", "custom"};
    for (int i = 0; i < 4; ++i)
    {
        LoadingConfig c;
        c.style = static_cast<LoadingStyle>(i);
        if (c.style == LoadingStyle::KeyArt || c.style == LoadingStyle::Custom) c.images = {"bg.png"};
        if (c.style == LoadingStyle::Custom)
        {
            CustomElement gg;
            gg.kind = CustomElement::Kind::Gauge;
            gg.width = 0.6f; gg.height = 0.012f;
            gg.keys = {{0.0f, 0.5f, 0.9f, 1.0f, 1.0f, 0.0f, Ease::Linear}};
            c.elements = {gg};
        }
        PreviewOptions po;
        po.width = 1280; po.height = 720;
        po.durationMs = 3000;
        po.intervalMs = 16;
        po.keepEvery = 60;
        po.maxImages = 4;
        po.cpuHeavyMainThread = true;
        po.useWarp = !hw;
        PreviewResult r = RenderPreviewFrames(c, po, loader);
        std::printf("  [%s] ok=%d adapter=%s フレーム数=%zu p50=%.2f p99=%.2f max=%.2f ms -> A1(p99<=20, max<=50): %s\n", names[i], r.ok ? 1 : 0, r.adapter.c_str(),
                    r.renderIntervals.count, r.renderIntervals.p50Ms, r.renderIntervals.p99Ms, r.renderIntervals.maxMs, r.renderIntervals.PassesA1() ? "PASS" : "FAIL");
        CHECK(r.ok);
        if (r.ok && !outDir.empty())
            WritePng((fs::path(outDir) / (std::string("stats_") + names[i] + ".png")).wstring(), r.images.back());
    }
}

} // namespace

int main(int argc, char** argv)
{
    std::string outDir;
    bool hw = false, stats = false;
    for (int i = 1; i < argc; ++i)
    {
        if (!std::strcmp(argv[i], "--out") && i + 1 < argc) outDir = argv[++i];
        else if (!std::strcmp(argv[i], "--hw")) hw = true;
        else if (!std::strcmp(argv[i], "--stats")) stats = true;
    }
    TestEasing();
    TestProgressEaser();
    TestShowGate();
    TestCrossfade();
    TestKeyframes();
    TestIntervalStats();
    TestConfigParse();
    TestLoadOptions();
    TestWiringLogic();
    TestRenderSmoke(outDir, hw);
    TestOverlayFlow();
    if (stats) MeasureStats(hw, outDir);
    std::printf("LoadingOverlayTests: %d checks, %d failures\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
