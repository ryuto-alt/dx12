#pragma once

#include <Windows.h>

#include <directx/d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <D3D12MemAlloc.h>

#include <memory>
#include <string>

#include "core/Types.h"

namespace dx12e
{

class Window;
struct DeviceCaps;   // W05-04（DeviceCaps.h）。120 TU に include を広げないよう前方宣言とポインタだけで持つ

// デバイス作成時のオプション（W05-03 で形を確定。W05-05 の DRED が dred を読む）。
struct GraphicsDeviceOptions
{
    bool dred = true;   // DRED（自動ブレッドクラム + ページフォールト情報）。--no-dred で false
    // true なら、初期化の直後に GPU の最低条件（graphics/GpuRequirements.h）を確かめ、足りなければ gpureq::UnsupportedGpuError を投げる。
    // Application（エディタ・配布ゲーム）だけが true にする。単体テストは false のまま（足りなくてもログだけ）。
    bool enforceGpuRequirements = false;
};

class GraphicsDevice
{
public:
    GraphicsDevice();   // .cpp で定義（unique_ptr<DeviceCaps> が不完全型のため）
    ~GraphicsDevice();

    GraphicsDevice(const GraphicsDevice&) = delete;
    GraphicsDevice& operator=(const GraphicsDevice&) = delete;

    void Initialize(Window& window, const GraphicsDeviceOptions& options = GraphicsDeviceOptions{});

    ID3D12Device5*      GetDevice()      const { return m_device.Get(); }
    // F1 以降（Enhanced Barriers など）が使う新しいインターフェース。取れなければ nullptr。
    ID3D12Device10*     GetDevice10()    const { return m_device10.Get(); }
    // 「自動」の品質（renderer/QualityAuto.h）が段を決める材料。
    const std::string&  GetGpuName()            const { return m_gpuName; }
    u64                 GetDedicatedVramBytes() const { return m_dedicatedVramBytes; }
    bool                IsIntegratedGpu()       const { return m_integratedGpu; }   // メモリを CPU と共有する（UMA）
    // W05-04 で中身が入る（DeviceCaps.h を include した TU だけが型を使える）。
    const DeviceCaps*   GetCaps()        const { return m_caps.get(); }
    const GraphicsDeviceOptions& GetOptions() const { return m_options; }
    IDXGIFactory6*      GetFactory()     const { return m_factory.Get(); }
    D3D12MA::Allocator* GetAllocator()   const { return m_allocator; }
    // 「DXR が何かしら使える」だけの弱い判定（Tier 1.0 でも true）。
    // ★レイトレのパスを分岐させるなら必ず SupportsInlineRaytracing() を使うこと。
    bool                IsDxrSupported() const { return m_dxrSupported; }

    // --- DXR ケーパビリティ（計画09 Step 0）------------------------------------
    // Tier の実値。TIER_1_0 では RayQuery（inline raytracing）が使えないため、
    // ブール値ひとつでは分岐できない（GTX 10 系のドライバフォールバックが TIER_1_0）。
    D3D12_RAYTRACING_TIER GetRaytracingTier()    const { return m_raytracingTier; }
    // ランタイム/ドライバが報告する最高シェーダモデル。RayQuery は SM 6.5 必須。
    D3D_SHADER_MODEL      GetHighestShaderModel() const { return m_highestShaderModel; }

