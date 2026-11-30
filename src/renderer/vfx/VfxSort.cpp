#include "renderer/vfx/VfxSort.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace dx12e::vfx
{

float SortFar(float projFar)
{
    if (!(projFar > 0.0f)) return kSortFarMax;   // NaN / 0 以下
    return std::min(projFar, kSortFarMax);       // +inf も 2000 になる
}

u32 QuantizeDepth20(float z, float nearZ, float sortFar)
{
    const float n = std::max(nearZ > 0.0f ? nearZ : 0.0f, 1.0e-4f);
    const float f = std::max(sortFar, n * 1.0001f);
    float x = std::log2(std::max(z, n) / n) / std::log2(f / n);
    if (!(x == x)) x = 0.0f;
    x = std::min(std::max(x, 0.0f), 1.0f);
    return static_cast<u32>(std::floor((1.0f - x) * float(kSortQ20Max) + 0.5f));
}

u32 QuantizeAge20(float age, float life)
{
    float x = life > 0.0f ? age / life : 1.0f;
    if (!(x == x)) x = 1.0f;
    x = std::min(std::max(x, 0.0f), 1.0f);
    return static_cast<u32>(std::floor((1.0f - x) * float(kSortQ20Max) + 0.5f));
}

SortKey PackSortKey(u32 priority, u32 q20, u32 poolIndex, u32 instIdx)
{
    SortKey k;
    k.hi = ((priority & 15u) << 28) | ((q20 & kSortQ20Max) << 8);
    k.lo = (poolIndex & kSortPoolMask) | ((instIdx & 255u) << 24);
    return k;
}

UnpackedSortKey UnpackSortKey(const SortKey& k)
{
    return { k.hi >> 28, (k.hi >> 8) & kSortQ20Max, k.lo & kSortPoolMask, k.lo >> 24 };
}

bool ResolveSortMode(Blend blend, SortMode sort, SortKeyMode& out)
{
    switch (sort)
    {
    case SortMode::None: return false;
    case SortMode::ViewDepth: out = SortKeyMode::ViewDepth; return true;
    case SortMode::ViewDistance: out = SortKeyMode::ViewDistance; return true;
    case SortMode::OldestFirst: out = SortKeyMode::OldestFirst; return true;
    default: break;   // Auto
    }
    if (blend == Blend::Alpha) { out = SortKeyMode::ViewDepth; return true; }
    return false;
}

u32 SortCapacity(u32 totalCap)
{
    u32 n = kSortLocalSize;
    while (n < totalCap && n < kSortMax) n <<= 1;
    return n;
}

std::vector<SortPass> PlanSortPasses(u32 N)
{
    std::vector<SortPass> out;
    if (N < kSortLocalSize || (N & (N - 1u)) != 0u) return out;
    SortPass local; local.kind = SortPass::Local;
    out.push_back(local);
    for (u32 k = kSortLocalSize * 2u; k <= N; k <<= 1)
    {
        for (u32 j = k >> 1; j > kSortLocalSize / 2u; j >>= 1)
        {
            SortPass g; g.kind = SortPass::Global; g.k = k; g.j = j;
            out.push_back(g);
        }
        SortPass m; m.kind = SortPass::MergeLocal; m.k = k;
        out.push_back(m);
    }
    return out;
}

namespace
{
// GPU の LowerIndex と同じ
u32 LowerIndex(u32 t, u32 j) { return ((t & ~(j - 1u)) << 1) | (t & (j - 1u)); }

void CompareSwap(std::vector<SortKey>& a, u32 i, u32 l, bool asc)
{
    if (asc ? SortKeyLess(a[l], a[i]) : SortKeyLess(a[i], a[l])) std::swap(a[i], a[l]);
}
} // namespace

void CpuBitonicSort(std::vector<SortKey>& keys)
{
    const u32 N = static_cast<u32>(keys.size());
    const std::vector<SortPass> plan = PlanSortPasses(N);
    for (const SortPass& p : plan)
    {
        if (p.kind == SortPass::Local)
        {
            for (u32 g = 0; g < N / kSortLocalSize; ++g)
            {
                const u32 base = g * kSortLocalSize;
                for (u32 k = 2; k <= kSortLocalSize; k <<= 1)
                    for (u32 j = k >> 1; j > 0; j >>= 1)
                        for (u32 t = 0; t < kSortLocalSize / 2u; ++t)
                        {
                            const u32 i = LowerIndex(t, j);
                            CompareSwap(keys, base + i, base + (i | j), ((base + i) & k) == 0u);
                        }
            }
        }
        else if (p.kind == SortPass::Global)
        {
            for (u32 t = 0; t < N / 2u; ++t)
            {
                const u32 i = LowerIndex(t, p.j);
                CompareSwap(keys, i, i | p.j, (i & p.k) == 0u);
            }
        }
        else
        {
            for (u32 g = 0; g < N / kSortLocalSize; ++g)
            {
                const u32 base = g * kSortLocalSize;
                for (u32 j = kSortLocalSize / 2u; j > 0; j >>= 1)
                    for (u32 t = 0; t < kSortLocalSize / 2u; ++t)
                    {
                        const u32 i = LowerIndex(t, j);
                        CompareSwap(keys, base + i, base + (i | j), ((base + i) & p.k) == 0u);
                    }
            }
        }
    }
}

SortSelection SelectSortInstances(const std::vector<SortCandidate>& cands)
{
    SortSelection r;
    u64 total = 0;
    for (const SortCandidate& c : cands) total += c.cap;
    if (total <= kSortMax && cands.size() <= kSortMaxInstances)
    {
        for (const SortCandidate& c : cands) r.sorted.push_back(c.id);
        r.totalCap = static_cast<u32>(total);
        return r;
    }
    // 近い順（同じ距離は入力の順）に、入る限り入れる
    std::vector<size_t> order(cands.size());
    std::iota(order.begin(), order.end(), size_t(0));
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return cands[a].distSq < cands[b].distSq; });
    std::vector<char> take(cands.size(), 0);
    u64 used = 0; u32 n = 0;
    for (size_t oi : order)
    {
        if (n >= kSortMaxInstances) break;
        if (used + cands[oi].cap > kSortMax) continue;
        take[oi] = 1; used += cands[oi].cap; ++n;
    }
    for (size_t i = 0; i < cands.size(); ++i) (take[i] ? r.sorted : r.overflow).push_back(cands[i].id);
    r.totalCap = static_cast<u32>(used);
    return r;
}

} // namespace dx12e::vfx
