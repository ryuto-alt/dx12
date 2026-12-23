// 「自動」の品質: GPU の名前・VRAM・DXR / DLSS の可否 → 段（renderer/QualityAuto.h）と、実行時の調整（renderer/QualityLimits.h）。
// ヘッダだけで完結（GPU 不要）。★段の境目の数値は budgets/quality_presets.json で変わる。ここは「どの GPU がどの段か」を固定する。
#include "renderer/QualityAuto.h"

#include <cstdio>
#include <cstring>

using namespace dx12e;

namespace { int g_failures = 0, g_checks = 0; }
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace
{
GpuFacts Gpu(const char* name, double gb, bool dxr = true, bool dlss = true, bool integrated = false)
{
    GpuFacts g;
    g.name = name; g.dedicatedVramBytes = static_cast<u64>(gb * 1024.0 * 1024.0 * 1024.0);
    g.dxr = dxr; g.dlss = dlss; g.integrated = integrated;
    return g;
}
bool Is(const GpuFacts& g, const char* tier)
{
    const QualityAutoDecision d = DecideQualityAuto(g);
    const char* got = GetQualityAutoTiers()[d.tier].id;
    if (std::strcmp(got, tier) == 0 && !d.reason.empty()) return true;
    std::printf("  %s → %s（期待 %s）: %s\n", g.name.c_str(), got, tier, d.reason.c_str());
    return false;
}
struct FakeRt { float reflectionMaxRoughness; bool reflectionHalfRes; };
struct FakeDdgi { float budgetMs; };
} // namespace

