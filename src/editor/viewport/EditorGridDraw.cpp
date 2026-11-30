#include "editor/viewport/EditorGridDraw.h"

#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#include "editor/viewport/GridMath.h"

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace dx12e::editorgrid
{
namespace
{
// HLSL の GridCB と一致（EditorGrid.hlsl）。行列は DirectXMath の並びのまま（HLSL 側は row_major）。
struct GridCB
{
    float invViewProj[16];
    float camPos[4];
    float camFwd[4];
    float vpRect[4];
    float depthInfo[4];
    float spacing[4];
    float phase[4];
    float params[4];
    float colMinor[4], colMajor[4], colAxisX[4], colAxisZ[4];
    float fadeA[4];
    float fadeB[4];
};
static_assert(sizeof(GridCB) == 64 + 13 * 16, "GridCB は 272B");
static_assert(sizeof(GridCB) <= 512, "CB の 1 枠に収まる");

bool ReadAll(const std::wstring& path, std::vector<char>& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return !out.empty();
}

// frac(x / s) を double で。カメラが遠くても位相が精度を失わない。
float PhaseOf(float x, float s)
{
    const double v = static_cast<double>(x) / static_cast<double>(s);
    return static_cast<float>(v - std::floor(v));
}
} // namespace

bool EditorGridDraw::Init(ID3D12Device* dev, DXGI_FORMAT rtvFormat, const std::wstring& shaderDir)
{
    if (!dev) return false;
    std::wstring dir = shaderDir;
    if (!dir.empty() && dir.back() != L'/' && dir.back() != L'\\') dir += L'\\';
    std::vector<char> vs, ps;
    if (!ReadAll(dir + L"EditorGrid_VS.cso", vs) || !ReadAll(dir + L"EditorGrid_PS.cso", ps)) return false;

    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 1;
    range.BaseShaderRegister = 0;
    range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER rp[2]{};
    rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    rp[0].Descriptor.ShaderRegister = 0;
    rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rp[1].DescriptorTable.NumDescriptorRanges = 1;
    rp[1].DescriptorTable.pDescriptorRanges = &range;
    rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC ss{};
    ss.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    ss.AddressU = ss.AddressV = ss.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    ss.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    ss.MaxLOD = D3D12_FLOAT32_MAX;
    ss.ShaderRegister = 0;
    ss.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rd{};
    rd.NumParameters = 2; rd.pParameters = rp; rd.NumStaticSamplers = 1; rd.pStaticSamplers = &ss;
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
    rt.SrcBlend = D3D12_BLEND_ONE;  rt.DestBlend = D3D12_BLEND_INV_SRC_ALPHA; rt.BlendOp = D3D12_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D12_BLEND_ZERO; rt.DestBlendAlpha = D3D12_BLEND_ONE; rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;   // バックバッファの α は変えない
    rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    g.DepthStencilState.DepthEnable = FALSE;   // 深度は読むだけ（束ねない・書かない）
    g.SampleMask = UINT_MAX;
    g.NumRenderTargets = 1;
    g.RTVFormats[0] = rtvFormat;
    g.SampleDesc = {1, 0};
    if (FAILED(dev->CreateGraphicsPipelineState(&g, IID_PPV_ARGS(&m_pso)))) { m_pso.Reset(); return false; }

    D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = static_cast<UINT64>(kSlot) * kRing;
    bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc = {1, 0};
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m_cb)))) { m_pso.Reset(); return false; }
    void* mapped = nullptr;
    D3D12_RANGE none{0, 0};
    if (FAILED(m_cb->Map(0, &none, &mapped))) { m_pso.Reset(); return false; }
    m_cbMapped = static_cast<unsigned char*>(mapped);
    return true;
}

