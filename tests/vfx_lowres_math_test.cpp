// UnoFX 半解像度の合成の純ロジックの試験（W2-D3 / VFX-07）。GPU 不要。
//   nearest-depth の選び方（段差の両側）、透過率の合成の式（2 層の前乗算を、全解像度で 1 層ずつ混ぜた結果と 1e-5 以内）、
//   auto の判定、被覆の値、速度の規約、.uvfx の resolution / velocity の読み書き。
#include "renderer/vfx/VfxAsset.h"
#include "renderer/vfx/VfxLowResMath.h"

#include <cmath>
#include <cstdio>
#include <random>
#include <string>

using namespace dx12e;
using namespace dx12e::vfx;
using namespace dx12e::vfx::lowres;

namespace { int g_failures = 0, g_checks = 0; }
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

namespace
{
void TestNearestDepth()
{
    // 平らな面: すべて近い -> バイリニア
    {
        const float z[4] = { 10.0f, 10.1f, 9.9f, 10.2f };
        const DepthPick p = PickNearestDepth(10.0f, z);
        CHECK(p.bilinear && !p.edge);
    }
    // 段差（手前の柱 z=2、奥の壁 z=20）。全解像度の画素が手前側 -> 手前のテクセルを選ぶ
    {
        const float z[4] = { 2.0f, 20.0f, 2.0f, 20.0f };
        const DepthPick near = PickNearestDepth(2.0f, z);
        CHECK(!near.bilinear && near.edge && (near.index == 0 || near.index == 2));
        CHECK(near.index == 0);   // 同点は先の添字
        // 奥側の画素 -> 奥のテクセル
        const DepthPick far = PickNearestDepth(20.0f, z);
        CHECK(!far.bilinear && far.index == 1);
        // 中間の深度（どちらにも近くない）でも最も近い 1 つを選ぶ
        const DepthPick mid = PickNearestDepth(5.0f, z);
        CHECK(!mid.bilinear && mid.index == 0);
        const DepthPick mid2 = PickNearestDepth(14.0f, z);
        CHECK(mid2.index == 1);
    }
    // 閾値の境界（5%）
    {
        const float zIn[4] = { 10.5f, 10.0f, 10.0f, 10.0f };    // 差 0.5 = ちょうど 5% -> バイリニア
        CHECK(PickNearestDepth(10.0f, zIn).bilinear);
        const float zOut[4] = { 10.6f, 10.0f, 10.0f, 10.0f };   // 6% -> nearest
        const DepthPick p = PickNearestDepth(10.0f, zOut);
        CHECK(!p.bilinear && p.index != 0);
    }
    // layers の重み（3x3）: 同じ深さ、または描いた物より奥なら、位置だけで決まる
    {
        float w[9];
        const float flat[9] = { 10, 10, 10, 10, 10, 10, 10, 10, 10 }, back[9] = { 30, 50, 60000, 90, 31, 44, 70, 80, 33 };
        for (const float fx : { -0.25f, 0.25f, 0.1f })
            for (const float fy : { -0.25f, 0.25f })
                for (const float* z : { flat, back })
                {
                    SmoothWeights(40.0f, z, 9.0f, fx, fy, w);
                    float cx = 0.0f, cy = 0.0f, phase[4] = {};
                    for (int i = 0; i < 9; ++i) { cx += w[i] * float(i % 3 - 1); cy += w[i] * float(i / 3 - 1); phase[((i % 3) & 1) + 2 * ((i / 3) & 1)] += w[i]; }
                    CHECK(std::fabs(cx - fx) < 1e-5f && std::fabs(cy - fy) < 1e-5f);   // 絵がずれない
                    for (const float p : phase) CHECK(std::fabs(p - 0.25f) < 1e-5f);   // 2x2 の 4 つのずらしが同じ重み = 網目が残らない
                }
        // 手前の柱の画素は柱のテクセルだけ、奥の画素は奥のテクセルだけ
        const float step[9] = { 2, 20, 20, 2, 20, 20, 2, 20, 20 };
        SmoothWeights(2.0f, step, 1e6f, -0.25f, 0.25f, w);
        CHECK(w[0] + w[3] + w[6] > 0.999f);
        SmoothWeights(20.0f, step, 1e6f, -0.25f, 0.25f, w);
        CHECK(w[0] + w[3] + w[6] < 0.001f);
        // 9 テクセルとも奥が透けていなければ、深さを見ない（炎に隠れた柱の縁が線にならない）。1 つでも透けていれば今までどおり
        SmoothWeights(20.0f, step, 1e6f, -0.25f, 0.25f, w, 0.0f);
        CHECK(std::fabs(w[0] + w[3] + w[6] - 0.375f) < 1e-5f);
        SmoothWeights(20.0f, step, 1e6f, -0.25f, 0.25f, w, 1.0f);
        CHECK(w[0] + w[3] + w[6] < 0.001f);
        // どのテクセルとも離れていても合計は 1
        SmoothWeights(7.0f, step, 1e6f, 0.25f, 0.25f, w);
        float sum = 0.0f;
        for (const float x : w) sum += x;
        CHECK(std::fabs(sum - 1.0f) < 1e-5f);
    }
    // 線形深度
    {
        const float A = 1.0001f, B = -0.10001f;   // near 0.1 / far 1000 の標準 Z の概形
        const float z = 7.0f;
        const float d = A + B / z;
        CHECK(std::fabs(LinearDepth(d, A, B, false) - z) < 1e-2f);
        CHECK(std::fabs(LinearDepth(A * 5.0f + B, A, B, true) - 5.0f) < 1e-4f);
    }
    CHECK(HalfDim(1280) == 640 && HalfDim(1281) == 641 && HalfDim(720) == 360 && HalfDim(1) == 1);
}

void TestTransmittanceComposite()
{
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    float worst = 0.0f;
    for (int i = 0; i < 20000; ++i)
    {
        const float scene[3] = { u(rng) * 4.0f, u(rng) * 4.0f, u(rng) * 4.0f };
        // 2 層（前乗算の色と不透明度。rgb <= a * 色の範囲に限らず任意でよい。式の同値性だけを見る）
        const float c1[3] = { u(rng), u(rng), u(rng) }, a1 = u(rng);
        const float c2[3] = { u(rng) * 2.0f, u(rng), u(rng) }, a2 = u(rng);
        // 全解像度: シーンへ 1 層ずつ
        float full[3] = { scene[0], scene[1], scene[2] };
        BlendLayerFull(full, c1, a1);
        BlendLayerFull(full, c2, a2);
        // 半解像度: (0,0,0,1) へ 2 層 -> scene * T + C
        Premul low;
        low = BlendLayerIntoLowRes(low, c1, a1);
        low = BlendLayerIntoLowRes(low, c2, a2);
        float out[3];
        CompositeOntoScene(scene, low, out);
        for (int k = 0; k < 3; ++k) worst = std::max(worst, std::fabs(out[k] - full[k]));
        CHECK(std::fabs(low.t - (1.0f - a1) * (1.0f - a2)) < 1e-6f);
    }
    CHECK(worst <= 1e-5f);
    // 加算の層（α = 0）は T を変えない
    Premul p;
    const float add[3] = { 0.5f, 0.25f, 0.125f };
    p = BlendLayerIntoLowRes(p, add, 0.0f);
    CHECK(p.t == 1.0f && p.r == 0.5f);
}

void TestAuto()
{
    HalfResInput in;
    in.alphaBlend = true; in.endSize = 1.0f; in.qualityHalfRes = true;
    CHECK(ResolveHalfRes(in));                                   // 品質 halfRes + alpha + 大きい
    in.qualityHalfRes = false;
    CHECK(!ResolveHalfRes(in));                                  // 品質が半解像度にしない（Cinematic）
    in.qualityHalfRes = true; in.endSize = 0.39f;
    CHECK(!ResolveHalfRes(in));                                  // 小さい（火花など）
    in.endSize = 0.4f;
    CHECK(ResolveHalfRes(in));                                   // ちょうど 0.4m
    in.alphaBlend = false;
    CHECK(!ResolveHalfRes(in));                                  // additive は auto では半解像度にしない
    in.resolution = Resolution::Half;
    CHECK(ResolveHalfRes(in));                                   // 明示の half は品質に関わらず
    in.qualityHalfRes = false;
    CHECK(ResolveHalfRes(in));
    in.haveDepth = false;
    CHECK(!ResolveHalfRes(in));                                  // 深度の無いビューは全解像度
    in.haveDepth = true; in.lowResAvailable = false;
    CHECK(!ResolveHalfRes(in));                                  // 縮退
    in.lowResAvailable = true; in.resolution = Resolution::Full; in.alphaBlend = true; in.endSize = 5.0f; in.qualityHalfRes = true;
    CHECK(!ResolveHalfRes(in));                                  // 明示の full
}

void TestCoverageAndVelocity()
{
    CHECK(std::fabs(CoverageValue(true, 0.3f, 1, 1, 1, 2.0f) - 0.6f) < 1e-6f);
    CHECK(CoverageValue(true, 0.9f, 1, 1, 1, 2.0f) == kCoverageMax);          // 上限 0.9
    CHECK(std::fabs(CoverageValue(false, 0.0f, 1, 0, 0, 1.0f) - 0.2126f) < 1e-6f);   // 加算は luma
    CHECK(CoverageValue(false, 0.0f, 5, 5, 5, 1.0f) == kCoverageMax);
    CHECK(CoverageValue(true, -1.0f, 0, 0, 0, 1.0f) == 0.0f);
    CHECK(std::fabs(CoverageFromTransmittance(0.5f, 1.0f) - 0.5f) < 1e-6f);
    CHECK(CoverageFromTransmittance(0.0f, 4.0f) == kCoverageMax);
    CHECK(CoverageFromTransmittance(1.0f, 4.0f) == 0.0f);
    const Vec2 v = ScreenVelocity(Vec2{ 0.2f, 0.1f }, Vec2{ 0.0f, 0.0f });
    CHECK(std::fabs(v.x - 0.1f) < 1e-6f && std::fabs(v.y + 0.05f) < 1e-6f);
    CHECK(WritesVelocity(0.6f, 0.5f) && !WritesVelocity(0.5f, 0.5f));
}

const char* kAsset = R"({
  "uvfx": 1, "name": "t", "duration": 2, "loop": true,
  "emitters": [ {
    "name": "smoke", "maxParticles": 64,
    "spawn": { "rate": 10 },
    "init": [ { "module": "lifetime", "range": [1, 2] }, { "module": "size", "start": [0.2, 0.3], "end": [0.8, 1.2] } ],
    "update": [],
    "render": { "blend": "alpha", "resolution": "half", "velocity": { "write": true, "alphaMin": 0.25 } }
  } ]
})";