    // ★DXR パスの唯一のゲート。Tier 1.1 以上 かつ SM 6.5 以上。
    //   （RayQuery = DXR 1.1 inline raytracing。dxc 1.8 で cs_6_4/ps_6_4 は
    //     "Opcode AllocateRayQuery not valid" で落ちることを実測済み）
    bool SupportsInlineRaytracing() const
    {
        return m_raytracingTier >= D3D12_RAYTRACING_TIER_1_1
            && m_highestShaderModel >= D3D_SHADER_MODEL_6_5;
    }
    // SM 6.6（ResourceDescriptorHeap[] のバインドレス）。計画09 Step 5 以降で使う。
    bool SupportsBindlessSm66() const { return m_highestShaderModel >= D3D_SHADER_MODEL_6_6; }
    // ★SM 6.6 Dynamic Resources（ResourceDescriptorHeap[]）の必要十分条件。
    //   仕様が要求するのは「SM 6.6 以上」かつ「Resource Binding Tier 3」の 2 つだけで、
    //   Agility SDK も OS バージョン条件も要らない（Win11 の in-box ランタイムに入っている）。
    //   出典: DirectX-Specs HLSL_SM_6_6_DynamicResources
    //   「must be supported on devices that support both D3D12_RESOURCE_BINDING_TIER_3
    //     and D3D_SHADER_MODEL_6_6」
    bool SupportsDynamicResources() const
    {
        return m_highestShaderModel  >= D3D_SHADER_MODEL_6_6
            && m_resourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3;
    }
    D3D12_RESOURCE_BINDING_TIER GetResourceBindingTier() const { return m_resourceBindingTier; }
    // メッシュシェーダ（D3D12_OPTIONS7.MeshShaderTier >= 1）。仮想ジオメトリ P3 のラスタが使う。
    //   ★SM 6.5 以上も要る（ms_6_5 / as_6_5）。環境変数 DX12_DISABLE_MESHSHADER=1 で「非対応」に落とせる（縮退検証用。DX12_DISABLE_DXR と同じ流儀）。
    //   非対応のとき VG はラスタせず、プロキシ（従来経路）が描かれる。Agility SDK は不要（in-box ランタイム）。
    bool SupportsMeshShaders() const { return m_meshShaderTier != D3D12_MESH_SHADER_TIER_NOT_SUPPORTED && m_highestShaderModel >= D3D_SHADER_MODEL_6_5; }
    D3D12_MESH_SHADER_TIER GetMeshShaderTier() const { return m_meshShaderTier; }
    // DXR 1.2（SER / OMM）。v1 のスコープ外。将来の判断材料としてログに出すだけ。
    bool SupportsDxr12()      const { return m_raytracingTier >= D3D12_RAYTRACING_TIER_1_2; }
    bool SupportsReordering() const { return m_serActuallyReorders; }
    // 実際に作成できたフィーチャーレベル。12_1 を無条件要求せず高い順に落とすため、
    // FL 12_0 止まりの GPU（AMD GCN/Polaris、Intel Gen9 など）でも起動できる。
    D3D_FEATURE_LEVEL GetFeatureLevel() const { return m_featureLevel; }

private:
    void QueryCapabilities();
    void CheckGpuRequirements();   // QueryCapabilities の後。DX12_SKIP_GPU_REQUIREMENTS=1 で省ける（開発・検証用）

    Microsoft::WRL::ComPtr<ID3D12Device5>  m_device;
    Microsoft::WRL::ComPtr<ID3D12Device10> m_device10;
    std::unique_ptr<DeviceCaps>            m_caps;   // 型は不完全。デストラクタは .cpp で定義
    GraphicsDeviceOptions                  m_options;
    Microsoft::WRL::ComPtr<IDXGIFactory6>  m_factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter1>  m_adapter;
    D3D12MA::Allocator*                    m_allocator = nullptr;
    std::string                            m_gpuName;     // UTF-8（起動条件のメッセージ用）
    std::string                            m_gpuDriver;   // 表示用ドライバ版
    u64                                    m_dedicatedVramBytes = 0;
    bool                                   m_integratedGpu = false;
    D3D_FEATURE_LEVEL                      m_featureLevel = D3D_FEATURE_LEVEL_11_0;
    bool                                   m_dxrSupported = false;
    D3D12_RAYTRACING_TIER                  m_raytracingTier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
    D3D_SHADER_MODEL                       m_highestShaderModel = D3D_SHADER_MODEL_6_0;
    D3D12_RESOURCE_BINDING_TIER            m_resourceBindingTier = D3D12_RESOURCE_BINDING_TIER_1;
    D3D12_MESH_SHADER_TIER                 m_meshShaderTier = D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
    bool                                   m_serActuallyReorders = false;
};

} // namespace dx12e
