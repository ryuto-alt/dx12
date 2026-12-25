#pragma once
// ===========================================================================
// UnoFX の lights[].castShadow: 影を持てる光を選ぶ（純ロジック。GPU 不要。tests/vfx_layer_test.cpp）。
//   同時に影を持てるのは、全エフェクトで明るい順に kMaxFxShadowLights 個。
//   影の濃さは、選ばれなかった中で一番明るい光との差だけで決める（前のコマを使わない）。
//   入れ替わる瞬間は両方の濃さが 0 なので、影が急に出たり消えたりしない。
// ===========================================================================
#include <algorithm>
#include <vector>

#include "core/Types.h"

namespace dx12e::vfx
{

inline constexpr u32   kMaxFxShadowLights = 2;
inline constexpr float kFxShadowBand = 1.15f;   // 次点の何倍明るければ影がいっぱいの濃さになるか

struct ShadowCandidate { float score = 0.0f; u32 id = 0; size_t light = 0; float strength = 0.0f; };

// カメラから遠い光は、見た目に効かないので下げる
inline float ShadowScore(float power, float range, float distToCamera)
{
    const float r = std::max(range, 0.1f);
    return power * r / (1.0f + std::max(0.0f, distToCamera - r) / r);
}

// c を明るい順に並べ、影を持つものだけ残して strength 0..1 を入れる
inline void PickShadowLights(std::vector<ShadowCandidate>& c)
{
    std::sort(c.begin(), c.end(), [](const ShadowCandidate& a, const ShadowCandidate& b) { return a.score != b.score ? a.score > b.score : a.id < b.id; });
    const float next = c.size() > kMaxFxShadowLights ? c[kMaxFxShadowLights].score : 0.0f;
    if (c.size() > kMaxFxShadowLights) c.resize(kMaxFxShadowLights);
    for (ShadowCandidate& x : c)
    {
        const float u = next > 0.0f ? std::clamp((x.score / next - 1.0f) / (kFxShadowBand - 1.0f), 0.0f, 1.0f) : 1.0f;
        x.strength = u * u * (3.0f - 2.0f * u);
    }
    std::erase_if(c, [](const ShadowCandidate& x) { return x.strength <= 0.001f; });
}

} // namespace dx12e::vfx
