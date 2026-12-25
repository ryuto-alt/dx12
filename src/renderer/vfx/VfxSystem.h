#pragma once
// ===========================================================================
// VfxSystem（W1-BD4 / UnoFX）: GPU リソース、アセットの読み込み、インスタンスの管理、シミュレーションと描画の記録。
//   VfxFeature（IRenderFeature）が Stage ごとに Update / Draw を呼ぶ。
//   * VfxComponent を持つエンティティが 1 つも無く、インスタンスも無いフレームは、コマンドを 1 つも記録しない
//     （GPU リソースも最初の 1 個が現れるまで作らない）。
//   * 粒子は 1 本のプール（kPoolCapacity 個）の中の、インスタンスごとの連続区間（リング）に置く。
// ===========================================================================
#include <directx/d3d12.h>
#include <wrl/client.h>

#include <chrono>
#include <future>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <vector>

#include <entt/entt.hpp>

#include "core/Types.h"
#include "renderer/RenderStageHooks.h"
#include "renderer/vfx/VfxAsset.h"
#include "renderer/vfx/VfxLayers.h"
#include "renderer/vfx/VfxLowRes.h"
#include "renderer/vfx/VfxLowResMath.h"
#include "renderer/vfx/VfxRuntime.h"
#include "renderer/vfx/VfxScreenPass.h"
#include "renderer/vfx/VfxSort.h"
#include "renderer/vfx/VfxSortGpu.h"
#include "renderer/vfx/VfxSpawnMath.h"

namespace dx12e
{
struct VfxComponent;
}

namespace dx12e::vfx
{

class VfxSystem
{
public:
    VfxSystem();
    ~VfxSystem();

    void Update(StageCtx& ctx);   // AfterDepthPrepass（主ビューだけ）
    void Draw(StageCtx& ctx);     // AfterTranslucent（どのビューでも。kViewParticles を持たないビューは何もしない）
    u64  VramBytes() const { return m_vram + m_screenPass.VramBytes(); }
    // 今フレーム、このステージで記録するものがあるか（false ならコマンドを 1 つも出さなくてよい）。
    //   lane C の FeatureRegistry が IRenderFeature::Active(Stage) を足したら、VfxFeature がこれを返す（needs_other_lane 参照）。
    bool WantsUpdate() const;
    bool WantsDraw() const;
    bool WantsScreen() const;            // 画面の反応（screen[]）が今フレームあるか
    void DrawScreen(StageCtx& ctx);      // PostPostUber: 最終の絵へ揺れ・閃光などを掛ける

    // ---- W2-D3 ----
    // 速度を書くエミッタ（velocity.write）が 1 つ以上あるか。BeforeShadows で速度プリパスを要求するかの判定
    bool WantsVelocity() const;
    void RequestVelocity(StageCtx& ctx);   // BeforeShadows（主ビューだけ）: ctx.RequestVelocityPrepass()
    // リアクティブマスクの被覆（K8。PI-03 の ReactiveMaskFeature が vfx::DrawReactiveCoverage 経由で呼ぶ）。描いたら true。VFX が無い / 今フレーム描いていない: false
    bool DrawCoverage(StageCtx& ctx, D3D12_CPU_DESCRIPTOR_HANDLE r8Rtv, float reactiveScale);
    // 今動いているシステム（1 つだけ。VfxCoverage.cpp が引く）。無ければ nullptr
    static VfxSystem* Active();

private:
    struct AssetEntry
    {
        bool        ok = false;
        std::string error;
        VfxAsset    asset;
        struct Em { u32 initStart = 0, initCount = 0, updStart = 0, updCount = 0; float maxLife = 1.0f; float endSize = 0.0f; };
        std::vector<Em> em;
        u64 hash = 0;   // ファイル内容のハッシュ（再読み込みの判定）
        u32 gen = 0;    // 最後に内容を見直したときのアセット世代
        bool psoReady = false;   // layers の PSO が全部出来た
    };

    struct Instance
    {
        entt::entity entity = entt::null;
        u32          emitter = 0;
        std::string  assetPath;
        u32          base = 0, cap = 0, statSlot = 0;
        SpawnClock   clk;
        float        prevPos[3] = {0, 0, 0};
        bool         havePrev = false;
        bool         paused = false;
        bool         finished = false;
        bool         touched = false;
        bool         fresh = true;   // 確保直後（最初の Update で範囲をクリアする）
        u32          seed = 0;
        bool         lit = false;    // VfxComponent::lights
    };

