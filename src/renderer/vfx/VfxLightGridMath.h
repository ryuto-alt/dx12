#pragma once
// 光の格子（.uvfx の layers[].light）の純ロジック: 細かさ、上限の割り振り、光の向きに沿った積分の並べ方。tests/vfx_layer_test.cpp。
//   shaders/vfx/VfxLightGrid.hlsl の CSSweep / CSFinal と式が一致すること。
#include <algorithm>
#include <cmath>
#include <vector>

#include "core/Types.h"

namespace dx12e::vfx
{

inline constexpr u32 kLightGridMax       = 8;                    // 同時に光の格子を持てる立体の数
inline constexpr u64 kLightGridBudget    = 64ull << 20;          // 格子と作業用の合計
inline constexpr u32 kLightGridCoarse    = 64;                   // 足りないときに落とす細かさ
inline constexpr u32 kLightGridShotMax   = 160;                  // 時間をかけて描く撮影の上限
inline constexpr u32 kLightGridMips      = 5;

struct GridDims { u32 x = 0, y = 0, z = 0; };
inline bool operator==(const GridDims& a, const GridDims& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

// 一番長い辺が res。各辺は 8 の倍数で 16 以上
inline GridDims LightGridDims(u32 res, const float ext[3])
{
    const float m = std::max({ ext[0], ext[1], ext[2], 1.0e-4f });
    const auto one = [&](float e) { return std::clamp((static_cast<u32>(std::ceil(static_cast<float>(res) * e / m)) + 7u) & ~7u, 16u, (res + 7u) & ~7u); };
    return { one(ext[0]), one(ext[1]), one(ext[2]) };
}
inline u64 LightGridBytes(const GridDims& d) { return u64(d.x) * d.y * d.z * 8; }              // RGBA16F
inline u32 LightSweepSide(const GridDims& d) { return 2 * std::max({ d.x, d.y, d.z }) + 8; }   // ずらした格子の幅
inline u64 LightWorkBytes(const GridDims& d)                                                    // RG16F + ミップ、R16F のずらした格子、半分の RG16F
{
    const u64 n = u64(d.x) * d.y * d.z, s = LightSweepSide(d);
    return n * 4 * 8 / 7 + s * s * std::max({ d.x, d.y, d.z }) * 2 + n / 8 * 4;
}

// 要求の細かさ → 実際の細かさ（0 = 格子なし。シェーダーは 2 点読みの古い方式で描く）
struct LightGridWant { float screen = 0.0f; u32 res = 96; float ext[3] = {1, 1, 1}; };
inline std::vector<u32> AssignLightGrids(const std::vector<LightGridWant>& want, u64 budget = kLightGridBudget)
{
    std::vector<u32> out(want.size(), 0), order(want.size());
    for (u32 i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](u32 a, u32 b) { return want[a].screen > want[b].screen; });
    if (order.size() > kLightGridMax) order.resize(kLightGridMax);
    for (u32 i : order) out[i] = want[i].res;
    const auto total = [&]
    {
        u64 sum = 0;
        std::vector<GridDims> works;   // 作業用は、同じ大きさどうしで使い回す
        for (u32 i : order)
        {
            if (!out[i]) continue;
            const GridDims d = LightGridDims(out[i], want[i].ext);
            sum += LightGridBytes(d);
            if (std::find(works.begin(), works.end(), d) == works.end()) { works.push_back(d); sum += LightWorkBytes(d); }
        }
        return sum;
    };
    for (size_t k = order.size(); k-- > 0 && total() > budget;) out[order[k]] = std::min(out[order[k]], kLightGridCoarse);
    for (size_t k = order.size(); k-- > 0 && total() > budget;) out[order[k]] = 0;
    return out;
}

// ---- まわりの灯り（ほかのエフェクトの lights と、場面の点光源・スポット）----
struct AroundLight
{
    float pos[3] = {0, 0, 0}, range = 1.0f;
    float col[3] = {0, 0, 0};                       // 色 × 強さ
    float dir[3] = {0, 0, 1}, cosOuter = -2.0f, cosInner = -1.0f;   // スポットの軸と円錐。cosOuter < -1 = 点光源
    u64   owner = ~0ull;                            // エフェクトの lights なら、そのエンティティ（自分の灯りは除く）
};
// 床や物に当たるときと同じ減衰（Lighting.hlsli）。physical = 物理ライティング単位の場面。shaders/vfx/fx/FxCommon.hlsli の FxAround と一致
inline float AroundFalloff(float d, float range, bool physical)
{
    const float x = d / std::max(range, 1.0e-4f), a = std::max(1.0f - x, 0.0f);
    if (!physical) return a * a;
    const float w = std::max(1.0f - x * x * x * x, 0.0f);
    return w * w / std::max(d * d, 0.0625f);
}
inline float AroundStep(float a, float b, float x) { x = std::clamp((x - a) / (b - a), 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); }

struct AroundPick
{
    u32   count = 0;                       // 向きと影を付けて受ける灯り（2 つまで）
    u32   light[2] = {0, 0};
    float weight[2] = {0, 0};              // 出し入れの重み 0..1
    float rest[3] = {0, 0, 0};             // 選ばれなかった分（箱の真ん中に届く色の合計）。向きを持たない光として足す
    bool Any() const { return count > 0 || rest[0] + rest[1] + rest[2] > 0.0f; }
};
// 箱（ワールド）に届く強さの順に 2 つ選ぶ。前のフレームは見ない（同じ時刻なら同じ絵）。
//   3 番目の強さに近づくほど重みを 0 へ下げ、下げた分は rest へ移す。順番が入れ替わる瞬間は、どちらも重み 0 なので絵が飛ばない
inline AroundPick PickAroundLights(const std::vector<AroundLight>& lights, const float lo[3], const float hi[3], u64 owner, bool physical = false)
{
    constexpr float kMin = 0.004f, kFull = 0.02f, kBand = 0.25f;
    struct Cand { u32 i; float s, w, mid; };
    std::vector<Cand> c;
    float half = 0.0f;
    for (int k = 0; k < 3; ++k) half += (hi[k] - lo[k]) * (hi[k] - lo[k]) * 0.25f;
    half = std::sqrt(half);
    for (u32 i = 0; i < lights.size(); ++i)
    {
        const AroundLight& l = lights[i];
        if (l.owner == owner && owner != ~0ull) continue;
        float d2 = 0.0f, m2 = 0.0f, along = 0.0f;
        for (int k = 0; k < 3; ++k)
        {
            const float o = std::max({ lo[k] - l.pos[k], l.pos[k] - hi[k], 0.0f }), m = 0.5f * (lo[k] + hi[k]) - l.pos[k];
            d2 += o * o; m2 += m * m; along += m * l.dir[k];
        }
        const float mid = std::sqrt(m2), power = std::max({ l.col[0], l.col[1], l.col[2] });
        float cone = 1.0f;
        if (l.cosOuter >= -1.0f && mid > half)   // 箱を包む球の、軸にいちばん近い所で見る
        {
            const float a = std::max(std::acos(std::clamp(along / mid, -1.0f, 1.0f)) - std::asin(half / mid), 0.0f);
            cone = std::clamp((std::cos(a) - l.cosOuter) / std::max(l.cosInner - l.cosOuter, 0.001f), 0.0f, 1.0f);
            cone *= cone;
        }
        const float s = power * AroundFalloff(std::sqrt(d2), l.range, physical) * cone;
        if (s > kMin) c.push_back({ i, s, AroundStep(kMin, kFull, s), AroundFalloff(mid, l.range, physical) * cone });
    }
    std::stable_sort(c.begin(), c.end(), [](const Cand& a, const Cand& b) { return a.s > b.s; });
    const float third = c.size() > 2 ? c[2].s : 0.0f;
    AroundPick out;
    for (size_t i = 0; i < c.size(); ++i)
    {
        const float w = i < 2 ? AroundStep(0.0f, kBand, (c[i].s - third) / c[i].s) : 0.0f;
        if (w > 0.0f) { out.light[out.count] = c[i].i; out.weight[out.count++] = w * c[i].w; }
        for (int k = 0; k < 3; ++k) out.rest[k] += (1.0f - w) * c[i].w * c[i].mid * lights[c[i].i].col[k];
    }
    return out;
}

// 光の来る方 dir（ローカル）へ端まで積分するための、ずらした格子。
//   主軸 m に沿って光の側から k = 0, 1, 2… と進む。列 (i, j) は k 番目で、残りの 2 軸の (i + ofs[0] + shear[0] * k, j + ofs[1] + shear[1] * k) を通る
struct LightSweep
{
    u32   axis = 1;                 // 主軸。残りの 2 軸は (axis + 1) % 3, (axis + 2) % 3
    bool  fromHigh = true;          // 番号の大きい側から始める
    float shear[2] = {0, 0}, ofs[2] = {0, 0};
    u32   w = 0, h = 0;             // 列の数
    float step = 0.0f;              // 1 歩の長さ（ローカル m）
};
inline LightSweep MakeLightSweep(const GridDims& n, const float ext[3], const float dir[3])
{
    const u32 dims[3] = { n.x, n.y, n.z };
    float d[3];
    for (int i = 0; i < 3; ++i) d[i] = dir[i] * static_cast<float>(dims[i]) / std::max(ext[i], 1.0e-4f);
    LightSweep s;
    s.axis = std::fabs(d[1]) >= std::fabs(d[0]) && std::fabs(d[1]) >= std::fabs(d[2]) ? 1u : std::fabs(d[0]) >= std::fabs(d[2]) ? 0u : 2u;
    const float m = std::max(std::fabs(d[s.axis]), 1.0e-6f), last = static_cast<float>(dims[s.axis] - 1);
    s.fromHigh = d[s.axis] > 0.0f;
    s.step = 1.0f / m;
    u32 size[2];
    for (u32 c = 0; c < 2; ++c)
    {
        const u32 a = (s.axis + 1 + c) % 3;
        s.shear[c] = -d[a] / m;
        s.ofs[c] = std::floor(std::min(0.0f, -s.shear[c] * last));
        size[c] = dims[a] + static_cast<u32>(std::ceil(std::fabs(s.shear[c]) * last)) + 1u;
    }
    s.w = size[0]; s.h = size[1];
    return s;
}

} // namespace dx12e::vfx
