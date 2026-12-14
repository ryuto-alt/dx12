#include "graphics/Texture.h"
#include "graphics/DeferredRelease.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/UploadRing.h"
#include "core/Assert.h"
#include "core/Logger.h"
#include "graphics/DredReport.h"

#include <cstring>
#include <vector>

namespace dx12e
{

void Texture::Initialize(
    GraphicsDevice& device,
    ID3D12GraphicsCommandList* cmdList,
    const D3D12_RESOURCE_DESC& desc,
    const D3D12_SUBRESOURCE_DATA* subresources,
    u32 subresourceCount)
{
    DX_ASSERT(cmdList, "CommandList must not be null");
    DX_ASSERT(subresources, "Subresource data must not be null");
    DX_ASSERT(subresourceCount > 0, "SubresourceCount must be > 0");

    m_width  = static_cast<u32>(desc.Width);
    m_height = desc.Height;
    m_format = desc.Format;
    m_mipLevels = desc.MipLevels;
    m_arraySize = (desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D)
                ? desc.DepthOrArraySize : 1;

    // 1. D3D12MA で DEFAULT ヒープにリソース確保 (COPY_DEST state)
    D3D12MA::ALLOCATION_DESC allocDesc{};
    allocDesc.HeapType = D3D12_HEAP_TYPE_DEFAULT;

    // W2-CF4: Copy キューに渡す資源は COMMON で作る（Copy キューは COPY_DEST へ暗黙に昇格して書く。COPY_DEST のままだと
    //   デバッグレイヤーが「COMMON が要る」と報告する）。同期へ落ちたときは下で COMMON → COPY_DEST の遷移を積む。
    UploadRing* ring = UploadContext::Ring();
    CreateResource(
        device.GetAllocator(),
        desc,
        ring ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_COPY_DEST,
        allocDesc);
    dred::NameTexture(m_resource.Get(), L"Texture", desc.Width, desc.Height, desc.MipLevels, desc.Format);   // W05-05: ページフォルトの割り当て名

    // 1b. W2-CF4: UploadContext の範囲内なら Copy キュー（UploadRing）へ出す。cmdList も専用の staging も使わず WaitIdle もしない。
    //     Direct キューが次の Execute の前に GPU 側で待ち、COMMON → PIXEL_SHADER_RESOURCE の遷移も Direct で積む。
    //     積めなかった（リング無し・Copy リストが作れない等）ときは、下の従来の同期の経路へ落とす。
    if (ring)
    {
        if (ring->UploadTexture(m_resource.Get(), desc, subresources, subresourceCount))
        {
            m_currentState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            Logger::Debug("Texture created async ({}x{}, format={})", m_width, m_height, static_cast<u32>(m_format));
            return;
        }
        // 同期へ落とす: COMMON → COPY_DEST（このあとの従来の経路が COPY_DEST から始まる）
        D3D12_RESOURCE_BARRIER toCopy{};
        toCopy.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        toCopy.Transition.pResource   = m_resource.Get();
        toCopy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        toCopy.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
        toCopy.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
        cmdList->ResourceBarrier(1, &toCopy);
    }

    // 2. 全 subresource のフットプリント取得でアップロードバッファサイズ計算
    //    （cube/mip 等の多 subresource に対応。2D 単枚は count=1 で従来同様）
    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(subresourceCount);
    std::vector<UINT>   numRowsArr(subresourceCount);
    std::vector<UINT64> rowSizeArr(subresourceCount);
    UINT64 totalBytes = 0;

    device.GetDevice()->GetCopyableFootprints(
        &desc, 0, subresourceCount, 0,
        footprints.data(), numRowsArr.data(), rowSizeArr.data(), &totalBytes);

    // 3. UPLOAD ヒープにアップロードバッファ作成（D3D12MAは使わず直接作成）
    D3D12_RESOURCE_DESC uploadDesc{};
    uploadDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    uploadDesc.Alignment        = 0;
    uploadDesc.Width            = totalBytes;
    uploadDesc.Height           = 1;
    uploadDesc.DepthOrArraySize = 1;
    uploadDesc.MipLevels        = 1;
    uploadDesc.Format           = DXGI_FORMAT_UNKNOWN;
    uploadDesc.SampleDesc       = {1, 0};
    uploadDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    uploadDesc.Flags            = D3D12_RESOURCE_FLAG_NONE;

    // 注: m_uploadBuffer（と Buffer.cpp の staging）は短命なので SetName しない（ページフォルトの対象になりにくい）。
    D3D12_HEAP_PROPERTIES uploadHeapProps{};
    uploadHeapProps.Type                 = D3D12_HEAP_TYPE_UPLOAD;
    uploadHeapProps.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    uploadHeapProps.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    uploadHeapProps.CreationNodeMask     = 1;
    uploadHeapProps.VisibleNodeMask      = 1;

    ThrowIfFailed(device.GetDevice()->CreateCommittedResource(
        &uploadHeapProps,
        D3D12_HEAP_FLAG_NONE,
        &uploadDesc,
        D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr,
        IID_PPV_ARGS(&m_uploadBuffer)));

    // 4. Upload buffer に Map → 各 subresource を row-by-row コピー → Unmap
    void* mapped = nullptr;
    ThrowIfFailed(m_uploadBuffer->Map(0, nullptr, &mapped));

    for (u32 sub = 0; sub < subresourceCount; ++sub)
    {
        const auto& fp      = footprints[sub];
        const UINT  numRows = numRowsArr[sub];
        const UINT64 rowSz  = rowSizeArr[sub];
        const auto& srcData = subresources[sub];

        // depth/array slice ごとに行コピー（2D テクスチャは slices=1）
        const UINT slices = fp.Footprint.Depth;
        for (UINT slice = 0; slice < slices; ++slice)
        {
            auto* dstSlice = static_cast<u8*>(mapped) + fp.Offset
                + static_cast<size_t>(slice) * fp.Footprint.RowPitch * numRows;
            const auto* srcSlice = static_cast<const u8*>(srcData.pData)
                + static_cast<size_t>(slice) * srcData.SlicePitch;
            for (UINT row = 0; row < numRows; ++row)
            {
                auto* dstRow = dstSlice + static_cast<size_t>(row) * fp.Footprint.RowPitch;
                const auto* srcRow = srcSlice + static_cast<size_t>(row) * srcData.RowPitch;
                std::memcpy(dstRow, srcRow, static_cast<size_t>(rowSz));
            }
        }
    }

    m_uploadBuffer->Unmap(0, nullptr);

    // 5. CopyTextureRegion で各 subresource をテクスチャへコピー
    for (u32 sub = 0; sub < subresourceCount; ++sub)
    {
        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource        = m_resource.Get();
        dst.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.SubresourceIndex = sub;

        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource       = m_uploadBuffer.Get();
        src.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint = footprints[sub];

        cmdList->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }

    // 6. バリア遷移: COPY_DEST → SHADER_RESOURCE
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource   = m_resource.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

    cmdList->ResourceBarrier(1, &barrier);
    m_currentState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

    Logger::Debug("Texture created ({}x{}, format={})", m_width, m_height, static_cast<u32>(m_format));
}

void Texture::AdoptFrom(Texture& src)
{
    if (&src == this) return;
    // 自分の旧リソースを手放す（DeferredRelease 行き = GPU が読み終わってから解放）。
    ReleaseResource();
    m_resource     = std::move(src.m_resource);
    m_allocation   = src.m_allocation;
    src.m_allocation = nullptr;
    m_currentState = src.m_currentState;
    m_uploadBuffer = std::move(src.m_uploadBuffer);
    m_width        = src.m_width;
    m_height       = src.m_height;
    m_mipLevels    = src.m_mipLevels;
    m_arraySize    = src.m_arraySize;
    m_format       = src.m_format;
    m_hasTransparentAlpha = src.m_hasTransparentAlpha;
    m_avgG = src.m_avgG;
    m_avgB = src.m_avgB;
    // m_srvIndex は **引き継がない**（自分のスロットを使い続ける）。
}

void Texture::CreateSRV(GraphicsDevice& device, D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle)
{
    DX_ASSERT(m_resource.Get(), "Resource must be initialized before creating SRV");

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format                        = m_format;
    srvDesc.ViewDimension                 = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping       = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MostDetailedMip     = 0;
    srvDesc.Texture2D.MipLevels           = (m_mipLevels > 0) ? m_mipLevels : 1;  // 全ミップを公開(旧: 1固定でミップが死んでいた)
    srvDesc.Texture2D.PlaneSlice          = 0;
    srvDesc.Texture2D.ResourceMinLODClamp = 0.0f;

    device.GetDevice()->CreateShaderResourceView(m_resource.Get(), &srvDesc, cpuHandle);
}

void Texture::CreateCubeSRV(GraphicsDevice& device, D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle, u32 mipLevels)
{
    DX_ASSERT(m_resource.Get(), "Resource must be initialized before creating cube SRV");

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format                          = m_format;
    srvDesc.ViewDimension                   = D3D12_SRV_DIMENSION_TEXTURECUBE;
    srvDesc.Shader4ComponentMapping         = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.TextureCube.MostDetailedMip     = 0;
    srvDesc.TextureCube.MipLevels           = mipLevels;
    srvDesc.TextureCube.ResourceMinLODClamp = 0.0f;

    device.GetDevice()->CreateShaderResourceView(m_resource.Get(), &srvDesc, cpuHandle);
}

void Texture::CreateArraySRV(GraphicsDevice& device, D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle)
{
    DX_ASSERT(m_resource.Get(), "Resource must be initialized before creating array SRV");

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format                              = m_format;
    srvDesc.ViewDimension                       = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    srvDesc.Shader4ComponentMapping             = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2DArray.MostDetailedMip      = 0;
    srvDesc.Texture2DArray.MipLevels            = (m_mipLevels > 0) ? m_mipLevels : 1;
    srvDesc.Texture2DArray.FirstArraySlice      = 0;
    srvDesc.Texture2DArray.ArraySize            = (m_arraySize > 0) ? m_arraySize : 1;
    srvDesc.Texture2DArray.PlaneSlice           = 0;
    srvDesc.Texture2DArray.ResourceMinLODClamp  = 0.0f;

    device.GetDevice()->CreateShaderResourceView(m_resource.Get(), &srvDesc, cpuHandle);
}

void Texture::FinishUpload()
{
    // アップロードステージングはコピーコマンドが GPU で完了するまで生かす必要がある。
    // DeferredRelease 経由で解放する（有効時はフェンス連動、無効時は即時 =
    // 呼び出し側が WaitIdle 済み前提）。
    if (m_uploadBuffer)
        DeferredRelease::Defer(std::move(m_uploadBuffer), nullptr);
}

} // namespace dx12e
