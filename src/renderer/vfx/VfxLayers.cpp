#include "renderer/vfx/VfxLayers.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <stdexcept>

#include "core/Logger.h"
#include "core/PathResolver.h"
#include "graphics/DeferredRelease.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/GpuMarker.h"
#include "graphics/GpuTimer.h"
#include "renderer/FrameConstants.h"
#include "renderer/ViewDesc.h"
#include "renderer/vfx/VfxNoise.h"
#include "renderer/vfx/VfxRuntime.h"
#include "resource/ShaderCompiler.h"

using Microsoft::WRL::ComPtr;

namespace dx12e::vfx
{

// shaders/vfx/fx/FxCommon.hlsli の FxLayerCB と一致させること
struct FxLayerCB
{
    DirectX::XMFLOAT4X4 viewProj, world, invWorld;   // 転置済み
    float camPos[4], camRight[4], camUp[4], camFwd[4];
    float time[4], look[4];
    float colA[4], colB[4], colC[4];
    float p[8][4];
    float depthP[4], screen[4], sunDir[4], sunCol[4], amb[4];
    u32   grid[4], srv[4];
    float ownPos[2][4], ownCol[2][4];
    float volA[2][4], volB[2][4];   // 焼いた立体の今のコマの組（a = 前、b = 次）。[0] = 箱の lo + 割合 / 動きの長さ、[1] = 箱の hi + コマの番号
    u32   volTiles[4], volRes[4], volSrv[4];
    float volScale[4];
    float quality[4];               // 時間をかけて描く撮影: 歩幅の倍率, 歩数の倍率, 歩き出しのずらし, 0
    float vlLo[4], vlHi[4];         // 光の格子の箱（ローカル m）。lo.w = 遮りの濃さ 1/m, hi.w = 床に落とす影の強さ
    float vlKey[4], vlMap[4];       // 主な光の来る方（ローカル）と種類 / 濃さと火の読み替え
    u32   vlSrv[4];                 // x = 光の格子, y = 噴くのをやめる時刻（秒、float）, z = 年齢 1.0 が表す秒（float。0 = 使わない）
    float volSize[4];               // 時間の方へならした箱の幅 x y z と、上の端 y
    float ownPos2[2][4], ownCol2[2][4];   // 自分の lights の 3 つ目と 4 つ目（レイヤーの ownLights が 3 以上のときだけ）
    float arPos[2][4], arCol[2][4], arDir[2][4], arRest[4];   // まわりの灯り（LayerRenderer::Around）
    u32   arSrv[4];                 // x = まわりの灯りの格子, y = 1 なら灯りがある
};
static_assert(sizeof(FxLayerCB) == 1072, "FxLayerCB は FxCommon.hlsli と一致");

namespace
{
constexpr u32 kNone = 0xFFFFFFFFu;
constexpr u32 kCbStride = (sizeof(FxLayerCB) + 255u) & ~255u;
constexpr const char* kShadowShader = "SmokeShadow";
constexpr const char* kBricks = "#2";   // PSO の名前の終わり。.uvol 版 2 用
constexpr u32 kCbPerRing = 512;   // 主ビューの更新 1 回ぶん（全ビューの合計）の描画の上限
// 副ビューが同じフレームの主ビューの更新より前に描くと、1 つ前の枠へ書き足す。その枠が使い回されるまでに 3 フレームを保証するため 4 本
constexpr u32 kCbRings = 4;
constexpr DXGI_FORMAT kSceneColorFmt = DXGI_FORMAT_R16G16B16A16_FLOAT;

void Barrier(ID3D12GraphicsCommandList* cmd, ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from; b.Transition.StateAfter = to;
    cmd->ResourceBarrier(1, &b);
}

bool CreateUpload(ID3D12Device* dev, u64 size, ComPtr<ID3D12Resource>& out)
{
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.SampleDesc = {1, 0};
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&out)));
}

void FillVolume(FxLayerCB& cb, const VolumeGpu& g, float t)
{
    const VolumeInfo& v = g.info;
    VolumePick p = PickVolumeFrames(v.table, VolumeTime(v, t));
    SmoothVolumeSize(v.table, VolumeTime(v, t), cb.volSize);
    if (v.version == 2)
    {
        // 要るコマが枠に無いとき（映像用の大きな素材をふつうに再生した、時刻の違う物を枠より多く並べた）は、片方で止めるか、一番近いコマで代える
        int sa = g.SlotOf(p.a), sb = g.SlotOf(p.b);
        if (sa < 0 && sb < 0)
        {
            int best = -1;
            for (size_t s = 0; s < g.slotFrame.size(); ++s)
                if (g.slotFrame[s] >= 0 && (best < 0 || std::abs(g.slotFrame[s] - int(p.a)) < std::abs(g.slotFrame[best] - int(p.a)))) best = static_cast<int>(s);
            if (best < 0) return;   // まだ 1 コマも無い = volume なしと同じ（描かない）
            sa = sb = best; p.a = p.b = static_cast<u32>(g.slotFrame[best]); p.f = 0.0f;
        }
        else if (sa < 0) { sa = sb; p.a = p.b; p.f = 0.0f; }
        else if (sb < 0) { sb = sa; p.b = p.a; p.f = 0.0f; }
        const VolumeFrame& a = v.table[p.a];
        const VolumeFrame& b = v.table[p.b];
        for (int i = 0; i < 3; ++i)
        {
            cb.volA[0][i] = a.lo[i]; cb.volA[1][i] = a.hi[i]; cb.volB[0][i] = b.lo[i]; cb.volB[1][i] = b.hi[i];
            cb.volRes[i] = v.n[i];
            cb.volTiles[i] = g.atlas[i].x | (g.atlas[i].y << 8) | (g.atlas[i].l << 16) | (static_cast<u32>(g.slotFrame.size()) << 24);
        }
        cb.volA[0][3] = p.f;                       cb.volA[1][3] = static_cast<float>(sa);
        cb.volB[0][3] = -b.motion * (b.t - a.t);   cb.volB[1][3] = static_cast<float>(sb);   // 速度 → 前のコマへ戻る長さ（版 1 の動きと同じ向き）
        cb.volTiles[3] = g.pageStride;
        cb.volSrv[0] = g.texSrv; cb.volSrv[1] = g.motionSrv; cb.volSrv[2] = g.tableSrv; cb.volSrv[3] = g.tempSrv;
        cb.volScale[0] = v.densityScale; cb.volScale[1] = v.tempScale; cb.volScale[2] = v.HasSoil() ? 1.0f : 0.0f; cb.volScale[3] = b.t - a.t;
        return;
    }
    const VolumeFrame& a = v.table[p.a];
    const VolumeFrame& b = v.table[p.b];
    for (int i = 0; i < 3; ++i)
    {
        cb.volA[0][i] = a.lo[i]; cb.volA[1][i] = a.hi[i];
        cb.volB[0][i] = b.lo[i]; cb.volB[1][i] = b.hi[i];
        cb.volRes[i] = v.n[i];
    }
    cb.volA[0][3] = p.f;      cb.volA[1][3] = static_cast<float>(p.a);
    cb.volB[0][3] = b.motion; cb.volB[1][3] = static_cast<float>(p.b);
    cb.volTiles[0] = g.tiles.x; cb.volTiles[1] = g.tiles.y; cb.volTiles[2] = g.tiles.z; cb.volTiles[3] = v.frames;
    cb.volRes[3] = v.nv[0] | (v.nv[1] << 10) | (v.nv[2] << 20);
    cb.volSrv[0] = g.texSrv; cb.volSrv[1] = g.motionSrv; cb.volSrv[2] = g.tableSrv;
    cb.volScale[0] = v.densityScale; cb.volScale[1] = v.tempScale; cb.volScale[3] = b.t - a.t;
}
} // namespace

LayerRenderer::~LayerRenderer()
{
    for (auto& kv : m_psos) PsoQueue::Get().Wait(kv.second.job);
    PsoQueue::Get().Wait(m_mirJob);
    if (m_cbMapped && m_cb) m_cb->Unmap(0, nullptr);
    // 記述子（m_noiseSrv）は返さない（VfxSystem のデストラクタと同じ理由: SRV ヒープは先に破棄済み）
    DeferredRelease::DeferObject(m_noise);
    DeferredRelease::DeferObject(m_behind);
    DeferredRelease::DeferObject(m_cb);
    DeferredRelease::DeferObject(m_rs);
    for (auto& kv : m_psos) DeferredRelease::DeferObject(kv.second.pso);
    DeferredRelease::DeferObject(m_mirPso);
    if (m_mirColor) DeferredRelease::Defer(std::move(m_mirColor), nullptr);
    if (m_mirDepth) DeferredRelease::Defer(std::move(m_mirDepth), nullptr);
}

