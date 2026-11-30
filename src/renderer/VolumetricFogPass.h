#pragma once

#include <directx/d3d12.h>
#include <wrl/client.h>
#include <DirectXMath.h>
#include <memory>
#include <string>

#include "core/Types.h"
#include "renderer/VolumetricFogSettings.h"

namespace dx12e
{
class GraphicsDevice;
class DescriptorHeap;
class ConstantBuffer;

// froxel（frustum-aligned voxel）ボリュメトリックフォグ。
//
// パス構成:
//   ① FogInject_CS    … 媒質（σ_s / σ_t）を 3D テクスチャへ注入
//   ② FogScatter_CS   … 太陽 + CSM（+ クラスタライト）の in-scattering と時間再投影
//   ③ FogIntegrate_CS … Z 方向の解析積分（Hillaire / Frostbite SIGGRAPH 2015）
//   ④ FogComposite    … フルスクリーン三角形 1 枚をブレンドでシーン RT へ合成
//
// ★このクラスは RTV も DSV も 1 個も消費しない。合成は
//   dst.rgb = src.rgb + dst.rgb * src.a（SrcBlend=ONE / DestBlend=SRC_ALPHA）で
//   既存のシーン RT へ直接書くため。メインのルートシグネチャにも
//   PerFrameConstants(b1) にも一切触れない ＝ カスタムシェーダにも自動でフォグがかかる。
//
// 諸元は shaders/fog/FogCommon.hlsli と一致させること（kFroxelX/Y/Z ↔ FROXEL_X/Y/Z）。
class Texture;
class VolumetricFogPass
{
public:
    VolumetricFogPass();
    ~VolumetricFogPass();
    // ★shaders/fog/FogCommon.hlsli の FROXEL_X/Y/Z と一致させること。
    static constexpr u32 kFroxelX = 160;
    static constexpr u32 kFroxelY = 90;
    static constexpr u32 kFroxelZ = 64;

    // BuildVolumes に渡すビュー依存パラメータ。Application::Render がその場で組む。
    struct ViewParams
    {
        DirectX::XMMATRIX view{};          // ジッタなしのビュー行列（非転置）
        DirectX::XMMATRIX prevViewProj{};  // 前フレームの viewProj（ジッタなし・非転置）
        float proj11 = 1.0f;               // 投影行列の _11
        float proj22 = 1.0f;               // 投影行列の _22
        DirectX::XMFLOAT3 cameraPos{};
        DirectX::XMFLOAT3 sunDir{};        // 光が進む方向（PerFrame の lightDir と同義）
        DirectX::XMFLOAT3 sunColor{};      // intensity 乗算済み
        // CSM。cascadeViewProj は Application::m_cascadeViewProj と同じ「非転置」で渡すこと。
        const DirectX::XMFLOAT4X4* cascadeViewProj = nullptr;  // 4 本
        DirectX::XMFLOAT4 cascadeSplits{};
        DirectX::XMFLOAT4 shadowParams{};
        // クラスタードライティング（Step F5）。clusterGrid.w == 0 なら点光源散乱は走らない。
        DirectX::XMFLOAT4 clusterParams{};
        DirectX::XMFLOAT4 clusterGrid{};
        u32   numLights        = 0;      // シーン総灯数（統計用。ループ上限はクラスタのカウント）
        u32   maxPerCluster    = 128;    // cluster::kMaxLightsPerCluster
        bool  physicalUnits    = false;  // 物理ライティング単位（点・スポットを cd の逆二乗で散乱させる。フォワードの UNO_PHYSICAL_LIGHTS と同じ）
        // スポット影。★Application の FrameConstants::spotShadowMatrix と同じ「転置済み」を渡すこと
        //   （未使用スロットは単位行列で埋まっている）。cascadeViewProj だけが非転置なので注意。
        const DirectX::XMFLOAT4X4* spotShadowMatrixTransposed = nullptr;  // 4 本
        float spotShadowTexel  = 0.0f;   // 1/kSpotShadowMapSize
        float pointShadowNear  = 0.1f;
        // ビューポート矩形。★どのフォグシェーダも読んでいない（FogCommon.hlsli:45 の gRect は
        //   宣言だけ）。CB を 1 本で済ませるために枠だけ残っている状態で、
        //   以前ここには「合成時に使う」と書いてあったが嘘だった。
        u32 vpLeft = 0, vpTop = 0, vpW = 1, vpH = 1;
        float nearZ = 0.1f, farZ = 1000.0f;
        // ディスクリプタ（すべて m_srvHeap 上・すでにバインド済みのヒープを前提）
        D3D12_GPU_DESCRIPTOR_HANDLE csmSrv{};            // t0  : Texture2DArray（CSM）
        D3D12_GPU_DESCRIPTOR_HANDLE clusterSrv{};        // t3-5: クラスタライト/インデックス/カウント
        D3D12_GPU_DESCRIPTOR_HANDLE punctualShadowSrv{}; // t6,7: スポット影配列 / ポイント影キューブ配列

