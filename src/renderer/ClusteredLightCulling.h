#pragma once

#include <directx/d3d12.h>
#include <wrl/client.h>
#include <DirectXMath.h>
#include <string>

#include "core/Types.h"
#include "renderer/ClusterMath.h"
#include "renderer/ClusterTableLayout.h"

namespace dx12e
{
class GraphicsDevice;
class DescriptorHeap;

// クラスタードライティング（Forward+）のライトカリング。
//
// compute 2 パス:
//   ① ClusterBuild_CS  … 16x9x24=3456 クラスタの AABB を view 空間で構築（Z は指数分割）
//   ② ClusterCull_CS   … 球 vs AABB（スポットは円錐追加）でライトをクラスタへ割り当て
//
// 結果は固定ストライドのインデックスリスト + クラスタ毎カウント。フォワード PS は
// slot kSlotClusterSRV のディスクリプタテーブル（t13,t14,t15）から読む。
//
// ★このテーブルは AllocateBlock(7) で確保してある。t13,t14,t15 に続く 4 本は
//   デカール（計画06）が t18,t19,t20,t21 として相乗りするための予約枠。
//   後からテーブルを広げるとルートシグネチャの再作成が全 PSO に波及するので最初から 7 で取る。
//   予約枠は「必ず有効なディスクリプタ」で埋めておくこと（DATA_VOLATILE でも
//   ディスクリプタ自体は静的扱いで、テーブルを Set した時点で初期化済みが要求される）。
class ClusteredLightCulling
{
public:
    // グリッド定数は src/renderer/ClusterMath.h（= shaders/forward/ClusterCommon.hlsli）に集約。
    static constexpr u32 kClusterCount        = cluster::kClusterCount;
    static constexpr u32 kMaxLightsPerCluster = cluster::kMaxLightsPerCluster;
    static constexpr u32 kMaxSceneLights      = cluster::kMaxSceneLights;

    // ディスクリプタテーブルの本数（正本は renderer/ClusterTableLayout.h。t13..15 + デカール + DDGI + 将来分の全 28 本）。
    // ★slot11 のテーブルは「新機能の SRV が相乗りする場所」。増やすときは renderer/ClusterTableLayout.h の
    //   表だけを直す（RootSignature.cpp のレンジはそこから生成される）。将来分（t35 以降）も含めた全長を確保する。
    static constexpr u32 kSrvTableSize = kClusterTableCount;
    // DDGI の irradiance アトラス（t22）/ 距離モーメント（t23）のテーブル内オフセット。
    static constexpr u32 kDdgiSrvOffset     = 7;
    static constexpr u32 kDdgiDistSrvOffset = 8;
    // DDGI のプローブデータ（t30。GI モード New の再配置オフセット + 状態）。
    static constexpr u32 kDdgiProbeSrvOffset = 9;
    // スポットのクッキー配列（t31。Texture2DArray）/ IES テクスチャ（t32。Texture2D 縦角 × 行）。
    static constexpr u32 kCookieSrvOffset = 10;
    static constexpr u32 kIesSrvOffset    = 11;
    // 反射プローブ: キューブ配列（t33。TextureCubeArray）/ プローブ情報（t34。StructuredBuffer<ReflProbeGpu>）。
    static constexpr u32 kReflProbeCubeSrvOffset = 12;
    static constexpr u32 kReflProbeInfoSrvOffset = 13;
    // 手書きのオフセットが宣言表とずれたらビルドを落とす。
    static_assert(kDdgiSrvOffset == ClusterTableOffsetOf(22) && kDdgiDistSrvOffset == ClusterTableOffsetOf(22) + 1);
    static_assert(kDdgiProbeSrvOffset == ClusterTableOffsetOf(30));
    static_assert(kCookieSrvOffset == ClusterTableOffsetOf(31) && kIesSrvOffset == ClusterTableOffsetOf(32));
    static_assert(kReflProbeCubeSrvOffset == ClusterTableOffsetOf(33) && kReflProbeInfoSrvOffset == ClusterTableOffsetOf(34));
    static_assert(kClusterTableExisting == 14 && ClusterTableOffsetOf(35) == kClusterTableExisting);
    // 型つきのヌル SRV（リソース無し。読むと 0）を dst へ書く。テーブルは Set の時点で全数が初期化済みである
    // ことをデバッグレイヤが要求するので、未使用の枠を DummyKind に合わせてこれで埋める（W05-24）。
    static void WriteDummySrv(ID3D12Device* dev, DummyKind kind, D3D12_CPU_DESCRIPTOR_HANDLE dst);
    // フレーム多重化数（FrameResources::kFrameCount と一致させること）。
    static constexpr u32 kFrameCount = 3;

