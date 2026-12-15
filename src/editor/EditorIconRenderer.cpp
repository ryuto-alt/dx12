#include "editor/EditorIconRenderer.h"
#include "ecs/EditorFlags.h"   // [H] 非表示のエンティティのアイコンを出さない
#include "editor/EditorContext.h"
#include "editor/EditorTheme.h"
#include "graphics/GraphicsDevice.h"
#include "resource/ShaderCompiler.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/DecalComponent.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/Lights.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include <entt/entt.hpp>
#include "renderer/Mesh.h"   // 選択 AABB ワイヤでローカル境界を読む
#include "core/Logger.h"
#include "core/Assert.h"

using namespace DirectX;

namespace dx12e
{

// ========== Initialize ==========

void EditorIconRenderer::Initialize(GraphicsDevice& device,
                                    DXGI_FORMAT rtvFormat,
                                    DXGI_FORMAT dsvFormat,
                                    const std::wstring& shaderDir)
{
    auto* dev = device.GetDevice();

    // --- Root Signature (same as PhysicsDebugRenderer) ---
    {
        D3D12_ROOT_PARAMETER rootParam{};
        rootParam.ParameterType             = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        rootParam.Constants.ShaderRegister  = 0;
        rootParam.Constants.RegisterSpace   = 0;
        rootParam.Constants.Num32BitValues  = 16;
        rootParam.ShaderVisibility          = D3D12_SHADER_VISIBILITY_VERTEX;

        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters     = 1;
        desc.pParameters       = &rootParam;
        desc.NumStaticSamplers = 0;
        desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT
                   | D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS
                   | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS
                   | D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS
                   | D3D12_ROOT_SIGNATURE_FLAG_DENY_PIXEL_SHADER_ROOT_ACCESS;

        Microsoft::WRL::ComPtr<ID3DBlob> serialized;
        Microsoft::WRL::ComPtr<ID3DBlob> error;
        ThrowIfFailed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1,
                                                  &serialized, &error));
        ThrowIfFailed(dev->CreateRootSignature(0,
            serialized->GetBufferPointer(), serialized->GetBufferSize(),
            IID_PPV_ARGS(&m_rootSignature)));
    }

    // --- Dynamic Vertex Buffer (Upload Heap, kFrames 区画リング) ---
    {
        const UINT bufferSize = kFrames * kMaxVertices * sizeof(IconLineVertex);

        D3D12_HEAP_PROPERTIES heapProps{};
        heapProps.Type = D3D12_HEAP_TYPE_UPLOAD;

        D3D12_RESOURCE_DESC resDesc{};
        resDesc.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
        resDesc.Width              = bufferSize;
        resDesc.Height             = 1;
        resDesc.DepthOrArraySize   = 1;
        resDesc.MipLevels          = 1;
        resDesc.SampleDesc         = { 1, 0 };
        resDesc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        ThrowIfFailed(dev->CreateCommittedResource(
            &heapProps, D3D12_HEAP_FLAG_NONE,
            &resDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&m_vertexBuffer)));

        m_vbView.BufferLocation = m_vertexBuffer->GetGPUVirtualAddress();
        m_vbView.StrideInBytes  = sizeof(IconLineVertex);
        m_vbView.SizeInBytes    = bufferSize;
    }

    // --- Billboard Root Signature (b0: viewProj 16 + invScreen 2 + pad 2 = 20 DWORD) ---
    {
        D3D12_ROOT_PARAMETER rootParam{};
        rootParam.ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        rootParam.Constants.ShaderRegister = 0;
        rootParam.Constants.Num32BitValues = 20;
        rootParam.ShaderVisibility         = D3D12_SHADER_VISIBILITY_VERTEX;

        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 1;
        desc.pParameters   = &rootParam;
        desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT
                   | D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS
                   | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS
                   | D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS
                   | D3D12_ROOT_SIGNATURE_FLAG_DENY_PIXEL_SHADER_ROOT_ACCESS;

        Microsoft::WRL::ComPtr<ID3DBlob> serialized, error;
        ThrowIfFailed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error));
        ThrowIfFailed(dev->CreateRootSignature(0, serialized->GetBufferPointer(),
            serialized->GetBufferSize(), IID_PPV_ARGS(&m_billboardRootSig)));
    }

    // --- PSO (通常アイコン + ビルボード) ---
    m_shaderDir = shaderDir;
    m_rtvFormat = rtvFormat;
    m_dsvFormat = dsvFormat;
    RecreatePipelines(device);

    // --- Billboard Dynamic Vertex Buffer (kFrames 区画リング) ---
    {
        const UINT bufferSize = kFrames * kMaxVertices * sizeof(IconBillboardVertex);
        D3D12_HEAP_PROPERTIES heapProps{};
        heapProps.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC resDesc{};
        resDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        resDesc.Width            = bufferSize;
        resDesc.Height           = 1;
        resDesc.DepthOrArraySize = 1;
        resDesc.MipLevels        = 1;
        resDesc.SampleDesc       = { 1, 0 };
        resDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ThrowIfFailed(dev->CreateCommittedResource(
            &heapProps, D3D12_HEAP_FLAG_NONE, &resDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m_billboardVB)));
        m_billboardVBView.BufferLocation = m_billboardVB->GetGPUVirtualAddress();
        m_billboardVBView.StrideInBytes  = sizeof(IconBillboardVertex);
        m_billboardVBView.SizeInBytes    = bufferSize;
    }

    m_vertices.reserve(2048);
    m_billboardVerts.reserve(2048);
    m_initialized = true;
    Logger::Info("EditorIconRenderer initialized");
}