        // ▼ W2-C7（version=2 の .cso だけが読む。V1 の経路は 1 つも読まない）。ヒープの添字（バインドレス）。kNoIndex = 無い。
        static constexpr u32 kNoIndex = 0xFFFFFFFFu;
        struct ExtraRead { ID3D12Resource* res = nullptr; D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON; };
        u32 csmSrvIndex = kNoIndex, csmStaticSrvIndex = kNoIndex, clusterSrvIndex = kNoIndex, punctualSrvIndex = kNoIndex;
        u32 cloudShadowSrvIndex = kNoIndex;      // 雲の影マップ（R16F）。今フレーム作られていて cloudShadow が ON のときだけ
        u32 atmosphereSrvBase = kNoIndex;        // AtmosphereRenderer::SrvBlockBase（大気が使えるときだけ）
        u32 ddgiIrradianceIndex = kNoIndex, ddgiDistanceIndex = kNoIndex, ddgiProbeDataIndex = kNoIndex;
        u32 skyCubeSrvIndex = kNoIndex;          // SH L1 を射影する立方体（大気の空キューブ / IBL の環境）
        float skyCubeMip = 2.0f;                 // 射影に引く mip
        float cloudBaseKm = 0.0f, cloudThickKm = 1.0f, cloudShadowStrength = 0.0f;
        bool  ddgiActive = false;                // ambientMode=2 で DDGI を読める
        DirectX::XMFLOAT4 ddgi[10]{};            // FrameConstants の ddgiOrigin / Spacing / Counts / C1 / Scroll0 / Scroll1 / C2 / C3 / Scroll2 / Scroll3
        float ddgiViewBias = 0.0f, ddgiNormalBias = 0.0f, ddgiUnitScale = 1.0f;
        float skyIblIntensity = 1.0f;   // 空の SH に掛ける iblIntensity（DDGI 側は skyScale で焼き込み済み）
        bool  staticCsmValid = false;            // 静的層（C5）のどれかのカスケードが有効
        DirectX::XMFLOAT4X4 staticViewProj[3]{}; // 非転置。パス内で転置する
        DirectX::XMFLOAT4   staticWrap[3]{};     // xy = 窓の UV のずれ / z = そのカスケードが有効(1/0)
        bool  atmosphereOn = false;              // 大気が ON（太陽の色づけ + extendBeyondRange を自動で切る）
        bool  deterministic = false;             // 決定論の撮影: 履歴を捨てて位相を固定
        u32   sliceCount = 64;                   // 実効のスライス数（8..128）
        // 計算で読むために一時的に NON_PIXEL を足すリソース（state = 呼び出し時点の状態。出口で戻す）
        ExtraRead extra[8]{};
        u32 extraCount = 0;
        void AddExtra(ID3D12Resource* r, D3D12_RESOURCE_STATES st) { if (r && extraCount < 8) extra[extraCount++] = {r, st}; }
    };

    void Initialize(GraphicsDevice& device, DescriptorHeap* srvHeap, const std::wstring& shaderDir);
    void Shutdown();

    // シェーダーホットリロード用。PSO のみ作り直す（ルートシグネチャ/ボリューム/CB は不変）。
    void RecreatePipelines(GraphicsDevice& device);

    // カメラのテレポート/シーン切替時に呼ぶ。次の 2 フレームは時間再投影を使わない。
    void InvalidateHistory() { m_warmup = 2; }

    // ①〜③（compute）。呼び出し後、積分済みボリュームは PIXEL_SHADER_RESOURCE 状態。
    // ★compute は PSO を graphics と共有するので、呼び出し側は直後に
    //   グラフィクスのルートシグネチャ / PSO / ディスクリプタヒープを再設定すること。
    void BuildVolumes(ID3D12GraphicsCommandList* cmd, GraphicsDevice& device,
                      const VolumetricFogSettings& s, const ViewParams& v, u32 frameIndex);

    // ④（graphics）。シーン RT がバインドされ、深度が PIXEL_SHADER_RESOURCE の状態で呼ぶ。
    // DSV は不要（ブレンドで書くだけ）。呼び出し側は直後に RootSig/PSO/トポロジを再設定すること。
    void Composite(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE depthSrvGpu,
                   u32 vpLeft, u32 vpTop, u32 vpW, u32 vpH, u32 frameIndex);

    bool IsReady() const { return m_psoInject && m_psoScatter && m_psoIntegrate && m_psoComposite; }

    // 決定論キャプチャ（#31）用。時間ジッタの位相を 0 へ戻す。毎フレーム呼べばジッタが固定され、
    // 時間再投影の履歴が不動点へ収束する＝同じ設定で撮れば同じ絵になる。
    void ResetTemporalPhase() { m_frameCounter = 0; }
    // 3D テクスチャが確保済みか（＝一度でも enabled で BuildVolumes が走ったか）。
    // 「今フレーム BuildVolumes を呼んだか」は呼び出し側がローカルのフラグで持つこと。
    bool VolumesAllocated() const { return m_integrated != nullptr || m_v2X != nullptr; }

