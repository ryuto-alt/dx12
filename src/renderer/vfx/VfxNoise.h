#pragma once
// ===========================================================================
// UnoFX のレイヤー用の 3D ノイズ（64^3 RGBA8 + ミップ。全方向に繰り返す。固定の種）。
//   R = Perlin-Worley（煙・炎の塊）, G = Worley fbm（細かい浸食）, B = リッジ状の fbm（稲妻・血管・炎の筋）, A = なめらかな値ノイズの fbm。
//   どのチャンネルも 0..1 に広げ、平均を 0.5 に合わせてある。
// ===========================================================================
#include <vector>

#include "core/Types.h"

namespace dx12e::vfx
{
inline constexpr u32 kFxNoiseRes  = 64;
inline constexpr u32 kFxNoiseMips = 7;   // 64, 32, ... 1

// mip ごとの RGBA8（詰めた配列。x が最速、次に y、z）
std::vector<std::vector<u8>> GenerateFxNoise();
} // namespace dx12e::vfx
