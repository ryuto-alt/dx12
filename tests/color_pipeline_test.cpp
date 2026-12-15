// W3-B4 / B5: Combine-LUT の CPU 基準（renderer/ColorPipelineMath.h / ColorPipeline.h）の純関数試験。GPU は要らない。
//   ・白の補正 / 色温度: 6500K・Tint 0 が恒等、3200K の xy、白の補正モードの白点
//   ・ColorCorrect（手計算の例）・領域の重みの合計・シェーパーの往復
//   ・LUT の再生成の鍵（効かない欄では変わらない）・CB の大きさ
//   HLSL 側との一致は tests/tonemap_gpu_test.cpp（GPU で LUT の中身を作って比べる）。
#include "renderer/ColorPipeline.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <thread>
#include <vector>

namespace
{
int g_failures = 0, g_checks = 0;
}
#define CHECK_MSG(cond, ...)                                              \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            std::printf("FAIL %s:%d: %s -- ", __FILE__, __LINE__, #cond); \
            std::printf(__VA_ARGS__);                                     \
            std::printf("\n");                                            \
            ++g_failures;                                                 \
        }                                                                 \
    } while (0)
#define CHECK(cond) CHECK_MSG(cond, "")

using namespace dx12e::color;
namespace drt = dx12e::drt;