void EditorIconRenderer::RecreatePipelines(GraphicsDevice& device)
{
    auto* dev = device.GetDevice();

    // --- PSO (LineList, DepthTest OFF) ---
    {
        auto vsData = ShaderCompiler::LoadFromFile(m_shaderDir + L"DebugLine_VS.cso");
        auto psData = ShaderCompiler::LoadFromFile(m_shaderDir + L"DebugLine_PS.cso");

        D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR",    0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        };

        D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc{};
        psoDesc.pRootSignature = m_rootSignature.Get();
        psoDesc.VS = { vsData.GetData(), vsData.GetSize() };
        psoDesc.PS = { psData.GetData(), psData.GetSize() };
        psoDesc.InputLayout = { inputLayout, _countof(inputLayout) };
        psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;

        psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        psoDesc.RasterizerState.FrontCounterClockwise = FALSE;
        psoDesc.RasterizerState.DepthBias = 0;
        psoDesc.RasterizerState.DepthBiasClamp = 0.0f;
        psoDesc.RasterizerState.SlopeScaledDepthBias = 0.0f;
        psoDesc.RasterizerState.DepthClipEnable = TRUE;
        psoDesc.RasterizerState.MultisampleEnable = FALSE;
        psoDesc.RasterizerState.AntialiasedLineEnable = TRUE;

        psoDesc.BlendState.AlphaToCoverageEnable = FALSE;
        psoDesc.BlendState.IndependentBlendEnable = FALSE;
        psoDesc.BlendState.RenderTarget[0].BlendEnable = FALSE;
        psoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

        psoDesc.DepthStencilState.DepthEnable    = FALSE;
        psoDesc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        psoDesc.DepthStencilState.StencilEnable  = FALSE;
        psoDesc.SampleMask = UINT_MAX;
        psoDesc.NumRenderTargets = 1;
        psoDesc.RTVFormats[0] = m_rtvFormat;
        // ★DepthEnable=FALSE なので DSV は使わない。UNKNOWN にしておけば呼び出し側が
        //   DSV を張らずに済む（#16 でメイン深度がレンダー解像度に縮み、表示解像度の
        //   バックバッファと束ねられなくなったため）。ビルボード PSO は元から UNKNOWN。
        psoDesc.DSVFormat = DXGI_FORMAT_UNKNOWN;
        psoDesc.SampleDesc = { 1, 0 };

        ThrowIfFailed(dev->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(&m_pso)));
    }

    // --- Billboard PSO (LineList, Depth OFF) ---
    {
        auto vsData = ShaderCompiler::LoadFromFile(m_shaderDir + L"IconBillboard_VS.cso");
        auto psData = ShaderCompiler::LoadFromFile(m_shaderDir + L"IconBillboard_PS.cso");

        D3D12_INPUT_ELEMENT_DESC layout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR",    0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 20, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        };

        D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc{};
        psoDesc.pRootSignature = m_billboardRootSig.Get();
        psoDesc.VS = { vsData.GetData(), vsData.GetSize() };
        psoDesc.PS = { psData.GetData(), psData.GetSize() };
        psoDesc.InputLayout = { layout, _countof(layout) };
        psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
        psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        psoDesc.RasterizerState.DepthClipEnable = TRUE;
        psoDesc.RasterizerState.AntialiasedLineEnable = TRUE;
        psoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        psoDesc.DepthStencilState.DepthEnable    = FALSE;
        psoDesc.DepthStencilState.StencilEnable  = FALSE;
        psoDesc.SampleMask = UINT_MAX;
        psoDesc.NumRenderTargets = 1;
        psoDesc.RTVFormats[0] = m_rtvFormat;
        psoDesc.DSVFormat = DXGI_FORMAT_UNKNOWN;
        psoDesc.SampleDesc = { 1, 0 };
        ThrowIfFailed(dev->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(&m_billboardPSO)));
    }
}

// ========== Frame ==========

void EditorIconRenderer::BeginFrame()
{
    m_vertices.clear();
    m_billboardVerts.clear();
    m_frustumCount = 0;
    m_cameraIconCount = 0;
}

// ========== Primitives ==========

void EditorIconRenderer::AddLine(XMFLOAT3 a, XMFLOAT3 b, XMFLOAT3 color)
{
    if (m_vertices.size() + 2 > kMaxVertices) return;
    m_vertices.push_back({ a, color });
    m_vertices.push_back({ b, color });
}

void EditorIconRenderer::AddBillboardLine(const XMFLOAT3& center,
                                          XMFLOAT2 a, XMFLOAT2 b,
                                          const XMFLOAT3& color)
{
    if (m_billboardVerts.size() + 2 > kMaxVertices) return;
    // DPI: a/b は論理 px のオフセット。アイコンの画面上の大きさを表示倍率に比例させる（100% で恒等）
    const f32 s = theme::Scale();
    m_billboardVerts.push_back({ center, { a.x * s, a.y * s }, color });
    m_billboardVerts.push_back({ center, { b.x * s, b.y * s }, color });
}