    // ---- W2-C7 ----
    // 直近の BuildVolumes が V2 で動いたか（合成が積分のテクスチャを選ぶ。ゴッドレイの自動停止の判定にも使う）。
    bool V2Active() const { return m_v2Active; }
    // 積分の SRV と寸法（StageCtx::fog へ。V2 が動いたフレームだけ有効。ptr==0 は無い）
    D3D12_GPU_DESCRIPTOR_HANDLE IntegratedSrvGpu() const;
    u32  IntegratedSrvIndex() const;
    u32  SliceCount() const { return m_v2Active ? m_v2Z : kFroxelZ; }
    // 診断（MCP get_volumetric_fog）: V2 の 3D テクスチャのバイト数 / 直近フレームの 3D テクスチャの読み書きの回数（froxel 全体 1 回 = 1）
    u64  V2VolumeBytes() const;
    struct V2Stats { float texReads = 0.0f, texWrites = 0.0f; u32 slices = 0; bool varianceClip = false; bool stbn = false; u32 burstLeft = 0; bool historyReset = false; };
    const V2Stats& GetV2Stats() const { return m_v2Stats; }

private:
    // ---- W2-C7: V2 の実装（.cpp）----
    bool EnsureV2(GraphicsDevice& device, u32 sliceCount, ID3D12GraphicsCommandList* cmd);
    bool CreateV2Pipelines(GraphicsDevice& device);
    void BuildVolumesV2(ID3D12GraphicsCommandList* cmd, GraphicsDevice& device,
                        const VolumetricFogSettings& s, const ViewParams& v, u32 frameIndex);
    // enabled になった最初のフレームで 3D テクスチャ 4 枚（28MB）を確保する。
    bool EnsureVolumes(GraphicsDevice& device);
    void Transition(ID3D12GraphicsCommandList* cmd, ID3D12Resource* res,
                    D3D12_RESOURCE_STATES& state, D3D12_RESOURCE_STATES next);

    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_computeRS;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_compositeRS;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoInject;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoScatter;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoIntegrate;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoComposite;

    Microsoft::WRL::ComPtr<ID3D12Resource> m_media;       // .rgb=σ_s .a=σ_t
    Microsoft::WRL::ComPtr<ID3D12Resource> m_scatter[2];  // .rgb=in-scattered radiance .a=σ_t（ピンポン）
    Microsoft::WRL::ComPtr<ID3D12Resource> m_integrated;  // .rgb=累積 in-scattering .a=transmittance

    D3D12_RESOURCE_STATES m_mediaState      = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES m_scatterState[2] = {D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                               D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    D3D12_RESOURCE_STATES m_integratedState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    // SRV ブロック（8 本連続）。レンジ (t1,t2) を組み替えるためにペアを複製してある:
    //   [0]=media [1]=scatter0 / [2]=media [3]=scatter1 / [4]=scatter0 [5]=scatter1 / [6]=integrated [7]=integrated
    u32 m_srvBlock = 0xFFFFFFFFu;
    // UAV ブロック（4 本連続）: [0]=media [1]=scatter0 [2]=scatter1 [3]=integrated
    u32 m_uavBlock = 0xFFFFFFFFu;

    std::unique_ptr<ConstantBuffer> m_fogCB;
    DescriptorHeap* m_srvHeap = nullptr;
    std::wstring    m_shaderDir;

    // ---- W2-C7: V2 ----
    static constexpr u32 kV2BlockSize = 9;   // [0]X SRV [1]X UAV [2]H0 SRV [3]H0 UAV [4]H1 SRV [5]H1 UAV [6]STBN SRV [7]SH SRV [8]SH UAV
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_v2RS;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_v2PsoScatter, m_v2PsoTemporal, m_v2PsoIntegrate, m_v2PsoSh;
    bool m_v2PsoFailed = false;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_v2X;        // 散乱の出力 → 積分の出力（別名で使い回す）
    Microsoft::WRL::ComPtr<ID3D12Resource> m_v2H[2];     // 履歴（読む / 書くのピンポン）
    Microsoft::WRL::ComPtr<ID3D12Resource> m_v2Sh;       // 空の SH L1（64B）
    std::unique_ptr<Texture>               m_v2Stbn;    // STBN（R8 Texture2DArray 64x64x32）。無ければ nullptr
    D3D12_RESOURCE_STATES m_v2XState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES m_v2HState[2] = {D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    D3D12_RESOURCE_STATES m_v2ShState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    bool m_v2StbnReady = false;
    bool m_v2StbnTried = false;
    u32  m_v2Block[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};
    u32  m_v2Gen = 0;
    u32  m_v2Z = 0;
    u32  m_v2Cur = 0;       // 履歴（次）の添字。前 = 1 - m_v2Cur
    u32  m_v2Warmup = 2;
    bool m_v2Active = false;
    std::unique_ptr<ConstantBuffer> m_fogCBV2;
    DirectX::XMFLOAT3 m_lastSunDir{0, -1, 0}, m_lastSunColor{0, 0, 0};
    bool m_haveLastSun = false;
    u32  m_v2Burst = 0;
    V2Stats m_v2Stats;

    u32  m_cur     = 0;   // scatter のピンポン
    u32  m_warmup  = 2;   // >0 の間は履歴を使わない（両スロットが埋まるまで）
    u64  m_frameCounter = 0;
};

} // namespace dx12e