    // layers / lights / events を持つアセットの、エンティティごとの時計（粒子のインスタンスと同じ進み方・seek・一時停止）
    struct FxInstance
    {
        std::string         assetPath;
        u32                 seed = 0;       // VfxComponent::seed
        u32                 lookSeed = 0;   // 置いた物ごとに違う種（LookSeed）
        double              time = 0.0;
        bool                paused = false;
        bool                lit = false;        // VfxComponent::lights（false なら lights を足さない）
        bool                screen = false;     // VfxComponent::screen
        bool                finished = false;   // loop:false で duration を過ぎた
        bool                touched = false;
        DirectX::XMFLOAT4X4 world{};
    };
    FxInstance& TouchFx(entt::entity e, const std::string& path, const VfxAsset& a, u32 seed, bool autoplay, const std::string& name, const DirectX::XMMATRIX& world);
    static std::vector<ClusterLight> ActiveLights(const FxInstance& fx, const VfxAsset& a, u32 shadowBase = 0);   // 今の時刻に光っている lights（ワールド。揺らぎと envelope 済み）
    void AppendLights(StageCtx& ctx) const;                            // Update の最後: lights を今フレームのクラスタへ足す
    u32 CountActiveLayers() const;                                     // 今の時刻に見えるレイヤーの数（画面外も含む）
    std::vector<LayerItem> CollectLayers(const ViewDesc& v) const;     // 今の時刻に見えるレイヤー（並べ替え済み）
    std::vector<AroundLight> CollectAround() const;                    // 立体の煙が受けるまわりの灯りの候補（場面の点光源・スポットと、全エフェクトの lights）
    ScreenState EvaluateScreen(const ViewDesc& v) const;               // 今の時刻の画面の反応（全エフェクトの合計）
    void DrawParticles(StageCtx& ctx);

    // ---- 初期化 ----
    bool EnsureGpu(StageCtx& ctx, bool wait);   // wait=true: カール場の生成を待つ（seek / 決定論キャプチャ）。false: 未了なら今フレームは見送る
    void FailGpu(const std::string& reason);    // 失敗を記録・ログ・統計へ出す（1 回だけ）
    bool CreatePipelines(ID3D12Device* dev);   // 裏のスレッド
    void Preload(StageCtx& ctx);   // 先読みの要求を 1 コマに少しずつ進める（主スレッドは待たない）
    bool CreateBuffers(ID3D12Device* dev, StageCtx& ctx);
    bool CreateCurlField(ID3D12Device* dev, ID3D12GraphicsCommandList* cmd, StageCtx& ctx, const std::vector<u16>& half);

    // ---- フリップブックのテクスチャ（BD7）----
    struct FlipTex
    {
        bool ok = false;
        std::string error;
        u32  gen = 0;                 // 失敗の再試行判定（アセット世代）
        Microsoft::WRL::ComPtr<ID3D12Resource> res;
        u32  srv = 0xFFFFFFFFu;
        u32  w = 0, h = 0, bpp = 4, dxgi = 0;
    };
    FlipTex* GetFlipTex(StageCtx& ctx, const std::string& path);                 // Update で呼ぶ（アップロードのコマンドを記録する）
    void     PrepareFlipbook(StageCtx& ctx, const RenderDesc& r);
    const FlipTex* FindFlipTex(const std::string& path) const;
    bool     BindFlipbook(const RenderDesc& r, bool lit, u32 out[24], const StageCtx& ctx) const;   // false = テクスチャが足りない（スプライトへ縮退）

    // ---- アセット / インスタンス ----
    AssetEntry* GetAsset(const std::string& path);
    Instance*   FindOrCreate(entt::entity e, u32 emitter, const std::string& assetPath, u32 cap, u32 seed, bool autoplay);
    void        Release(Instance& inst);
    bool        AllocRange(u32 size, u32& base);
    void        FreeRange(u32 base, u32 size);

