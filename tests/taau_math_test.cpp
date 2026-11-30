// TAAU の純関数の検算（W2-BD-B7）。renderer/TaauMath.h（ヘッダオンリー・GPU 非依存）。
//   大きさの計画（DLSS / TAAU / 空間スケールの 3 系統 x 撮影中のオフスクリーン）、位相数、ミップバイアス、再構成の重みの正規化、RCAS。
#include "renderer/TaauMath.h"

#include <cmath>
#include <cstdio>

using namespace dx12e;
using namespace dx12e::upscale;

namespace { int g_failures = 0, g_checks = 0; }
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } \
    } while (0)
static bool Near(float a, float b, float e = 1e-5f) { return std::fabs(a - b) <= e; }

static RenderPlanOut Plan(Kind k, u32 w, u32 h, float renderScale = 1.0f, float taauScale = 0.67f, u32 dlssW = 0, u32 dlssH = 0)
{
    RenderPlanIn in;
    in.dispW = w; in.dispH = h; in.kind = k; in.renderScale = renderScale; in.taauScale = taauScale;
    in.dlssRenderW = dlssW; in.dlssRenderH = dlssH;
    return PlanRenderSizes(in);
}

int main()
{
    // ---- 大きさの計画: 画面（1920x1080）と撮影中のオフスクリーン（3840x2160 / 1280x720）が同じ関数を通る ----
    const u32 sizes[][2] = { {1920, 1080}, {3840, 2160}, {1280, 720}, {960, 540} };
    for (const auto& sz : sizes)
    {
        const u32 w = sz[0], h = sz[1];
        // TAAU: ポスト = 表示、内部 = 表示 x 0.67（四捨五入）
        const RenderPlanOut t = Plan(Kind::Taau, w, h);
        CHECK(t.postW == w && t.postH == h);
        CHECK(t.renderW == static_cast<u32>(std::lround(w * 0.67)) && t.renderH == static_cast<u32>(std::lround(h * 0.67)));
        CHECK(t.renderW < t.postW && t.renderH < t.postH);
        // DLSS: ポスト = 表示、内部 = NGX の答え
        u32 rw, rh; NominalRenderSize(w, h, DlssQuality::Quality, rw, rh);
        const RenderPlanOut d = Plan(Kind::Dlss, w, h, 0.5f, 0.5f, rw, rh);   // 空間スケールも TAAU の比も DLSS では無視される
        CHECK(d.postW == w && d.postH == h && d.renderW == rw && d.renderH == rh);
        // 空間スケール（TAA native）: 内部 = ポスト = 表示 x renderScale
        const RenderPlanOut s = Plan(Kind::Taa, w, h, 0.5f);
        CHECK(s.renderW == s.postW && s.renderH == s.postH);
        CHECK(s.renderW == static_cast<u32>(std::lround(w * 0.5)));
        const RenderPlanOut s1 = Plan(Kind::Taa, w, h, 1.0f);
        CHECK(s1.renderW == w && s1.renderH == h && s1.postW == w);
    }
    // TAAU の比は 0.33..1.0 へ clamp、内部は 16 以上・表示以下。renderScale は TAAU では使われない
    CHECK(Plan(Kind::Taau, 1920, 1080, 0.25f, 5.0f).renderW == 1920);
    CHECK(Plan(Kind::Taau, 1920, 1080, 1.0f, 0.01f).renderW == static_cast<u32>(std::lround(1920 * 0.33)));
    CHECK(Plan(Kind::Taau, 16, 16).renderW >= 16);
    CHECK(Plan(Kind::Taau, 1920, 1080, 0.25f, 0.67f).renderW == Plan(Kind::Taau, 1920, 1080, 1.0f, 0.67f).renderW);
    // 0.67 の内部解像度 = 1286 x 724（1080p）。要件の「1280x720」は 2/3 の丸め
    CHECK(Plan(Kind::Taau, 1920, 1080, 1.0f, 2.0f / 3.0f).renderW == 1280 && Plan(Kind::Taau, 1920, 1080, 1.0f, 2.0f / 3.0f).renderH == 720);

    // ---- 位相数: 0.67 で 18、上限 72、DLAA 8 ----
    {
        const RenderPlanOut t = Plan(Kind::Taau, 1920, 1080);
        CHECK(JitterPhaseCount(t.renderW, t.postW) == 18);
        CHECK(JitterPhaseCount(1280, 1920) == 18);
        CHECK(JitterPhaseCount(1920, 1920) == 8);
        CHECK(JitterPhaseCount(640, 1920) == 72);   // 3.0 倍
        CHECK(JitterPhaseCount(100, 1920) == 72);   // 上限
    }

    // ---- ミップバイアス: 0.67 で約 -1.08（DLSS は約 -1.58）。DLSS との差はどの比でもちょうど 0.5 ----
    CHECK(Near(TaauMipBias(1286, 1920), -1.0778f, 1e-3f));
    CHECK(Near(TextureMipBias(1286, 1920), -1.5778f, 1e-3f));
    for (u32 r = 320; r <= 3840; r += 37)
    {
        const float dlss = TextureMipBias(r, 1920);
        const float taau = TaauMipBias(r, 1920);
        CHECK(Near(taau - dlss, 0.5f, 1e-6f));
    }
    CHECK(TaauMipBias(0, 1920) == 0.0f);
    CHECK(Near(TaauMipBias(1920, 1920, 0.0f), 0.0f));                       // 同じ解像度 + offset 0
    CHECK(Near(TaauMipBias(1286, 1920, -0.25f) - TaauMipBias(1286, 1920, -0.5f), 0.25f));   // offset がそのまま足される

    // ---- 再構成の重み: 正規化（合計 1）、ジッタ + 位置で中心が最大、wCenter / W_ref の範囲 ----
    CHECK(Near(TaauReconstructWeight(0.0f), 1.0f));
    CHECK(Near(TaauWeightRef(), std::exp(-2.29f * kTaauKernelScale * kTaauKernelScale * 0.25f)));
    CHECK(kTaauKernelScale >= 1.0f && kTaauKernelScale <= 2.0f);
    for (u32 o = 0; o < 40; ++o)
    {
        for (int jj = -4; jj <= 4; ++jj)
        {
            const float jx = jj * 0.125f, jy = -jj * 0.0625f;
            const float qx = TaauOutputToInput(o, 1286, 1920), qy = TaauOutputToInput(o * 3 + 1, 724, 1080);
            const TaauGather g = TaauGatherWeights(qx, qy, jx, jy);
            float sum = 0.0f; int best = 0;
            for (int i = 0; i < 9; ++i) { sum += TaauNormalizedWeight(g, i); if (g.taps[i].w > g.taps[best].w) best = i; }
            CHECK(Near(sum, 1.0f, 1e-5f));
            CHECK(g.taps[best].dx == 0 && g.taps[best].dy == 0);   // 中心 = 最も近い画素 = 重み最大
            CHECK(g.wCenter == g.taps[4].w);
            // 中心の距離は各軸 0.5 以内なので d2 <= 0.5 → 重み >= exp(-1.145)
            CHECK(g.wCenter >= TaauReconstructWeight(0.5f) - 1e-4f && g.wCenter <= 1.0f + 1e-6f);
            CHECK(g.wSum >= g.wCenter);
        }
    }
    // 位置が内部の画素の中心にぴったり重なる（比 1・ジッタ 0）と中心の重み = 1
    {
        const TaauGather g = TaauGatherWeights(10.5f, 20.5f, 0.0f, 0.0f);
        CHECK(g.i0x == 10 && g.i0y == 20 && Near(g.wCenter, 1.0f));
        // 隣は距離 1 の重み
        CHECK(Near(g.taps[5].w, TaauReconstructWeight(1.0f)));
    }
    // ジッタを打ち消した位置: 内容が +0.25 ずれたサンプルは、中心から 0.25 左へ寄った出力位置で重み 1
    {
        const TaauGather g = TaauGatherWeights(10.25f, 20.5f, 0.25f, 0.0f);   // 画素 10 の本当の位置 = 10.5 - 0.25 = 10.25
        CHECK(g.i0x == 10 && Near(g.wCenter, 1.0f));
    }

    // ---- 混ぜる比率: 履歴が無効なら 1、中心の重みが小さいほど遅く蓄積する、d = 0.5 で基準 ----
    CHECK(TaauAlpha(0.9f, 1.0f, false) == 1.0f);
    CHECK(Near(TaauAlpha(0.9f, 1.0f, true), 0.1f));                         // 重みが基準以上 → 1 - feedback
    CHECK(Near(TaauAlpha(0.9f, TaauWeightRef(), true), 0.1f));
    CHECK(Near(TaauAlpha(0.9f, TaauWeightRef() * 0.5f, true), 0.05f));      // 半分の重み → 半分の速さ
    CHECK(TaauAlpha(0.9f, 0.0f, true) == 0.0f);
    CHECK(TaauAlpha(0.0f, 1.0f, true) == 1.0f);

    // ---- RCAS ----
    CHECK(Near(RcasLimit(), 0.1875f));
    CHECK(Near(RcasConstant(0.0f), 1.0f) && Near(RcasConstant(1.0f), 0.5f) && Near(RcasConstant(0.2f), std::exp2(-0.2f)));
    CHECK(Near(RcasConstant(-1.0f), 1.0f));   // 負は 0 へ
    // 可逆のトーンマップ: x / (1 + m) の後 x' / (1 - m') で元に戻る（HDR の大きな値でも）
    for (float m : { 0.0f, 0.1f, 1.0f, 8.0f, 100.0f })
    {
        const float mapped = m * RcasTonemapScale(m);
        CHECK(mapped < 1.0f);
        CHECK(Near(mapped * RcasInverseScale(mapped), m, m * 1e-3f + 1e-4f));
    }
    // 平らな領域はローブ 0 に近い（鮮鋭化しない）: 4 近傍 = 中心 = 0.5
    {
        const float lobe = RcasLobe(RcasLobeChannel(0.5f, 0.5f, 0.5f, 0.5f, 0.5f), 0, 0, 1.0f);
        CHECK(lobe <= 0.0f && lobe >= -RcasLimit() - 1e-6f);
        CHECK(Near(RcasResolve(0.0f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f), 0.5f));   // ローブ 0 は恒等
        // 平らな領域でも値は変わらない（lobe*(4x) + x) / (4 lobe + 1) = x
        CHECK(Near(RcasResolve(lobe, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f), 0.5f));
    }
    // 孤立した明るい画素は周りを引いて中心を持ち上げる（エッジの強調）。ローブは負で下限に収まる
    {
        const float lobeC = RcasLobeChannel(0.2f, 0.2f, 0.4f, 0.2f, 0.2f);
        const float lobe = RcasLobe(lobeC, lobeC, lobeC, 1.0f);
        CHECK(lobe < 0.0f && lobe >= -RcasLimit() - 1e-6f);
        const float out = RcasResolve(lobe, 0.2f, 0.2f, 0.4f, 0.2f, 0.2f);
        CHECK(out > 0.4f);
    }
    // 強さ（con）が小さいほどローブが小さい
    {
        const float l1 = RcasLobe(-0.1f, -0.1f, -0.1f, RcasConstant(0.0f));
        const float l2 = RcasLobe(-0.1f, -0.1f, -0.1f, RcasConstant(1.0f));
        CHECK(std::fabs(l2) < std::fabs(l1));
    }
    // ローブは 3 チャンネルの最大（= 0 に最も近い。どのチャンネルも飽和しないための安全側）を使い、0 を超えず、下限 -RcasLimit
    CHECK(RcasLobe(0.3f, 0.1f, 0.2f, 1.0f) == 0.0f);
    CHECK(Near(RcasLobe(-1.0f, -0.05f, -0.02f, 1.0f), -0.02f));
    CHECK(Near(RcasLobe(-1.0f, -0.9f, -0.5f, 1.0f), -RcasLimit()));

    std::printf("taau_math_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
