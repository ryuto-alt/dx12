// UnoFX グローバルソートの純ロジックの試験（W2-D2 / VFX-04b）。GPU 不要。renderer/vfx/VfxSort.cpp を直接コンパイルする。
//   キーのパックと逆変換、q20 の単調性、全順序（下位キー）、sortPriority が深度より優先、priority 15 は priority 0 のどの深度より後、
//   sortFar が無限遠でも有限、詰め物が最後、Bitonic の計画（65,536 件で 21 回）と CPU 実行が std::sort と一致、上限を超えたときの選び方。
#include "renderer/vfx/VfxSort.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <set>
#include <vector>

using namespace dx12e;
using namespace dx12e::vfx;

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
void TestPackUnpack()
{
    std::mt19937 rng(7);
    for (int i = 0; i < 20000; ++i)
    {
        const u32 pri = rng() & 15u, q = rng() & kSortQ20Max, pool = rng() & kSortPoolMask, inst = rng() & 255u;
        const SortKey k = PackSortKey(pri, q, pool, inst);
        const UnpackedSortKey u = UnpackSortKey(k);
        CHECK(u.priority == pri && u.q20 == q && u.poolIndex == pool && u.instIdx == inst);
        CHECK((k.hi & 0xFFu) == 0u);                          // hi の下位 8bit は 0
        CHECK(((k.lo >> kSortPoolBits) & 0x3Fu) == 0u);       // lo の bit18..23 は 0
        CHECK(SortKeyLess(k, kSortPad));                      // 実キーは詰め物より前
    }
    // 仕様の式そのもの
    const SortKey k = PackSortKey(8, 0x12345, 0x2ABCD, 0x5A);
    CHECK(k.hi == ((8u << 28) | (0x12345u << 8)));
    CHECK(k.lo == (0x2ABCDu | (0x5Au << 24)));
}

void TestDepthMonotonic()
{
    const float nearZ = 0.1f, far = SortFar(1000.0f);
    CHECK(far == 1000.0f);
    u32 prev = QuantizeDepth20(nearZ, nearZ, far);
    CHECK(prev == kSortQ20Max);                               // near ちょうど = 最も手前（最大）
    for (float z = nearZ; z < far * 1.2f; z *= 1.01f)
    {
        const u32 q = QuantizeDepth20(z, nearZ, far);
        CHECK(q <= prev);                                      // 奥ほど小さい（単調非増加）
        prev = q;
    }
    CHECK(QuantizeDepth20(far, nearZ, far) == 0u);
    CHECK(QuantizeDepth20(far * 10.0f, nearZ, far) == 0u);
    CHECK(QuantizeDepth20(0.0f, nearZ, far) == kSortQ20Max);  // near より手前は最大へ丸める
    CHECK(QuantizeDepth20(-5.0f, nearZ, far) == kSortQ20Max);
    // 対数なので、手前の細かい差が残る（1m と 1.01m が区別できる）
    CHECK(QuantizeDepth20(1.0f, nearZ, far) > QuantizeDepth20(1.05f, nearZ, far));
    // 年齢: 古いほど小さい（先に描く）
    CHECK(QuantizeAge20(0.9f, 1.0f) < QuantizeAge20(0.1f, 1.0f));
    CHECK(QuantizeAge20(0.0f, 1.0f) == kSortQ20Max);
    CHECK(QuantizeAge20(1.0f, 1.0f) == 0u);
    CHECK(QuantizeAge20(1.0f, 0.0f) == 0u);                   // life 0 は有限（最も古い扱い）
}

void TestFarInfinite()
{
    const float inf = std::numeric_limits<float>::infinity();
    CHECK(SortFar(inf) == kSortFarMax);
    CHECK(SortFar(5000.0f) == kSortFarMax);
    CHECK(SortFar(300.0f) == 300.0f);
    CHECK(SortFar(std::numeric_limits<float>::quiet_NaN()) == kSortFarMax);
    CHECK(SortFar(0.0f) == kSortFarMax);
    // projFar = +inf（Reverse-Z の無限遠）でも q20 は有限で範囲内
    const float f = SortFar(inf);
    for (float z : { 0.05f, 0.1f, 1.0f, 50.0f, 1999.0f, 2000.0f, 1.0e6f, 3.0e38f })
    {
        const u32 q = QuantizeDepth20(z, 0.1f, f);
        CHECK(q <= kSortQ20Max);
    }
    // 壊れた near / far でも有限（発散しない）
    CHECK(QuantizeDepth20(1.0f, 0.0f, f) <= kSortQ20Max);
    CHECK(QuantizeDepth20(1.0f, -1.0f, f) <= kSortQ20Max);
    CHECK(QuantizeDepth20(1.0f, 10.0f, 5.0f) <= kSortQ20Max);   // sortFar < near
    CHECK(QuantizeDepth20(1.0f, 0.1f, std::numeric_limits<float>::quiet_NaN()) <= kSortQ20Max);
}

