#include "editor/viewport/EditorIconsDraw.h"

#include <climits>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#include "editor/viewport/ViewportIcons.gen.h"

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace dx12e::editoricons
{
namespace
{
// HLSL の VpCB と一致（IconSdf.hlsl / EditorLines.hlsl）。行列は DirectXMath の並びのまま（HLSL 側は row_major）。
struct IconCB
{
    float viewProj[16];
    float camPos[4];
    float camFwd[4];
    float vpRect[4];
    float depthInfo[4];
    float params[4];
    float sizes[4];
    float sdf[4];
    float sdf2[4];
    float colHalo[4];
    float colRing[4];
    float colHover[4];
    float farInfo[4];
};
static_assert(sizeof(IconCB) == 64 + 12 * 16, "IconCB は 256B");
static_assert(sizeof(IconCB) <= EditorIconsDraw::kCbBytes, "CB の枠に収まる");

bool ReadAll(const std::wstring& path, std::vector<char>& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return !out.empty();
}

D3D12_GRAPHICS_PIPELINE_STATE_DESC BasePso(ID3D12RootSignature* rs, DXGI_FORMAT rtvFormat, const std::vector<char>& vs, const std::vector<char>& ps)
{
    D3D12_GRAPHICS_PIPELINE_STATE_DESC g{};
    g.pRootSignature = rs;
    g.VS = { vs.data(), vs.size() };
    g.PS = { ps.data(), ps.size() };
    g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    g.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    g.RasterizerState.DepthClipEnable = FALSE;   // 近面は VS で自分で切る（クリップ z < 0 の頂点を作らない）
    auto& rt = g.BlendState.RenderTarget[0];
    rt.BlendEnable = TRUE;   // 乗算済みアルファ
    rt.SrcBlend = D3D12_BLEND_ONE;  rt.DestBlend = D3D12_BLEND_INV_SRC_ALPHA; rt.BlendOp = D3D12_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D12_BLEND_ZERO; rt.DestBlendAlpha = D3D12_BLEND_ONE; rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;   // バックバッファの α は変えない
    rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    g.DepthStencilState.DepthEnable = FALSE;
    g.SampleMask = UINT_MAX;
    g.NumRenderTargets = 1;
    g.RTVFormats[0] = rtvFormat;
    g.SampleDesc = {1, 0};
    return g;
}
} // namespace

bool EditorIconsDraw::Init(ID3D12Device* dev, DXGI_FORMAT rtvFormat, const std::wstring& shaderDir)
{
    if (!dev) return false;
    std::wstring dir = shaderDir;
    if (!dir.empty() && dir.back() != L'/' && dir.back() != L'\\') dir += L'\\';
    std::vector<char> ivs, ips, lvs, lps;
    if (!ReadAll(dir + L"IconSdf_VS.cso", ivs) || !ReadAll(dir + L"IconSdf_PS.cso", ips)
        || !ReadAll(dir + L"EditorLines_VS.cso", lvs) || !ReadAll(dir + L"EditorLines_PS.cso", lps)) return false;

    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    for (int i = 0; i < 2; ++i)
    {
        ranges[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[i].NumDescriptors = 1;
        ranges[i].BaseShaderRegister = static_cast<UINT>(i);   // t0 = アトラス, t1 = 深度
        ranges[i].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    }
    D3D12_ROOT_PARAMETER rp[3]{};
    rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    rp[0].Descriptor.ShaderRegister = 0;
    rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rp[1].DescriptorTable.NumDescriptorRanges = 1;
    rp[1].DescriptorTable.pDescriptorRanges = &ranges[0];
    rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    rp[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rp[2].DescriptorTable.NumDescriptorRanges = 1;
    rp[2].DescriptorTable.pDescriptorRanges = &ranges[1];
    rp[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;   // 深度は VS（アイコンの遮蔽）で読む
    D3D12_STATIC_SAMPLER_DESC ss{};
    ss.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    ss.AddressU = ss.AddressV = ss.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    ss.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    ss.MaxLOD = D3D12_FLOAT32_MAX;
    ss.ShaderRegister = 0;
    ss.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rd{};
    rd.NumParameters = 3; rd.pParameters = rp; rd.NumStaticSamplers = 1; rd.pStaticSamplers = &ss;
    rd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT
             | D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS
             | D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;
    ComPtr<ID3DBlob> blob, err;
    if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err))) return false;
    if (FAILED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rs)))) return false;

    {
        const D3D12_INPUT_ELEMENT_DESC il[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"TEXCOORD", 0, DXGI_FORMAT_R32_UINT,        0, 12, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM,  0, 16, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"TEXCOORD", 1, DXGI_FORMAT_R32_UINT,        0, 20, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"TEXCOORD", 2, DXGI_FORMAT_R32_FLOAT,       0, 24, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
        };
        auto g = BasePso(m_rs.Get(), rtvFormat, ivs, ips);
        g.InputLayout = { il, static_cast<UINT>(sizeof(il) / sizeof(il[0])) };
        if (FAILED(dev->CreateGraphicsPipelineState(&g, IID_PPV_ARGS(&m_psoIcon)))) { m_psoIcon.Reset(); return false; }
    }
    {
        const D3D12_INPUT_ELEMENT_DESC il[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"TEXCOORD", 0, DXGI_FORMAT_R32_FLOAT,       0, 12, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"POSITION", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT,       0, 28, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM,  0, 32, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"TEXCOORD", 2, DXGI_FORMAT_R32_FLOAT,       0, 36, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"TEXCOORD", 3, DXGI_FORMAT_R32_FLOAT,       0, 40, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"TEXCOORD", 4, DXGI_FORMAT_R32_FLOAT,       0, 44, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
        };
        auto g = BasePso(m_rs.Get(), rtvFormat, lvs, lps);
        g.InputLayout = { il, static_cast<UINT>(sizeof(il) / sizeof(il[0])) };
        if (FAILED(dev->CreateGraphicsPipelineState(&g, IID_PPV_ARGS(&m_psoLine)))) { m_psoIcon.Reset(); m_psoLine.Reset(); return false; }
    }

    D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = static_cast<UINT64>(kSlotBytes) * kRing;
    bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc = {1, 0};
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m_ring)))) { m_psoIcon.Reset(); m_psoLine.Reset(); return false; }
    void* mapped = nullptr;
    D3D12_RANGE none{0, 0};
    if (FAILED(m_ring->Map(0, &none, &mapped))) { m_psoIcon.Reset(); m_psoLine.Reset(); return false; }
    m_ringMapped = static_cast<unsigned char*>(mapped);
    return true;
}