    // ---- 記録 ----
    // 1 ステップぶんの計画（CPU で放出数を決め、定数を作る。GPU への記録は Execute がフェーズごとにまとめて行う）
    struct PendingStep
    {
        u32  cb[36] = {};
        u32  simCount = 0, emitCount = 0;
        bool statClear = false;
    };
    struct Work { Instance* in = nullptr; bool clear = false; std::vector<PendingStep> steps; };
    void BeginCompute(StageCtx& ctx);
    // 主ビューの深度・行列をシミュレーションへ渡す（SimViewCB。b1）。work が空なら呼ばない。深度を読むなら RequireDepth で DEPTH_READ を含む状態にする
    void UploadSimView(StageCtx& ctx, bool withDepth = true);
    // ---- グローバルソート（W2-D2）----
    bool CreateSortResources(ID3D12Device* dev);
    void RecordSort(StageCtx& ctx, bool simViewReady);          // Update（主ビュー）: キー列の作成と並べ替え。VfxSim のスコープの中
    void DrawSorted(StageCtx& ctx, bool hasDepth, u32 depthIdx);   // Draw（主ビュー）: ソート済みの描画（半解像度の組 -> 合成 -> 全解像度の組 -> 速度の組）
    // W2-D3: ソート済みの描画の 1 本（組 = GroupCB.x。0 全解像度 / 1 半解像度 / 2 すべて / 3 速度）
    void BindSortedCommon(StageCtx& ctx, D3D12_GPU_VIRTUAL_ADDRESS instVa);
    void ExecSortedGroup(ID3D12GraphicsCommandList* cmd, u32 group, u32 minmaxSrv, float covScale);
    bool EnsureLowRes(StageCtx& ctx);
    // vfx_probe: 全インスタンスの範囲を読み戻しへ積む / 数フレーム後に取り出す
    void RecordProbeCopy(ID3D12GraphicsCommandList* cmd);
    void PollProbe();
    PendingStep PlanStep(Instance& inst, const AssetEntry& a, const EmitterDesc& em, const AssetEntry::Em& aem,
                         const float rows[12], const float curPos[3], double stepDt, bool isLast, float emissionMul);
    void Execute(StageCtx& ctx, std::vector<Work>& work);
    void UavBarrier(ID3D12GraphicsCommandList* cmd, ID3D12Resource* r);
    void Transition(ID3D12GraphicsCommandList* cmd, ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to);
    void PublishStats(ID3D12GraphicsCommandList* cmd);

    // ---- GPU ----
    bool m_gpuBase = false, m_gpuFailed = false, m_gpuReady = false;
    std::string m_gpuError;
    PsoQueue::Handle m_pipeJob, m_sortJob;   // 基本のパイプラインとソートの一式を裏で作る（終わるまで m_gpuBase は false）
    bool m_pipeOk = false, m_sortOk = false;
    std::vector<PreloadRequest> m_preload;   // 残りの先読み
    u32 m_preloadCount = 0;
    std::chrono::steady_clock::time_point m_preloadStart;
    std::future<std::vector<u16>> m_curlFuture;   // カール場は別スレッドで生成（初回の VFX 配置でのヒッチを避ける）
    u32 m_assetGen = 0;                            // Runtime のアセット世代（変わったら内容を見直す）
    bool m_opsFullWarned = false, m_poolWarned = false;
    u32  m_statsDirty = 0;                         // 統計の読み戻しを続けるフレーム数（計算した後の 4 フレーム）
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_simRS, m_drawRS;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoEmit, m_psoSim, m_psoClear, m_psoStatClear, m_psoDraw, m_psoFlip;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_pool, m_stats, m_opsUpload, m_curl, m_dummyDepth;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_readback[4];
    Microsoft::WRL::ComPtr<ID3D12Resource> m_simViewUpload;   // SimViewCB の 3 本のリング（256B 刻み）
    u8*   m_simViewMapped = nullptr;
    u32   m_simViewRing = 0;
    D3D12_GPU_VIRTUAL_ADDRESS m_simViewVa = 0;
    u64   m_computeSerial = 0;
    // vfx_probe の読み戻し（1 枚だけ。新しい要求が来たら作り直す）
    struct ProbeRange { u32 entity = 0, emitter = 0, cap = 0, count = 0; u64 offset = 0; };
    Microsoft::WRL::ComPtr<ID3D12Resource> m_probeRb;
    std::vector<ProbeRange> m_probeRanges;
    u32   m_probeCopyFrame = 0;
    u64   m_probeSerial = 0;
    bool  m_probePending = false;
    GOp*  m_opsMapped = nullptr;
    u32   m_opsUsed = 0;
    u32   m_curlSrv = 0xFFFFFFFFu, m_dummyDepthSrv = 0xFFFFFFFFu;
    u32*  m_readbackMapped[4] = {nullptr, nullptr, nullptr, nullptr};
    u32   m_readbackWritten = 0;
    D3D12_RESOURCE_STATES m_poolState = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES m_statsState = D3D12_RESOURCE_STATE_COMMON;
    u64   m_vram = 0;
    bool  m_computeBound = false;

