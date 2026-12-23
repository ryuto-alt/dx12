#pragma once

#include <directx/d3d12.h>
#include <memory>

#include "core/Types.h"

namespace dx12e
{
class GraphicsDevice;
class DescriptorHeap;
class Texture;

// 時空間ブルーノイズ（assets/engine/noise/stbn_vec2_64x64x32.dds。R8G8_UNORM の Texture2DArray 64x64x32）を読み、
// srvIndex に SRV を作る。コピーは cmd に積む。戻った後の状態はピクセル / 非ピクセルの両方から読める。
// 読めない・SRV が足りないときは null（srvIndex は触らない）。
std::unique_ptr<Texture> CreateStbnVec2(GraphicsDevice& device, DescriptorHeap& srvHeap,
                                        ID3D12GraphicsCommandList* cmd, u32& srvIndex);
} // namespace dx12e