// ========== 常時表示アイコン ==========

void EditorIconRenderer::AddCameraIcon(const XMFLOAT3& pos,
                                       const XMFLOAT4& quat,
                                       const XMFLOAT3& color)
{
    // カメラの向き（quat）に追従する 3D カメラアイコン。
    // ローカル軸: x=Right, y=Up, z=Forward。レンズは +Forward に伸びる。
    // → カメラが斜め下を向けばアイコンも斜め下を向く。
    XMMATRIX rot = XMMatrixRotationQuaternion(XMLoadFloat4(&quat));
    XMVECTOR R = rot.r[0];
    XMVECTOR U = rot.r[1];
    XMVECTOR F = rot.r[2];
    XMVECTOR P = XMLoadFloat3(&pos);

    // ローカル座標(r,u,f)をワールド点へ
    auto W = [&](f32 r, f32 u, f32 f) {
        XMFLOAT3 o;
        XMStoreFloat3(&o, P + R * r + U * u + F * f);
        return o;
    };
    auto box = [&](const XMFLOAT3 v[8], const int e[12][2], int n) {
        for (int i = 0; i < n; ++i) AddLine(v[e[i][0]], v[e[i][1]], color);
    };

    // 本体ボックス（背面 f=-0.30 〜 前面 f=0）
    const f32 bw = 0.18f, bh = 0.13f, bBack = -0.30f, bFront = 0.0f;
    const XMFLOAT3 body[8] = {
        W(-bw, -bh, bBack), W(bw, -bh, bBack), W(bw, bh, bBack), W(-bw, bh, bBack),     // 背面 0-3
        W(-bw, -bh, bFront), W(bw, -bh, bFront), W(bw, bh, bFront), W(-bw, bh, bFront), // 前面 4-7
    };
    const int bodyEdges[12][2] = {
        {0,1},{1,2},{2,3},{3,0}, {4,5},{5,6},{6,7},{7,4}, {0,4},{1,5},{2,6},{3,7},
    };
    box(body, bodyEdges, 12);

    // レンズ（前面から +Forward へ広がる台形錐）
    const f32 ln0 = 0.08f, ln1 = 0.12f, lf1 = 0.26f;
    const XMFLOAT3 lens[8] = {
        W(-ln0, -ln0, bFront), W(ln0, -ln0, bFront), W(ln0, ln0, bFront), W(-ln0, ln0, bFront), // 根元 0-3
        W(-ln1, -ln1, lf1),    W(ln1, -ln1, lf1),    W(ln1, ln1, lf1),    W(-ln1, ln1, lf1),    // 先端 4-7
    };
    const int lensEdges[8][2] = {
        {4,5},{5,6},{6,7},{7,4}, {0,4},{1,5},{2,6},{3,7}, // 先端の四角 + 側面4本（根元は本体前面と重複なので省略）
    };
    box(lens, lensEdges, 8);
}

void EditorIconRenderer::AddDirLightIcon(const XMFLOAT3& pos,
                                         const XMFLOAT3& color)
{
    // 太陽マーク（ビルボード）: 中心円 + 放射線8本。どの角度からも常に見える。
    const f32 r = 8.0f;        // 中心円(px)
    const f32 rayIn = 12.0f;
    const f32 rayOut = 18.0f;

    const u32 seg = 16;
    const float step = XM_2PI / static_cast<float>(seg);
    for (u32 i = 0; i < seg; ++i)
    {
        float a0 = step * static_cast<float>(i);
        float a1 = step * static_cast<float>(i + 1);
        AddBillboardLine(pos, { cosf(a0) * r, sinf(a0) * r },
                              { cosf(a1) * r, sinf(a1) * r }, color);
    }
    for (int i = 0; i < 8; ++i)
    {
        float a = XM_2PI * static_cast<float>(i) / 8.0f;
        float cx = cosf(a), sy = sinf(a);
        AddBillboardLine(pos, { cx * rayIn, sy * rayIn },
                              { cx * rayOut, sy * rayOut }, color);
    }
}

void EditorIconRenderer::AddPointLightIcon(const XMFLOAT3& pos,
                                           const XMFLOAT3& color)
{
    // 電球マーク（ビルボード）: 円 + 下のソケット線。
    const f32 r = 8.0f;
    const u32 seg = 14;
    const float step = XM_2PI / static_cast<float>(seg);
    for (u32 i = 0; i < seg; ++i)
    {
        float a0 = step * static_cast<float>(i);
        float a1 = step * static_cast<float>(i + 1);
        AddBillboardLine(pos, { cosf(a0) * r, sinf(a0) * r - 3.0f },
                              { cosf(a1) * r, sinf(a1) * r - 3.0f }, color);
    }
    // ソケット
    AddBillboardLine(pos, {-4.0f, -11.0f}, { 4.0f, -11.0f}, color);
    AddBillboardLine(pos, {-3.0f, -14.0f}, { 3.0f, -14.0f}, color);
}

// ========== 選択時のみ表示 ==========