    // ---- ソート（W2-D2）----
    bool m_sortAvail = false;                      // パイプライン / バッファが揃っている（無ければ従来の経路だけ）
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_sortRS, m_sortedDrawRS;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoSort[kSortPsoCount], m_psoSorted, m_psoSortedDepth;
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> m_drawSig;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_sortKeys, m_sortMeta, m_sortInstUpload, m_drawInstUpload;   // キー（64k x 8B）、件数と DRAW の引数、表（3 本のリング）
    u8*   m_sortInstMapped = nullptr;
    u8*   m_drawInstMapped = nullptr;
    u32   m_sortRing = 0;
    u32   m_sortSlot = 0;                          // 今フレームの Update が使ったリングの枠（Draw が同じ枠の表を作る）
    D3D12_RESOURCE_STATES m_keysState = D3D12_RESOURCE_STATE_COMMON, m_metaState = D3D12_RESOURCE_STATE_COMMON;
    bool  m_sortRecorded = false;                  // Update が今フレームのキー列を作った（Draw が主ビューで 1 回だけ消費する）
    std::vector<u64> m_sortedKeys;                 // ソート済みのインスタンス（m_instances の鍵。instIdx の順）
    u32   m_sortN = 0, m_sortOverflow = 0;         // 今の並べる件数、従来の経路へ回したインスタンスの数
    bool  m_sortOverflowWarned = false;

    // ---- 半解像度の合成・速度・被覆（W2-D3）----
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoSortedHalf, m_psoVelocity, m_psoCoverage;   // 半解像度の RT / 速度の RT / 反応マスク（R8）へ描く、ソート済みの描画の版
    LowRes m_lowRes;
    bool   m_lowResWarned = false;
    bool   m_physicalLights = false;               // 場面が物理ライティング単位（Update が毎フレーム読む）
    bool   m_halfRes = false;                      // 品質プリセットの vfx.halfRes（Update が毎フレーム読む）
    u32    m_covAge = 1000;                        // 被覆の口が最後に呼ばれてからの RecordSort の回数（呼ばれた直後 0）。加算を group の経路へ入れる判断に使う
    float  m_lastDt = 0.0f;                       // 前の位置の復元に使う dt（直近の Update の実時間 dt）
    DirectX::XMFLOAT4X4 m_prevViewProj{};          // 前フレームの主ビューのジッタなし viewProj
    bool   m_havePrevViewProj = false;
    u32    m_statHalf = 0, m_statVelocity = 0;     // 今フレームの半解像度の組 / 速度を書く組のインスタンス数
    bool   m_statLowResActive = false, m_statLowResFallback = false;
    float  m_statEdgePct = 0.0f;
    // 被覆の口が使う、今フレームのソート済みの描画の記録（Draw が書き、BeforeTemporal の DrawCoverage が読む）
    struct CoverageFrame
    {
        bool valid = false;
        D3D12_GPU_VIRTUAL_ADDRESS instVa = 0;
        bool anyFull = false, anyHalf = false;
        float projA = 1.0f, projB = 0.0f;
        bool ortho = false;
        u32  fullW = 0, fullH = 0;
    } m_cov;

    // ---- CPU ----
    std::map<std::string, AssetEntry> m_assets;
    std::map<std::string, FlipTex> m_flipTex;
    mutable std::set<std::string> m_flipWarned;   // 縮退を警告した（アセット|texture）
    std::map<u64, Instance> m_instances;
    struct ShotBase { double t = 0.0; bool paused = true; };
    std::map<u32, ShotBase> m_shotBase;   // 時間をかけて描く撮影（VfxCapture.h）の間だけ: 撮り始めの時刻。鍵 = エンティティ
    std::map<u32, FxInstance> m_fx;   // 鍵 = エンティティ
    LayerRenderer m_layers;
    ScreenPass    m_screenPass;
    u32 m_statLayersDrawn = 0;        // 主ビューで直近に描いたレイヤーの数
    struct Range { u32 base, size; bool used; };
    std::vector<Range> m_ranges;
    bool m_statUsed[256] = {};
    u32  m_frame = 0;
    u32  m_alive[256] = {};   // 読み戻した生存数（数フレーム遅れ）
};

} // namespace dx12e::vfx