void EditorGridDraw::Record(ID3D12GraphicsCommandList* cmd, unsigned ringIndex, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                            D3D12_GPU_DESCRIPTOR_HANDLE depthSrv, const GridDrawParams& p)
{
    if (!m_pso || !cmd || p.vpW == 0 || p.vpH == 0) return;
    const float minor = p.minorSpacing > 0.0f ? p.minorSpacing : kDefaultMinorM;
    const float major = MajorSpacing(minor);

    GridCB cb{};
    const XMMATRIX vp  = XMLoadFloat4x4(&p.viewProj);
    const XMMATRIX inv = XMMatrixInverse(nullptr, vp);
    XMFLOAT4X4 invF; XMStoreFloat4x4(&invF, inv);
    std::memcpy(cb.invViewProj, &invF, sizeof(cb.invViewProj));
    cb.camPos[0] = p.camPos.x; cb.camPos[1] = p.camPos.y; cb.camPos[2] = p.camPos.z; cb.camPos[3] = p.ortho ? 1.0f : 0.0f;
    cb.camFwd[0] = p.camFwd.x; cb.camFwd[1] = p.camFwd.y; cb.camFwd[2] = p.camFwd.z; cb.camFwd[3] = p.planeY;
    cb.vpRect[0] = static_cast<float>(p.vpLeft); cb.vpRect[1] = static_cast<float>(p.vpTop);
    cb.vpRect[2] = static_cast<float>(p.vpW);    cb.vpRect[3] = static_cast<float>(p.vpH);
    cb.depthInfo[0] = static_cast<float>(p.internalW ? p.internalW : p.vpW);
    cb.depthInfo[1] = static_cast<float>(p.internalH ? p.internalH : p.vpH);
    cb.depthInfo[2] = p.proj._33; cb.depthInfo[3] = p.proj._43;
    cb.spacing[0] = minor; cb.spacing[1] = major;
    cb.phase[0] = PhaseOf(p.camPos.x, minor); cb.phase[1] = PhaseOf(p.camPos.z, minor);
    cb.phase[2] = PhaseOf(p.camPos.x, major); cb.phase[3] = PhaseOf(p.camPos.z, major);
    cb.params[0] = p.hairPx; cb.params[1] = p.accentPx; cb.params[2] = Saturate(p.opacity); cb.params[3] = p.hasDepth ? 1.0f : 0.0f;
    std::memcpy(cb.colMinor, p.colMinor, 16); std::memcpy(cb.colMajor, p.colMajor, 16);
    std::memcpy(cb.colAxisX, p.colAxisX, 16); std::memcpy(cb.colAxisZ, p.colAxisZ, 16);
    cb.fadeA[0] = kMinorFadeM.start; cb.fadeA[1] = kMinorFadeM.end; cb.fadeA[2] = kMajorFadeM.start; cb.fadeA[3] = kMajorFadeM.end;
    cb.fadeB[0] = kOriginFadeM.start; cb.fadeB[1] = kOriginFadeM.end; cb.fadeB[2] = kStepFadeLoPx; cb.fadeB[3] = kStepFadeHiPx;

    const unsigned slot = ringIndex % kRing;
    std::memcpy(m_cbMapped + static_cast<size_t>(slot) * kSlot, &cb, sizeof(cb));

    cmd->SetGraphicsRootSignature(m_rs.Get());
    cmd->SetPipelineState(m_pso.Get());
    cmd->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    D3D12_VIEWPORT vpt{static_cast<float>(p.vpLeft), static_cast<float>(p.vpTop), static_cast<float>(p.vpW), static_cast<float>(p.vpH), 0.0f, 1.0f};
    D3D12_RECT sc{static_cast<LONG>(p.vpLeft), static_cast<LONG>(p.vpTop), static_cast<LONG>(p.vpLeft + p.vpW), static_cast<LONG>(p.vpTop + p.vpH)};
    cmd->RSSetViewports(1, &vpt);
    cmd->RSSetScissorRects(1, &sc);
    cmd->SetGraphicsRootConstantBufferView(0, m_cb->GetGPUVirtualAddress() + static_cast<UINT64>(slot) * kSlot);
    if (p.hasDepth && depthSrv.ptr) cmd->SetGraphicsRootDescriptorTable(1, depthSrv);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->DrawInstanced(3, 1, 0, 0);
}

} // namespace dx12e::editorgrid
