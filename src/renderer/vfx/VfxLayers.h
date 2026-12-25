#pragma once
// ===========================================================================
// UnoFX の「形のあるレイヤー」（.uvfx の layers[]）の描画。書式と約束は docs/VFX_LAYERS.md、シェーダーは shaders/vfx/fx/。
//   VfxSystem が、時刻の決まったレイヤーの一覧（LayerItem）を作って Draw に渡す。ここは時刻を持たない。
//   * シェーダーは名前で読む（Fx<名前>_VS.cso / Fx<名前>_PS.cso）。PSO は「名前 × 深度を書くか × 描画先」で作って覚える。
//   * 頂点バッファなし。定数は 1 レイヤー 1 つの CBV（4 本のリング。1 本 = 主ビューの更新 1 回ぶん）。
//   * resolution: half は、主ビューだけ半解像度の RT（前乗算の色 + 透過率）へ描き、深度を見てシーンへ戻す（VfxLowRes）。
//     並び順で続いている half のレイヤーは 1 回の合成にまとめる。副ビューと、深度や RT の無いときは全解像度で描く。
//   * layers を使うアセットが現れるまで GPU リソースを作らない。
// ===========================================================================
#include <directx/d3d12.h>
#include <wrl/client.h>
#include <DirectXMath.h>

#include <future>
#include <map>
#include <string>
#include <vector>

#include "core/Types.h"
#include "renderer/RenderStageHooks.h"
#include "renderer/vfx/VfxAsset.h"
#include "renderer/vfx/VfxLayerMath.h"
#include "renderer/vfx/VfxLightGrid.h"
#include "renderer/vfx/VfxLowRes.h"
#include "renderer/vfx/VfxPsoQueue.h"
#include "renderer/vfx/VfxVolumeStore.h"

namespace dx12e::vfx
{

struct FxLayerCB;   // VfxLayers.cpp（shaders/vfx/fx/FxCommon.hlsli の FxLayerCB と一致）

struct LayerItem
{
    const LayerDesc*    desc = nullptr;
    u64                 key = 0;         // 光の格子を持つための番号（エンティティ << 8 | レイヤー）
    LayerTime           time;
    float               fxTime = 0.0f;
    float               envelope = 1.0f;
    float               seed01 = 0.0f;
    float               radius = 0.0f;   // bounds のワールドの半径（CullAndSort が書く。0 = 範囲なし）
    DirectX::XMFLOAT4X4 world{};   // レイヤーのローカル -> ワールド
    float               viewDepth = 0.0f;
    float               ownPos[4][4] = {};   // 同じエフェクトの、今光っている lights の強い順に 2 つ（レイヤーの ownLights で 4 つまで）。xyz = ワールド位置, w = 届く距離（0 = 無し）
    float               ownCol[4][4] = {};   // rgb = 色 × 強さ（クラスタへ足すのと同じ値）
    float               mirror = 0.0f, mirrorHeight = 0.0f;   // 床への映り込みの強さ（0 = 無し）と、水平面の高さ
};

class LayerRenderer
{
public:
    LayerRenderer() = default;
    ~LayerRenderer();
    LayerRenderer(const LayerRenderer&) = delete;
    LayerRenderer& operator=(const LayerRenderer&) = delete;

    // シェーダーを読む（アセットの読み込み時）。読めなければ false と、場所つきのエラー文
    bool LoadShaders(const VfxAsset& a, std::string& error);
    // 共通のリソースとノイズ。wait = false なら、ノイズが出来るまで false を返す（エラーではない）
    bool EnsureReady(StageCtx& ctx, bool wait);
    bool Failed() const { return m_failed; }
    // 使う焼いた立体（volume）を全部用意する。読んでいる途中のものがあれば false（主ビューの更新で毎フレーム呼ぶ）
    bool PrepareVolumes(StageCtx& ctx, const VfxAsset& a, u32 assetGen, bool wait);
    std::string VolumeError() const { return m_volumes.LastError(); }
    // アセットの PSO を裏で作り始める（作り始めてあるものは何もしない）。wait = 出来るまで待つ。戻り値 = 全部終わったか。
    //   まだ読んでいない立体は版 2 とみなし、読み終わって違えば、描くときに作り直す
    bool PreparePsos(ID3D12GraphicsCommandList* cmd, const VfxAsset& a, bool wait);
    bool PrepareLow(ID3D12Device* dev, DescriptorHeap* heap) { m_low.Create(dev, heap); return !m_low.Pending(); }   // 半解像度の合成の PSO
    u32  Waiting() const { return m_waiting; }   // 主ビューの直近の Draw で、準備が終わらず描かなかったレイヤーの数
    void BeginFrame();   // 主ビューの更新 1 回につき 1 度（定数のリングを進める）

    // カメラから見えるものだけ残し、order → 奥から順に並べる
    static void CullAndSort(std::vector<LayerItem>& items, const ViewDesc& v);
    // 光の格子（layers[].light）を作る。Draw の前に 1 回。このフレームに作ったものは作り直さない（副ビューも同じものを読む）
    //   around = まわりの灯りの候補（場面の点光源・スポットと、全エフェクトの lights）。physical = 物理ライティング単位の場面
    void BuildLight(StageCtx& ctx, const std::vector<LayerItem>& items, const std::vector<AroundLight>& around, bool physical);
    // items は CullAndSort 済み。front = 粒子の後に描く組（order >= kLayerOrderFront）。solid は front = false で一番先に描く。描いた数を返す
    u32 Draw(StageCtx& ctx, const std::vector<LayerItem>& items, bool front);
    // 濡れた床への映り込み（.uvfx の floorMirror）。水平面で折り返したカメラで半解像度へ描き、床の画素へ足す。主ビューだけ。
    //   v = MirrorView で作ったビュー。items はそのビューで CullAndSort 済みで、mirror > 0 のものだけ
    static ViewDesc MirrorView(const ViewDesc& v, float height);
    void DrawMirror(StageCtx& ctx, const ViewDesc& mirrored, const std::vector<LayerItem>& items);