void EditorIconRenderer::AddCameraFrustum(const XMFLOAT3& pos,
                                          const XMFLOAT4& quat,
                                          f32 fovDegrees, f32 /*nearClip*/, f32 farClip,
                                          const XMFLOAT3& color,
                                          bool ortho, f32 orthoSize)
{
    // エディタ表示用の near/far（実際の値だと大きすぎるのでクランプ）
    const f32 nearDraw = 0.3f;
    const f32 farDraw  = (std::min)(farClip, 6.0f);
    const f32 aspect   = 16.0f / 9.0f;

    // 透視: near/far で台形に広がる。正射: near/far 同サイズ＝箱（2D カメラと一目で分かる）。
    f32 halfH_n, halfW_n, halfH_f, halfW_f;
    if (ortho)
    {
        const f32 hh = orthoSize;            // 縦の半分（CameraComponent.orthoSize 相当）
        const f32 hw = orthoSize * aspect;
        halfH_n = halfH_f = hh;
        halfW_n = halfW_f = hw;
    }
    else
    {
        const f32 t = tanf(XMConvertToRadians(fovDegrees) * 0.5f);
        halfH_n = t * nearDraw; halfW_n = halfH_n * aspect;
        halfH_f = t * farDraw;  halfW_f = halfH_f * aspect;
    }

    // カメラの座標系を quaternion から構築
    XMMATRIX rot = XMMatrixRotationQuaternion(XMLoadFloat4(&quat));
    XMVECTOR R = rot.r[0];  // right
    XMVECTOR U = rot.r[1];  // up
    XMVECTOR F = rot.r[2];  // forward
    XMVECTOR P = XMLoadFloat3(&pos);

    // 近面 4頂点
    XMFLOAT3 nTL, nTR, nBL, nBR;
    XMStoreFloat3(&nTL, P + F * nearDraw + U * halfH_n - R * halfW_n);
    XMStoreFloat3(&nTR, P + F * nearDraw + U * halfH_n + R * halfW_n);
    XMStoreFloat3(&nBL, P + F * nearDraw - U * halfH_n - R * halfW_n);
    XMStoreFloat3(&nBR, P + F * nearDraw - U * halfH_n + R * halfW_n);

    // 遠面 4頂点
    XMFLOAT3 fTL, fTR, fBL, fBR;
    XMStoreFloat3(&fTL, P + F * farDraw + U * halfH_f - R * halfW_f);
    XMStoreFloat3(&fTR, P + F * farDraw + U * halfH_f + R * halfW_f);
    XMStoreFloat3(&fBL, P + F * farDraw - U * halfH_f - R * halfW_f);
    XMStoreFloat3(&fBR, P + F * farDraw - U * halfH_f + R * halfW_f);

    // 近面 4辺
    AddLine(nTL, nTR, color);
    AddLine(nTR, nBR, color);
    AddLine(nBR, nBL, color);
    AddLine(nBL, nTL, color);

    // 遠面 4辺
    AddLine(fTL, fTR, color);
    AddLine(fTR, fBR, color);
    AddLine(fBR, fBL, color);
    AddLine(fBL, fTL, color);

    // 接続 4本
    AddLine(nTL, fTL, color);
    AddLine(nTR, fTR, color);
    AddLine(nBR, fBR, color);
    AddLine(nBL, fBL, color);
}

void EditorIconRenderer::AddDirectionalArrow(const XMFLOAT3& origin,
                                             const XMFLOAT3& direction,
                                             f32 length,
                                             const XMFLOAT3& color)
{
    XMVECTOR dir = XMVector3Normalize(XMLoadFloat3(&direction));
    XMVECTOR O = XMLoadFloat3(&origin);
    XMVECTOR tip = O + dir * length;

    // シャフト
    XMFLOAT3 tipF;
    XMStoreFloat3(&tipF, tip);
    AddLine(origin, tipF, color);

    // 矢頭の垂直ベクトル計算（Gram-Schmidt安定化）
    XMVECTOR worldUp = XMVectorSet(0, 1, 0, 0);
    if (fabsf(XMVectorGetX(XMVector3Dot(dir, worldUp))) > 0.99f)
        worldUp = XMVectorSet(1, 0, 0, 0);

    XMVECTOR perp1 = XMVector3Normalize(XMVector3Cross(dir, worldUp));
    XMVECTOR perp2 = XMVector3Cross(dir, perp1);

    const f32 headLen = 0.4f;
    const f32 headR   = 0.15f;
    XMVECTOR base = tip - dir * headLen;

    // 矢頭 4本
    XMFLOAT3 h1, h2, h3, h4;
    XMStoreFloat3(&h1, base + perp1 * headR);
    XMStoreFloat3(&h2, base - perp1 * headR);
    XMStoreFloat3(&h3, base + perp2 * headR);
    XMStoreFloat3(&h4, base - perp2 * headR);
    AddLine(tipF, h1, color);
    AddLine(tipF, h2, color);
    AddLine(tipF, h3, color);
    AddLine(tipF, h4, color);

    // 3本の追加矢印（太陽光の放射線イメージ）
    for (int i = 0; i < 3; ++i)
    {
        f32 offset = static_cast<f32>(i - 1) * 0.6f;
        XMVECTOR rayOrigin = O + perp1 * offset;
        XMFLOAT3 ro, rt;
        XMStoreFloat3(&ro, rayOrigin);
        XMStoreFloat3(&rt, rayOrigin + dir * (length * 0.6f));
        AddLine(ro, rt, color);
    }
}

