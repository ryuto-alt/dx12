#include "gui/uiv2/UiV2Renderer.h"

#include <imgui.h>

#include <chrono>
#include <climits>
#include <cstring>
#include <fstream>
#include <iterator>

#include "core/Logger.h"
#include "gui/uiv2/UiShapes.h"
#include "gui/uiv2/UiV2Guard.h"

using Microsoft::WRL::ComPtr;

namespace dx12e::ui::v2
{
namespace
{
bool ReadAll(const std::wstring& path, std::vector<char>& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return !out.empty();
}

using Clock = std::chrono::steady_clock;
double MsSince(Clock::time_point t0) { return std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); }
} // namespace

Renderer& Renderer::Get()
{
    static Renderer r;
    return r;
}

u64 Renderer::VramBytes() const
{
    return m_ring ? static_cast<u64>(m_slots) * ShapeStore::kMaxShapes * sizeof(Shape) : 0ull;
}

bool Renderer::Init(ID3D12Device* dev, ID3D12CommandQueue* queue, DXGI_FORMAT rtvFormat, const std::wstring& shaderDir, u32 framesInFlight)
{
    if (!dev || Ready()) return Ready();
    std::wstring dir = shaderDir;
    if (!dir.empty() && dir.back() != L'/' && dir.back() != L'\\') dir += L'\\';
    std::vector<char> vs, ps;
    if (!ReadAll(dir + L"UiShapes_VS.cso", vs) || !ReadAll(dir + L"UiShapes_PS.cso", ps))
    {
        Logger::Warn("UI v2: UiShapes の .cso が無い（{}）。形の層は無効", "shaders/editor/UiShapes.hlsl");
        return false;
    }

    D3D12_ROOT_PARAMETER rp[2]{};
    rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    rp[0].Constants.ShaderRegister = 0;
    rp[0].Constants.Num32BitValues = 8;
    rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    rp[1].Descriptor.ShaderRegister = 0;
    rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;   // 頂点と画素の両方が読む
    D3D12_ROOT_SIGNATURE_DESC rd{};
    rd.NumParameters = 2;
    rd.pParameters = rp;
    rd.Flags = D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS
             | D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;
    ComPtr<ID3DBlob> blob, err;
    if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err))) return false;
    if (FAILED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rs)))) return false;

    D3D12_GRAPHICS_PIPELINE_STATE_DESC g{};
    g.pRootSignature = m_rs.Get();
    g.VS = { vs.data(), vs.size() };
    g.PS = { ps.data(), ps.size() };
    g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    g.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    g.RasterizerState.DepthClipEnable = TRUE;
    auto& rt = g.BlendState.RenderTarget[0];
    rt.BlendEnable = TRUE;   // 乗算済みアルファ
    rt.SrcBlend = D3D12_BLEND_ONE; rt.DestBlend = D3D12_BLEND_INV_SRC_ALPHA; rt.BlendOp = D3D12_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D12_BLEND_ZERO; rt.DestBlendAlpha = D3D12_BLEND_ONE; rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;   // バックバッファの α は変えない
    rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    g.DepthStencilState.DepthEnable = FALSE;
    g.SampleMask = UINT_MAX;
    g.NumRenderTargets = 1;
    g.RTVFormats[0] = rtvFormat;
    g.SampleDesc = {1, 0};
    if (FAILED(dev->CreateGraphicsPipelineState(&g, IID_PPV_ARGS(&m_pso)))) { m_pso.Reset(); return false; }

    m_slots = (framesInFlight < 1 ? 1u : framesInFlight) + 1u;
    D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = static_cast<UINT64>(ShapeStore::kMaxShapes) * sizeof(Shape) * m_slots;
    bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc = {1, 0};
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m_ring)))) { m_pso.Reset(); return false; }
    void* mapped = nullptr;
    D3D12_RANGE none{0, 0};
    if (FAILED(m_ring->Map(0, &none, &mapped))) { m_ring.Reset(); m_pso.Reset(); return false; }
    m_ringMapped = static_cast<u8*>(mapped);

    // GPU 時間（バッチごとのタイムスタンプ 2 個）。取れなくても描画には影響しない。
    m_slotTimed.assign(m_slots, 0u);
    if (queue && SUCCEEDED(queue->GetTimestampFrequency(&m_tsFreq)) && m_tsFreq != 0)
    {
        D3D12_QUERY_HEAP_DESC qd{};
        qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        qd.Count = kMaxTimed * 2;
        D3D12_HEAP_PROPERTIES rh{}; rh.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rdsc = bd;
        rdsc.Width = static_cast<UINT64>(kMaxTimed) * 2 * sizeof(u64) * m_slots;
        if (FAILED(dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&m_qheap)))
            || FAILED(dev->CreateCommittedResource(&rh, D3D12_HEAP_FLAG_NONE, &rdsc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_qread))))
        {
            m_qheap.Reset(); m_qread.Reset(); m_tsFreq = 0;
        }
    }
    else m_tsFreq = 0;

    ShapeStore::Get().SetDrawHook(&Renderer::DrawBatchHook);
    Logger::Info("UI v2: 形の層を初期化（上限 {} 図形 × {} スロット、GPU 計測 {}）", ShapeStore::kMaxShapes, m_slots, m_tsFreq ? "あり" : "なし");
    return true;
}