void TestOrdering()
{
    // 同じ深度でも下位キーで全順序（1 つも等しいキーが無い）
    std::vector<SortKey> keys;
    for (u32 inst = 0; inst < 4; ++inst)
        for (u32 pool = 0; pool < 64; ++pool) keys.push_back(PackSortKey(8, 777, inst * 100 + pool, inst));
    std::vector<SortKey> shuffled = keys;
    std::mt19937 rng(3);
    std::shuffle(shuffled.begin(), shuffled.end(), rng);
    std::sort(shuffled.begin(), shuffled.end(), SortKeyLess);
    CHECK(shuffled == keys);   // どの並びから並べても同じ結果（追記の順に依存しない）
    for (size_t i = 1; i < shuffled.size(); ++i) CHECK(SortKeyLess(shuffled[i - 1], shuffled[i]));

    // sortPriority は深度より優先。priority 15 の粒子は priority 0 のどの深度の粒子よりも後（昇順の列で後ろ）
    const SortKey farLow = PackSortKey(0, 0, 1, 0), nearLow = PackSortKey(0, kSortQ20Max, 2, 0);
    const SortKey farHigh = PackSortKey(15, 0, 3, 0), nearHigh = PackSortKey(15, kSortQ20Max, 4, 0);
    CHECK(SortKeyLess(farLow, nearLow));          // 同じ priority では奥が先
    CHECK(SortKeyLess(nearLow, farHigh));         // priority 15 の最も奥でも、priority 0 の最も手前より後
    CHECK(SortKeyLess(nearLow, nearHigh));
    CHECK(SortKeyLess(farHigh, nearHigh));
    for (u32 p = 0; p < 15; ++p)
        CHECK(SortKeyLess(PackSortKey(p, kSortQ20Max, kSortPoolMask, 255), PackSortKey(p + 1, 0, 0, 0)));
    // 詰め物は最後
    CHECK(SortKeyLess(PackSortKey(15, kSortQ20Max, kSortPoolMask, 255), kSortPad));
    std::vector<SortKey> v = { kSortPad, farHigh, nearLow, kSortPad, farLow };
    std::sort(v.begin(), v.end(), SortKeyLess);
    CHECK(v[3] == kSortPad && v[4] == kSortPad && v[0] == farLow);
}

void TestResolveMode()
{
    SortKeyMode m = SortKeyMode::OldestFirst;
    CHECK(ResolveSortMode(Blend::Alpha, SortMode::Auto, m) && m == SortKeyMode::ViewDepth);
    CHECK(!ResolveSortMode(Blend::Additive, SortMode::Auto, m));
    CHECK(ResolveSortMode(Blend::Additive, SortMode::ViewDepth, m) && m == SortKeyMode::ViewDepth);   // 煙の中の火の粉
    CHECK(ResolveSortMode(Blend::Alpha, SortMode::ViewDistance, m) && m == SortKeyMode::ViewDistance);
    CHECK(ResolveSortMode(Blend::Alpha, SortMode::OldestFirst, m) && m == SortKeyMode::OldestFirst);
    CHECK(!ResolveSortMode(Blend::Alpha, SortMode::None, m));
}

void TestPlan()
{
    CHECK(SortCapacity(0) == 2048 && SortCapacity(1) == 2048 && SortCapacity(2048) == 2048);
    CHECK(SortCapacity(2049) == 4096 && SortCapacity(40000) == 65536 && SortCapacity(65536) == 65536);
    CHECK(SortCapacity(1u << 30) == kSortMax);
    CHECK(PlanSortPasses(2048).size() == 1);
    CHECK(PlanSortPasses(4096).size() == 3);       // Local + k=4096 の Global(2048) + MergeLocal
    CHECK(PlanSortPasses(65536).size() == 21);     // 仕様: N = 65,536 で 21 回の dispatch
    CHECK(PlanSortPasses(1000).empty() && PlanSortPasses(3000).empty());
    // k = 4096..N の各 k で、j > 1024 は Global、残りは MergeLocal 1 回
    u32 globals = 0, merges = 0;
    for (const SortPass& p : PlanSortPasses(65536))
    {
        if (p.kind == SortPass::Global) { ++globals; CHECK(p.j > 1024 && p.j < p.k); }
        if (p.kind == SortPass::MergeLocal) ++merges;
    }
    CHECK(globals == 15 && merges == 5);   // 1+2+3+4+5 と 5 回
}

