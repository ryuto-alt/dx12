#include "gui/uiv2/UiV2Icons.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>
#include <string>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "core/Logger.h"
#include "graphics/DescriptorHeap.h"
#include "gui/uiv2/UiV2IconAtlas.gen.h"

using Microsoft::WRL::ComPtr;

namespace dx12e::ui::v2::icons
{
namespace
{
constexpr int kRowY[4] = {0, 16, 36, 60};
constexpr int kAtlasH = 92;   // 16 + 20 + 24 + 32

int SizeIndex(int size)
{
    for (int i = 0; i < 4; ++i)
        if (kSizes[i] == size) return i;
    return -1;
}
} // namespace

int Count() { return kIconCount; }
const char* Name(int index) { return (index >= 0 && index < kIconCount) ? kIconNames[index] : nullptr; }

int Find(const char* name)
{
    if (!name) return -1;
    // 自作アイコン（assets/editor/icons_v2/icons_v2.json）の ID は "ui.<名前>"。アトラスの名前は接頭辞なし。
    if (name[0] == 'u' && name[1] == 'i' && name[2] == '.') name += 3;
    for (int i = 0; i < kIconCount; ++i)
        if (std::strcmp(kIconNames[i], name) == 0) return i;
    return -1;
}

const char* LargeIconPath(const char* id, int size)
{
    thread_local char buf[160];
    if (!id) { buf[0] = 0; return buf; }
    std::string s = "large/";
    for (const char* p = id; *p && s.size() < 140; ++p) s.push_back((*p == '.') ? '_' : *p);
    s += std::format("_{}.png", size);
    s.copy(buf, sizeof(buf) - 1);
    buf[std::min(s.size(), sizeof(buf) - 1)] = 0;
    return buf;
}

int NearestSize(float px)
{
    int best = kSizes[0];
    float bd = 1e9f;
    for (int s : kSizes)
    {
        const float d = std::fabs(static_cast<float>(s) - px);
        if (d < bd) { bd = d; best = s; }
    }
    return best;
}

int AtlasWidth() { return kIconCount * 32; }
int AtlasHeight() { return kAtlasH; }

AtlasRect RectFor(int index, int size)
{
    const int si = SizeIndex(size);
    if (si < 0 || index < 0 || index >= kIconCount) return {0, 0, 0, 0};
    return {index * size, kRowY[si], size, size};
}

const uint8_t* Bitmap(int index, int size)
{
    if (index < 0 || index >= kIconCount) return nullptr;
    switch (size)
    {
    case 16: return kBitmap16 + static_cast<size_t>(index) * 16 * 16;
    case 20: return kBitmap20 + static_cast<size_t>(index) * 20 * 20;
    case 24: return kBitmap24 + static_cast<size_t>(index) * 24 * 24;
    case 32: return kBitmap32 + static_cast<size_t>(index) * 32 * 32;
    default: return nullptr;
    }
}

Atlas& Atlas::Get()
{
    static Atlas a;
    return a;
}

bool Atlas::Valid(int index) const { return Ready() && index >= 0 && index < kIconCount; }

bool Atlas::Create(ID3D12Device* dev, ID3D12GraphicsCommandList* cmd, DescriptorHeap& heap)
{
    if (Ready()) return true;
    if (!dev || !cmd) return false;
    const UINT w = static_cast<UINT>(AtlasWidth()), h = static_cast<UINT>(AtlasHeight());

    // 1 枚の RGBA8（白 + アルファ）に並べる。
    std::vector<uint8_t> pix(static_cast<size_t>(w) * h * 4, 0);
    for (int si = 0; si < 4; ++si)
    {
        const int s = kSizes[si];
        for (int i = 0; i < kIconCount; ++i)
        {
            const uint8_t* bm = Bitmap(i, s);
            for (int y = 0; y < s; ++y)
                for (int x = 0; x < s; ++x)
                {
                    uint8_t* d = &pix[((static_cast<size_t>(kRowY[si] + y)) * w + static_cast<size_t>(i * s + x)) * 4];
                    d[0] = d[1] = d[2] = 255;
                    d[3] = bm[y * s + x];
                }
        }
    }

    D3D12_HEAP_PROPERTIES dh{}; dh.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC td{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; td.Width = w; td.Height = h; td.DepthOrArraySize = 1; td.MipLevels = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc = {1, 0}; td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (FAILED(dev->CreateCommittedResource(&dh, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_tex)))) return false;

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT rows = 0; UINT64 rowBytes = 0, total = 0;
    dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, &rows, &rowBytes, &total);
    D3D12_HEAP_PROPERTIES uh{}; uh.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC ud{};
    ud.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; ud.Width = total; ud.Height = 1; ud.DepthOrArraySize = 1; ud.MipLevels = 1;
    ud.SampleDesc = {1, 0}; ud.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(dev->CreateCommittedResource(&uh, D3D12_HEAP_FLAG_NONE, &ud, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m_upload)))) { m_tex.Reset(); return false; }
    u8* mapped = nullptr;
    D3D12_RANGE none{0, 0};
    if (FAILED(m_upload->Map(0, &none, reinterpret_cast<void**>(&mapped)))) { m_tex.Reset(); m_upload.Reset(); return false; }
    for (UINT y = 0; y < h; ++y)
        std::memcpy(mapped + fp.Offset + static_cast<size_t>(y) * fp.Footprint.RowPitch, &pix[static_cast<size_t>(y) * w * 4], static_cast<size_t>(w) * 4);
    m_upload->Unmap(0, nullptr);

    D3D12_TEXTURE_COPY_LOCATION dst{}; dst.pResource = m_tex.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; dst.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION src{}; src.pResource = m_upload.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; src.PlacedFootprint = fp;
    cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource = m_tex.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    cmd->ResourceBarrier(1, &b);

    const u32 idx = heap.AllocateIndex();
    if (idx == DescriptorHeap::kInvalidIndex) { Logger::Warn("UI v2: アイコンの SRV を確保できない"); return false; }
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = td.Format;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(m_tex.Get(), &sv, heap.GetCpuHandle(idx));
    m_srv = heap.GetGpuHandle(idx);
    m_srvIndex = idx;
    m_heap = &heap;
    return true;
}