void EditorIconRenderer::AddPointLightSphere(const XMFLOAT3& center,
                                             f32 radius, u32 segments,
                                             const XMFLOAT3& color)
{
    const float step = XM_2PI / static_cast<float>(segments);

    for (u32 i = 0; i < segments; ++i)
    {
        float a0 = step * static_cast<float>(i);
        float a1 = step * static_cast<float>(i + 1);
        float c0 = cosf(a0), s0 = sinf(a0);
        float c1 = cosf(a1), s1 = sinf(a1);

        // XZ circle
        AddLine({ center.x + c0 * radius, center.y, center.z + s0 * radius },
                { center.x + c1 * radius, center.y, center.z + s1 * radius }, color);
        // XY circle
        AddLine({ center.x + c0 * radius, center.y + s0 * radius, center.z },
                { center.x + c1 * radius, center.y + s1 * radius, center.z }, color);
        // YZ circle
        AddLine({ center.x, center.y + c0 * radius, center.z + s0 * radius },
                { center.x, center.y + c1 * radius, center.z + s1 * radius }, color);
    }

    // 中心から4方向の小さな十字（光源マーク）
    const f32 crossSize = 0.3f;
    AddLine({ center.x - crossSize, center.y, center.z },
            { center.x + crossSize, center.y, center.z }, color);
    AddLine({ center.x, center.y - crossSize, center.z },
            { center.x, center.y + crossSize, center.z }, color);
    AddLine({ center.x, center.y, center.z - crossSize },
            { center.x, center.y, center.z + crossSize }, color);
}

// ========== Collect ==========