bool EditorIconsDraw::CreateAtlas(ID3D12Device* dev, ID3D12GraphicsCommandList* cmd, const uint8_t* r8, unsigned w, unsigned h)
{
    if (!dev || !cmd || !r8 || w == 0 || h == 0) return false;
    D3D12_HEAP_PROPERTIES dh{}; dh.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC td{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; td.Width = w; td.Height = h; td.DepthOrArraySize = 1; td.MipLevels = 1;
    td.Format = DXGI_FORMAT_R8_UNORM; td.SampleDesc = {1, 0}; td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    ComPtr<ID3D12Resource> tex;
    if (FAILED(dev->CreateCommittedResource(&dh, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&tex)))) return false;

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT rows = 0; UINT64 rowBytes = 0, total = 0;
    dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, &rows, &rowBytes, &total);
    D3D12_HEAP_PROPERTIES uh{}; uh.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC ud{};
    ud.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; ud.Width = total; ud.Height = 1; ud.DepthOrArraySize = 1; ud.MipLevels = 1;
    ud.SampleDesc = {1, 0}; ud.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> up;
    if (FAILED(dev->CreateCommittedResource(&uh, D3D12_HEAP_FLAG_NONE, &ud, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&up)))) return false;
    unsigned char* m = nullptr;
    D3D12_RANGE none{0, 0};
    if (FAILED(up->Map(0, &none, reinterpret_cast<void**>(&m)))) return false;
    for (UINT y = 0; y < h; ++y) std::memcpy(m + fp.Offset + static_cast<size_t>(y) * fp.Footprint.RowPitch, r8 + static_cast<size_t>(y) * w, w);
    up->Unmap(0, nullptr);

    D3D12_TEXTURE_COPY_LOCATION dst{}; dst.pResource = tex.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; dst.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION src{}; src.pResource = up.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; src.PlacedFootprint = fp;
    cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource = tex.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    cmd->ResourceBarrier(1, &b);
    m_atlas = tex; m_atlasUpload = up; m_atlasW = w; m_atlasH = h;
    return true;
}