void Renderer::Shutdown()
{
    ShapeStore::Get().SetDrawHook(nullptr);
    ShapeStore::Get().SetEnabled(false);
    if (m_ring && m_ringMapped) m_ring->Unmap(0, nullptr);
    m_ringMapped = nullptr;
    m_ring.Reset(); m_pso.Reset(); m_rs.Reset(); m_qheap.Reset(); m_qread.Reset();
    m_cmd = nullptr;
}

void Renderer::ReadGpuTimes(u32 slot)
{
    if (!m_qread || m_tsFreq == 0) return;
    const u32 n = m_slotTimed[slot];
    if (n == 0) { return; }
    const u64 slotBytes = static_cast<u64>(kMaxTimed) * 2 * sizeof(u64);
    D3D12_RANGE rr{ slot * slotBytes, slot * slotBytes + static_cast<u64>(n) * 2 * sizeof(u64) };
    void* p = nullptr;
    if (FAILED(m_qread->Map(0, &rr, &p))) return;
    const u64* ts = reinterpret_cast<const u64*>(static_cast<const u8*>(p) + slot * slotBytes);
    u64 total = 0;
    for (u32 i = 0; i < n; ++i)
        if (ts[2 * i + 1] >= ts[2 * i]) total += ts[2 * i + 1] - ts[2 * i];
    D3D12_RANGE wr{0, 0};
    m_qread->Unmap(0, &wr);
    m_stats.gpuMs = static_cast<double>(total) * 1000.0 / static_cast<double>(m_tsFreq);
}

void Renderer::BeginRender(ID3D12GraphicsCommandList* cmd, const ImDrawData* dd)
{
    m_cmd = nullptr;
    if (!Ready() || !cmd || !dd) return;
    const auto t0 = Clock::now();
    ShapeStore& store = ShapeStore::Get();

    m_slot = static_cast<u32>(m_frame % m_slots);
    ++m_frame;
    // 数フレーム前（フレームの余裕ぶん前）のスロットの GPU 時間を読む。
    ReadGpuTimes(static_cast<u32>((m_slot + 1) % m_slots));
    m_slotTimed[m_slot] = 0;
    m_timedThisFrame = 0;

    const auto& shapes = store.Shapes();
    m_stats.shapes = static_cast<u32>(shapes.size());
    m_stats.batches = static_cast<u32>(store.Batches().size());
    m_stats.overflow = store.Overflow();
    if (shapes.empty()) { m_stats.cpuRecordMs = MsSince(t0); return; }

    const u64 slotBytes = static_cast<u64>(ShapeStore::kMaxShapes) * sizeof(Shape);
    const u32 uploadN = static_cast<u32>(shapes.size() < ShapeStore::kMaxShapes ? shapes.size() : ShapeStore::kMaxShapes);
    std::memcpy(m_ringMapped + m_slot * slotBytes, shapes.data(), static_cast<size_t>(uploadN) * sizeof(Shape));
    m_va = m_ring->GetGPUVirtualAddress() + m_slot * slotBytes;
    m_uploaded = uploadN;
    if (m_va == 0)   // GPU アドレス 0 のまま描くとページフォールトでデバイスが消える
    {
        if (!m_warnedGuard) { m_warnedGuard = true; Logger::Warn("UI v2: 図形バッファの GPU アドレスが 0。形の層をこのフレームは描かない"); }
        m_cmd = nullptr;
        return;
    }

    m_dispPos[0] = dd->DisplayPos.x; m_dispPos[1] = dd->DisplayPos.y;
    m_scale[0] = dd->FramebufferScale.x; m_scale[1] = dd->FramebufferScale.y;
    m_fbW = dd->DisplaySize.x * dd->FramebufferScale.x;
    m_fbH = dd->DisplaySize.y * dd->FramebufferScale.y;
    m_view[0] = dd->DisplayPos.x; m_view[1] = dd->DisplayPos.y;
    m_view[2] = 2.0f / dd->DisplaySize.x; m_view[3] = 2.0f / dd->DisplaySize.y;
    m_cmd = cmd;
    m_recordAccum = MsSince(t0);
}

