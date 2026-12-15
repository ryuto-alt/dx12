#include "renderer/LtcTables.h"

#include <cstring>

#include "core/Logger.h"
#include "core/vfs/Vfs.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/Texture.h"

namespace dx12e
{
namespace
{
u32 Rd32(const std::vector<u8>& f, size_t off)
{
    u32 v = 0;
    std::memcpy(&v, f.data() + off, 4);
    return v;
}
} // namespace

bool ParseLtcDds(const std::vector<u8>& f, LtcDdsView& out)
{
    out = {};
    if (f.size() < 148) return false;
    if (std::memcmp(f.data(), "DDS ", 4) != 0) return false;
    if (Rd32(f, 4) != 124) return false;
    if (std::memcmp(f.data() + 84, "DX10", 4) != 0) return false;
    const u32 height = Rd32(f, 12), width = Rd32(f, 16);
    const u32 mips = Rd32(f, 28);
    const u32 fmt = Rd32(f, 128), dim = Rd32(f, 132), arr = Rd32(f, 140);
    if (fmt != 10 /*DXGI_FORMAT_R16G16B16A16_FLOAT*/ || dim != 3 || arr == 0 || arr > 16) return false;
    if (mips > 1) return false;
    if (width == 0 || height == 0 || width > 1024 || height > 1024) return false;
    const size_t bytes = static_cast<size_t>(width) * height * 8 * arr;
    if (f.size() < 148 + bytes) return false;
    out.width = width; out.height = height; out.arraySize = arr; out.dxgiFormat = fmt;
    out.data = f.data() + 148; out.bytes = bytes;
    return true;
}

LtcTables::LtcTables() = default;
LtcTables::~LtcTables() = default;

bool LtcTables::Build(GraphicsDevice& device, ID3D12GraphicsCommandList* cmd)
{
    if (m_tex) return true;
    if (m_failed) return false;
    const std::vector<u8> file = vfs::ReadEngineAsset(kAssetPath);
    LtcDdsView v;
    if (!ParseLtcDds(file, v))
    {
        Logger::Warn("面光源の LTC の表を読めませんでした（{}）: 面光源は代表点（点光源）で描きます", kAssetPath);
        m_failed = true;
        return false;
    }
    D3D12_RESOURCE_DESC d{};
    d.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width            = v.width;
    d.Height           = v.height;
    d.DepthOrArraySize = static_cast<UINT16>(v.arraySize);
    d.MipLevels        = 1;
    d.Format           = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.SampleDesc       = {1, 0};
    d.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    const u32 rowPitch = v.width * 8;
    const u32 slicePitch = rowPitch * v.height;
    std::vector<D3D12_SUBRESOURCE_DATA> subs(v.arraySize);
    for (u32 s = 0; s < v.arraySize; ++s)
    {
        subs[s].pData      = v.data + static_cast<size_t>(s) * slicePitch;
        subs[s].RowPitch   = rowPitch;
        subs[s].SlicePitch = slicePitch;
    }
    auto t = std::make_unique<Texture>();
    t->Initialize(device, cmd, d, subs.data(), v.arraySize);
    t->FinishUpload();
    m_tex = std::move(t);
    return true;
}

void LtcTables::WriteSrv(GraphicsDevice& device, D3D12_CPU_DESCRIPTOR_HANDLE dst)
{
    if (m_tex) m_tex->CreateArraySRV(device, dst);
}

} // namespace dx12e
