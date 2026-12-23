// TAA v2 の純関数の検算（W2-BD-B2）。renderer/TaauMath.h（ヘッダオンリー・GPU 非依存）。
//   シェーダ（TaaV2.hlsl / ReactiveMask.hlsl）と同じ式を CPU 参照として持ち、境界値を確かめる。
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

int main()
{
    const TaaV2 v{};

    // Blackman-Harris の Gauss 近似: d=0 で 1、単調減少、d=1 で exp(-2.29)
    CHECK(Near(ReconstructWeight(0.0f), 1.0f));
    CHECK(Near(ReconstructWeight(1.0f), std::exp(-2.29f)));
    CHECK(ReconstructWeight(0.25f) > ReconstructWeight(1.0f));
    CHECK(ReconstructWeight(2.0f) < 0.02f);

    // リアクティブ: 差分なし = 0 / しきい値未満 = 0 / 上限でクランプ / 暗い画素は分母の下限
    CHECK(ReactiveFromDiff(0.0f, 1.0f, v) == 0.0f);
    CHECK(ReactiveFromDiff(0.04f, 1.0f, v) == 0.0f);                    // r=0.04 < 0.05
    CHECK(Near(ReactiveFromDiff(0.3f, 1.0f, v), 0.3f));
    CHECK(Near(ReactiveFromDiff(5.0f, 1.0f, v), v.reactiveMax));        // 上限 0.9
    CHECK(Near(ReactiveFromDiff(0.025f, 0.0f, v), 0.5f));               // 分母は 0.05 で止まる
    TaaV2 sc = v; sc.reactiveScale = 2.0f;
    CHECK(Near(ReactiveFromDiff(0.2f, 1.0f, sc), 0.4f));
    TaaV2 th = v; th.reactiveThreshold = 0.5f;
    CHECK(ReactiveFromDiff(0.3f, 1.0f, th) == 0.0f);

    // 遮蔽解除: 3x3 の範囲から 3% を超えて外れたら捨てる
    CHECK(!IsDisoccluded(10.2f, 10.0f, 10.0f, 0.03f, 0.0f));   // 奥へ 2%
    CHECK(IsDisoccluded(10.4f, 10.0f, 10.0f, 0.03f, 0.0f));    // 奥へ 4% は静止でも捨てる
    CHECK(IsDisoccluded(9.0f, 10.0f, 10.0f, 0.03f, 1.0f));     // 手前に現れた面は、動いているときだけ捨てる
    CHECK(!IsDisoccluded(9.0f, 10.0f, 10.0f, 0.03f, 0.0f));
    CHECK(!IsDisoccluded(10.0f, 8.0f, 12.0f, 0.03f, 1.0f));    // 浅い角度の床（隣の画素で深度が大きく変わる）は捨てない

    // 安定度: 一致で +1/N（上限 1）、不一致で半分
    CHECK(Near(NextStability(0.0f, 1.0f, 1.01f, 16.0f), 1.0f / 16.0f));
    CHECK(Near(NextStability(0.98f, 1.0f, 1.0f, 16.0f), 1.0f));
    CHECK(Near(NextStability(0.8f, 1.0f, 1.2f, 16.0f), 0.4f));
    float s = 0.0f;
    for (int i = 0; i < 16; ++i) s = NextStability(s, 1.0f, 1.0f, 16.0f);
    CHECK(Near(s, 1.0f, 1e-4f));                  // stableFrames 回で 1 に届く

    // 分散クリップの γ: s=0 で varianceGamma、s=1 で stableGammaMin
    CHECK(Near(StableGamma(1.0f, 0.75f, 0.0f), 1.0f));
    CHECK(Near(StableGamma(1.0f, 0.75f, 1.0f), 0.75f));
    CHECK(Near(StableGamma(1.0f, 0.75f, 0.5f), 0.875f));

    // feedback: 静止 = fMax、速い = fMin、遮蔽解除 = 0、リアクティブ 1 = 0
    CHECK(Near(FeedbackV2(0.97f, 0.88f, 0.0f, 8.0f, 0.0f, false), 0.97f));
    CHECK(Near(FeedbackV2(0.97f, 0.88f, 8.0f, 8.0f, 0.0f, false), 0.88f));
    CHECK(Near(FeedbackV2(0.97f, 0.88f, 100.0f, 8.0f, 0.0f, false), 0.88f));
    CHECK(FeedbackV2(0.97f, 0.88f, 0.0f, 8.0f, 0.0f, true) == 0.0f);
    CHECK(Near(FeedbackV2(0.97f, 0.88f, 0.0f, 8.0f, 1.0f, false), 0.0f));
    CHECK(Near(FeedbackV2(0.97f, 0.88f, 0.0f, 8.0f, 0.5f, false), 0.485f));

    // VRAM: 1280x720 の v2 履歴（RGBA16F x2 + R16F x2）= 約 9.2MB
    const u64 b = TaaV2HistoryBytes(1280, 720);
    CHECK(b == u64(1280) * 720 * 10 * 2);
    // 設計の内訳（pre 3.7 + R8 0.9 + prevZ 1.8x2 + 履歴 7.4x2 MB）。native のときの履歴は設計の数字どおり約 18.4MB（prevZ 込み）、
    // pre / R8 を足して約 23MB。EXEC の「約 +18MB」は内訳の合計（約 23MB）と合わない（履歴 + prevZ だけで 18.4MB）。実測の数字を上限にする。
    const u64 total = b + u64(1280) * 720 * 4 + u64(1280) * 720;
    CHECK(b < 19u * 1000u * 1000u);
    CHECK(total < 24u * 1000u * 1000u);   // PP §3.3 の「履歴と RT」0.35GB に十分入る

    std::printf("taa_v2_math_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