namespace
{
Xy XyOfRgb709(V3 rgb)
{
    const V3 xyz = Mul(kRec709ToXyz, rgb);
    const double s = xyz.x + xyz.y + xyz.z;
    return { xyz.x / s, xyz.y / s };
}
V3 RgbOfXy(Xy c) { return Mul(Inverse(kRec709ToXyz), XyToXyz(c)); }

void TestWhiteBalance()
{
    std::mt19937 rng(1234);
    std::uniform_real_distribution<double> d(0.0, 8.0);
    for (int mode = 0; mode < 2; ++mode)
    {
        const Mat3 m = WhiteBalanceMatrix709(mode, 6500.0, 0.0);
        double worst = 0.0;
        for (int i = 0; i < 1000; ++i)
        {
            const V3 c{ d(rng), d(rng), d(rng) };
            const V3 o = Mul(m, c);
            worst = (std::max)({ worst, std::fabs(o.x - c.x), std::fabs(o.y - c.y), std::fabs(o.z - c.z) });
        }
        CHECK_MSG(worst <= 1e-6, "mode %d identity worst %.3g", mode, worst);
    }

    // 3200K（色温度モード）: 基準白（6500K の軌跡上の白）が 3200K の白へ写る
    const Xy loc3200 = LocusXy(3200.0);
    // ★計画書は xy(0.4232, 0.3974) としていたが、Planck 軌跡の文献式（Kang 2002 の三次式）は 3200K で (0.4232, 0.3991)。
    //   y の 0.3974 は式から出ない値なので、式の値 0.3991 を採る（x は計画書どおり）。
    CHECK_MSG(std::fabs(loc3200.x - 0.4232) <= 5e-4 && std::fabs(loc3200.y - 0.3991) <= 5e-4, "3200K xy (%.4f, %.4f)", loc3200.x, loc3200.y);
    {
        const Mat3 m = WhiteBalanceMatrix709(kWbColorTemp, 3200.0, 0.0);
        const Xy out = XyOfRgb709(Mul(m, RgbOfXy(LocusXy(kWbReferenceK))));
        CHECK_MSG(std::fabs(out.x - loc3200.x) <= 5e-4 && std::fabs(out.y - loc3200.y) <= 5e-4, "color-temp white (%.4f, %.4f)", out.x, out.y);
    }
    // 白の補正モード: T の光で撮った白が基準白へ戻る（複数の T / Tint）
    for (double t : { 2700.0, 3200.0, 4500.0, 5600.0, 8000.0, 12000.0 })
        for (double tint : { -0.5, 0.0, 0.5 })
        {
            const Mat3 m = WhiteBalanceMatrix709(kWbCorrect, t, tint);
            const Xy src = WhitePoint(t, tint);
            const Xy out = XyOfRgb709(Mul(m, RgbOfXy(src)));
            const Xy ref = LocusXy(kWbReferenceK);
            CHECK_MSG(std::fabs(out.x - ref.x) <= 5e-4 && std::fabs(out.y - ref.y) <= 5e-4, "wb-correct T=%g tint=%g (%.4f, %.4f)", t, tint, out.x, out.y);
        }
    // 色温度は 1 ステップで単調（暖色 → 寒色で R/B 比が下がる）
    {
        double prev = 1e9;
        for (double t = 2000.0; t <= 12000.0; t += 500.0)
        {
            const V3 o = Mul(WhiteBalanceMatrix709(kWbColorTemp, t, 0.0), V3{ 0.5, 0.5, 0.5 });
            const double rb = o.x / o.z;
            CHECK_MSG(rb < prev + 1e-9, "R/B not monotonic at %g", t);
            prev = rb;
        }
    }
}

void TestColorCorrect()
{
    auto closeV3 = [](V3 a, V3 b, double tol) {   // ★near は Windows のマクロなので使えない
        return std::fabs(a.x - b.x) <= tol && std::fabs(a.y - b.y) <= tol && std::fabs(a.z - b.z) <= tol;
    };
    const V3 grey{ 0.25, 0.25, 0.25 };
    CcRegion r;
    // 1) 既定は恒等
    CHECK(closeV3(ColorCorrect({ 0.3, 0.1, 0.6 }, r), { 0.3, 0.1, 0.6 }, 1e-9));
    // 2) ゲイン 2
    r = CcRegion{}; r.gain = { 2, 2, 2 };
    CHECK(closeV3(ColorCorrect({ 0.3, 0.1, 0.6 }, r), { 0.6, 0.2, 1.2 }, 1e-5));
    // 3) オフセット 0.1
    r = CcRegion{}; r.off = { 0.1, 0.1, 0.1 };
    CHECK(closeV3(ColorCorrect({ 0.3, 0.1, 0.6 }, r), { 0.4, 0.2, 0.7 }, 1e-5));
    // 4) コントラスト 2（0.18 を軸）: 0.36 → 0.72、0.18 → 0.18
    r = CcRegion{}; r.con = { 2, 2, 2 };
    CHECK(closeV3(ColorCorrect({ 0.36, 0.36, 0.36 }, r), { 0.72, 0.72, 0.72 }, 1e-5));
    CHECK(closeV3(ColorCorrect({ 0.18, 0.18, 0.18 }, r), { 0.18, 0.18, 0.18 }, 1e-5));
    // 5) ガンマ 2: 0.25 → 0.5
    r = CcRegion{}; r.gam = { 2, 2, 2 };
    CHECK(closeV3(ColorCorrect(grey, r), { 0.5, 0.5, 0.5 }, 1e-5));
    // 6) 彩度 0: 輝度（AP1）だけになる
    r = CcRegion{}; r.sat = { 0, 0, 0 };
    {
        const V3 c{ 0.8, 0.2, 0.1 };
        const double l = LumaAp1(c);
        CHECK(closeV3(ColorCorrect(c, r), { l, l, l }, 1e-5));
    }
    // 0 でも NaN を出さない
    r = CcRegion{}; r.con = { 0, 0, 0 };
    {
        const V3 o = ColorCorrect({ 0, 0, 0 }, r);
        CHECK(std::isfinite(o.x) && std::isfinite(o.y) && std::isfinite(o.z));
    }

    // 領域の重みの合計 = 1
    GradeParams gp;
    double worst = 0.0;
    for (int i = 0; i <= 2000; ++i)
    {
        const double luma = std::pow(10.0, -4.0 + 6.0 * i / 2000.0);
        const RegionWeights w = ShadowMidHighWeights(luma, gp);
        worst = (std::max)(worst, std::fabs(w.s + w.m + w.h - 1.0));
        CHECK_MSG(w.s >= -1e-12 && w.h >= -1e-12, "negative weight at %g", luma);
    }
    CHECK_MSG(worst <= 1e-12, "weights sum worst %.3g", worst);
}

void TestShaper()
{
    double worst = 0.0;
    for (int i = 0; i <= 1000; ++i)
    {
        const double u = i / 1000.0;
        worst = (std::max)(worst, std::fabs(LinearToShaper(ShaperToLinear(u)) - u));
    }
    CHECK_MSG(worst <= 1e-5, "shaper round trip %.3g", worst);
    CHECK_MSG(std::fabs(ShaperToLinear(0.0)) <= 1e-12, "shaper(0) = %.3g", ShaperToLinear(0.0));
    CHECK_MSG(std::fabs(ShaperToLinear(0.5) - (0.18 - kShaperC)) <= 1e-9, "shaper(0.5)");
    CHECK(std::fabs(ShaperToLutCoord(0.0) - 0.5 / kLutSize) < 1e-12 && std::fabs(ShaperToLutCoord(1.0) - (kLutSize - 0.5) / kLutSize) < 1e-12);
}

void TestPipeline()
{
    using dx12e::PostProcessSettings;
    PostProcessSettings s;
    s.enabled = true;
    // 既定のグレーディング（cgV2On = true だが全部既定）は、グレーディング無しと同じ値になる
    for (int tm : { 0, 1, 2, 3, 4, 5 })
    {
        PostProcessSettings a = s; a.tonemapper = tm; a.cgV2On = false;
        PostProcessSettings b = s; b.tonemapper = tm; b.cgV2On = true;
        const PipelineParams pa = MakePipelineParams(a), pb = MakePipelineParams(b);
        double worst = 0.0;
        std::mt19937 rng(7 + tm);
        std::uniform_real_distribution<double> d(0.0, 3.0);
        for (int i = 0; i < 500; ++i)
        {
            const V3 c{ d(rng), d(rng), d(rng) };
            const V3 x = EvalDisplay(c, pa, nullptr), y = EvalDisplay(c, pb, nullptr);
            worst = (std::max)({ worst, std::fabs(x.x - y.x), std::fabs(x.y - y.y), std::fabs(x.z - y.z) });
        }
        CHECK_MSG(worst <= 2e-5, "tm %d default grade vs none: %.3g", tm, worst);
    }
    // ID 0 / 2 の符号化は pow(1/2.2)、3 以降は sRGB
    {
        PostProcessSettings a = s; a.tonemapper = 2; a.cgV2On = false;
        const V3 o = EvalDisplay({ 0.18, 0.18, 0.18 }, MakePipelineParams(a), nullptr);
        CHECK(std::fabs(o.x - std::pow(0.18, 1.0 / 2.2)) <= 1e-9);
        a.tonemapper = 4;
        const V3 o4 = EvalDisplay({ 0.18, 0.18, 0.18 }, MakePipelineParams(a), nullptr);
        CHECK_MSG(std::fabs(o4.x - SrgbOetf(0.18)) <= 1e-6, "linear tonemap %.9f", o4.x);   // PhotometricMath は float
    }

    // LUT を使う設定か
    {
        PostProcessSettings a;
        CHECK(!WantsCombineLut(a));
        a.cgV2On = true; a.enabled = true;
        CHECK(WantsCombineLut(a));
        a.enabled = false;
        CHECK(!WantsCombineLut(a));
        a.tonemapper = kTmAgxFull;
        CHECK(WantsCombineLut(a));
    }

    // 再生成の鍵: 効かない欄では変わらない / 効く欄で変わる
    {
        PostProcessSettings a; a.enabled = true; a.cgV2On = true; a.tonemapper = 0;
        const uint64_t k0 = CombineLutKey(MakePipelineParams(a));
        PostProcessSettings b = a; b.filmSlope = 1.3f;                   // ID 0 では film は効かない
        CHECK(CombineLutKey(MakePipelineParams(b)) == k0);
        b = a; b.exposure = 3.0f; b.ev100 = 5.0f; b.exposureMode = 1;     // 露出は鍵に入らない
        CHECK(CombineLutKey(MakePipelineParams(b)) == k0);
        b = a; b.wbTempK = 4000.0f;
        CHECK(CombineLutKey(MakePipelineParams(b)) != k0);
        b = a; b.ccGlobalGain = { 1.2f, 1.0f, 1.0f };
        CHECK(CombineLutKey(MakePipelineParams(b)) != k0);
        b = a; b.tonemapper = 3;
        const uint64_t k3 = CombineLutKey(MakePipelineParams(b));
        b.filmSlope = 1.3f;
        CHECK(CombineLutKey(MakePipelineParams(b)) != k3);
        b = a; b.tonemapper = 1;
        CHECK(CombineLutKey(MakePipelineParams(b)) != k0);
    }
    static_assert(sizeof(CombineLutCB) == 432, "CombineLutCB");
}
// ---- B5: AgX 完全版 / Uno DRT ----
void TestAgxAndDrt()
{
    using dx12e::PostProcessSettings;
    // 行列の導出が tools/color/agx_matrices.py（--cpp の出力）と一致する（パラメータを変えたら両方の表を更新する）
    {
        static const double kIn[9] = { 0.547936717526, 0.335329836893, 0.116784846350,
                                       0.095569025523, 0.870879967020, 0.033538193911,
                                       0.031642215104, 0.115561982939, 0.852593543887 };
        static const double kOut[9] = { 1.739214520500, -0.669239491902, -0.070134018576,
                                        -0.148082477619, 1.235431086646, -0.087325691762,
                                        -0.066877123885, -0.152673210755, 1.219790355810 };
        const Mat3 a = AgxSrgbToInset(), b = AgxOutsetToSrgb();
        double w = 0.0;
        for (int i = 0; i < 9; ++i) w = (std::max)({ w, std::fabs(a[i] - kIn[i]), std::fabs(b[i] - kOut[i]) });
        CHECK_MSG(w <= 1e-9, "AgX matrices vs python: %.3g", w);
        // 白（1,1,1）は inset でほぼ保たれる（回転を入れているので 1e-3 のずれまで。行の和は 1 に近い）
        const V3 wv = Mul(AgxSrgbToInset(), V3{ 1, 1, 1 });
        CHECK_MSG(std::fabs(wv.x - 1) < 1e-3 && std::fabs(wv.y - 1) < 1e-3 && std::fabs(wv.z - 1) < 1e-3, "AgX inset keeps white (%.6f %.6f %.6f)", wv.x, wv.y, wv.z);
    }
    // 中間灰（0.18）の表示値（sRGB の符号化後）
    auto grey = [](int tm, int look) {
        PostProcessSettings s; s.enabled = true; s.tonemapper = tm; s.agxLook = look; s.drtPeakNits = 100.0f;
        const PipelineParams p = MakePipelineParams(s);
        drt::Drt d(100.0);
        return EvalDisplay({ 0.18, 0.18, 0.18 }, p, tm == 7 ? &d : nullptr);
    };
    const V3 gBase = grey(6, 0), gPunchy = grey(6, 1), gDrt = grey(7, 0);
    std::printf("  mid-grey display: AgX base %.4f punchy %.4f golden %.4f / DRT %.4f\n", gBase.y, gPunchy.y, grey(6, 2).y, gDrt.y);
    CHECK_MSG(gBase.y >= 0.49 && gBase.y <= 0.51, "AgX base mid-grey %.4f", gBase.y);
    CHECK_MSG(gPunchy.y >= 0.38 && gPunchy.y <= 0.40, "AgX punchy mid-grey %.4f", gPunchy.y);
    CHECK_MSG(gDrt.y >= 0.34 && gDrt.y <= 0.36, "DRT mid-grey %.4f", gDrt.y);
    // 無彩色は無彩色のまま
    CHECK(std::fabs(gBase.x - gBase.z) < 1e-3 && std::fabs(gDrt.x - gDrt.z) < 2e-3);

    // トーンスケール（ACES 2.0 の文書の表）
    struct Row { double peak, y, nits; };
    const Row rows[] = { { 100, 0.18, 10.000 }, { 100, 1.0, 45.757 }, { 100, 2.0, 63.988 },
                         { 1000, 0.18, 14.512 }, { 1000, 1.0, 106.564 }, { 1000, 2.0, 205.783 } };
    for (const Row& r : rows)
    {
        const double v = drt::TonescaleNits(drt::MakeTonescale(r.peak), r.y);
        CHECK_MSG(std::fabs(v - r.nits) / r.nits <= 0.005, "tonescale peak %g y %g: %.4f vs %.4f", r.peak, r.y, v, r.nits);
    }
    // 中間灰まわりの log-log 傾き < 1.55
    {
        const drt::Tonescale ts = drt::MakeTonescale(100.0);
        const double a = drt::TonescaleNits(ts, 0.18 * 0.9), b = drt::TonescaleNits(ts, 0.18 * 1.1);
        const double slope = std::log(b / a) / std::log(1.1 / 0.9);
        CHECK_MSG(slope < 1.55, "mid-grey slope %.3f", slope);
    }
    // 単調（明るい入力ほど明るい）・有限
    {
        drt::Drt d(100.0);
        double prev = -1.0;
        for (int i = 0; i <= 60; ++i)
        {
            const double y = std::pow(10.0, -3.0 + 0.1 * i);
            const double in[3] = { y, y, y };
            double o[3];
            d.Eval(in, o);
            CHECK_MSG(std::isfinite(o[0]) && std::isfinite(o[1]) && std::isfinite(o[2]), "DRT non-finite at %g", y);
            CHECK_MSG(o[1] >= prev - 1e-6, "DRT not monotonic at %g", y);
            prev = o[1];
        }
    }
    // 表の作成時間（参考値。環境で変わるので上限は緩く 5 秒。実測は出力する）
    {
        const auto t0 = std::chrono::steady_clock::now();
        const std::vector<float> t = drt::BuildTable(100.0);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("  DRT table build (65^3, %u hw threads): %.1f ms\n", std::thread::hardware_concurrency(), ms);
        CHECK(t.size() == static_cast<size_t>(65) * 65 * 65 * 4);
        CHECK_MSG(ms < 5000.0, "DRT table build %.1f ms", ms);
        // 表の格子点 = Eval の値
        drt::Drt d(100.0);
        const int idx[3] = { 20, 33, 50 };
        const double in[3] = { ShaperToLinear(idx[0] / 64.0), ShaperToLinear(idx[1] / 64.0), ShaperToLinear(idx[2] / 64.0) };
        double o[3];
        d.Eval(in, o);
        const float* p = &t[((static_cast<size_t>(idx[2]) * 65 + idx[1]) * 65 + idx[0]) * 4];
        CHECK(std::fabs(p[0] - o[0]) < 1e-6 && std::fabs(p[1] - o[1]) < 1e-6 && std::fabs(p[2] - o[2]) < 1e-6);
    }
    // 色相の保存（hdr_range の目安: 明るい高彩度の赤・緑・青が ±5 度以内）
    {
        auto hue = [](V3 c) { return std::atan2(std::sqrt(3.0) * (c.y - c.z), 2.0 * c.x - c.y - c.z) * 180.0 / 3.14159265358979323846; };
        drt::Drt d(100.0);
        const V3 cols[] = { { 1.0, 0.1, 0.05 }, { 0.1, 1.0, 0.2 }, { 0.1, 0.3, 1.0 }, { 0.8, 0.4, 0.05 } };
        for (const V3& c : cols)
            for (double k : { 0.5, 2.0, 8.0 })
            {
                const double in[3] = { c.x * k, c.y * k, c.z * k };
                double o[3];
                d.Eval(in, o);
                const V3 a = Mul(kAp1ToRec709, V3{ in[0], in[1], in[2] });
                double dh = hue({ o[0], o[1], o[2] }) - hue(a);
                if (dh > 180) dh -= 360; else if (dh < -180) dh += 360;
                // ★計画書の ±5 度は hdr_range のシーンでの目標。ここは純関数の 8 倍の過剰露出まで含めた粗い下限（10 度）で、実測は出力する
                CHECK_MSG(std::fabs(dh) <= 10.0 || (std::min)({ o[0], o[1], o[2] }) > 0.9, "DRT hue shift %.2f deg for (%.2f %.2f %.2f) x%.1f", dh, c.x, c.y, c.z, k);
            }
    }
}
} // namespace

int main()
{
    TestWhiteBalance();
    TestColorCorrect();
    TestShaper();
    TestPipeline();
    TestAgxAndDrt();
    std::printf("ColorPipelineTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