void Atlas::Tick(u64 frame, u32 framesInFlight)
{
    if (!m_upload) return;
    if (!m_frameSet) { m_createdFrame = frame; m_frameSet = true; return; }
    if (frame > m_createdFrame + framesInFlight + 2) m_upload.Reset();   // 転送は終わっている
}

void Atlas::Shutdown()
{
    if (m_heap && m_srvIndex != 0xFFFFFFFFu) m_heap->Free(m_srvIndex);
    m_heap = nullptr; m_srvIndex = 0xFFFFFFFFu;
    m_srv = {};
    m_tex.Reset(); m_upload.Reset();
}

void Atlas::Draw(ImDrawList* dl, int index, int size, ImVec2 pos, ImU32 col) const
{
    if (!Valid(index) || !dl) return;
    const int si = SizeIndex(size);
    if (si < 0) return;
    const AtlasRect r = RectFor(index, size);
    const float W = static_cast<float>(AtlasWidth()), H = static_cast<float>(AtlasHeight());
    const ImVec2 p0(std::floor(pos.x + 0.5f), std::floor(pos.y + 0.5f));
    const ImVec2 p1(p0.x + static_cast<float>(size), p0.y + static_cast<float>(size));
    dl->AddImage(static_cast<ImTextureID>(m_srv.ptr), p0, p1,
                 ImVec2(static_cast<float>(r.x) / W, static_cast<float>(r.y) / H),
                 ImVec2(static_cast<float>(r.x + r.w) / W, static_cast<float>(r.y + r.h) / H), col);
}

} // namespace dx12e::ui::v2::icons
