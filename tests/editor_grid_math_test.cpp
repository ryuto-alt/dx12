// 床グリッド（W2-A5）の純関数テスト。editor/viewport/GridMath.h（ヘッダオンリー・GPU 不要）。
//   ・間隔の丸め（snap 0.25 → 細線 0.25、主線 1.25）
//   ・フェードの重みの単調性・段のフェードの 7 / 14px の境界・地平線のフェード・距離のフェード
//   ・床との交差（|dir.y| < 1e-4 / t < 0 は捨てる）
//   ・Pristine の 1 軸の被覆: 線幅（px）が距離によらず一定・セルが詰まったら一様へ
//   ・遮蔽の可視度の単調性
#include "editor/viewport/GridMath.h"

#include <cmath>
#include <cstdio>

using namespace dx12e::editorgrid;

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
bool Near(float a, float b, float eps = 1e-5f) { return std::fabs(a - b) <= eps; }

void TestSpacing()
{
    CHECK(Near(MinorSpacing(0.25f, true), 0.25f));
    CHECK(Near(MajorSpacing(MinorSpacing(0.25f, true)), 1.25f));
    CHECK(Near(MinorSpacing(1.0f, true), 1.0f));
    CHECK(Near(MajorSpacing(1.0f), 5.0f));
    CHECK(Near(MinorSpacing(0.001f, true), kMinMinorM));   // 下限へ丸める
    CHECK(Near(MinorSpacing(100.0f, true), kMaxMinorM));   // 上限へ丸める
    CHECK(Near(MinorSpacing(0.25f, false), kDefaultMinorM));   // 連動しないなら既定の 0.5m
    CHECK(Near(MajorSpacing(MinorSpacing(0.25f, false)), 2.5f));
    CHECK(Near(MinorSpacing(0.0f, true), kDefaultMinorM));    // 0 / 負 / NaN は既定
    CHECK(Near(MinorSpacing(-1.0f, true), kDefaultMinorM));
    CHECK(Near(MinorSpacing(std::nanf(""), true), kDefaultMinorM));
    CHECK(Near(MinorSpacing(0.1f + 0.2f, true), 0.3f));   // float の揺れを 0.001 刻みで落とす
}

void TestFades()
{
    // 距離: start 以内は 1、end 以遠は 0、単調に減る
    const FadeRange rs[3] = {kMinorFadeM, kMajorFadeM, kOriginFadeM};
    for (const FadeRange& r : rs)
    {
        CHECK(Near(DistanceFade(0.0f, r), 1.0f));
        CHECK(Near(DistanceFade(r.start, r), 1.0f));
        CHECK(Near(DistanceFade(r.end, r), 0.0f));
        CHECK(Near(DistanceFade(r.end * 2.0f, r), 0.0f));
        float prev = 2.0f;
        for (float d = 0.0f; d <= r.end + 5.0f; d += 0.25f)
        {
            const float w = DistanceFade(d, r);
            CHECK(w <= prev + 1e-6f);
            CHECK(w >= 0.0f && w <= 1.0f);
            prev = w;
        }
    }
    // GG §5.6 の値そのもの
    CHECK(kMinorFadeM.start == 9.0f && kMinorFadeM.end == 24.0f);
    CHECK(kMajorFadeM.start == 18.0f && kMajorFadeM.end == 56.0f);
    CHECK(kOriginFadeM.start == 40.0f && kOriginFadeM.end == 90.0f);
    // 近い順に細線 < 主線 < 原点線の順で長く残る
    CHECK(DistanceFade(30.0f, kMinorFadeM) < DistanceFade(30.0f, kMajorFadeM));
    CHECK(DistanceFade(60.0f, kMajorFadeM) < DistanceFade(60.0f, kOriginFadeM));

    // 段: 7px 未満で 0、14px 以上で 1、境界の外側は一定、中は単調
    CHECK(Near(StepFade(0.0f), 0.0f));
    CHECK(Near(StepFade(6.99f), 0.0f, 1e-3f));
    CHECK(Near(StepFade(7.0f), 0.0f));
    CHECK(Near(StepFade(14.0f), 1.0f));
    CHECK(Near(StepFade(500.0f), 1.0f));
    CHECK(Near(StepFade(10.5f), 0.5f, 1e-4f));
    float prev = -1.0f;
    for (float px = 0.0f; px <= 20.0f; px += 0.1f)
    {
        const float w = StepFade(px);
        CHECK(w >= prev - 1e-6f);
        prev = w;
    }

    // 地平線: |dir.y| <= 0.02 で 0、>= 0.10 で 1、単調
    CHECK(Near(HorizonFade(0.0f), 0.0f));
    CHECK(Near(HorizonFade(0.02f), 0.0f));
    CHECK(Near(HorizonFade(0.10f), 1.0f, 1e-5f));
    CHECK(Near(HorizonFade(1.0f), 1.0f));
    CHECK(Near(HorizonFade(0.06f), 0.5f, 1e-4f));
    prev = -1.0f;
    for (float y = 0.0f; y <= 0.2f; y += 0.002f)
    {
        const float w = HorizonFade(y);
        CHECK(w >= prev - 1e-6f);
        prev = w;
    }
}