void EditorIconRenderer::CollectFromRegistry(entt::registry& registry,
                                             const EditorContext& ctx,
                                             entt::entity viewThroughCamera)
{
    const XMFLOAT3 colorDefault  = { 0.8f, 0.8f, 0.8f };
    const XMFLOAT3 colorSelected  = { 1.0f, 0.9f, 0.0f };
    const XMFLOAT3 colorDirLight  = { 1.0f, 0.9f, 0.2f };
    const XMFLOAT3 colorPointLight = { 1.0f, 0.6f, 0.1f };
    const XMFLOAT3 colorSpotLight = { 0.5f, 0.85f, 1.0f };
    const XMFLOAT3 colorCamActive = { 0.2f, 0.8f, 1.0f };
    // [H] 非表示のエンティティはアイコン / 補助線も出さない（Play 中は無視。何も立っていなければ判定ごと省く）
    const bool hideActive = !ctx.isPlaying && eflags::AnyOf<EditorHidden>(registry);

    // --- Camera ---
    {
        auto view = registry.view<const Transform, const CameraComponent>();
        for (auto [entity, tf, cam] : view.each())
        {
            if (hideActive && eflags::IsHidden(registry, entity)) continue;   // [H] エディタ専用の非表示（アイコンも隠す）
            bool selected = ctx.IsSelected(entity);
            XMFLOAT3 iconColor = cam.isActive ? colorCamActive : colorDefault;

            // Euler → quaternion
            XMFLOAT4 quat;
            if (tf.useQuaternion)
            {
                quat = tf.quaternion;
            }
            else
            {
                XMVECTOR q = XMQuaternionRotationRollPitchYaw(
                    XMConvertToRadians(tf.rotation.x),
                    XMConvertToRadians(tf.rotation.y),
                    XMConvertToRadians(tf.rotation.z));
                XMStoreFloat4(&quat, q);
            }

            // 常時: カメラの向きに追従する 3D カメラアイコン（斜め下を向けばアイコンも斜め下）
            // ★いま描画に使っているカメラ自身のアイコンも描かない（その視点からは自分の本体・レンズの線が壁のように見える）
            if (entity != viewThroughCamera)
            {
                ++m_cameraIconCount;
                AddCameraIcon(tf.position, quat, selected ? colorSelected : iconColor);
            }

            // フラスタム線画（3D）。正射は箱、透視は台形。
            //  ・選択時          : farClip までそのまま（画角の確認用）
            //  ・一時停止(F1)中  : アクティブカメラを選択しなくても常に出す。ただし
            //    ★短く切る。farClip は 400m 等になりがちで、そのまま描くと線が画面全体を
            //      覆って「どっちを向いているか」がかえって読めなくなる。
            const bool pausedActive = ctx.paused && cam.isActive && !selected;
            // ★いま描画に使っているカメラ自身の枠は描かない（その視点から自分の枠を見ると画面いっぱいのトンネルになる）
            if ((selected || pausedActive) && entity != viewThroughCamera)
            {
                ++m_frustumCount;
                const f32 farVis = pausedActive ? (cam.farClip < 6.0f ? cam.farClip : 6.0f)
                                                : cam.farClip;
                AddCameraFrustum(tf.position, quat, cam.fovDegrees, cam.nearClip, farVis,
                                 selected ? colorSelected : colorCamActive,
                                 cam.projection == CameraProjection::Orthographic, cam.orthoSize);
            }
        }
    }

    // --- DirectionalLight ---
    {
        auto view = registry.view<const Transform, const DirectionalLight>();
        for (auto [entity, tf, dl] : view.each())
        {
            if (hideActive && eflags::IsHidden(registry, entity)) continue;   // [H] エディタ専用の非表示（アイコンも隠す）
            bool selected = ctx.IsSelected(entity);

            // 常時: 太陽アイコン
            AddDirLightIcon(tf.position, selected ? colorSelected : colorDirLight);

            // 選択時のみ: 方向矢印 + 放射線
            if (selected)
                AddDirectionalArrow(tf.position, dl.direction, 2.0f, colorSelected);
        }
    }

    // --- PointLight ---
    {
        auto view = registry.view<const Transform, const PointLight>();
        for (auto [entity, tf, pl] : view.each())
        {
            if (hideActive && eflags::IsHidden(registry, entity)) continue;   // [H] エディタ専用の非表示（アイコンも隠す）
            bool selected = ctx.IsSelected(entity);

            // 常時: ダイヤモンド十字アイコン
            AddPointLightIcon(tf.position, selected ? colorSelected : colorPointLight);

            // 選択時のみ: range 球体ワイヤーフレーム
            if (selected)
            {
                f32 radius = (std::min)(pl.range, 20.0f);
                AddPointLightSphere(tf.position, radius, 16, colorSelected);
            }
        }
    }

    // --- SpotLight ---
    {
        auto view = registry.view<const Transform, const SpotLight>();
        for (auto [entity, tf, sl] : view.each())
        {
            if (hideActive && eflags::IsHidden(registry, entity)) continue;   // [H] エディタ専用の非表示（アイコンも隠す）
            bool selected = ctx.IsSelected(entity);

            // 常時: アイコン
            AddPointLightIcon(tf.position, selected ? colorSelected : colorSpotLight);

            // 選択時のみ: コーン軸方向の矢印（照らす向きを可視化）
            if (selected)
            {
                f32 len = (std::min)(sl.range, 20.0f);
                AddDirectionalArrow(tf.position, sl.direction, len,
                                    selected ? colorSelected : colorSpotLight);
            }
        }
    }

    // --- ParticleEmitter（配置エフェクト）---
    {
        const XMFLOAT3 colorEmitter = { 1.0f, 0.55f, 0.15f };
        auto view = registry.view<const Transform, const ParticleEmitter>();
        for (auto [entity, tf, pe] : view.each())
        {
            if (hideActive && eflags::IsHidden(registry, entity)) continue;   // [H] エディタ専用の非表示（アイコンも隠す）
            bool selected = ctx.IsSelected(entity);
            AddPointLightIcon(tf.position, selected ? colorSelected : colorEmitter);
        }
    }

    // --- Trigger（イベント範囲）: アイコン + 選択時に範囲ワイヤーフレーム ---
    {
        const XMFLOAT3 colorTrigger = { 0.3f, 1.0f, 0.55f };
        auto view = registry.view<const Transform, const Trigger>();
        for (auto [entity, tf, tr] : view.each())
        {
            if (hideActive && eflags::IsHidden(registry, entity)) continue;   // [H] エディタ専用の非表示（アイコンも隠す）
            bool selected = ctx.IsSelected(entity);
            XMFLOAT3 col = selected ? colorSelected : colorTrigger;
            XMFLOAT3 c = { tf.position.x + tr.offset.x,
                           tf.position.y + tr.offset.y,
                           tf.position.z + tr.offset.z };
            AddPointLightIcon(c, col);

            if (tr.shape == static_cast<int>(TriggerShape::Sphere))
            {
                f32 sc = (std::max)((std::max)(tf.scale.x, tf.scale.y), tf.scale.z);
                AddPointLightSphere(c, tr.radius * sc, 16, col);
            }
            else
            {
                f32 hx = tr.halfExtents.x * tf.scale.x;
                f32 hy = tr.halfExtents.y * tf.scale.y;
                f32 hz = tr.halfExtents.z * tf.scale.z;
                XMFLOAT3 p[8] = {
                    { c.x-hx, c.y-hy, c.z-hz }, { c.x+hx, c.y-hy, c.z-hz },
                    { c.x+hx, c.y-hy, c.z+hz }, { c.x-hx, c.y-hy, c.z+hz },
                    { c.x-hx, c.y+hy, c.z-hz }, { c.x+hx, c.y+hy, c.z-hz },
                    { c.x+hx, c.y+hy, c.z+hz }, { c.x-hx, c.y+hy, c.z+hz },
                };
                const int edges[12][2] = {
                    {0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},{0,4},{1,5},{2,6},{3,7}
                };
                for (const auto& ed : edges) AddLine(p[ed[0]], p[ed[1]], col);
            }
        }
    }

    // --- Decal（投影デカール）: 投影ボックスの OBB ワイヤーフレーム + 投影方向の矢印 ---
    // これが無いと「どこにデカールがあるか」が全く見えない（テクスチャが貼れるまでは特に）。
    // ★Trigger と違い回転を反映する必要があるので、単位立方体の 8 頂点をワールド行列で変換する。
    {
        const XMFLOAT3 colorDecal = { 1.0f, 0.45f, 0.85f };
        auto view = registry.view<const Transform, const DecalComponent>();
        for (auto [entity, tf, dc] : view.each())
        {
            if (hideActive && eflags::IsHidden(registry, entity)) continue;   // [H] エディタ専用の非表示（アイコンも隠す）
            (void)dc;
            bool selected = ctx.IsSelected(entity);
            XMFLOAT3 col = selected ? colorSelected : colorDecal;

            XMMATRIX world = tf.GetWorldMatrix();
            XMFLOAT3 p[8];
            for (int i = 0; i < 8; ++i)
            {
                XMVECTOR v = XMVectorSet((i & 1) ? 0.5f : -0.5f,
                                         (i & 2) ? 0.5f : -0.5f,
                                         (i & 4) ? 0.5f : -0.5f, 1.0f);
                XMStoreFloat3(&p[i], XMVector3TransformCoord(v, world));
            }
            const int edges[12][2] = {
                {0,1},{1,3},{3,2},{2,0},{4,5},{5,7},{7,6},{6,4},{0,4},{1,5},{2,6},{3,7}
            };
            for (const auto& ed : edges) AddLine(p[ed[0]], p[ed[1]], col);

            // 投影軸（ローカル -Y 方向へ投影する）。上面の中心から下向きの矢印を出す。
            XMFLOAT3 top{}, dirDown{};
            XMStoreFloat3(&top, XMVector3TransformCoord(XMVectorSet(0.0f, 0.5f, 0.0f, 1.0f), world));
            XMStoreFloat3(&dirDown,
                XMVector3Normalize(XMVector3TransformNormal(XMVectorSet(0.0f, -1.0f, 0.0f, 0.0f), world)));
            const f32 len = (std::max)(tf.scale.y, 0.01f) * 0.6f;
            AddDirectionalArrow(top, dirDown, len, col);

            AddPointLightIcon(top, col);
        }
    }

    // --- 選択中メッシュのワールド AABB ワイヤ ---
    //
    // ★ライト / カメラ / デカールには選択色が付くのに、**メッシュだけ何も出なかった**。
    //   ギズモは原点に立つだけなので「どの物を掴んでいるか」が分からず、
    //   同じ形が並ぶ場所（壁 200 枚、街の箱）では選択が実質見えない。
    //   とくに精密ピッキングの**循環選択**（同じ場所を連打して手前→奥へ 1 段ずつ）は、
    //   今どの層にいるかが見えないと機能として成立しない。
    //   Unity / Unreal が例外なく持っている輪郭表示の最小版として、既存の線描画へ相乗りする
    //   （新しいパスも PSO もルートシグネチャも増やさない）。
    // ★輪郭（SelectionOutline。エディタ専用の後処理）に置き換えたので既定 OFF。帯 > 表示 > バウンディングボックスで戻せる。
    if (ctx.vpPrefs.showBounds)
    {
        // プライマリ（最後に掴んだもの）だけ明るくして、複数選択の中でも区別できるようにする。
        const XMFLOAT3 colPrimary = { 1.0f, 0.62f, 0.0f };
        const XMFLOAT3 colOther   = { 0.62f, 0.40f, 0.05f };
        // 「全選択」した時に線が数万本になるのを避ける。輪郭は数が多いと意味を失うので上限で足りる。
        constexpr size_t kMaxOutlines = 256;

        size_t drawn = 0;
        for (entt::entity e : ctx.selectedEntities)
        {
            if (drawn >= kMaxOutlines) break;
            if (!registry.valid(e)) continue;
            const auto* mr = registry.try_get<MeshRenderer>(e);
            if (!mr || mr->meshes.empty()) continue;

            const XMMATRIX world = ComputeWorldMatrix(registry, e);

            // 全サブメッシュのローカル AABB をワールドへ移して包む。
            // ★ノードアニメ持ちは meshNodeTransforms がサブメッシュごとの追加変換を持つので、
            //   描画側（BuildDrawList）と同じ合成順 nodeMat * world で掛ける。ずれると枠だけ浮く。
            XMVECTOR mn = XMVectorReplicate( 1e30f);
            XMVECTOR mx = XMVectorReplicate(-1e30f);
            bool any = false;
            for (size_t mi = 0; mi < mr->meshes.size(); ++mi)
            {
                const Mesh* mesh = mr->meshes[mi];
                if (!mesh) continue;
                XMMATRIX mw = world;
                if (mi < mr->meshNodeTransforms.size())
                    mw = XMLoadFloat4x4(&mr->meshNodeTransforms[mi]) * world;

                const XMFLOAT3 lmn = mesh->GetAABBMin(), lmx = mesh->GetAABBMax();
                for (int i = 0; i < 8; ++i)
                {
                    const XMVECTOR c = XMVectorSet((i & 1) ? lmx.x : lmn.x,
                                                   (i & 2) ? lmx.y : lmn.y,
                                                   (i & 4) ? lmx.z : lmn.z, 1.0f);
                    const XMVECTOR w = XMVector3TransformCoord(c, mw);
                    mn = XMVectorMin(mn, w);
                    mx = XMVectorMax(mx, w);
                    any = true;
                }
            }
            if (!any) continue;

            // 面とぴったり一致すると線が Z ファイトで点線になるので、対角の 0.6% だけ膨らませる。
            const XMVECTOR diag = XMVectorSubtract(mx, mn);
            const f32 pad = (std::max)(0.001f, XMVectorGetX(XMVector3Length(diag)) * 0.006f);
            const XMVECTOR pv = XMVectorReplicate(pad);
            mn = XMVectorSubtract(mn, pv);
            mx = XMVectorAdd(mx, pv);

            XMFLOAT3 a{}, b{};
            XMStoreFloat3(&a, mn);
            XMStoreFloat3(&b, mx);
            const XMFLOAT3 p[8] = {
                {a.x, a.y, a.z}, {b.x, a.y, a.z}, {a.x, b.y, a.z}, {b.x, b.y, a.z},
                {a.x, a.y, b.z}, {b.x, a.y, b.z}, {a.x, b.y, b.z}, {b.x, b.y, b.z},
            };
            const int edges[12][2] = {
                {0,1},{1,3},{3,2},{2,0},{4,5},{5,7},{7,6},{6,4},{0,4},{1,5},{2,6},{3,7}
            };
            const XMFLOAT3 col = (e == ctx.selectedEntity) ? colPrimary : colOther;
            for (const auto& ed : edges) AddLine(p[ed[0]], p[ed[1]], col);
            ++drawn;
        }
    }
}