bool LayerRenderer::LoadShaders(const VfxAsset& a, std::string& error)
{
    const std::wstring dir = PathResolver::ShaderDirW();
    bool shadow = false;
    for (const LayerDesc& l : a.layers) shadow = shadow || (l.light.res > 0 && l.light.shadow > 0.0f);
    for (size_t i = 0; i < a.layers.size() + (shadow ? 1 : 0); ++i)
    {
        const std::string name = i < a.layers.size() ? a.layers[i].shader : kShadowShader;
        if (m_shaders.count(name)) continue;
        const auto has = [&](const char* suffix)
        {
            std::error_code ec;
            const auto size = std::filesystem::file_size(dir + PathResolver::Utf8ToWide("Fx" + name + suffix), ec);
            return !ec && size > 0;
        };
        if (const char* missing = !has("_VS.cso") ? "_VS.cso" : !has("_PS.cso") ? "_PS.cso" : nullptr)
        {
            error = "layers[" + std::to_string(i) + "].shader: '" + name + "' の Fx" + name + missing +
                    " を読めない（shaders/manifest/vfx_*.cmake への登録と、ビルドの Shaders を確認）";
            return false;
        }
        m_shaders.emplace(name, Shader{ has("_PS2.cso") });
    }
    return true;
}

bool LayerRenderer::EnsureRootSignature(ID3D12Device* dev)
{
    if (m_rs) return true;
    D3D12_ROOT_PARAMETER p{};
    p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;   // b0 = FxLayerCB
    D3D12_STATIC_SAMPLER_DESC s[2]{};
    for (u32 i = 0; i < 2; ++i)
    {
        s[i].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        s[i].AddressU = s[i].AddressV = s[i].AddressW = i == 0 ? D3D12_TEXTURE_ADDRESS_MODE_WRAP : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        s[i].MaxLOD = D3D12_FLOAT32_MAX;
        s[i].ShaderRegister = i;
        s[i].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    }
    D3D12_ROOT_SIGNATURE_DESC d{};
    d.NumParameters = 1; d.pParameters = &p; d.NumStaticSamplers = 2; d.pStaticSamplers = s;
    d.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
    return MakeRootSignature(dev, d, m_rs);
}

bool LayerRenderer::CreateCommon(ID3D12Device* dev)
{
    if (!EnsureRootSignature(dev)) return false;
    if (!CreateUpload(dev, u64(kCbStride) * kCbPerRing * kCbRings, m_cb)) return false;
    m_cb->SetName(L"UnoFX LayerCB");
    const D3D12_RANGE none{0, 0};
    void* m = nullptr;
    if (FAILED(m_cb->Map(0, &none, &m))) return false;
    m_cbMapped = static_cast<u8*>(m);
    m_vram += u64(kCbStride) * kCbPerRing * kCbRings;
    return true;
}

bool LayerRenderer::UploadNoise(ID3D12Device* dev, StageCtx& ctx, const std::vector<std::vector<u8>>& mips)
{
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    d.Width = kFxNoiseRes; d.Height = kFxNoiseRes; d.DepthOrArraySize = static_cast<UINT16>(kFxNoiseRes); d.MipLevels = static_cast<UINT16>(kFxNoiseMips);
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc = {1, 0};
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp[kFxNoiseMips]{};
    UINT64 total = 0;
    dev->GetCopyableFootprints(&d, 0, kFxNoiseMips, 0, fp, nullptr, nullptr, &total);
    ComPtr<ID3D12Resource> upload;
    u8* dst = nullptr;
    const D3D12_RANGE none{0, 0};
    if (!CreateUpload(dev, total, upload) || FAILED(upload->Map(0, &none, reinterpret_cast<void**>(&dst)))) return false;
    for (u32 m = 0; m < kFxNoiseMips; ++m)
    {
        const u32 n = kFxNoiseRes >> m;
        for (u32 z = 0; z < n; ++z)
            for (u32 y = 0; y < n; ++y)
                std::memcpy(dst + fp[m].Offset + (u64(z) * n + y) * fp[m].Footprint.RowPitch, mips[m].data() + (u64(z) * n + y) * n * 4, u64(n) * 4);
    }
    upload->Unmap(0, nullptr);
    // 記録したコマンドが参照するものは、途中の失敗ですぐ解放されないよう、失敗し得る確保を先に済ませる
    const u32 srv = ctx.descriptors->AllocateIndex();
    if (srv == kNone) return false;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_noise)))) return false;
    m_noise->SetName(L"UnoFX Noise3D");
    for (u32 m = 0; m < kFxNoiseMips; ++m)
    {
        D3D12_TEXTURE_COPY_LOCATION to{}, from{};
        to.pResource = m_noise.Get(); to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; to.SubresourceIndex = m;
        from.pResource = upload.Get(); from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; from.PlacedFootprint = fp[m];
        ctx.cmd->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }
    Barrier(ctx.cmd, m_noise.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    DeferredRelease::Defer(std::move(upload), nullptr);
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = d.Format; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture3D.MipLevels = kFxNoiseMips;
    dev->CreateShaderResourceView(m_noise.Get(), &sv, ctx.descriptors->GetCpuHandle(srv));
    m_noiseSrv = srv;
    m_vram += u64(kFxNoiseRes) * kFxNoiseRes * kFxNoiseRes * 4 * 8 / 7;
    return true;
}