    u64  VramBytes() const { return m_vram + m_behindBytes + m_low.VramBytes() + m_volumes.VramBytes() + m_light.VramBytes(); }
    float VolumeQuality() const { float q = 1.0f; for (const auto& [k, v] : m_quality) q = std::min(q, v.q); return q; }   // 今のフレームで一番下げた画質（1 = 下げていない）
    bool HalfActive() const { return m_halfDrawn; }   // 主ビューで直近に半解像度の合成をしたか

private:
    struct Shader { bool ps2 = false; };   // .cso の有無だけ持つ（中身は PSO を作る裏のスレッドで読む。初めてのファイルは 1 本 8ms ほど掛かる）。ps2 = .uvol 版 2 を読む方がある
    enum class Target : u8 { Solid, Scene, Half, Shadow, MirrorSolid };
    void FillBase(FxLayerCB& cb, const StageCtx& ctx) const;
    void FillItem(FxLayerCB& cb, const LayerItem& it, const VolumeGpu* vol) const;
    void FillLight(FxLayerCB& cb, const LayerItem& it, const VolumeGpu& vol) const;
    void BudgetFrame(StageCtx& ctx, const std::vector<LayerItem>& items);   // 立体が多いフレームの画質を m_quality へ
    u64  PushCb(const FxLayerCB& cb);   // GPU のアドレス。上限なら 0
    std::string PsoName(const LayerDesc& l) const;
    struct Pso { PsoQueue::Handle job; Microsoft::WRL::ComPtr<ID3D12PipelineState> pso; };   // job が終わって pso が null = 作れなかった（1 回だけ警告）
    // 無ければ裏で作り始める。null = まだ出来ていない（pending なら m_waiting に数える）か、作れなかった
    ID3D12PipelineState* GetPso(ID3D12GraphicsCommandList* cmd, const std::string& shader, Target target, bool hasDsv);
    Pso* RequestPso(ID3D12GraphicsCommandList* cmd, const std::string& shader, Target target, bool hasDsv, bool now);
    Microsoft::WRL::ComPtr<ID3D12PipelineState> BuildPso(ID3D12Device* dev, const std::string& name, bool two, Target target, bool hasDsv) const;   // 裏のスレッド
    bool EnsureRootSignature(ID3D12Device* dev);
    bool CreateCommon(ID3D12Device* dev);
    bool CopyBehind(StageCtx& ctx);   // ゆがみが読む、今のシーン色の写しを作る（描画先の束ね直しは呼び出し側）
    bool UploadNoise(ID3D12Device* dev, StageCtx& ctx, const std::vector<std::vector<u8>>& mips);

    std::map<std::string, Shader> m_shaders;
    std::map<std::string, Pso> m_psos;   // 裏のスレッドが書くので、消さない（番地が変わらない）
    u32 m_waiting = 0;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rs;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_noise, m_cb;
    std::future<std::vector<std::vector<u8>>> m_noiseFuture;
    u8*  m_cbMapped = nullptr;
    u32  m_ring = 0, m_used = 0;
    u32  m_noiseSrv = 0xFFFFFFFFu;
    u64  m_vram = 0;
    bool m_ready = false, m_failed = false, m_fullWarned = false;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_behind;   // blend: distort が読む写し（使うまで作らない。足りないときだけ大きくする）
    u32  m_behindW = 0, m_behindH = 0, m_behindSrv = 0xFFFFFFFFu;
    u64  m_behindBytes = 0;
    bool m_behindFailed = false;
    LowRes m_low;                 // 粒子の半解像度とは別に持つ（粒子の側は反応マスクが後段で読むので、上書きしない）
    bool m_lowReduced = false;    // 今のビューの深度を縮小済み
    bool m_halfDrawn = false;
    // 映り込みの RT（半解像度の色と深度）と合成
    void RequestMirrorPso(ID3D12Device* dev);   // 裏で作り始める（m_mirJob）
    bool EnsureMirror(ID3D12Device* dev, DescriptorHeap* heap, u32 w, u32 h);
    Microsoft::WRL::ComPtr<ID3D12Resource> m_mirColor, m_mirDepth;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_mirRtv, m_mirDsv;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_mirPso;
    PsoQueue::Handle m_mirJob;
    u32  m_mirSrv = 0xFFFFFFFFu, m_mirW = 0, m_mirH = 0;
    bool m_mirFailed = false;
    VolumeStore m_volumes;
    bool m_volumeWait = false;   // このフレームは立体の展開を待つ（seek と撮影）
    LightGrid   m_light;
    struct Around { float pos[2][4] = {}, col[2][4] = {}, dir[2][4] = {}, rest[4] = {}; };
    std::map<u64, Around> m_around;                      // このフレームに煙が受ける、まわりの灯り（LayerItem::key）。灯りの届かない煙は入らない
    struct Quality { float q = 1.0f, refine = 1.0f; };   // 画質 0.25〜1、縁を原寸で描き直す基準の倍率（大きいほど描き直しが減る）
    std::map<u64, Quality> m_quality;                    // 上限を超えたフレームだけ、立体ごと（LayerItem::key）。空 = 下げていない
    u32         m_frame = 0;
};

} // namespace dx12e::vfx