int main()
{
    const auto& tiers = GetQualityAutoTiers();

    // ---- 実在の GPU（名前は DXGI の Description の形）。VRAM は公称より少し小さく返る ----
    CHECK(Is(Gpu("NVIDIA GeForce RTX 5060", 7.75), "epic_plus"));
    CHECK(Is(Gpu("NVIDIA GeForce RTX 3060", 11.8), "epic"));
    CHECK(Is(Gpu("NVIDIA GeForce RTX 3060 Laptop GPU", 5.86), "epic"));
    CHECK(Is(Gpu("NVIDIA GeForce RTX 4090", 23.6), "ultra"));
    CHECK(Is(Gpu("NVIDIA GeForce GTX 1660", 5.86, /*dxr*/ false, /*dlss*/ false), "high"));
    CHECK(Is(Gpu("NVIDIA GeForce GTX 1660", 5.86, /*dxr*/ true,  /*dlss*/ false), "high"));   // DXR ありと言われても Epic にはしない
    CHECK(Is(Gpu("AMD Radeon RX 7800 XT", 15.9, true, false), "epic"));
    CHECK(Is(Gpu("AMD Radeon RX 6600", 7.95, true, false), "high"));                          // レイトレーシングが弱い
    CHECK(Is(Gpu("Intel(R) UHD Graphics 770", 0.12, false, false, true), "low"));
    CHECK(Is(Gpu("AMD Radeon(TM) 780M Graphics", 0.5, true, false, true), "medium"));
    CHECK(Is(Gpu("Microsoft Basic Render Driver", 0.0, false, false, true), "low"));

    // ---- 表に無い名前: VRAM から。どれも落ちず、必ず段が決まる ----
    CHECK(Is(Gpu("NVIDIA GeForce RTX 9090", 31.5), "epic_plus"));
    CHECK(Is(Gpu("Foo Bar 9000", 7.9), "epic"));
    CHECK(Is(Gpu("Foo Bar 9000", 7.9, false, false), "high"));
    CHECK(Is(Gpu("", 0.0, false, false), "low"));
    CHECK(!DecideQualityAuto(Gpu("Foo Bar 9000", 7.9)).known);

    // ---- 名前の読み分け ----
    {
        const auto m = [](const char* n) { return DecideQualityAuto(Gpu(n, 8.0)); };
        CHECK(m("NVIDIA GeForce RTX 5060 Ti").matched == "rtx 5060 ti");       // 長い方を優先
        CHECK(m("RTX3060Ti").matched == "rtx 3060 ti");                         // くっついた書き方
        CHECK(m("AMD Radeon RX 7900 XTX").matched == "rx 7900 xtx");
        CHECK(m("NVIDIA GeForce RTX 3060 Laptop GPU").laptop && !m("NVIDIA GeForce RTX 3060").laptop);
        CHECK(m("NVIDIA GeForce RTX 2080 with Max-Q Design").laptop);
        CHECK(m("AMD Radeon RX 7600M XT").matched == "rx 7600" && m("AMD Radeon RX 7600M XT").laptop);
        CHECK(m("AMD Radeon RX 6800S").matched == "rx 6800" && m("AMD Radeon RX 6800S").laptop);
        CHECK(m("AMD Radeon 780M Graphics").matched == "radeon 780m");          // 内蔵の M はノート用の印ではない
        CHECK(m("NVIDIA RTX A2000").matched.empty());                           // 単語の途中・別の系列に当てない
        CHECK(m("NVIDIA GeForce RTX 3060 Laptop GPU").score < m("NVIDIA GeForce RTX 3060").score);
    }

    // ---- 制約: VRAM が足りなければ速くても下げる / DXR が無ければレイトレーシングの段にしない / DLSS なしは同じか軽い ----
    CHECK(Is(Gpu("NVIDIA GeForce RTX 3060 Ti", 3.9), "epic_light"));
    CHECK(Is(Gpu("NVIDIA GeForce RTX 2060 Laptop GPU", 5.86), "epic_light"));
    for (const auto& g : qualityauto::kGpus)
        for (const double gb : { 2.0, 4.0, 6.0, 8.0, 12.0, 24.0 })
        {
            const QualityAutoDecision on = DecideQualityAuto(Gpu(g.match, gb)), noDxr = DecideQualityAuto(Gpu(g.match, gb, false)),
                                      noDlss = DecideQualityAuto(Gpu(g.match, gb, true, false));
            CHECK(on.known && on.matched == g.match);
            CHECK(static_cast<double>(tiers[on.tier].minVramGb) <= gb);
            CHECK(!tiers[noDxr.tier].needsDxr);
            CHECK(noDlss.tier >= on.tier && noDxr.tier >= on.tier);
            CHECK(DecideQualityAuto(Gpu(g.match, gb + 1.0)).tier <= on.tier);   // VRAM が増えて段が下がることは無い
        }

    // ---- 表: 重い段から順・最後は無条件・既存の 5 段の上にだけ乗る ----
    CHECK(tiers.back().minScore == 0.0f && tiers.back().minVramGb == 0.0f && !tiers.back().needsDxr);
    for (size_t i = 0; i < tiers.size(); ++i)
    {
        CHECK(tiers[i].base < QualityPresetId::Count);
        if (i) CHECK(tiers[i].minScore < tiers[i - 1].minScore && tiers[i].base <= tiers[i - 1].base);
    }

    // ---- 調整: 既定は何も変えない。使う値 = min(上限, max(シーンの値, 引き上げ)) ----
    using namespace qualitytuning;
    CHECK(ActiveQualityTuning() == QualityTuning{});
    for (const int v : { 8, 48, 64, 128 }) CHECK(FogSlices(v) == v && CloudSteps(v) == v);
    for (const int v : { 0, 1, 2, 3 }) CHECK(DlssQuality(v) == v);
    for (const bool half : { false, true })
        CHECK(Rt(FakeRt{0.6f, half}).reflectionMaxRoughness == 0.6f && Rt(FakeRt{0.6f, half}).reflectionHalfRes == half);
    CHECK(Ddgi(FakeDdgi{1.0f}).budgetMs == 1.0f);

    QualityTuning cap;
    cap.rtReflectMaxRoughness = 0.4f; cap.rtReflectHalfRes = true; cap.ddgiBudgetMs = 0.5f; cap.fogSlices = 64; cap.cloudSteps = 32; cap.dlssQuality = 2;
    ActiveQualityTuning() = cap;
    CHECK(FogSlices(128) == 64 && FogSlices(48) == 48 && CloudSteps(64) == 32 && CloudSteps(16) == 16);
    CHECK(DlssQuality(1) == 2 && DlssQuality(3) == 3);
    CHECK(Rt(FakeRt{0.6f, false}).reflectionMaxRoughness == 0.4f && Rt(FakeRt{0.3f, false}).reflectionMaxRoughness == 0.3f && Rt(FakeRt{0.3f, false}).reflectionHalfRes);
    CHECK(Ddgi(FakeDdgi{1.0f}).budgetMs == 0.5f && Ddgi(FakeDdgi{0.2f}).budgetMs == 0.2f);

    QualityTuning up;
    up.rtReflectFullRes = true; up.ddgiBudgetMinMs = 2.0f; up.fogSlicesMin = 128; up.cloudStepsMin = 96; up.dlssQualityMin = 0;
    ActiveQualityTuning() = up;
    CHECK(FogSlices(64) == 128 && CloudSteps(48) == 96 && CloudSteps(128) == 128 && DlssQuality(1) == 0);
    CHECK(!Rt(FakeRt{0.6f, true}).reflectionHalfRes && Ddgi(FakeDdgi{1.0f}).budgetMs == 2.0f && Ddgi(FakeDdgi{3.0f}).budgetMs == 3.0f);

    // ---- DLAA: 段 x 出力の大きさ。1920x1200 までは DLAA、それより大きければ Quality ----
    {
        struct Out { unsigned w, h; bool dlaa; };
        const Out outs[] = { {1920, 1080, true}, {1920, 1200, true}, {1920, 1201, false}, {2560, 1440, false}, {3840, 2160, false} };
        int seen = 0;
        for (const QualityAutoTier& t : tiers)
        {
            const std::string id = t.id;
            const bool plus = id == "epic_plus" || id == "ultra";
            if (!plus && id != "epic") continue;
            ++seen;
            ActiveQualityTuning() = t.tune;
            for (const Out& o : outs)
            {
                CHECK(DlssQuality(1, o.w, o.h) == (plus && o.dlaa ? 0 : 1));
                if (plus) CHECK(DlssQuality(0, o.w, o.h) == (o.dlaa ? 0 : 1));   // シーンの値が DLAA でも、大きい出力では Quality
                CHECK(DlssQuality(2, o.w, o.h) == 2 && DlssQuality(3, o.w, o.h) == 3);   // 軽い品質のシーンは引き上げない
            }
        }
        CHECK(seen == 3);
        ActiveQualityTuning() = QualityTuning{};
        for (const Out& o : outs) for (const int v : { 0, 1, 2, 3 }) CHECK(DlssQuality(v, o.w, o.h) == v);   // 「自動」でなければ何も変えない
    }
    ActiveQualityTuning() = QualityTuning{};

    std::printf("quality_auto: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
