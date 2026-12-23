#include "graphics/RenderTarget.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/DeferredRelease.h"
#include "graphics/CommandList.h"
#include "core/Assert.h"
#include "graphics/DredReport.h"
#include "graphics/ResolutionLevels.h"
#include "graphics/DeferredRelease.h"

namespace dx12e
{
RenderTarget::RenderTarget() = default;
RenderTarget::~RenderTarget() = default;

void RenderTarget::Initialize(GraphicsDevice& device,
                              DescriptorHeap* rtvHeap,
                              DescriptorHeap* srvHeap,
                              u32 width, u32 height,
                              DXGI_FORMAT format,
                              const float clearColor[4])
{
    m_rtvHeap = rtvHeap;
    m_srvHeap = srvHeap;
    m_width   = (width  > 0) ? width  : 1;
    m_height  = (height > 0) ? height : 1;
    m_format  = format;
    for (int i = 0; i < 4; ++i) m_clear[i] = clearColor[i];

    CreateResourceAndViews(device, /*allocateViews*/true);
}

void RenderTarget::Resize(GraphicsDevice& device, u32 width, u32 height)
{
    if (width == 0 || height == 0) return;
    if (reslevel::InScope() && m_srvHeap)   // 動的解像度の適用中は GPU を待っていない
    {
        if (!ResizeLeveled(device, width, height) && !RecreateDeferred(device, width, height)) ThrowIfFailed(E_OUTOFMEMORY);
        return;
    }
    m_width  = width;
    m_height = height;
    m_resource.Reset();
    if (m_levels)   // 動的解像度をやめた: レベルの組を手放し、元の SRV の番号へ戻す
    {
        m_levels.reset();
        m_srvIndex = m_baseSrvIndex;
    }
    // RTV ハンドル / SRV インデックスは既存のものへ作り直す（再確保しない）
    CreateResourceAndViews(device, /*allocateViews*/false);
}

bool RenderTarget::ResizeDeferred(GraphicsDevice& device, u32 width, u32 height)
{
    if (width == 0 || height == 0) return false;
    if (m_resource && width == m_width && height == m_height) return true;
    if (reslevel::Active() && ResizeLeveled(device, width, height)) return true;
    return RecreateDeferred(device, width, height);
}

bool RenderTarget::RecreateDeferred(GraphicsDevice& device, u32 width, u32 height)
{
    const u32 newSrv = m_srvHeap->AllocateIndex();
    if (newSrv == DescriptorHeap::kInvalidIndex) return false;
    if (m_levels) { m_levels.reset(); m_srvIndex = m_baseSrvIndex; }   // 今の SRV は段階の組の持ち物（組が遅延解放する）
    if (m_resource) DeferredRelease::Defer(std::move(m_resource), nullptr);
    m_srvHeap->Free(m_srvIndex);   // シェーダ可視ヒープの Free はフェンス完了まで再利用されない
    m_srvIndex = newSrv;
    m_width  = width;
    m_height = height;
    CreateResourceAndViews(device, /*allocateViews*/false);
    return true;
}

bool RenderTarget::ResizeLeveled(GraphicsDevice& device, u32 width, u32 height)
{
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width            = width;
    desc.Height           = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels        = 1;
    desc.Format           = m_format;
    desc.SampleDesc       = {1, 0};
    desc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = m_format;
    for (int i = 0; i < 4; ++i) clear.Color[i] = m_clear[i];

    const bool first = !m_levels;
    if (first) m_levels = std::make_unique<LeveledTexture>();
    bool created = false;
    LeveledTexture::Entry* e = m_levels->Use(device.GetDevice(), desc, &clear, m_initialState, m_state, m_srvHeap, 1, created);
    if (!e)
    {
        if (!first) m_srvIndex = m_baseSrvIndex;
        m_levels.reset();
        return false;   // 呼び出し側が RecreateDeferred へ落ちる
    }
    if (first)
    {
        m_baseSrvIndex = m_srvIndex;
        if (m_resource) DeferredRelease::Defer(std::move(m_resource), nullptr);
    }
    m_width    = width;
    m_height   = height;
    m_resource = e->res;
    m_srvIndex = e->desc;
    m_state    = m_initialState;
    if (created)
    {
        dred::NameTexture(m_resource.Get(), L"RenderTarget", m_width, m_height, 1, m_format);
        WriteSrv(device, m_srvIndex);
    }
    WriteRtv(device);   // RTV は記録時に読まれるだけなので 1 本を書き直してよい
    return true;
}

void RenderTarget::CreateResourceAndViews(GraphicsDevice& device, bool allocateViews)
{
    auto* dev = device.GetDevice();

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width            = m_width;
    desc.Height           = m_height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels        = 1;
    desc.Format           = m_format;
    desc.SampleDesc       = {1, 0};
    desc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

    D3D12_CLEAR_VALUE clear{};
    clear.Format = m_format;
    clear.Color[0] = m_clear[0];
    clear.Color[1] = m_clear[1];
    clear.Color[2] = m_clear[2];
    clear.Color[3] = m_clear[3];

    D3D12_HEAP_PROPERTIES heapProps{};
    heapProps.Type = D3D12_HEAP_TYPE_DEFAULT;

    m_state = m_initialState;
    ThrowIfFailed(dev->CreateCommittedResource(
        &heapProps, D3D12_HEAP_FLAG_NONE,
        &desc, m_state, &clear, IID_PPV_ARGS(&m_resource)));
    dred::NameTexture(m_resource.Get(), L"RenderTarget", m_width, m_height, 1, m_format);   // W05-05

    if (allocateViews)
    {
        m_rtv      = m_rtvHeap->Allocate();
        m_srvIndex = m_srvHeap->AllocateIndex();
    }

    WriteRtv(device);
    WriteSrv(device, m_srvIndex);
}

void RenderTarget::WriteRtv(GraphicsDevice& device)
{
    D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
    rtvDesc.Format        = m_format;
    rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    device.GetDevice()->CreateRenderTargetView(m_resource.Get(), &rtvDesc, m_rtv);
}

void RenderTarget::WriteSrv(GraphicsDevice& device, u32 index)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format                  = m_format;
    srvDesc.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels     = 1;
    device.GetDevice()->CreateShaderResourceView(m_resource.Get(), &srvDesc, m_srvHeap->GetCpuHandle(index));
}

void RenderTarget::Transition(CommandList& cmd, D3D12_RESOURCE_STATES newState)
{
    if (m_state == newState) return;
    cmd.TransitionResource(m_resource.Get(), m_state, newState);
    m_state = newState;
}

} // namespace dx12e