void TestAsset()
{
    ParseResult r = ParseUvfx(kAsset);
    CHECK(r.ok);
    if (!r.ok) { std::printf("  %s\n", r.error.c_str()); return; }
    const RenderDesc& rd = r.asset.emitters[0].render;
    CHECK(rd.resolution == Resolution::Half && rd.velocityWrite && rd.velocityAlphaMin == 0.25f);
    CHECK(std::fabs(EmitterEndSize(r.asset.emitters[0]) - 1.2f) < 1e-6f);
    // 読み書きの往復
    const std::string s = SerializeUvfx(r.asset);
    ParseResult r2 = ParseUvfx(s);
    CHECK(r2.ok && r2.asset.emitters[0].render.resolution == Resolution::Half && r2.asset.emitters[0].render.velocityWrite);
    CHECK(SerializeUvfx(r2.asset) == s);
    // 既定のままなら書かない
    VfxAsset d = r.asset;
    d.emitters[0].render.resolution = Resolution::Full;   // 書かない = full（O7: 既存アセットは自動で半解像度にならない）
    d.emitters[0].render.velocityWrite = false;
    d.emitters[0].render.velocityAlphaMin = 0.5f;
    const std::string sd = SerializeUvfx(d);
    CHECK(sd.find("resolution") == std::string::npos && sd.find("velocity") == std::string::npos);
    CHECK(ParseUvfx(sd).asset.emitters[0].render.resolution == Resolution::Full);
    // auto は明示したときだけ（書いて読み戻せる）
    d.emitters[0].render.resolution = Resolution::Auto;
    const std::string sa = SerializeUvfx(d);
    CHECK(sa.find("\"auto\"") != std::string::npos && ParseUvfx(sa).asset.emitters[0].render.resolution == Resolution::Auto);
    // 不正な値はエラー
    std::string bad = kAsset;
    bad.replace(bad.find("\"half\""), 6, "\"quarter\"");
    CHECK(!ParseUvfx(bad).ok);
    std::string bad2 = kAsset;
    bad2.replace(bad2.find("0.25"), 4, "2.0");
    CHECK(!ParseUvfx(bad2).ok);
}
} // namespace

int main()
{
    TestNearestDepth();
    TestTransmittanceComposite();
    TestAuto();
    TestCoverageAndVelocity();
    TestAsset();
    std::printf("vfx_lowres_math_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
