#pragma once

#include <directx/d3d12.h>
#include <wrl/client.h>
#include <string>

#include "core/Types.h"

namespace dx12e
{

class GraphicsDevice;
class DescriptorHeap;

// 環境キューブから IBL 派生（irradiance / prefiltered / BRDF LUT）を compute で生成し、
// shader-visible SRV ヒープ上に連続3枚(t5,t6,t7)を確保して保持する。
// 環境キューブが無い場合でも 1x1 ダミーを生成し、テーブルは常に bind 可能（hasIBL で分岐）。
class IBLBaker
{
public:
    // 初期化（compute RootSig / 3 PSO 生成）。1回だけ呼ぶ。
    void Initialize(GraphicsDevice& device, const std::wstring& shaderDirW);

    // シェーダーホットリロード用。3 compute PSO のみ作り直す(ルートシグネチャ/リソースは不変のため触らない)。
    void RecreatePipelines(GraphicsDevice& device);

    // 環境キューブ(envCube, SRV は不要・リソースから内部で SRV を作る)から派生を生成。
    // cmdList は記録のみ（Close/Execute/WaitIdle は呼び出し側）。
    // envCube が null の場合は黒ダミーを生成（hasIBL=false 運用）。
    // SRV 連続3枚は srvHeap.AllocateBlock(3) で確保し、先頭=irradiance。
    void Bake(GraphicsDevice& device, ID3D12GraphicsCommandList* cmdList,
              DescriptorHeap& srvHeap, ID3D12Resource* envCube);

    // ---- 増分再ベイク（物理大気 A1）-----------------------------------------------------------------------------
    // Bake で一度焼いた派生（SRV ブロックは作り直さない）を、環境キューブの中身が変わったときに「段ごと」に焼き直す。
    //   stage 0 = irradiance（拡散）/ stage 1..5 = prefilter の mip 0..4（スペキュラ）。BRDF LUT は環境に依らないので焼き直さない。
    //   1 段 = 1 回の Dispatch（数フレームに割って呼ぶ）。各段は「UAV へ遷移 → 書く → PIXEL_SHADER_RESOURCE へ戻す」を 1 回の
    //   呼び出しの中で完結する（フォワードが同フレームで読んでも状態が合う）。envCube は PIXEL_SHADER_RESOURCE 状態で渡すこと。
    //   frameSlot はディスクリプタの 3 面リング用（0..2。GPU が使用中のディスクリプタを書き換えないため）。
    //   Bake 済みで環境キューブの 1 面サイズが Bake 時と同じときだけ true。それ以外は false（呼び出し側は Bake し直す）。
    static constexpr u32 kRebakeStageCount = 6;
    bool  RebakeStage(GraphicsDevice& device, ID3D12GraphicsCommandList* cmdList, DescriptorHeap& srvHeap,
                      ID3D12Resource* envCube, u32 stage, u32 frameSlot);
    // RebakeStage が確保したディスクリプタを返す（Application の終了時 / SRV ブロックを解放するとき）。
    void  FreeRebakeDescriptors(DescriptorHeap& srvHeap);

    // ---- 派生セットの複数持ち（設計書 §4.4。最大 kMaxSets 個。キャッシュの管理は IblSetCache / Application 側）----
    //   各セット = irradiance + prefiltered + 自前の永続 SRV ブロック（6 枚）。BRDF LUT はセット間で共有（1 回だけ焼く）。
    //   Bake は「バックグラウンドで焼く先」（SetBakeTarget。未指定ならアクティブ＝その場で焼き直し）へ書き、終わったらそのセットをアクティブにする。
    //   ★GPU が読んでいるかもしれないセット（直前までアクティブだった物）へ焼いてはいけない。選ぶのは IblSetCache の仕事。
    //   ★SRV ブロックはセットごとに永続（Bake のたびに作り直さない）。呼び出し側は FreeBlock しない（ReleaseSrvBlocks が終了時に返す）。
    static constexpr int kMaxSets = 3;
    // IblSetCache のキー（パス + 焼き込みパラメータ）に混ぜる値。サイズを変えたら別キーになる。
    static constexpr u32 IrradianceSize() { return kIrradianceSize; }
    static constexpr u32 PrefilterSize()  { return kPrefilterSize; }
    static constexpr u32 PrefilterMipCount() { return kPrefilterMips; }
    int   ActiveSet()          const { return m_active; }
    void  SetBakeTarget(int set) { m_target = (set >= 0 && set < kMaxSets) ? set : -1; m_targetMode = true; }
    // 焼かずにアクティブを切り替える（キャッシュヒット）。そのセットが焼き済み（valid）でなければ false。
    bool  ActivateSet(int set);
    // 終了時 / 全作り直し時に、全セットの SRV ブロックを返す。
    void  ReleaseSrvBlocks(DescriptorHeap& srvHeap);

    bool  IsValid()            const { return m_sets[m_active].valid; }
    bool  HasEnvironment()     const { return m_sets[m_active].hasEnv; }
    u32   GetIrradianceSrv()   const { return m_sets[m_active].block; }  // ブロック先頭(=t5)
    float GetMaxPrefilterMip() const { return static_cast<float>(kPrefilterMips - 1); }
    // BRDF LUT（t7。rg = split-sum / b = シーンの方向アルベド）が焼けているか / その SRV（ブロック先頭 + 2）。
    // マルチスキャッタの補償はこれが焼けているときだけ有効にする（未初期化の LUT を読むと金属が真っ白に飛ぶ）。
    bool  IsBrdfLutReady()     const { return m_lutBaked && m_sets[m_active].block != 0xFFFFFFFFu; }
    u32   GetBrdfLutSrv()      const { return m_sets[m_active].block + 2; }