bool LayerRenderer::EnsureReady(StageCtx& ctx, bool wait)
{
    if (m_ready) return true;
    if (m_failed) return false;
    if (!m_noiseFuture.valid()) m_noiseFuture = std::async(std::launch::async, [] { return GenerateFxNoise(); });
    if (!wait && m_noiseFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
    const std::vector<std::vector<u8>> mips = m_noiseFuture.get();
    ComPtr<ID3D12Device> dev;
    if (FAILED(ctx.cmd->GetDevice(IID_PPV_ARGS(&dev))) || !CreateCommon(dev.Get()) || !UploadNoise(dev.Get(), ctx, mips))
    {
        m_failed = true;
        Logger::Error("UnoFX: レイヤーの共通リソースを作れない。layers は描かれない");
        return false;
    }
    m_ready = true;
    Logger::Info("UnoFX: レイヤーの初期化（3D ノイズ {}^3）", kFxNoiseRes);
    return true;
}

bool LayerRenderer::CopyBehind(StageCtx& ctx)
{
    if (m_behindFailed || !ctx.sceneColor || !ctx.TransitionSceneColorFn || !ctx.internalW || !ctx.internalH) return false;
    const D3D12_RESOURCE_DESC src = ctx.sceneColor->GetDesc();
    if (src.SampleDesc.Count != 1 || src.Format != kSceneColorFmt) return false;
    if (ctx.internalW > m_behindW || ctx.internalH > m_behindH)
    {
        const u32 w = std::max(ctx.internalW, m_behindW), h = std::max(ctx.internalH, m_behindH);
        ComPtr<ID3D12Device> dev;
        ComPtr<ID3D12Resource> tex;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = kSceneColorFmt; d.SampleDesc = {1, 0};
        // 前の番号は、同じフレームの前のビューがまだ読む。新しい番号を取り、古い組は GPU が終わってから返す
        const u32 srv = ctx.descriptors->AllocateIndex();
        if (srv == kNone || FAILED(ctx.cmd->GetDevice(IID_PPV_ARGS(&dev))) ||
            FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&tex))))
        {
            m_behindFailed = true;
            Logger::Error("UnoFX: ゆがみ（blend: distort）が読む写し {}x{} を作れない。ゆがみは描かれない", w, h);
            return false;
        }
        tex->SetName(L"UnoFX Behind copy");
        dev->CreateShaderResourceView(tex.Get(), nullptr, ctx.descriptors->GetCpuHandle(srv));
        if (m_behind)
        {
            DeferredRelease::DeferObject(m_behind);
            DeferredRelease::Defer([](u64 heap, u32 index, u32) { reinterpret_cast<DescriptorHeap*>(static_cast<uintptr_t>(heap))->Free(index); },
                                   static_cast<u64>(reinterpret_cast<uintptr_t>(ctx.descriptors)), m_behindSrv, 0u);
        }
        m_behind = std::move(tex);
        m_behindSrv = srv; m_behindW = w; m_behindH = h;
        m_behindBytes = dev->GetResourceAllocationInfo(0, 1, &d).SizeInBytes;
    }
    if (!ctx.RequireSceneColor(D3D12_RESOURCE_STATE_COPY_SOURCE)) return false;
    Barrier(ctx.cmd, m_behind.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION to{}, from{};
    to.pResource = m_behind.Get();   to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.pResource = ctx.sceneColor; from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    const D3D12_BOX box{0, 0, 0, std::min(ctx.internalW, static_cast<u32>(src.Width)), std::min(ctx.internalH, src.Height), 1};
    ctx.cmd->CopyTextureRegion(&to, 0, 0, 0, &from, &box);
    Barrier(ctx.cmd, m_behind.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    ctx.RequireSceneColor(D3D12_RESOURCE_STATE_RENDER_TARGET);
    return true;
}

std::string LayerRenderer::PsoName(const LayerDesc& l) const
{
    if (l.volume.empty()) return l.shader;
    if (const VolumeGpu* vol = m_volumes.Find(l.volume)) return vol->info.version == 2 ? l.shader + kBricks : l.shader;
    const auto sh = m_shaders.find(l.shader);
    return sh != m_shaders.end() && sh->second.ps2 ? l.shader + kBricks : l.shader;   // まだ読んでいない（先読み）
}

LayerRenderer::Pso* LayerRenderer::RequestPso(ID3D12GraphicsCommandList* cmd, const std::string& shader, Target target, bool hasDsv, bool now)
{
    const std::string key = shader + (target == Target::MirrorSolid ? "|mirror" : target == Target::Solid ? "|solid" : target == Target::Half ? "|half" : target == Target::Shadow ? "|shadow" : "|blend") + (hasDsv ? "" : "|nodepth");
    if (const auto it = m_psos.find(key); it != m_psos.end())
    {
        if (now) PsoQueue::Get().Hurry(it->second.job);
        return &it->second;
    }
    const bool two = shader.ends_with(kBricks);
    const auto sh = m_shaders.find(two ? shader.substr(0, shader.size() - std::strlen(kBricks)) : shader);
    ComPtr<ID3D12Device> dev;
    if (sh == m_shaders.end() || FAILED(cmd->GetDevice(IID_PPV_ARGS(&dev))) || !EnsureRootSignature(dev.Get())) return nullptr;
    Pso& out = m_psos[key];
    out.job = PsoQueue::Get().Submit([this, &out, name = sh->first, dev, two, target, hasDsv]
                                     { out.pso = BuildPso(dev.Get(), name, two, target, hasDsv); }, now);
    return &out;
}

ID3D12PipelineState* LayerRenderer::GetPso(ID3D12GraphicsCommandList* cmd, const std::string& shader, Target target, bool hasDsv)
{
    Pso* p = RequestPso(cmd, shader, target, hasDsv, true);
    if (!p) return nullptr;
    if (Runtime::Get().WaitGpu()) PsoQueue::Get().Wait(p->job);
    return p->job->Done() ? p->pso.Get() : nullptr;
}

ComPtr<ID3D12PipelineState> LayerRenderer::BuildPso(ID3D12Device* dev, const std::string& name, bool two, Target target, bool hasDsv) const
{
    const bool solid = target == Target::Solid || target == Target::MirrorSolid;
    const std::wstring path = PathResolver::ShaderDirW() + PathResolver::Utf8ToWide("Fx" + name);
    std::vector<u8> vs, ps;
    try { vs = ShaderCompiler::LoadFromFile(path + L"_VS.cso").data; ps = ShaderCompiler::LoadFromFile(path + (two ? L"_PS2.cso" : L"_PS.cso")).data; }
    catch (const std::exception&) {}
    if (two && ps.empty()) { Logger::Warn("UnoFX: Fx{} は .uvol 版 2 を読めない（manifest に Fx{}_PS2 を FX_VOLUME2=1 で足す）。描かない", name, name); return nullptr; }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC g{};
    g.pRootSignature = m_rs.Get();
    g.VS = { vs.data(), vs.size() };
    g.PS = { ps.data(), ps.size() };
    g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    g.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    g.RasterizerState.DepthClipEnable = TRUE;
    auto& rt = g.BlendState.RenderTarget[0];
    rt.BlendEnable = solid ? FALSE : TRUE;
    rt.SrcBlend = D3D12_BLEND_ONE;  rt.DestBlend = D3D12_BLEND_INV_SRC_ALPHA; rt.BlendOp = D3D12_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D12_BLEND_ZERO; rt.DestBlendAlpha = D3D12_BLEND_ONE; rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    // シーンの α は変えない（半解像度の RT の α は透過率の積）
    rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;
    if (target == Target::Half)
    {
        rt.SrcBlendAlpha = D3D12_BLEND_ZERO; rt.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
    if (target == Target::MirrorSolid)   // 映り込みの RT では α = 透過率 0
    {
        rt.BlendEnable = TRUE;
        rt.SrcBlend = D3D12_BLEND_ONE; rt.DestBlend = D3D12_BLEND_ZERO;
        rt.SrcBlendAlpha = D3D12_BLEND_ZERO; rt.DestBlendAlpha = D3D12_BLEND_ZERO;
        rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
    if (target == Target::Shadow) { rt.SrcBlend = D3D12_BLEND_ZERO; rt.DestBlend = D3D12_BLEND_SRC_COLOR; }   // 掛け算で暗くする
    g.DepthStencilState.DepthEnable = hasDsv ? TRUE : FALSE;
    g.DepthStencilState.DepthWriteMask = solid ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    g.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    g.DSVFormat = hasDsv ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_UNKNOWN;
    g.SampleMask = UINT_MAX;
    g.NumRenderTargets = 1;
    g.RTVFormats[0] = kSceneColorFmt;
    g.SampleDesc = {1, 0};
    ComPtr<ID3D12PipelineState> out = MakePso(dev, g, name.c_str());
    if (!out) Logger::Warn("UnoFX: レイヤーの PSO を作れない（Fx{}。VSMain と PSMain の受け渡しが FxV2P のままか確認）", name);
    return out;
}

bool LayerRenderer::PrepareVolumes(StageCtx& ctx, const VfxAsset& a, u32 assetGen, bool wait)
{
    bool done = true;
    m_volumeWait = wait;
    for (const LayerDesc& l : a.layers)
        if (!l.volume.empty() && !m_volumes.Request(ctx, l.volume, assetGen, wait)) done = false;
    return done;
}

// 映り込みに出さない層: 床に貼り付いた跡（鏡像が元の絵と重なって二重になる）と、暗い煙や土（見分けが付かないのに重い）
static bool SkipInMirror(const std::string& shader)
{
    static const char* const names[] = { "GroundMark", "Frost", "FrostField", "BlastScar", "Scar", "FloorCut", "MeltSpot", "CrawlArc", "GroundMist", "RingDust", "DustRing", "PebbleShadow",
                                         "ShieldFloor", "RiftFloor", "CircleFloor", "CircleAsh", "MoltenPuddle", "MoltenPool", "SmokePlume", "SmokeTrail", "GasDust", "DustSpike", "MuzzleGas" };
    for (const char* n : names) if (shader == n) return true;
    return false;
}

bool LayerRenderer::PreparePsos(ID3D12GraphicsCommandList* cmd, const VfxAsset& a, bool wait)
{
    std::vector<Pso*> all;
    ComPtr<ID3D12Device> dev;
    for (const LayerDesc& l : a.layers)
    {
        const std::string name = PsoName(l);
        all.push_back(RequestPso(cmd, name, l.blend == LayerBlend::Solid ? Target::Solid : l.resolution == Resolution::Half ? Target::Half : Target::Scene, true, wait));
        if (a.mirrorStrength > 0.0f && l.blend != LayerBlend::Distort && !SkipInMirror(l.shader))
            all.push_back(RequestPso(cmd, name, l.blend == LayerBlend::Solid ? Target::MirrorSolid : Target::Half, true, wait));
        if (l.refine > 0.0f) all.push_back(RequestPso(cmd, name, Target::Scene, true, wait));
        if (l.light.res > 0 && l.light.shadow > 0.0f) all.push_back(RequestPso(cmd, kShadowShader, Target::Shadow, false, wait));
        if (l.light.res > 0 && (dev || SUCCEEDED(cmd->GetDevice(IID_PPV_ARGS(&dev))))) m_light.Ready(dev.Get(), wait);
    }
    bool done = !m_light.Pending();
    if (a.mirrorStrength > 0.0f && (dev || SUCCEEDED(cmd->GetDevice(IID_PPV_ARGS(&dev)))) && EnsureRootSignature(dev.Get()))
    {
        RequestMirrorPso(dev.Get());
        if (wait) PsoQueue::Get().Wait(m_mirJob);
        done = done && m_mirJob->Done();
    }
    for (Pso* p : all)
    {
        if (!p) continue;
        if (wait) PsoQueue::Get().Wait(p->job);
        done = done && p->job->Done();
    }
    return done;
}

void LayerRenderer::BeginFrame()
{
    m_volumes.BeginFrame();
    m_light.Trim(++m_frame);
    m_around.clear();
    m_ring = (m_ring + 1) % kCbRings;
    m_used = 0;
}

void LayerRenderer::CullAndSort(std::vector<LayerItem>& items, const ViewDesc& v)
{
    using namespace DirectX;
    // 錐台の 5 面（遠い面は見ない）。行ベクトル規約: clip = p * M なので面は M の列から
    XMFLOAT4X4 m;
    XMStoreFloat4x4(&m, XMMatrixTranspose(XMLoadFloat4x4(&v.viewProj)));   // 行 = 元の列
    const XMVECTOR c0 = XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(m.m[0])), c1 = XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(m.m[1]));
    const XMVECTOR c2 = XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(m.m[2])), c3 = XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(m.m[3]));
    const XMVECTOR planes[5] = { c3 + c0, c3 - c0, c3 + c1, c3 - c1, c2 };
    size_t n = 0;
    for (LayerItem& it : items)
    {
        const XMFLOAT4X4& w = it.world;
        const XMVECTOR center = XMVectorSet(w._41, w._42, w._43, 1.0f);
        bool visible = true;
        it.radius = 0.0f;
        if (it.desc->bounds > 0.0f)
        {
            float s = 0.0f;   // 一番大きい軸の拡大率
            for (int r = 0; r < 3; ++r) s = std::max(s, std::sqrt(w.m[r][0] * w.m[r][0] + w.m[r][1] * w.m[r][1] + w.m[r][2] * w.m[r][2]));
            const float radius = it.radius = it.desc->bounds * s;
            for (const XMVECTOR& p : planes)
                if (XMVectorGetX(XMVector4Dot(p, center)) < -radius * XMVectorGetX(XMVector3Length(p))) { visible = false; break; }
        }
        if (!visible) continue;
        it.viewDepth = w._41 * v.view._13 + w._42 * v.view._23 + w._43 * v.view._33 + v.view._43;
        if (&items[n] != &it) items[n] = it;
        ++n;
    }
    items.resize(n);
    std::stable_sort(items.begin(), items.end(), [](const LayerItem& a, const LayerItem& b)
                     { return a.desc->order != b.desc->order ? a.desc->order < b.desc->order : a.viewDepth > b.viewDepth; });
}