void TestCpuBitonic()
{
    std::mt19937 rng(42);
    for (u32 n : { 2048u, 4096u, 8192u, 65536u })
    {
        for (int variant = 0; variant < 3; ++variant)
        {
            std::vector<SortKey> keys(n);
            for (u32 i = 0; i < n; ++i)
            {
                if (variant == 0) keys[i] = { rng(), rng() };                      // 乱数
                else if (variant == 1) keys[i] = { rng() % 8u, rng() % 16u };      // 重複が多い
                else keys[i] = (rng() % 3u == 0u) ? kSortPad : SortKey{ rng() % 100u, i };   // 詰め物が混ざる
            }
            std::vector<SortKey> expect = keys;
            std::sort(expect.begin(), expect.end(), SortKeyLess);
            CpuBitonicSort(keys);
            CHECK(keys == expect);
        }
    }
}

void TestSelect()
{
    auto mk = [](u32 id, u32 cap, float d) { SortCandidate c; c.id = id; c.cap = cap; c.distSq = d; return c; };
    {
        const SortSelection s = SelectSortInstances({ mk(10, 30000, 5), mk(11, 30000, 1) });
        CHECK(s.overflow.empty() && s.sorted.size() == 2 && s.sorted[0] == 10 && s.totalCap == 60000);   // 入力の順を保つ
    }
    {
        // 合計 90000 > 65536: 近い順に入れる。30000 + 30000 = 60000、次の 30000 は入らない（飛ばす）
        const SortSelection s = SelectSortInstances({ mk(0, 30000, 9), mk(1, 30000, 1), mk(2, 30000, 4) });
        CHECK(s.sorted.size() == 2 && s.sorted[0] == 1 && s.sorted[1] == 2);   // 入力の順（1, 2）で、近い 2 つ（距離 1 と 4）
        CHECK(s.overflow.size() == 1 && s.overflow[0] == 0);
        CHECK(s.totalCap == 60000);
        // 入らない大きいものを飛ばして、次の小さいものを入れる
        const SortSelection t = SelectSortInstances({ mk(0, 60000, 1), mk(1, 20000, 2), mk(2, 5000, 3) });
        CHECK(t.sorted.size() == 2 && t.sorted[0] == 0 && t.sorted[1] == 2 && t.overflow.size() == 1 && t.overflow[0] == 1);
        CHECK(t.totalCap == 65000);
        // どのインスタンスも sorted か overflow のどちらか 1 回（描かれない粒子が出ない）
        std::set<u32> all(t.sorted.begin(), t.sorted.end());
        all.insert(t.overflow.begin(), t.overflow.end());
        CHECK(all.size() == 3);
    }
    {
        // 同じ入力は同じ結果（決定論）。距離が同じなら入力の順
        std::vector<SortCandidate> c;
        for (u32 i = 0; i < 10; ++i) c.push_back(mk(i, 10000, 1.0f));
        const SortSelection a = SelectSortInstances(c), b = SelectSortInstances(c);
        CHECK(a.sorted == b.sorted && a.overflow == b.overflow);
        CHECK(a.sorted.size() == 6 && a.sorted[0] == 0 && a.sorted[5] == 5);
    }
    {
        // 件数の上限（256）
        std::vector<SortCandidate> c;
        for (u32 i = 0; i < 300; ++i) c.push_back(mk(i, 10, float(i)));
        const SortSelection s = SelectSortInstances(c);
        CHECK(s.sorted.size() == kSortMaxInstances && s.overflow.size() == 300 - kSortMaxInstances);
        CHECK(s.sorted.back() == 255);
    }
}
} // namespace

int main()
{
    TestPackUnpack();
    TestDepthMonotonic();
    TestFarInfinite();
    TestOrdering();
    TestResolveMode();
    TestPlan();
    TestCpuBitonic();
    TestSelect();
    std::printf("vfx_sort_key_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
