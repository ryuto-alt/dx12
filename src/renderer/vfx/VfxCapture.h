#pragma once
// 時間をかけて描く撮影（screenshot_final の accumulate）の設定と、k 枚目の値（純ロジック。tests/vfx_layer_test.cpp）。
//   同じ時刻のまわりを samples 回描き、トーンマップ前の線形の色で平均する。k ごとに変えるのは、画素の中の位置（ジッタ）、レイマーチの歩き出し、
//   エフェクトの時刻（シャッターの開いている間）。どれも k と samples だけで決まる（同じ設定なら毎回同じ絵）。
#include "core/Types.h"

namespace dx12e::vfx
{

inline constexpr u32 kMaxShotSamples = 256;

struct ShotQuality
{
    u32   samples = 0;       // 0 = 使わない（従来の撮影）
    float shutter = 0.5f;    // 1 コマの長さに対する、シャッターの開いている割合 0..1（0 = 動きのぶれなし）
    float fps     = 60.0f;   // 1 コマの長さ = 1 / fps 秒
    float stride  = 0.5f;    // 立体の歩幅の倍率（小さいほど細かい）
    float steps   = 2.0f;    // 立体の歩数の上限の倍率
    bool  full    = true;    // half のレイヤーと粒子も原寸で描く
    float light   = 1.0f;    // 光の格子の細かさの倍率
};

// 主ビューの 1 フレームぶん。active = false のときは全部、何もしない値
struct ShotSample
{
    bool   active = false;
    bool   full   = false;
    float  stride = 1.0f, steps = 1.0f, light = 1.0f;
    float  march  = 0.0f;       // 歩き出しのずらし 0..1（0 = ずらさない）
    double time   = 0.0;        // エフェクトの時刻へ足す秒
};

inline float RadicalInverse(u32 i, u32 base)
{
    float f = 1.0f, r = 0.0f;
    for (; i > 0; i /= base) { f /= static_cast<float>(base); r += f * static_cast<float>(i % base); }
    return r;
}

// ジッタは TAA と同じ Halton(2, 3)、歩き出しは底 5、時刻は等分の真ん中（4 つが互いにそろわない）
inline ShotSample MakeShotSample(const ShotQuality& q, u32 k)
{
    ShotSample s;
    if (q.samples == 0) return s;
    s.active = true; s.full = q.full; s.stride = q.stride; s.steps = q.steps; s.light = q.light;
    s.march = q.samples > 1 ? RadicalInverse(k + 1u, 5u) : 0.0f;
    s.time  = q.samples > 1 && q.fps > 0.0f ? static_cast<double>(q.shutter) / q.fps * ((k + 0.5) / q.samples) : 0.0;
    return s;
}

} // namespace dx12e::vfx
