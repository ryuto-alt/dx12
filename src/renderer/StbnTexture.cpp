#include "renderer/StbnTexture.h"

#include "core/vfs/Vfs.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/Texture.h"

#include <cstring>
#include <vector>

namespace dx12e
{
namespace
{
// DX10 ヘッダ付き DDS（tools/gen/blue_noise.py の出力）の中身。形が違えば空。
std::vector<u8> LoadStbnVec2()
{
    std::vector<u8> all = vfs::ReadEngineAsset("engine/noise/stbn_vec2_64x64x32.dds");
    constexpr size_t kHeader = 4 + 124 + 20, kBytes = 64u * 64u * 32u * 2u;
    if (all.size() < kHeader + kBytes) return {};
    auto rd = [&](size_t off) { u32 v; std::memcpy(&v, all.data() + off, 4); return v; };
    if (rd(0) != 0x20534444u || rd(84) != 0x30315844u || rd(12) != 64u || rd(16) != 64u) return {};
    if (rd(128) != static_cast<u32>(DXGI_FORMAT_R8G8_UNORM) || rd(140) != 32u) return {};
    return std::vector<u8>(all.begin() + static_cast<std::ptrdiff_t>(kHeader),
                           all.begin() + static_cast<std::ptrdiff_t>(kHeader + kBytes));
}
} // namespace

std::unique_ptr<Texture> CreateStbnVec2(GraphicsDevice& device, DescriptorHeap& srvHeap,
                                        ID3D12GraphicsCommandList* cmd, u32& srvIndex)
{
    const std::vector<u8> data = LoadStbnVec2();
    if (data.empty()) return nullptr;
    const u32 srv = srvHeap.AllocateIndex();
    if (srv == DescriptorHeap::kInvalidIndex) return nullptr;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = 64; d.Height = 64; d.DepthOrArraySize = 32; d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R8G8_UNORM; d.SampleDesc = {1, 0}; d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    std::vector<D3D12_SUBRESOURCE_DATA> sub(32);
    for (u32 i = 0; i < 32; ++i)
    {
        sub[i].pData = data.data() + static_cast<size_t>(i) * 8192u;
        sub[i].RowPitch = 128; sub[i].SlicePitch = 8192;
    }
    auto tex = std::make_unique<Texture>();
    tex->Initialize(device, cmd, d, sub.data(), 32);
    tex->FinishUpload();
    tex->CreateArraySRV(device, srvHeap.GetCpuHandle(srv));
    // Texture はピクセルシェーダ用の状態で終わる。compute からも読むので広げておく（以後は遷移しない）。
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = tex->GetResource();
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &b);
    srvIndex = srv;
    return tex;
}
} // namespace dx12e