void LayerRenderer::FillBase(FxLayerCB& base, const StageCtx& ctx) const
{
    using namespace DirectX;
    const ViewDesc& v = *ctx.view;
    base = FxLayerCB{};
    XMStoreFloat4x4(&base.viewProj, XMMatrixTranspose(XMLoadFloat4x4(&v.viewProjJittered)));
    base.camPos[0] = v.position.x; base.camPos[1] = v.position.y; base.camPos[2] = v.position.z; base.camPos[3] = v.orthographic ? 1.0f : 0.0f;
    base.camRight[0] = v.view._11; base.camRight[1] = v.view._21; base.camRight[2] = v.view._31;
    base.camUp[0]    = v.view._12; base.camUp[1]    = v.view._22; base.camUp[2]    = v.view._32;
    base.camFwd[0]   = v.view._13; base.camFwd[1]   = v.view._23; base.camFwd[2]   = v.view._33;
    base.depthP[0] = v.proj._33; base.depthP[1] = v.proj._43;
    base.screen[0] = static_cast<float>(ctx.internalW); base.screen[1] = static_cast<float>(ctx.internalH);
    base.screen[2] = 1.0f / static_cast<float>(std::max(ctx.internalW, 1u)); base.screen[3] = 1.0f / static_cast<float>(std::max(ctx.internalH, 1u));
    base.sunDir[1] = 1.0f;
    base.amb[0] = base.amb[1] = base.amb[2] = 0.3f;
    if (const FrameConstantsData* fc = ctx.perFrameCpu)
    {
        base.sunDir[0] = -fc->lightDir.x; base.sunDir[1] = -fc->lightDir.y; base.sunDir[2] = -fc->lightDir.z;
        base.sunCol[0] = fc->lightColor.x; base.sunCol[1] = fc->lightColor.y; base.sunCol[2] = fc->lightColor.z;
        base.sunDir[3] = (base.sunCol[0] + base.sunCol[1] + base.sunCol[2]) > 0.0f ? 1.0f : 0.0f;
        base.amb[0] = base.amb[1] = base.amb[2] = fc->ambientStrength * (fc->hasIBL ? fc->iblIntensity : 1.0f);
    }
    const ShotSample& shot = Runtime::Get().Shot();
    base.quality[0] = shot.stride; base.quality[1] = shot.steps; base.quality[2] = shot.march; base.quality[3] = shot.active && shot.light <= 0.0f ? 64.0f : 0.0f;
    base.grid[3] = kNone;
    if (ctx.perFrameCpu && ctx.perFrameCpu->hasIBL != 0u && ctx.skyIrradianceSrv != kNone)
    {
        base.grid[3] = ctx.skyIrradianceSrv;
        base.amb[3] = ctx.perFrameCpu->iblIntensity;
    }
    for (u32& s : base.volSrv) s = kNone;
    base.srv[0] = kNone; base.srv[1] = m_noiseSrv; base.srv[2] = kNone; base.srv[3] = kNone;
    base.vlSrv[0] = kNone; base.arSrv[0] = kNone;
}

void LayerRenderer::FillItem(FxLayerCB& cb, const LayerItem& it, const VolumeGpu* vol) const
{
    using namespace DirectX;
    const LayerDesc& l = *it.desc;
    const XMMATRIX w = XMLoadFloat4x4(&it.world);
    XMStoreFloat4x4(&cb.world, XMMatrixTranspose(w));
    XMStoreFloat4x4(&cb.invWorld, XMMatrixTranspose(XMMatrixInverse(nullptr, w)));
    cb.time[0] = it.time.t; cb.time[1] = it.time.t01; cb.time[2] = it.time.duration; cb.time[3] = it.fxTime;
    cb.look[0] = l.intensity * it.envelope; cb.look[1] = l.softDistance; cb.look[2] = it.seed01;
    cb.look[3] = std::cbrt(std::fabs(XMVectorGetX(XMMatrixDeterminant(w))));
    std::memcpy(cb.colA, l.colorA, sizeof(cb.colA)); std::memcpy(cb.colB, l.colorB, sizeof(cb.colB)); std::memcpy(cb.colC, l.colorC, sizeof(cb.colC));
    std::memcpy(cb.p, l.params, sizeof(cb.p));
    std::memcpy(cb.ownPos, it.ownPos, sizeof(cb.ownPos)); std::memcpy(cb.ownCol, it.ownCol, sizeof(cb.ownCol));
    std::memcpy(cb.ownPos2, it.ownPos + 2, sizeof(cb.ownPos2)); std::memcpy(cb.ownCol2, it.ownCol + 2, sizeof(cb.ownCol2));
    if (vol) FillVolume(cb, *vol, it.time.t);
    cb.grid[0] = l.gridU; cb.grid[1] = l.gridV; cb.grid[2] = l.instances;
    if (vol && l.light.res > 0) FillLight(cb, it, *vol);
    if (const auto q = vol ? m_quality.find(it.key) : m_quality.end(); q != m_quality.end())
    {
        cb.quality[0] /= q->second.q;                  // 歩幅
        cb.quality[1] *= 0.3f + 0.7f * q->second.q;     // 歩数の上限
    }
}