void TestIntersect()
{
    float t = -1.0f;
    CHECK(IntersectPlaneY(10.0f, -1.0f, 0.0f, t) && Near(t, 10.0f));
    CHECK(IntersectPlaneY(-2.0f, 0.5f, 0.0f, t) && Near(t, 4.0f));       // 下から見上げる
    CHECK(IntersectPlaneY(3.0f, 1.0f, 1.0f, t) == false);                // 床が後ろ（t < 0）
    CHECK(IntersectPlaneY(10.0f, 5e-5f, 0.0f, t) == false);              // 地平線と平行
    CHECK(IntersectPlaneY(10.0f, -5e-5f, 0.0f, t) == false);
    CHECK(IntersectPlaneY(10.0f, -2e-4f, 0.0f, t) && t > 0.0f);          // 閾値のすぐ外は当たる
    CHECK(IntersectPlaneY(0.0f, -1.0f, 0.0f, t) && Near(t, 0.0f));       // 床の上ちょうど
    CHECK(IntersectPlaneY(10.0f, -1.0f, 2.0f, t) && Near(t, 8.0f));      // GridPlane の高さ
}

void TestPristine()
{
    // 線の幅が距離によらず linePx 程度に保たれる（セルを細かく積分した被覆 / uvDeriv ≒ 線幅 px）。
    // uvDeriv = 1 / セルの画面上の幅（px）。セルが 8px 以上あるとき、積分は linePx に近い。
    for (float linePx : {1.0f, 2.0f})
    {
        for (float cellPx : {16.0f, 32.0f, 64.0f, 256.0f})
        {
            const float d = 1.0f / cellPx;
            double sum = 0.0;
            const int n = 4096;
            for (int i = 0; i < n; ++i) sum += PristineAxis((static_cast<float>(i) + 0.5f) / n, d, linePx);
            const double widthPx = sum / n * cellPx;   // セル 1 つぶんの被覆の合計を px へ
            CHECK(std::fabs(widthPx - linePx) < 0.35 * linePx + 0.15);
        }
    }
    // 0..1 に収まる
    for (float d : {0.001f, 0.01f, 0.1f, 0.4f, 0.8f, 2.0f})
        for (int i = 0; i < 64; ++i)
        {
            const float g = PristineAxis(i / 64.0f, d, 2.0f);
            CHECK(g >= -1e-5f && g <= 1.0f + 1e-5f);
        }
    // セルが 2px 未満（uvDeriv >= 1）では位相によらず一様（モアレにならない）
    const float a = PristineAxis(0.0f, 1.5f, 1.0f), b = PristineAxis(0.5f, 1.5f, 1.0f);
    CHECK(Near(a, b, 1e-4f));
    // 線の上は明るく、セルの中央は暗い
    CHECK(PristineAxis(0.0f, 0.02f, 1.0f) > 0.5f);
    CHECK(PristineAxis(0.5f, 0.02f, 1.0f) < 1e-4f);
    // 2 軸の和集合
    CHECK(Near(UnionAxes(0.0f, 0.0f), 0.0f) && Near(UnionAxes(1.0f, 0.3f), 1.0f) && Near(UnionAxes(0.5f, 0.5f), 0.75f));
}

void TestOcclusion()
{
    const float sceneZ = 10.0f, soft = 0.05f;
    CHECK(Near(OcclusionVisibility(5.0f, sceneZ, soft), 1.0f));            // 手前は見える
    CHECK(Near(OcclusionVisibility(sceneZ, sceneZ, soft), 1.0f));          // 同じ面（床の上）は見える
    CHECK(Near(OcclusionVisibility(sceneZ * 1.002f, sceneZ, soft), 1.0f)); // 0.2% 以内は許容
    CHECK(Near(OcclusionVisibility(sceneZ + 1.0f, sceneZ, soft), 0.0f));   // 奥は消える
    float prev = 2.0f;
    for (float z = 9.0f; z <= 11.0f; z += 0.005f)
    {
        const float v = OcclusionVisibility(z, sceneZ, soft);
        CHECK(v <= prev + 1e-6f);
        prev = v;
    }
}
} // namespace

int main()
{
    TestSpacing();
    TestFades();
    TestIntersect();
    TestPristine();
    TestOcclusion();
    std::printf("editor_grid_math_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