    // shaders/forward/ClusterCommon.hlsli の ClusterLight と完全一致（64B）。
    struct LightGPU
    {
        DirectX::XMFLOAT3 position;    float range;
        DirectX::XMFLOAT3 color;       float type;        // 0=point / 1=spot
        DirectX::XMFLOAT3 direction;   float cosOuter;
        float             cosInner;    float sinOuter;
        float             shadowIndex; float sourceRadius;   // sourceRadius: 光源の半径[m]（物理ライティング単位の .cso だけが読む。HLSL 側の名前は _pad）
        // ▼ スポットのクッキー / IES / ローカル光コンタクトシャドウ（後半 32B）。point / 未使用は index=-1。
        float             cookieIndex; float iesIndex;
        float             cookieStrength; float contactChannel;
        DirectX::XMFLOAT3 axisRight;   float cookieTanOuter;
    };
    static_assert(sizeof(LightGPU) == 96, "ClusterLight must be 96 bytes (ClusterCommon.hlsli)");

    void Initialize(GraphicsDevice& device, DescriptorHeap* srvHeap, const std::wstring& shaderDir);
    void Shutdown();

    // シェーダーホットリロード用。PSO のみ作り直す。
    void RecreatePipelines(GraphicsDevice& device);

    // CPU が集めたライト列を UPLOAD リングへ書く。戻り値は実際に書けた灯数（kMaxSceneLights で頭打ち）。
    u32 UploadLights(const LightGPU* lights, u32 count, u32 frameIndex);

    // ===== クラスタードを使わないビュー（副ビュー / 正射 / render_clustered=0）のライト添字リング =====
    // CPU が選んだ「そのビューに効く最大 kFallbackMaxLights 灯」の添字を、フレームごとの UPLOAD バッファ
    // （StructuredBuffer<uint>、t50 = kSlotClusterSRV のテーブルの 28 本目）へ書く。ビューごとに 64 個ずつのスロット。
    // frameStamp はフレームごとに変わる値（変わったらそのフレームのスロットを先頭から取り直す）。
    // 戻り値は base（シェーダが g_fallbackLightIndex[base + k] を引く）。スロットが無い / 未初期化なら 0xFFFFFFFF
    // （呼び出し側は従来の先頭 64 灯へ戻す。警告は 1 度だけ出す）。
    static constexpr u32 kFallbackRingSrvOffset = 27;
    u32 AllocFallbackIndices(u32 frameIndex, u64 frameStamp, const u32* indices, u32 count);

    // AABB 構築 + カリングを 1 回で。呼び出し後、index/count は PIXEL_SHADER_RESOURCE 状態。
    // view はジッタなしのビュー行列（非転置）。proj11/proj22 は投影行列の _11/_22。
    void Dispatch(ID3D12GraphicsCommandList* cmd, DirectX::FXMMATRIX view,
                  float proj11, float proj22,
                  float zNear, float zFarCluster, float zFarCamera,
                  u32 numLights, u32 frameIndex);

    // Dispatch をスキップしたフレームでも、テーブルをバインドする前に呼ぶ
    // （UAV → PIXEL_SHADER_RESOURCE 遷移。既に読取状態なら no-op）。
    void EnsureReadable(ID3D12GraphicsCommandList* cmd);

    // フォワードパスの kSlotClusterSRV へ渡す GPU ハンドル（テーブル先頭 = t13）。
    D3D12_GPU_DESCRIPTOR_HANDLE GetSrvTable(u32 frameIndex) const;
    // 上と同じものの SRV index 版（ダミーバインドしたい呼び出し側用）。
    u32 GetSrvTableIndex(u32 frameIndex) const;

    bool IsReady() const
    {
        if (!m_psoCull || !m_psoBuild) return false;
        for (u32 f = 0; f < kFrameCount; ++f)
            if (m_srvBlock[f] == 0xFFFFFFFFu) return false;
        return true;
    }

private:
    void EnsureUavState(ID3D12GraphicsCommandList* cmd);

    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoBuild;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoCull;

    Microsoft::WRL::ComPtr<ID3D12Resource> m_aabbBuf;    // DEFAULT / UAV のみ（PS からは読まない）
    Microsoft::WRL::ComPtr<ID3D12Resource> m_indexBuf;   // DEFAULT / UAV + SRV
    Microsoft::WRL::ComPtr<ID3D12Resource> m_countBuf;   // DEFAULT / UAV + SRV
    Microsoft::WRL::ComPtr<ID3D12Resource> m_lightBuf[kFrameCount];   // UPLOAD リング
    u8*  m_lightMapped[kFrameCount] = {};
    Microsoft::WRL::ComPtr<ID3D12Resource> m_fbBuf[kFrameCount];       // フォールバックの添字リング（UPLOAD）
    u32* m_fbMapped[kFrameCount] = {};
    u64  m_fbStamp[kFrameCount]  = {~0ull, ~0ull, ~0ull};
    u32  m_fbUsed[kFrameCount]   = {};                                  // 今フレームに配ったスロット数
    bool m_fbWarned = false;

    DescriptorHeap* m_srvHeap = nullptr;
    u32  m_srvBlock[kFrameCount] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};

    D3D12_RESOURCE_STATES m_indexState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES m_countState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    std::wstring m_shaderDir;
};

} // namespace dx12e