// 光の格子の箱、濃さの読み替え、主な光（太陽 → 自分の lights → 空の明るい側。暗い方は選ばない）
void LayerRenderer::FillLight(FxLayerCB& cb, const LayerItem& it, const VolumeGpu& vol) const
{
    using namespace DirectX;
    const LightGridDesc& g = it.desc->light;
    float ext = 0.0f, lo[3], hi[3];
    const VolumePick p = PickVolumeFrames(vol.info.table, VolumeTime(vol.info, it.time.t));
    for (int i = 0; i < 3; ++i)
    {
        lo[i] = vol.info.table[p.a].lo[i] + (vol.info.table[p.b].lo[i] - vol.info.table[p.a].lo[i]) * p.f;
        hi[i] = vol.info.table[p.a].hi[i] + (vol.info.table[p.b].hi[i] - vol.info.table[p.a].hi[i]) * p.f;
        ext = std::max(ext, hi[i] - lo[i]);
    }
    for (int i = 0; i < 3; ++i) { cb.vlLo[i] = lo[i] - g.margin * ext; cb.vlHi[i] = hi[i] + g.margin * ext; }
    float fade = 1.0f;
    if (g.fade > 0.0f && it.time.duration > 0.0f) { fade = std::clamp((it.time.duration - it.time.t) / g.fade, 0.0f, 1.0f); fade = fade * fade * (3.0f - 2.0f * fade); }
    if (g.rise > 0.0f) { const float r = std::clamp(it.time.t / g.rise, 0.0f, 1.0f); fade *= r * r * (3.0f - 2.0f * r); }
    cb.vlLo[3] = g.sigma * fade;
    cb.vlHi[3] = g.shadow;
    const float stopAt = it.time.duration > 0.0f && g.stop[0] > 0.0f ? it.time.duration - g.stop[0] : 1e6f;
    std::memcpy(&cb.vlSrv[1], &stopAt, sizeof(float)); std::memcpy(&cb.vlSrv[2], &g.stop[1], sizeof(float));
    cb.vlMap[0] = g.edge[0]; cb.vlMap[1] = g.edge[1]; cb.vlMap[2] = g.fire[0]; cb.vlMap[3] = g.fire[1];

    const XMMATRIX inv = XMMatrixInverse(nullptr, XMLoadFloat4x4(&it.world));
    const XMVECTOR center = XMVectorSet((lo[0] + hi[0]) * 0.5f, (lo[1] + hi[1]) * 0.5f, (lo[2] + hi[2]) * 0.5f, 1.0f);
    const auto lum = [](const float* c) { return 0.30f * c[0] + 0.59f * c[1] + 0.11f * c[2]; };
    XMVECTOR dir = XMVectorSet(-0.45f, 0.80f, -0.40f, 0.0f);   // 光が無い場面の、空の明るい側（どのビューでも同じ向き）
    float kind = 3.0f, best = 0.02f;
    if (cb.sunDir[3] > 0.5f && lum(cb.sunCol) > best) { best = lum(cb.sunCol); kind = 1.0f; dir = XMVectorSet(cb.sunDir[0], cb.sunDir[1], cb.sunDir[2], 0.0f); }
    if (cb.ownPos[0][3] > 0.0f)   // 煙の中の灯りは向きを持たない（火の回り込みの方で照らす）
    {
        const XMVECTOR lp = XMVector3TransformCoord(XMVectorSet(cb.ownPos[0][0], cb.ownPos[0][1], cb.ownPos[0][2], 1.0f), inv);
        XMFLOAT3 q; XMStoreFloat3(&q, lp);
        const bool inside = q.x > lo[0] && q.x < hi[0] && q.y > lo[1] && q.y < hi[1] && q.z > lo[2] && q.z < hi[2];
        const XMVECTOR wc = XMVector3TransformCoord(center, XMLoadFloat4x4(&it.world));
        const XMVECTOR d = XMVectorSet(cb.ownPos[0][0], cb.ownPos[0][1], cb.ownPos[0][2], 1.0f) - wc;
        const float a = std::max(1.0f - XMVectorGetX(XMVector3Length(d)) / cb.ownPos[0][3], 0.0f);
        if (!inside && lum(cb.ownCol[0]) * a * a > best) { kind = 2.0f; dir = d; }
    }
    XMFLOAT3 k; XMStoreFloat3(&k, XMVector3Normalize(XMVector3TransformNormal(dir, inv)));
    cb.vlKey[0] = k.x; cb.vlKey[1] = k.y; cb.vlKey[2] = k.z; cb.vlKey[3] = kind;
    cb.vlSrv[0] = m_light.Srv(it.key, m_frame);
    if (const auto a = m_around.find(it.key); a != m_around.end())
    {
        std::memcpy(cb.arPos, a->second.pos, sizeof(cb.arPos)); std::memcpy(cb.arCol, a->second.col, sizeof(cb.arCol));
        std::memcpy(cb.arDir, a->second.dir, sizeof(cb.arDir)); std::memcpy(cb.arRest, a->second.rest, sizeof(cb.arRest));
        cb.arSrv[0] = m_light.AroundSrv(it.key, m_frame); cb.arSrv[1] = 1;
    }
}

// 立体がたくさん出たフレームだけ、画面で小さいものから歩幅を広げる。時間をかけて描く撮影と、副ビューでは何もしない
void LayerRenderer::BudgetFrame(StageCtx& ctx, const std::vector<LayerItem>& items)
{
    using namespace DirectX;
    m_quality.clear();
    if (!ctx.primary || Runtime::Get().Shot().active) return;
    const ViewDesc& v = *ctx.view;
    const XMMATRIX vp = XMLoadFloat4x4(&v.viewProj);
    std::vector<VolumeLoad> load;
    std::vector<u64> keys;
    for (const LayerItem& it : items)
    {
        const VolumeGpu* vol = it.desc->volume.empty() ? nullptr : m_volumes.Find(it.desc->volume);
        if (!vol) continue;
        const VolumePick p = PickVolumeFrames(vol->info.table, VolumeTime(vol->info, it.time.t));
        const VolumeFrame &a = vol->info.table[p.a], &b = vol->info.table[p.b];
        const XMMATRIX m = XMLoadFloat4x4(&it.world) * vp;
        float x0 = 1.0f, y0 = 1.0f, x1 = -1.0f, y1 = -1.0f; bool behind = false;
        for (int k = 0; k < 8; ++k)
        {
            float c[3];
            for (int i = 0; i < 3; ++i) c[i] = (k >> i) & 1 ? a.hi[i] + (b.hi[i] - a.hi[i]) * p.f : a.lo[i] + (b.lo[i] - a.lo[i]) * p.f;
            XMFLOAT4 s; XMStoreFloat4(&s, XMVector4Transform(XMVectorSet(c[0], c[1], c[2], 1.0f), m));
            const float w = std::max(s.w, 0.05f);
            behind |= s.w < 0.05f;
            x0 = std::min(x0, s.x / w); x1 = std::max(x1, s.x / w); y0 = std::min(y0, s.y / w); y1 = std::max(y1, s.y / w);
        }
        VolumeLoad l;
        l.fx = it.key >> 8;
        l.heat = it.desc->light.stop[1] > 0.0f ? 0.0f : VolumeHeat(vol->info, it.time.t);   // stop のある煙は、温度の欄が年齢
        l.cover = behind ? 1.0f : std::max(std::min(x1, 1.0f) - std::max(x0, -1.0f), 0.0f) * std::max(std::min(y1, 1.0f) - std::max(y0, -1.0f), 0.0f) * 0.25f;
        const auto ease = [](float x) { x = std::clamp(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); };
        l.ramp = ease(it.time.t / 0.25f) * (it.time.duration > 0.0f ? ease((it.time.duration - it.time.t) / 0.6f) : 1.0f);
        load.push_back(l); keys.push_back(it.key);
    }
    const std::vector<float> q = BudgetVolumes(load);
    float sum = 0.0f, weight = 0.0f;
    for (size_t i = 0; i < q.size(); ++i) { const float c = VolumeCostMs(load[i].cover) * load[i].ramp; sum += c * q[i]; weight += c; }
    if (weight <= 0.0f || sum >= weight * 0.9999f) return;
    for (size_t i = 0; i < q.size(); ++i) m_quality[keys[i]] = { q[i], 1.0f + 2.5f * (1.0f - sum / weight) * (1.0f - 0.6f * load[i].heat) };
}

u64 LayerRenderer::PushCb(const FxLayerCB& cb)
{
    if (m_used >= kCbPerRing) return 0;
    const u64 off = (u64(m_ring) * kCbPerRing + m_used++) * kCbStride;
    std::memcpy(m_cbMapped + off, &cb, sizeof(cb));
    return m_cb->GetGPUVirtualAddress() + off;
}

