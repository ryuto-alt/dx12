// フォグ V2（renderer/VolumetricFogMath.h）の純関数の検査。GPU 不要。W2-C7 LS-05a。
// 実行: ctest --output-on-failure -R FogV2Math
#include "renderer/VolumetricFogMath.h"

#include <cmath>
#include <cstdio>

using namespace dx12e::fogmath;

namespace
{
int g_fail = 0, g_checks = 0;
#define CHECK(cond, ...)                                                                                   \
    do {                                                                                                   \
        ++g_checks;                                                                                        \
        if (!(cond)) { ++g_fail; std::printf("  NG  line %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } \
    } while (0)
} // namespace

int main()
{
    // ---- 位相関数の球面積分が 1 ± 1e-3（HG / Draine / 混合。水滴の直径 5..50 µm の全域）----
    for (float d = 5.0f; d <= 50.0f; d += 2.5f)
    {
        const MiePhaseParams p = MiePhaseFromDiameter(d);
        const double ihg = IntegrateSphere([&](double c) { return HenyeyGreenstein(c, p.gHg); });
        const double idr = IntegrateSphere([&](double c) { return Draine(c, p.gD, p.alpha); });
        const double imx = IntegrateSphere([&](double c) { return MiePhase(c, p); });
        CHECK(std::fabs(ihg - 1.0) < 1e-3, "d=%.1f HG の積分 %.6f", d, ihg);
        CHECK(std::fabs(idr - 1.0) < 1e-3, "d=%.1f Draine の積分 %.6f", d, idr);
        CHECK(std::fabs(imx - 1.0) < 1e-3, "d=%.1f 混合の積分 %.6f", d, imx);
        CHECK(p.w >= 0.0f && p.w <= 1.0f, "d=%.1f 重み w=%.4f が [0,1] の外", d, p.w);
        CHECK(p.gHg > 0.0f && p.gHg < 1.0f && p.gD > -1.0f && p.gD < 1.0f, "d=%.1f g が範囲の外", d);
        CHECK(p.alpha > 0.0f, "d=%.1f alpha=%.3f", d, p.alpha);
    }
    // ---- 4 係数が analytic.py（Jendersie & d'Eon の当てはめ）と一致 ----
    {
        struct Ref { float d, gHg, gD, alpha, w; };
        static const Ref refs[] = {
            { 5.0f,  0.9706779637913735f, 0.5083416163246844f, 17.06809849400308f, 0.44782948956417074f },
            { 10.0f, 0.988176691700256f,  0.5556712547839497f, 21.995520856274638f, 0.4819554318404214f },
            { 20.0f, 0.9946100488447231f, 0.5937905847209213f, 27.113693722212247f, 0.4981594843291369f },
            { 40.0f, 0.9974189203448397f, 0.6192843233156717f, 31.27258993629309f, 0.5060553300922669f },
            { 50.0f, 0.997952443482353f,  0.6250844703668166f, 32.315427791972155f, 0.5076183244841661f },
        };
        for (const Ref& r : refs)
        {
            const MiePhaseParams p = MiePhaseFromDiameter(r.d);
            CHECK(std::fabs(p.gHg - r.gHg) < 1e-5, "d=%.0f gHg %.6f vs %.6f", r.d, p.gHg, r.gHg);
            CHECK(std::fabs(p.gD - r.gD) < 1e-5, "d=%.0f gD %.6f vs %.6f", r.d, p.gD, r.gD);
            CHECK(std::fabs(p.alpha - r.alpha) < 1e-3, "d=%.0f alpha %.5f vs %.5f", r.d, p.alpha, r.alpha);
            CHECK(std::fabs(p.w - r.w) < 1e-5, "d=%.0f w %.6f vs %.6f", r.d, p.w, r.w);
        }
    }
    // 範囲の外の直径は端へクランプ（発散しない）
    {
        const MiePhaseParams a = MiePhaseFromDiameter(1.0f), b = MiePhaseFromDiameter(kDropletMinUm);
        CHECK(a.gHg == b.gHg && a.w == b.w, "下限のクランプ");
        const MiePhaseParams c = MiePhaseFromDiameter(1000.0f), e = MiePhaseFromDiameter(kDropletMaxUm);
        CHECK(c.gHg == e.gHg && c.w == e.w, "上限のクランプ");
    }
    // 光芒の形: 前方のピークが等方より十分強く、後方の暈（Draine の α）が HG 単体より持ち上がる（d=20µm）
    {
        const MiePhaseParams p = MiePhaseFromDiameter(20.0f);
        const double fwd = MiePhase(1.0, p), bwd = MiePhase(-1.0, p), iso = 1.0 / (4.0 * kPi);
        CHECK(fwd > 50.0 * iso, "前方ピーク %.3f", fwd);
        CHECK(bwd > HenyeyGreenstein(-1.0, p.gHg), "後方の暈 %.5f が HG 単体 %.5f 以下", bwd, HenyeyGreenstein(-1.0, p.gHg));
        CHECK(fwd > bwd, "前方 > 後方");
    }
    // 等方（g=0, α=0）は 1/4π
    CHECK(std::fabs(Draine(0.3, 0.0, 0.0) - 1.0 / (4.0 * kPi)) < 1e-12, "等方");
    CHECK(std::fabs(HenyeyGreenstein(-0.7, 0.0) - 1.0 / (4.0 * kPi)) < 1e-12, "HG の等方");

    // ---- 均質媒質の単一散乱の閉形式 ----
    {
        const double E = 3.0, sT = 0.04, sS = 0.036, ph = 0.2, dist = 50.0;
        const double got = HomogeneousSingleScatter(E, sS, sT, ph, dist);
        // 区間を 100000 分割して数値積分（光の透過率 1・視線の透過率 exp(-σt x)）
        double ref = 0.0;
        const int n = 100000;
        for (int i = 0; i < n; ++i)
        {
            const double x = (i + 0.5) * dist / n;
            ref += E * sS * ph * std::exp(-sT * x) * (dist / n);
        }
        CHECK(std::fabs(got - ref) / ref < 1e-6, "閉形式 %.6f と数値積分 %.6f", got, ref);
        CHECK(HomogeneousSingleScatter(E, sS, 0.0, ph, dist) == 0.0, "σt=0");
    }

    // ---- 時間フィルタ ----
    CHECK(ClipToBox(5.0f, 1.0f, 0.5f, 1.25f) == 1.0f + 0.625f, "上へクリップ");
    CHECK(ClipToBox(-5.0f, 1.0f, 0.5f, 1.25f) == 1.0f - 0.625f, "下へクリップ");
    CHECK(ClipToBox(1.2f, 1.0f, 0.5f, 1.25f) == 1.2f, "箱の中はそのまま");
    CHECK(ClipToBox(2.0f, 1.0f, 0.0f, 1.25f) == 1.0f, "σ=0 は平均へ（静止した一様な領域の履歴は現在の値へ収束）");
    CHECK(TemporalBlend(0.05f, 0) == 0.05f, "通常の混ぜ率");
    CHECK(TemporalBlend(0.05f, 3) == kTemporalBurstBlend, "太陽が動いた直後は 0.5");
    CHECK(TemporalBlend(0.8f, 2) == 0.8f, "元が 0.5 より大きければ下げない");

    // ---- スライス数 ----
    CHECK(kSlicesEpic == 128 && kSlicesHigh == 96 && kSlicesLow == 64 && kDegradedSlices == 96, "スライス数の定数");

    std::printf("FogV2MathTests: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