// ========== Render ==========

void EditorIconRenderer::Render(ID3D12GraphicsCommandList* cmdList,
                                const XMFLOAT4X4& viewProj,
                                u32 screenW, u32 screenH)
{
    if (!m_initialized) return;

    // フレーム多重化: 前フレームが in-flight で読んでいる区画を上書きしないよう巡回
    m_frameIdx = (m_frameIdx + 1) % kFrames;

    // --- 3D 選択補助線（フラスタム/範囲球/矢印）---
    if (!m_vertices.empty())
    {
        u32 vertexCount = static_cast<u32>(m_vertices.size());
        if (vertexCount > kMaxVertices) vertexCount = kMaxVertices;

        const UINT regionBytes  = kMaxVertices * sizeof(IconLineVertex);
        const UINT regionOffset = m_frameIdx * regionBytes;

        void* mapped = nullptr;
        D3D12_RANGE readRange = { 0, 0 };
        ThrowIfFailed(m_vertexBuffer->Map(0, &readRange, &mapped));
        memcpy(static_cast<u8*>(mapped) + regionOffset, m_vertices.data(),
               vertexCount * sizeof(IconLineVertex));
        m_vertexBuffer->Unmap(0, nullptr);

        m_vbView.BufferLocation = m_vertexBuffer->GetGPUVirtualAddress() + regionOffset;
        m_vbView.SizeInBytes    = regionBytes;

        cmdList->SetPipelineState(m_pso.Get());
        cmdList->SetGraphicsRootSignature(m_rootSignature.Get());
        cmdList->SetGraphicsRoot32BitConstants(0, 16, &viewProj, 0);
        cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_LINELIST);
        cmdList->IASetVertexBuffers(0, 1, &m_vbView);
        cmdList->DrawInstanced(vertexCount, 1, 0, 0);
    }

    // --- ビルボードアイコン（常にカメラを向く・一定サイズ）---
    if (!m_billboardVerts.empty())
    {
        u32 vertexCount = static_cast<u32>(m_billboardVerts.size());
        if (vertexCount > kMaxVertices) vertexCount = kMaxVertices;

        const UINT regionBytes  = kMaxVertices * sizeof(IconBillboardVertex);
        const UINT regionOffset = m_frameIdx * regionBytes;

        void* mapped = nullptr;
        D3D12_RANGE readRange = { 0, 0 };
        ThrowIfFailed(m_billboardVB->Map(0, &readRange, &mapped));
        memcpy(static_cast<u8*>(mapped) + regionOffset, m_billboardVerts.data(),
               vertexCount * sizeof(IconBillboardVertex));
        m_billboardVB->Unmap(0, nullptr);

        m_billboardVBView.BufferLocation = m_billboardVB->GetGPUVirtualAddress() + regionOffset;
        m_billboardVBView.SizeInBytes    = regionBytes;

        struct IconCB {
            XMFLOAT4X4 viewProj;
            float invScreen[2];
            float pad[2];
        } cb{};
        cb.viewProj = viewProj;
        cb.invScreen[0] = (screenW > 0) ? 1.0f / static_cast<float>(screenW) : 0.0f;
        cb.invScreen[1] = (screenH > 0) ? 1.0f / static_cast<float>(screenH) : 0.0f;

        cmdList->SetPipelineState(m_billboardPSO.Get());
        cmdList->SetGraphicsRootSignature(m_billboardRootSig.Get());
        cmdList->SetGraphicsRoot32BitConstants(0, 20, &cb, 0);
        cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_LINELIST);
        cmdList->IASetVertexBuffers(0, 1, &m_billboardVBView);
        cmdList->DrawInstanced(vertexCount, 1, 0, 0);
    }
}

} // namespace dx12e