void LayerRenderer::BuildLight(StageCtx& ctx, const std::vector<LayerItem>& items, const std::vector<AroundLight>& around, bool physical)
{
    using namespace DirectX;
    if (!m_ready || !ctx.view) return;
    std::vector<VolumeWant> vols;
    for (const LayerItem& it : items) if (!it.desc->volume.empty()) vols.push_back({ it.desc->volume, it.time.t });
    if (!vols.empty()) m_volumes.Stream(ctx, vols, m_volumeWait || Runtime::Get().Shot().active);
    std::vector<const LayerItem*> todo;
    std::vector<LightGridWant> want;
    const ShotSample& shot = Runtime::Get().Shot();
    for (const LayerItem& it : items)
    {
        const LayerDesc& l = *it.desc;
        if (l.light.res == 0 || l.volume.empty() || m_light.Srv(it.key, m_frame) != kNone) continue;
        const VolumeGpu* vol = m_volumes.Find(l.volume);
        if (!vol) continue;
        LightGridWant w;
        // 辺の比は全部のコマの箱の最大で決める（時刻ごとにテクスチャを作り直さない）
        for (int i = 0; i < 3; ++i) { w.ext[i] = 0.0f; for (const VolumeFrame& f : vol->info.table) w.ext[i] = std::max(w.ext[i], f.hi[i] - f.lo[i]); }
        w.res = l.light.res;
        if (shot.active) w.res = std::clamp(static_cast<u32>(static_cast<float>(w.res) * (shot.light > 0.0f ? shot.light : 2.0f)), 32u, kLightGridShotMax);
        w.screen = it.radius / std::max(it.viewDepth, 0.1f);
        todo.push_back(&it); want.push_back(w);
    }
    if (todo.empty()) return;
    ComPtr<ID3D12Device> dev;
    if (FAILED(ctx.cmd->GetDevice(IID_PPV_ARGS(&dev))) || !m_light.Ready(dev.Get(), Runtime::Get().WaitGpu())) return;
    const std::vector<u32> res = AssignLightGrids(want, shot.active ? kLightGridBudget * 4 : kLightGridBudget);
    FxLayerCB base;
    FillBase(base, ctx);
    std::vector<LightGrid::Job> jobs;
    for (size_t i = 0; i < todo.size(); ++i)
    {
        FxLayerCB cb = base;
        FillItem(cb, *todo[i], m_volumes.Find(todo[i]->desc->volume));
        LightGrid::Job j;
        if (!around.empty())   // 箱に届くまわりの灯りを 2 つ選ぶ
        {
            const XMMATRIX w = XMLoadFloat4x4(&todo[i]->world);
            float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
            for (int c = 0; c < 8; ++c)
            {
                XMFLOAT3 p;
                XMStoreFloat3(&p, XMVector3TransformCoord(XMVectorSet(c & 1 ? cb.vlHi[0] : cb.vlLo[0], c & 2 ? cb.vlHi[1] : cb.vlLo[1], c & 4 ? cb.vlHi[2] : cb.vlLo[2], 1.0f), w));
                const float v[3] = { p.x, p.y, p.z };
                for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], v[k]); hi[k] = std::max(hi[k], v[k]); }
            }
            const AroundPick pick = PickAroundLights(around, lo, hi, todo[i]->key >> 8, physical);
            if (pick.Any())
            {
                Around& a = m_around[todo[i]->key];
                for (u32 n = 0; n < pick.count; ++n)
                {
                    const AroundLight& l = around[pick.light[n]];
                    for (int k = 0; k < 3; ++k) { a.pos[n][k] = l.pos[k]; a.col[n][k] = l.col[k] * pick.weight[n]; a.dir[n][k] = l.dir[k]; }
                    a.pos[n][3] = l.range; a.col[n][3] = l.cosInner; a.dir[n][3] = l.cosOuter;
                }
                for (int k = 0; k < 3; ++k) a.rest[k] = pick.rest[k];
                a.rest[3] = physical ? 1.0f : 0.0f;
                j.around = true;
                FillLight(cb, *todo[i], *m_volumes.Find(todo[i]->desc->volume));
            }
        }
        if (!res[i]) continue;
        j.bricks = m_volumes.Find(todo[i]->desc->volume)->info.version == 2;
        j.key = todo[i]->key; j.dims = LightGridDims(res[i], want[i].ext);
        for (int k = 0; k < 3; ++k) { j.ext[k] = cb.vlHi[k] - cb.vlLo[k]; j.dir[k] = cb.vlKey[k]; }
        if ((j.cb = PushCb(cb)) != 0) jobs.push_back(j);
    }
    GpuScope scope(ctx.cmd, ctx.timer, GpuTimer::VfxLighting);
    m_light.Build(ctx.cmd, dev.Get(), *ctx.descriptors, jobs, m_frame);
}

u32 LayerRenderer::Draw(StageCtx& ctx, const std::vector<LayerItem>& items, bool front)
{
    using namespace DirectX;
    if (!m_ready || items.empty() || !ctx.view) return 0;
    ID3D12GraphicsCommandList* cmd = ctx.cmd;
    const ViewDesc& v = *ctx.view;

    FxLayerCB base;
    FillBase(base, ctx);
    const ShotSample& shot = Runtime::Get().Shot();

    const float fullScreen[4] = { base.screen[0], base.screen[1], base.screen[2], base.screen[3] };
    if (!front) BudgetFrame(ctx, items);
    if (!front) { m_lowReduced = false; if (ctx.primary) { m_halfDrawn = false; m_waiting = 0; } }
    const auto waiting = [&] { if (ctx.primary) ++m_waiting; };   // 準備が終わらないので、このフレームは描かないレイヤー

    ID3D12PipelineState* cur = nullptr;
    auto common = [&]
    {
        ID3D12DescriptorHeap* heaps[] = { ctx.descriptors->GetHeap() };
        cmd->SetDescriptorHeaps(1, heaps);
        cmd->SetGraphicsRootSignature(m_rs.Get());
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cur = nullptr;
    };
    auto bindScene = [&](D3D12_CPU_DESCRIPTOR_HANDLE dsv)
    {
        common();
        cmd->OMSetRenderTargets(1, &ctx.sceneRtv, FALSE, dsv.ptr != 0 ? &dsv : nullptr);
        std::memcpy(base.screen, fullScreen, sizeof(fullScreen));
        base.depthP[3] = 0.0f; base.srv[3] = kNone;
        const D3D12_VIEWPORT vp{0.0f, 0.0f, fullScreen[0], fullScreen[1], 0.0f, 1.0f};
        const D3D12_RECT sc{0, 0, LONG(ctx.internalW), LONG(ctx.internalH)};
        cmd->RSSetViewports(1, &vp);
        cmd->RSSetScissorRects(1, &sc);
    };

    const auto cbHasLight = [&](const LayerItem& i) { return i.desc->light.res > 0 && m_light.Srv(i.key, m_frame) != kNone; };
    u32 drawn = 0;
    // 組 0 = solid（深度を書く。深度は読めない）、組 1 = ブレンド（読み取り専用の深度でテストし、SRV としても読む）
    for (int pass = front ? 1 : 0; pass < 2; ++pass)
    {
        const bool solid = pass == 0;
        bool prepared = false, hasDsv = false, lowOk = false;
        bool shadowDone = false;
        bool behindFresh = false;   // 写しの後に、ゆがみ以外を描いていない（続けて並ぶゆがみは 1 枚の写しを分け合う）
        D3D12_CPU_DESCRIPTOR_HANDLE dsv{};
        LowRes::Params lp;
        enum class Bound { None, Scene, Half } bound = Bound::None;
        float refine = 0.0f;                   // 今の half の組の refine
        std::vector<const LayerItem*> group;   // 縁の画素を原寸で描き直す組（refine > 0 のときだけ覚える）
        auto closeHalf = [&]
        {
            if (bound != Bound::Half) return;
            m_low.EndHalf(cmd);
            bound = Bound::None;
            m_halfDrawn = true;
            float keep = m_quality.empty() ? 1.0f : 1e6f;   // 炎を含む組は、縁の描き直しをあまり減らさない
            for (const LayerItem* g : group) if (const auto q = m_quality.find(g->key); q != m_quality.end()) keep = std::min(keep, q->second.refine);
            lp.refine = refine * (keep < 1e6f ? keep : 1.0f);
            bool ready = refine > 0.0f && !group.empty() && m_used + group.size() < kCbPerRing;
            for (const LayerItem* g : group) ready = ready && GetPso(cmd, PsoName(*g->desc), Target::Scene, true);   // 描き直せないものがあれば、縁を抜かない
            const bool mark = ready && m_low.MarkEdges(cmd, ctx.descriptors, lp);
            if (!mark) lp.refine = 0.0f;
            m_low.Composite(cmd, ctx.descriptors, ctx.sceneRtv, lp);
            if (mark)
            {
                bindScene(m_low.MaskDsv());
                const D3D12_VIEWPORT vp{0.0f, 0.0f, fullScreen[0], fullScreen[1], 0.5f, 1.0f};
                cmd->RSSetViewports(1, &vp);
                for (const LayerItem* g : group)
                {
                    ID3D12PipelineState* pso = GetPso(cmd, PsoName(*g->desc), Target::Scene, true);
                    if (!pso) continue;
                    FxLayerCB cb = base;
                    FillItem(cb, *g, g->desc->volume.empty() ? nullptr : m_volumes.Find(g->desc->volume));
                    cmd->SetPipelineState(pso);
                    cmd->SetGraphicsRootConstantBufferView(0, PushCb(cb));
                    cmd->DrawInstanced(g->desc->gridU * g->desc->gridV * 6u, g->desc->instances, 0, 0);
                }
                cur = nullptr;
            }
            group.clear();
        };
        for (const LayerItem& it : items)
        {
            const LayerDesc& l = *it.desc;
            if ((l.blend == LayerBlend::Solid) != solid) continue;
            if (!solid && (l.order >= kLayerOrderFront) != front) continue;
            const VolumeGpu* vol = l.volume.empty() ? nullptr : m_volumes.Find(l.volume);
            if (!l.volume.empty() && !vol) continue;   // 読めなかった（警告は出し済み）
            if (l.light.res > 0 && m_light.Pending()) { waiting(); continue; }
            if (!prepared)
            {
                prepared = true;
                if (solid)
                {
                    if (ctx.depth && v.depthDsv.ptr != 0 && ctx.depthDsvReadOnly.ptr != 0 && ctx.RequireDepth(D3D12_RESOURCE_STATE_DEPTH_WRITE)) dsv = v.depthDsv;
                    base.srv[0] = kNone; base.depthP[2] = 0.0f;
                }
                else if (ctx.depth && ctx.depthSrv.ptr != 0 &&
                         ctx.RequireDepth(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                          (ctx.depthDsvReadOnly.ptr != 0 ? D3D12_RESOURCE_STATE_DEPTH_READ : D3D12_RESOURCE_STATES(0))))
                {
                    dsv = ctx.depthDsvReadOnly;
                    base.srv[0] = static_cast<u32>((ctx.depthSrv.ptr - ctx.descriptors->GetGpuHandle(0).ptr) / ctx.descriptors->GetDescriptorSize());
                    base.depthP[2] = 1.0f;
                }
                hasDsv = dsv.ptr != 0;
            }
            // 煙の影: 最初の「光の格子を持つ立体」の直前に、全部の煙の分をまとめて床と物へ落とす
            if (!solid && !shadowDone && cbHasLight(it) && base.depthP[2] > 0.0f)
            {
                shadowDone = true;
                closeHalf();
                bindScene({});   // 深度テストは使わない（影は、四角より手前の面にも落ちる）
                bound = Bound::None; behindFresh = false;
                ID3D12PipelineState* sp = GetPso(cmd, kShadowShader, Target::Shadow, false);
                for (const LayerItem& o : items)
                {
                    if (!sp || !cbHasLight(o) || o.desc->light.shadow <= 0.0f) continue;
                    FxLayerCB sc = base;
                    FillItem(sc, o, m_volumes.Find(o.desc->volume));
                    sc.grid[0] = sc.grid[1] = 1;
                    const u64 at = PushCb(sc);
                    if (!at) break;
                    cmd->SetPipelineState(sp);
                    cmd->SetGraphicsRootConstantBufferView(0, at);
                    cmd->DrawInstanced(6, 1, 0, 0);
                }
                cur = nullptr;
            }
            // 半解像度は主ビューだけ（大きさの違うビューごとに RT を作り直さない）
            bool half = l.resolution == Resolution::Half && ctx.primary && base.depthP[2] > 0.0f && !(shot.active && shot.full);
            if (half && !m_lowReduced)
            {
                ComPtr<ID3D12Device> dev;
                lowOk = SUCCEEDED(cmd->GetDevice(IID_PPV_ARGS(&dev))) && m_low.Resize(dev.Get(), ctx.descriptors, ctx.internalW, ctx.internalH, Runtime::Get().WaitGpu());
            }
            else if (half) lowOk = m_low.Ready();
            if (half && !lowOk && m_low.Pending()) { waiting(); continue; }
            half = half && lowOk;
            if (half && bound == Bound::Half && l.refine != refine) closeHalf();   // refine の違うものは別の組
            ID3D12PipelineState* pso = GetPso(cmd, PsoName(l), solid ? Target::Solid : half ? Target::Half : Target::Scene, half || hasDsv);
            if (!pso) { waiting(); continue; }
            if (m_used + 1 >= kCbPerRing)
            {
                if (!m_fullWarned) { m_fullWarned = true; Logger::Warn("UnoFX: 1 フレームに描けるレイヤーの上限（{}）を超えた。残りは描かない", kCbPerRing); }
                closeHalf();
                return drawn;
            }
            const bool distort = l.blend == LayerBlend::Distort;
            if (distort && !behindFresh)
            {
                closeHalf();
                if (!CopyBehind(ctx)) continue;
                base.srv[2] = m_behindSrv;
                behindFresh = true;
                bound = Bound::None;
            }
            else if (!distort) behindFresh = false;
            if (half && bound != Bound::Half)
            {
                lp.projA = v.proj._33; lp.projB = v.proj._43; lp.ortho = v.orthographic;
                // 続けて描く half のうち一番奥（bounds が無ければ全部の深さを区別する）
                lp.smoothFar = 0.0f;
                for (const LayerItem& o : items)
                    if (o.desc->resolution == Resolution::Half && o.desc->blend != LayerBlend::Solid)
                        lp.smoothFar = std::max(lp.smoothFar, o.radius > 0.0f ? std::max(o.viewDepth + o.radius + o.desc->softDistance, 0.1f) : 1e6f);
                lp.fullW = ctx.internalW; lp.fullH = ctx.internalH; lp.fullDepthSrv = base.srv[0];
                if (!m_lowReduced) { m_low.ReduceDepth(cmd, ctx.descriptors, lp); m_lowReduced = true; }
                common();
                m_low.BeginHalf(cmd);
                // 半解像度の 1 テクセルは、いつも全解像度の 2x2 画素に当てる（奇数の幅でも合成とずれない）
                base.screen[0] = fullScreen[0] * 0.5f; base.screen[1] = fullScreen[1] * 0.5f;
                base.screen[2] = fullScreen[2] * 2.0f; base.screen[3] = fullScreen[3] * 2.0f;
                base.depthP[3] = 1.0f; base.srv[3] = m_low.MinMaxSrvIndex();
                const D3D12_VIEWPORT vp{0.0f, 0.0f, base.screen[0], base.screen[1], 0.0f, 1.0f};
                cmd->RSSetViewports(1, &vp);
                bound = Bound::Half;
                refine = l.refine;
            }
            else if (!half && bound != Bound::Scene)
            {
                closeHalf();
                bindScene(dsv);
                bound = Bound::Scene;
            }
            if (half && refine > 0.0f) group.push_back(&it);
            FxLayerCB cb = base;
            FillItem(cb, it, vol);
            const u64 addr = PushCb(cb);
            if (pso != cur) { cmd->SetPipelineState(pso); cur = pso; }
            cmd->SetGraphicsRootConstantBufferView(0, addr);
            cmd->DrawInstanced(l.gridU * l.gridV * 6u, l.instances, 0, 0);
            ++drawn;
        }
        closeHalf();
    }
    return drawn;
}