void EditorIconsDraw::Record(ID3D12GraphicsCommandList* cmd, unsigned ringIndex, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                             D3D12_GPU_DESCRIPTOR_HANDLE atlasSrv, D3D12_GPU_DESCRIPTOR_HANDLE depthSrv, const OverlayParams& p,
                             const IconInstance* icons, unsigned iconCount, const LineInstance* lines, unsigned lineCount)
{
    if (!Ready() || !cmd || p.vpW == 0 || p.vpH == 0 || !m_atlas) return;
    if (iconCount > kMaxIcons) iconCount = kMaxIcons;
    if (lineCount > kMaxLines) lineCount = kMaxLines;
    if (iconCount == 0 && lineCount == 0) return;

    const unsigned slot = ringIndex % kRing;
    unsigned char* base = m_ringMapped + static_cast<size_t>(slot) * kSlotBytes;
    const D3D12_GPU_VIRTUAL_ADDRESS va = m_ring->GetGPUVirtualAddress() + static_cast<UINT64>(slot) * kSlotBytes;

    IconCB cb{};
    std::memcpy(cb.viewProj, &p.viewProj, sizeof(cb.viewProj));
    cb.camPos[0] = p.camPos.x; cb.camPos[1] = p.camPos.y; cb.camPos[2] = p.camPos.z; cb.camPos[3] = p.ortho ? 1.0f : 0.0f;
    cb.camFwd[0] = p.camFwd.x; cb.camFwd[1] = p.camFwd.y; cb.camFwd[2] = p.camFwd.z;
    cb.vpRect[0] = static_cast<float>(p.vpLeft); cb.vpRect[1] = static_cast<float>(p.vpTop);
    cb.vpRect[2] = static_cast<float>(p.vpW);    cb.vpRect[3] = static_cast<float>(p.vpH);
    cb.depthInfo[0] = static_cast<float>(p.internalW ? p.internalW : p.vpW);
    cb.depthInfo[1] = static_cast<float>(p.internalH ? p.internalH : p.vpH);
    cb.depthInfo[2] = p.proj33; cb.depthInfo[3] = p.proj43;
    cb.params[0] = p.dpi; cb.params[1] = (p.hasDepth && depthSrv.ptr) ? 1.0f : 0.0f; cb.params[2] = p.occludedAlpha; cb.params[3] = p.farScale;
    cb.sizes[0] = kHaloRadiusLogical * p.dpi; cb.sizes[1] = kStrokeLogical * p.dpi; cb.sizes[2] = kHaloGrowLogical * p.dpi; cb.sizes[3] = kGlyphBoxLogical * p.dpi;
    cb.sdf[0] = static_cast<float>(vpicons::kAtlasCols); cb.sdf[1] = static_cast<float>(vpicons::kAtlasRows);
    cb.sdf[2] = vpicons::kTexelsPerUnit; cb.sdf[3] = vpicons::kCellUnits;
    cb.sdf2[0] = static_cast<float>(m_atlasW); cb.sdf2[1] = static_cast<float>(m_atlasH);
    cb.sdf2[2] = vpicons::kSdfRangeTexels; cb.sdf2[3] = vpicons::kAuthoredStrokeUnits;
    std::memcpy(cb.colHalo, p.colHalo, 16); std::memcpy(cb.colRing, p.colRing, 16); std::memcpy(cb.colHover, p.colHover, 16);
    cb.farInfo[0] = p.farStartM; cb.farInfo[1] = p.farEndM;
    std::memcpy(base, &cb, sizeof(cb));
    if (lineCount) std::memcpy(base + kLineOffset, lines, static_cast<size_t>(lineCount) * sizeof(LineInstance));
    if (iconCount) std::memcpy(base + kIconOffset, icons, static_cast<size_t>(iconCount) * sizeof(IconInstance));

    cmd->SetGraphicsRootSignature(m_rs.Get());
    cmd->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    D3D12_VIEWPORT vpt{static_cast<float>(p.vpLeft), static_cast<float>(p.vpTop), static_cast<float>(p.vpW), static_cast<float>(p.vpH), 0.0f, 1.0f};
    D3D12_RECT sc{static_cast<LONG>(p.vpLeft), static_cast<LONG>(p.vpTop), static_cast<LONG>(p.vpLeft + p.vpW), static_cast<LONG>(p.vpTop + p.vpH)};
    cmd->RSSetViewports(1, &vpt);
    cmd->RSSetScissorRects(1, &sc);
    cmd->SetGraphicsRootConstantBufferView(0, va);
    cmd->SetGraphicsRootDescriptorTable(1, atlasSrv);
    cmd->SetGraphicsRootDescriptorTable(2, depthSrv.ptr ? depthSrv : atlasSrv);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

    if (lineCount)
    {
        D3D12_VERTEX_BUFFER_VIEW vb{va + kLineOffset, lineCount * static_cast<UINT>(sizeof(LineInstance)), sizeof(LineInstance)};
        cmd->SetPipelineState(m_psoLine.Get());
        cmd->IASetVertexBuffers(0, 1, &vb);
        cmd->DrawInstanced(4, lineCount, 0, 0);
    }
    if (iconCount)
    {
        D3D12_VERTEX_BUFFER_VIEW vb{va + kIconOffset, iconCount * static_cast<UINT>(sizeof(IconInstance)), sizeof(IconInstance)};
        cmd->SetPipelineState(m_psoIcon.Get());
        cmd->IASetVertexBuffers(0, 1, &vb);
        cmd->DrawInstanced(4, iconCount, 0, 0);
    }
}

} // namespace dx12e::editoricons
