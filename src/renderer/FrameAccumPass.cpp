#include "renderer/FrameAccumPass.h"

#include "core/Assert.h"
#include "graphics/DeferredRelease.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/GraphicsDevice.h"
#include "resource/ShaderCompiler.h"

namespace dx12e
{
namespace
{
constexpr D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
}

FrameAccumPass::~FrameAccumPass()   // 直前のフレームが GPU で使っている。全部、完了してから返す
{
    DeferredRelease::DeferObject(m_mean);
    DeferredRelease::DeferObject(m_pso);
    DeferredRelease::DeferObject(m_rs);
    for (const u32 i : { m_srv, m_uav })
        if (m_heap && i != DescriptorHeap::kInvalidIndex)
            DeferredRelease::Defer([](u64 heap, u32 index, u32) { reinterpret_cast<DescriptorHeap*>(static_cast<uintptr_t>(heap))->Free(index); },
                                   static_cast<u64>(reinterpret_cast<uintptr_t>(m_heap)), i, 0u);
}

u32 FrameAccumPass::Add(GraphicsDevice& device, ID3D12GraphicsCommandList* cmd, DescriptorHeap& heap, const std::wstring& shaderDir,
                        u32 srcSrv, u32 w, u32 h, u32 k, std::string& err)
{
    ID3D12Device* dev = device.GetDevice();
    if (!m_pso)
    {
        const auto cs = ShaderCompiler::LoadFromFile(shaderDir + L"FrameAccum_CS.cso");
        D3D12_ROOT_PARAMETER p{};
        p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p.Constants.Num32BitValues = 5;
        D3D12_ROOT_SIGNATURE_DESC d{};
        d.NumParameters = 1; d.pParameters = &p;
        d.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
        Microsoft::WRL::ComPtr<ID3DBlob> blob, eb;
        ThrowIfFailed(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &eb));
        ThrowIfFailed(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rs)));
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = m_rs.Get(); pd.CS = { cs.GetData(), cs.GetSize() };
        ThrowIfFailed(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&m_pso)));
    }
    if (!m_mean || m_w != w || m_h != h)
    {
        if (k != 0) { err = "撮影の途中で解像度が変わった"; return DescriptorHeap::kInvalidIndex; }
        if (m_mean) DeferredRelease::DeferObject(m_mean);
        m_heap = &heap;
        if (m_srv == DescriptorHeap::kInvalidIndex) m_srv = heap.AllocateIndex();
        if (m_uav == DescriptorHeap::kInvalidIndex) m_uav = heap.AllocateIndex();
        if (m_srv == DescriptorHeap::kInvalidIndex || m_uav == DescriptorHeap::kInvalidIndex) { err = "SRV ヒープが一杯"; return DescriptorHeap::kInvalidIndex; }
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = w; rd.Height = h; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; rd.SampleDesc = {1, 0};
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, kRead, nullptr, IID_PPV_ARGS(&m_mean)))) { err = "平均を入れるテクスチャを作れない"; return DescriptorHeap::kInvalidIndex; }
        m_mean->SetName(L"FrameAccum mean");
        dev->CreateShaderResourceView(m_mean.Get(), nullptr, heap.GetCpuHandle(m_srv));
        dev->CreateUnorderedAccessView(m_mean.Get(), nullptr, nullptr, heap.GetCpuHandle(m_uav));
        m_w = w; m_h = h;
    }
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = m_mean.Get(); b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = kRead; b.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    cmd->ResourceBarrier(1, &b);
    ID3D12DescriptorHeap* heaps[] = { heap.GetHeap() };
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetComputeRootSignature(m_rs.Get());
    cmd->SetPipelineState(m_pso.Get());
    const u32 c[5] = { srcSrv, m_uav, w, h, k };
    cmd->SetComputeRoot32BitConstants(0, 5, c, 0);
    cmd->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    cmd->ResourceBarrier(1, &b);
    return m_srv;
}

} // namespace dx12e