// ---- 濡れた床への映り込み ----

ViewDesc LayerRenderer::MirrorView(const ViewDesc& v, float height)
{
    using namespace DirectX;
    ViewDesc m = v;
    const XMMATRIX r = XMMatrixScaling(1.0f, -1.0f, 1.0f) * XMMatrixTranslation(0.0f, 2.0f * height, 0.0f);   // y' = 2h - y
    XMStoreFloat4x4(&m.view, r * XMLoadFloat4x4(&v.view));
    XMStoreFloat4x4(&m.viewProj, r * XMLoadFloat4x4(&v.viewProj));
    XMStoreFloat4x4(&m.viewProjJittered, r * XMLoadFloat4x4(&v.viewProjJittered));
    m.position.y = 2.0f * height - v.position.y;
    return m;
}

void LayerRenderer::RequestMirrorPso(ID3D12Device* device)
{
    if (m_mirJob) return;
    m_mirJob = PsoQueue::Get().Submit([this, dev = ComPtr<ID3D12Device>(device)]
    {
        std::vector<u8> vs, ps;
        try
        {
            const std::wstring dir = PathResolver::ShaderDirW();
            vs = ShaderCompiler::LoadFromFile(dir + L"FxFloorMirror_VS.cso").data;
            ps = ShaderCompiler::LoadFromFile(dir + L"FxFloorMirror_PS.cso").data;
        }
        catch (const std::exception&) {}
        if (vs.empty() || ps.empty()) { Logger::Warn("UnoFX: FxFloorMirror のシェーダーを読めない。床への映り込みは描かない"); return; }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC g{};
        g.pRootSignature = m_rs.Get();
        g.VS = { vs.data(), vs.size() }; g.PS = { ps.data(), ps.size() };
        g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; g.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        auto& rt = g.BlendState.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = D3D12_BLEND_ONE; rt.DestBlend = D3D12_BLEND_INV_SRC_ALPHA; rt.BlendOp = D3D12_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D12_BLEND_ZERO; rt.DestBlendAlpha = D3D12_BLEND_ONE; rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;
        g.SampleMask = UINT_MAX; g.NumRenderTargets = 1; g.RTVFormats[0] = kSceneColorFmt; g.SampleDesc = {1, 0};
        m_mirPso = MakePso(dev.Get(), g, "FloorMirror");
        if (!m_mirPso) Logger::Warn("UnoFX: 床への映り込みの PSO を作れない");
    });
}