    // ---- W2-C9 / MH-2: BRDF LUT v2（64 x 66。shaders/ibl/IntegrateBRDFV2.hlsl）と V2 用の SRV ブロック ----
    // V1 と同じ並び（irradiance / prefiltered / LUT）で、+2 の位置だけ LUT v2 にしたブロックが同じ連続領域の後半（+3..+5）にある。
    // shadingRevision=2 かつ brdfV2 のビューだけがこちらを張る（RS の DWORD も t7 の宣言も変えない）。V1 のビュー・プレビュー・サムネイル・反射プローブは従来のブロックのまま。
    // LUT v2 が焼けていない（.cso が無い等）ときは false。呼ぶ側は V1 のブロックへ縮退し、フラグも立てない。
    bool  IsBrdfLutV2Ready()   const { return m_lutV2Baked && m_sets[m_active].block != 0xFFFFFFFFu; }
    u32   GetIrradianceSrvV2() const { return m_sets[m_active].block + 3; }   // IBL テーブル（t5, t6, t7）の先頭（V2 の LUT 入り）
    u32   GetBrdfLutSrvV2()    const { return m_sets[m_active].block + 5; }

    // アクティブなセットの SRV ブロック（V1 の 3 枚 + V2 の 3 枚）。★解放は ReleaseSrvBlocks だけ（セットごとの永続ブロック）。
    u32   GetSrvBlockStart()   const { return m_sets[m_active].block; }
    u32   GetSrvBlockCount()   const { return 6; }

    void  Reset();   // Shutdown で device 解放前に呼ぶ

private:
    static constexpr u32 kIrradianceSize = 32;
    static constexpr u32 kPrefilterSize  = 128;
    static constexpr u32 kPrefilterMips  = 5;
    static constexpr u32 kBrdfSize       = 512;
    // LUT の形式。rg = split-sum / b = シーンの方向アルベド（R16G16 だと b が無い）
    static constexpr DXGI_FORMAT kBrdfFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;

    void CreateDerivedResources(GraphicsDevice& device);
    void BakeLutV2Once(GraphicsDevice& device, ID3D12GraphicsCommandList* cmdList, DescriptorHeap& srvHeap);   // Bake の末尾（環境の有無に依らず 1 回）

    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_computeRS;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoIrradiance;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoIrradianceMip;   // 増分再ベイク用（mip 付きの大気環境キューブから軽く畳む。shaders/atmosphere/AtmosphereIrradiance.hlsl）
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoPrefilter;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoBrdf;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoBrdfV2;   // IntegrateBRDFV2_CS（無くても動く。V2 の LUT が無いだけ）

    // 派生セット（irradiance + prefiltered）。state は 2 枚の現在ステート（Bake は何度も呼ばれるので毎回見て遷移する）
    struct DerivedSet
    {
        Microsoft::WRL::ComPtr<ID3D12Resource> irradiance;
        Microsoft::WRL::ComPtr<ID3D12Resource> prefiltered;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        u32  block = 0xFFFFFFFFu;     // 永続の SRV ブロック（6 枚）。初回の Bake で確保
        u32  bakedEnvSize = 0;        // 最後の Bake の環境キューブ 1 面サイズ（RebakeStage の定数と対応）
        bool valid  = false;
        bool hasEnv = false;
    };
    DerivedSet m_sets[kMaxSets];
    int m_active = 0;
    int m_target = -1;
    bool m_targetMode = false;   // 一度でも SetBakeTarget を使った baker は、毎回 Acquire した先へ焼く（アクティブへのその場焼きを禁止）
    u32 CbSlotBase(int set) const { return static_cast<u32>(set) * 8u; }   // m_cbUpload のセットごとのスロット先頭（0..5 を使う）
    void EnsureSetBlock(GraphicsDevice& device, DescriptorHeap& srvHeap, int set);
    // BRDF LUT（共有）を 1 回だけ焼く。環境に依らない。
    void BakeLutOnce(GraphicsDevice& device, ID3D12GraphicsCommandList* cmdList, DescriptorHeap& srvHeap);
    D3D12_RESOURCE_STATES m_lutState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    Microsoft::WRL::ComPtr<ID3D12Resource> m_brdfLut;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_brdfLutV2;   // 64 x 66 RGBA16F（本体 64 x 64 + 行 64 の平均 + 予約の行）
    // constants 用 upload バッファ（Dispatch ごとに別オフセット）
    Microsoft::WRL::ComPtr<ID3D12Resource> m_cbUpload;

    // RecreatePipelines 用に保持
    std::wstring m_shaderDir;

    u32  m_rebakeBlock = 0xFFFFFFFFu;  // RebakeStage 用: (env SRV 1 + UAV 6) × 3 面ぶん。遅延確保
    bool m_lutRebake = false;     // シェーダのホットリロード後、次の Bake で LUT を焼き直す（焼き済みフラグは保つ）
    bool m_lutV2Rebake = false;
    bool m_lutV2Baked = false;   // LUT v2 を焼いたか（環境に依らない。1 回だけ）
    D3D12_RESOURCE_STATES m_lutV2State = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    bool m_lutBaked = false;   // BRDF LUT を一度でも焼いたか（環境に依らない。環境無しの Bake でも焼く）
    bool m_initialized = false;
};

} // namespace dx12e