void Renderer::DrawBatchHook(u32 batchIndex, const ImVec4& clipRect)
{
    Renderer& r = Get();
    if (r.m_cmd) r.DrawBatch(batchIndex, clipRect);
}

void Renderer::DrawBatch(u32 batchIndex, const ImVec4& clip)
{
    const auto t0 = Clock::now();
    const auto& batches = ShapeStore::Get().Batches();
    if (batchIndex >= batches.size()) return;
    const Batch& b = batches[batchIndex];
    if (b.count == 0) return;
    if (m_va == 0 || !m_rs || !m_pso || !guard::BatchInRange(b.first, b.count, m_uploaded) || !(m_fbW > 0.0f) || !(m_fbH > 0.0f))
    {
        if (!m_warnedGuard)
        {
            m_warnedGuard = true;
            Logger::Warn("UI v2: 形の層のバッチが範囲外か GPU アドレスが 0（batch {} first {} count {} / アップロード {} / va {}）。描かずに飛ばす",
                         batchIndex, b.first, b.count, m_uploaded, static_cast<unsigned long long>(m_va));
        }
        return;
    }

    const float cx0 = (clip.x - m_dispPos[0]) * m_scale[0];
    const float cy0 = (clip.y - m_dispPos[1]) * m_scale[1];
    const float cx1 = (clip.z - m_dispPos[0]) * m_scale[0];
    const float cy1 = (clip.w - m_dispPos[1]) * m_scale[1];
    if (cx1 <= cx0 || cy1 <= cy0) return;

    const bool timed = m_qheap && m_timedThisFrame < kMaxTimed;
    const u32 qi = m_timedThisFrame;
    if (timed) m_cmd->EndQuery(m_qheap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, qi * 2);

    D3D12_VIEWPORT vp{0.0f, 0.0f, m_fbW, m_fbH, 0.0f, 1.0f};
    m_cmd->RSSetViewports(1, &vp);
    const D3D12_RECT sc{static_cast<LONG>(cx0), static_cast<LONG>(cy0), static_cast<LONG>(cx1), static_cast<LONG>(cy1)};
    m_cmd->RSSetScissorRects(1, &sc);
    m_cmd->SetGraphicsRootSignature(m_rs.Get());
    m_cmd->SetPipelineState(m_pso.Get());
    u32 consts[8]{};
    std::memcpy(consts, m_view, 4 * sizeof(float));
    consts[4] = b.first;
    m_cmd->SetGraphicsRoot32BitConstants(0, 8, consts, 0);
    m_cmd->SetGraphicsRootShaderResourceView(1, m_va);
    m_cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    m_cmd->DrawInstanced(4, b.count, 0, 0);

    if (timed)
    {
        m_cmd->EndQuery(m_qheap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, qi * 2 + 1);
        ++m_timedThisFrame;
    }
    m_recordAccum += MsSince(t0);
}

void Renderer::EndRender()
{
    if (m_cmd && m_qheap && m_timedThisFrame > 0)
    {
        const u64 slotBytes = static_cast<u64>(kMaxTimed) * 2 * sizeof(u64);
        m_cmd->ResolveQueryData(m_qheap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, m_timedThisFrame * 2, m_qread.Get(), m_slot * slotBytes);
        m_slotTimed[m_slot] = m_timedThisFrame;
    }
    if (m_cmd) m_stats.cpuRecordMs = m_recordAccum;
    m_cmd = nullptr;
}

} // namespace dx12e::ui::v2