bool LayerRenderer::EnsureMirror(ID3D12Device* dev, DescriptorHeap* heap, u32 w, u32 h)
{
    if (m_mirFailed) return false;
    RequestMirrorPso(dev);
    if (Runtime::Get().WaitGpu()) PsoQueue::Get().Wait(m_mirJob);
    if (!m_mirJob->Done()) return false;   // 出来るまでは、映り込みだけ描かない
    if (!m_mirRtv)
    {
        m_mirFailed = true;   // 途中で失敗したら二度と試さない
        if (!m_mirPso) return false;
        D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.NumDescriptors = 1; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        D3D12_DESCRIPTOR_HEAP_DESC dd{}; dd.NumDescriptors = 1; dd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_mirRtv))) || FAILED(dev->CreateDescriptorHeap(&dd, IID_PPV_ARGS(&m_mirDsv)))) return false;
        m_mirSrv = heap->AllocateIndex();
        if (m_mirSrv == kNone) return false;
        m_mirFailed = false;
    }
    const u32 hw = std::max((w + 1) / 2, 1u), hh = std::max((h + 1) / 2, 1u);
    if (m_mirColor && m_mirW == hw && m_mirH == hh) return true;
    if (m_mirColor) DeferredRelease::Defer(std::move(m_mirColor), nullptr);
    if (m_mirDepth) DeferredRelease::Defer(std::move(m_mirDepth), nullptr);
    if (m_mirW != 0)   // 使用中の SRV の枠を書き換えない（大きさが変わるのはまれなので、古い枠は残す）
    {
        const u32 s = heap->AllocateIndex();
        if (s == kNone) { m_mirFailed = true; return false; }
        m_mirSrv = s;
    }
    D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = hw; d.Height = hh; d.DepthOrArraySize = 1; d.MipLevels = 1; d.SampleDesc = {1, 0};
    d.Format = kSceneColorFmt; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE cc{}; cc.Format = kSceneColorFmt; cc.Color[3] = 1.0f;
    D3D12_CLEAR_VALUE dc{}; dc.Format = DXGI_FORMAT_D32_FLOAT; dc.DepthStencil.Depth = 1.0f;
    bool ok = SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &cc, IID_PPV_ARGS(&m_mirColor)));
    d.Format = DXGI_FORMAT_D32_FLOAT; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    ok = ok && SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_DEPTH_WRITE, &dc, IID_PPV_ARGS(&m_mirDepth)));
    if (!ok) { m_mirFailed = true; Logger::Warn("UnoFX: 床への映り込みの RT を作れない"); return false; }
    m_mirColor->SetName(L"UnoFX FloorMirror");
    dev->CreateRenderTargetView(m_mirColor.Get(), nullptr, m_mirRtv->GetCPUDescriptorHandleForHeapStart());
    dev->CreateDepthStencilView(m_mirDepth.Get(), nullptr, m_mirDsv->GetCPUDescriptorHandleForHeapStart());
    dev->CreateShaderResourceView(m_mirColor.Get(), nullptr, heap->GetCpuHandle(m_mirSrv));
    m_mirW = hw; m_mirH = hh;
    return true;
}

void LayerRenderer::DrawMirror(StageCtx& ctx, const ViewDesc& mv, const std::vector<LayerItem>& items)
{
    using namespace DirectX;
    if (!m_ready || items.empty() || !ctx.view || !ctx.primary || ctx.view->orthographic || !ctx.depth || ctx.depthSrv.ptr == 0) return;
    ID3D12GraphicsCommandList* cmd = ctx.cmd;
    ComPtr<ID3D12Device> dev;
    if (FAILED(cmd->GetDevice(IID_PPV_ARGS(&dev))) || !EnsureMirror(dev.Get(), ctx.descriptors, ctx.internalW, ctx.internalH)) return;
    if (!ctx.RequireDepth(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)) return;

    // 鏡像を描く。シーンの深度とは比べない（床より下に物は無い）。solid 同士と solid の奥だけ、自前の深度で隠す
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_mirRtv->GetCPUDescriptorHandleForHeapStart(), dsv = m_mirDsv->GetCPUDescriptorHandleForHeapStart();
    Barrier(cmd, m_mirColor.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const float clear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    cmd->ClearRenderTargetView(rtv, clear, 0, nullptr);
    cmd->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    cmd->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    ID3D12DescriptorHeap* heaps[] = { ctx.descriptors->GetHeap() };
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetGraphicsRootSignature(m_rs.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D12_VIEWPORT vp{0.0f, 0.0f, float(m_mirW), float(m_mirH), 0.0f, 1.0f};
    const D3D12_RECT sc{0, 0, LONG(m_mirW), LONG(m_mirH)};
    cmd->RSSetViewports(1, &vp);
    cmd->RSSetScissorRects(1, &sc);

    FxLayerCB base;
    FillBase(base, ctx);
    XMStoreFloat4x4(&base.viewProj, XMMatrixTranspose(XMLoadFloat4x4(&mv.viewProjJittered)));
    base.camPos[0] = mv.position.x; base.camPos[1] = mv.position.y; base.camPos[2] = mv.position.z;
    base.camRight[0] = mv.view._11; base.camRight[1] = mv.view._21; base.camRight[2] = mv.view._31;
    base.camUp[0]    = mv.view._12; base.camUp[1]    = mv.view._22; base.camUp[2]    = mv.view._32;
    base.camFwd[0]   = mv.view._13; base.camFwd[1]   = mv.view._23; base.camFwd[2]   = mv.view._33;
    base.depthP[0] = mv.proj._33; base.depthP[1] = mv.proj._43;
    base.screen[0] = float(m_mirW); base.screen[1] = float(m_mirH); base.screen[2] = 1.0f / float(m_mirW); base.screen[3] = 1.0f / float(m_mirH);
    const auto put = [&](const FxLayerCB& cb) -> bool
    {
        const u64 at = PushCb(cb);
        if (at) cmd->SetGraphicsRootConstantBufferView(0, at);
        return at != 0;
    };
    float strength = 0.0f, height = 0.0f;
    u32 drawn = 0;
    for (int pass = 0; pass < 2; ++pass)
        for (const LayerItem& it : items)
        {
            const LayerDesc& l = *it.desc;
            const bool solid = l.blend == LayerBlend::Solid;
            if (solid != (pass == 0)) continue;
            if (l.blend == LayerBlend::Distort || SkipInMirror(l.shader)) continue;
            const VolumeGpu* vol = l.volume.empty() ? nullptr : m_volumes.Find(l.volume);
            if (!l.volume.empty() && !vol) continue;
            // 深度は solid だけが書く。どちらも α は透過率として RT へ残す
            ID3D12PipelineState* pso = GetPso(cmd, PsoName(l), solid ? Target::MirrorSolid : Target::Half, true);
            if (!pso) continue;
            FxLayerCB cb = base;
            FillItem(cb, it, vol);
            cb.look[1] = 0.0f;   // シーンの深度は無いので、柔らかい当たりは使わない
            if (!put(cb)) break;
            cmd->SetPipelineState(pso);
            cmd->DrawInstanced(l.gridU * l.gridV * 6u, l.instances, 0, 0);
            strength = std::max(strength, it.mirror); height = it.mirrorHeight;
            ++drawn;
        }
    Barrier(cmd, m_mirColor.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (drawn == 0) return;

    // 床の画素へ足す（FxFloorMirror.hlsl）
    const ViewDesc& v = *ctx.view;
    FxLayerCB cb = base;
    XMStoreFloat4x4(&cb.world, XMMatrixTranspose(XMMatrixInverse(nullptr, XMLoadFloat4x4(&v.viewProjJittered))));   // NDC → ワールド
    cb.camPos[0] = v.position.x; cb.camPos[1] = v.position.y; cb.camPos[2] = v.position.z;
    cb.camRight[0] = v.view._11; cb.camRight[1] = v.view._21; cb.camRight[2] = v.view._31;
    cb.camUp[0]    = v.view._12; cb.camUp[1]    = v.view._22; cb.camUp[2]    = v.view._32;
    cb.camFwd[0]   = v.view._13; cb.camFwd[1]   = v.view._23; cb.camFwd[2]   = v.view._33;
    cb.screen[0] = float(ctx.internalW); cb.screen[1] = float(ctx.internalH); cb.screen[2] = 1.0f / float(ctx.internalW); cb.screen[3] = 1.0f / float(ctx.internalH);
    cb.p[0][0] = height; cb.p[0][1] = strength; cb.p[0][2] = v.proj._11; cb.p[0][3] = v.proj._22;
    cb.time[0] = items.front().fxTime; cb.time[1] = float(ctx.frameIndex % 64u);
    cb.srv[0] = static_cast<u32>((ctx.depthSrv.ptr - ctx.descriptors->GetGpuHandle(0).ptr) / ctx.descriptors->GetDescriptorSize());
    cb.srv[2] = m_mirSrv;
    cmd->OMSetRenderTargets(1, &ctx.sceneRtv, FALSE, nullptr);
    const D3D12_VIEWPORT fvp{0.0f, 0.0f, float(ctx.internalW), float(ctx.internalH), 0.0f, 1.0f};
    const D3D12_RECT fsc{0, 0, LONG(ctx.internalW), LONG(ctx.internalH)};
    cmd->RSSetViewports(1, &fvp);
    cmd->RSSetScissorRects(1, &fsc);
    if (!put(cb)) return;
    cmd->SetPipelineState(m_mirPso.Get());
    cmd->DrawInstanced(3, 1, 0, 0);
}

} // namespace dx12e::vfx
