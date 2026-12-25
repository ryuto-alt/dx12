#pragma once
// ===========================================================================
// UnoFX の半解像度の描画の GPU 資源と合成（W2-D3 / VFX-07）。VfxSystem が持つ。式は VfxLowResMath.h / shaders/vfx/VfxLowRes.hlsl。
//   半解像度の RT（RGBA16F。(0,0,0,1) でクリア。RGB = 前乗算の色、A = 透過率）、深度の最小 / 最大（R16G16F）、
//   最大の深度で作った半解像度の D32（隠れた画素をハードウェアで捨てる）、nearest-depth の合成、縁の画素のカウンタ。
//   VRAM は内部 1280x720 で 3.6MB（RT 1.8 + 最小 / 最大 0.9 + 深度 0.9）。
//   作れなかったとき（メモリ不足など）は Ready() が false のまま。呼ぶ側が全解像度で描く。
// ===========================================================================
#include <directx/d3d12.h>
#include <wrl/client.h>

#include "core/Types.h"
#include "renderer/vfx/VfxPsoQueue.h"
#include "graphics/ResolutionLevels.h"

namespace dx12e
{
class DescriptorHeap;
}

namespace dx12e::vfx
{

class LowRes
{
public:
    LowRes() = default;
    ~LowRes();
    LowRes(const LowRes&) = delete;
    LowRes& operator=(const LowRes&) = delete;

    struct Params
    {
        float projA = 1.0f, projB = 0.0f;   // 線形深度（透視は d = A + B / z、正射は d = A * z + B）
        bool  ortho = false;
        float coverageScale = 1.0f;         // CoverageUpsample のとき
        u32   fullW = 0, fullH = 0;         // 全解像度（内部解像度）
        u32   fullDepthSrv = 0;             // 全解像度の NDC 深度の SRV（共有ヒープの番号）
        bool  countEdges = false;           // 合成で縁の画素を数える
        float refine = 0.0f;                // > 0: 縁の画素を MarkEdges で選び、合成はそこを飛ばす（後から原寸で描く）。値 = 縁とみなす変化の大きさ
        float smoothFar = 0.0f;             // > 0: 深度の近さで重みを付けて混ぜる（layers）。値 = 描いた物の一番奥の線形深度。そこより奥の面は同じ深さとみなす
    };

    // パイプラインと資源を作る（最初の半解像度の描画の前に 1 回。失敗したら false で、以後 Ready() は false のまま）
    bool Create(ID3D12Device* dev, DescriptorHeap* heap);
    // 全解像度が変わったら作り直す。false = 作れない（呼ぶ側は全解像度で描く）
    //   PSO は裏で作る。wait = false なら、出来るまで false を返し、その間は Pending() が true
    bool Resize(ID3D12Device* dev, DescriptorHeap* heap, u32 fullW, u32 fullH, bool wait);
    bool Ready() const { return m_ready; }
    bool Pending() const { return m_job && !m_job->Done(); }
    u32  Width() const { return m_w; }
    u32  Height() const { return m_h; }
    u64  VramBytes() const { return m_vram + m_maskBytes; }

    // ---- 1 フレームの流れ（VfxDraw の機能の中。全解像度の深度は SRV を含む状態であること）----
    // 深度の縮小: 最小 / 最大の線形深度（CS）と、最大の NDC 深度の半解像度の D32（PS）
    void ReduceDepth(ID3D12GraphicsCommandList* cmd, DescriptorHeap* heap, const Params& p);
    // 半解像度の組の描画を始める（RT をクリアして張る。D32 は読み取り専用）。この後、呼び出し側が自前のルートシグネチャ / PSO で描く
    void BeginHalf(ID3D12GraphicsCommandList* cmd);
    void EndHalf(ID3D12GraphicsCommandList* cmd);
    // 原寸で描き直す縁の画素を選ぶ（EndHalf の後、Composite の前）。false = 使えない（呼ぶ側は refine を 0 にして、全部を合成する）
    //   描き直しは、MaskDsv() を張り、ビューポートの深度を 0.5〜1、比較を LESS_EQUAL にすると、選んだ画素だけになる
    bool MarkEdges(ID3D12GraphicsCommandList* cmd, DescriptorHeap* heap, const Params& p);
    D3D12_CPU_DESCRIPTOR_HANDLE MaskDsv() const { return m_maskDsv; }
    // 半解像度の RT をシーンへ合成する（scene * T + C）
    void Composite(ID3D12GraphicsCommandList* cmd, DescriptorHeap* heap, D3D12_CPU_DESCRIPTOR_HANDLE sceneRtv, const Params& p);
    // 半解像度の組の 1 - T を、合成と同じ方法でアップサンプルして反応マスク（R8）へ MAX で足す（PI-03 の被覆の口）
    void CoverageUpsample(ID3D12GraphicsCommandList* cmd, DescriptorHeap* heap, D3D12_CPU_DESCRIPTOR_HANDLE r8Rtv, const Params& p);
    // 半解像度の色 / 最小最大の SRV が、今フレーム内容を持っているか（Composite 済み。被覆が読めるか）
    bool HasFrame() const { return m_hasFrame; }
    void NewFrame() { m_hasFrame = false; }

    // 縁の画素の割合（%）。数フレーム遅れの読み戻しで更新する。毎フレーム呼ぶ
    float PollEdgePct();

    D3D12_CPU_DESCRIPTOR_HANDLE ColorRtv() const { return m_rtv; }
    D3D12_CPU_DESCRIPTOR_HANDLE DepthDsvReadOnly() const { return m_dsvRo; }
    u32 MinMaxSrvIndex() const { return m_minmaxSrv; }

    // 半解像度の組を描く PSO が合わせるフォーマット
    static constexpr DXGI_FORMAT kColorFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
    static constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D32_FLOAT;

private:
    void Transition(ID3D12GraphicsCommandList* cmd, ID3D12Resource* r, D3D12_RESOURCE_STATES& cur, D3D12_RESOURCE_STATES to);
    void SetCommon(ID3D12GraphicsCommandList* cmd, DescriptorHeap* heap, const Params& p, u32 w, u32 h);

    void CreatePsos(ID3D12Device* dev);
    PsoQueue::Handle m_job;
    bool m_ready = false, m_created = false, m_hasFrame = false;
    u32  m_w = 0, m_h = 0, m_fullW = 0, m_fullH = 0;
    u64  m_vram = 0;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rs;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoReduce, m_psoDepthWrite, m_psoComposite, m_psoCoverage;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoMask, m_psoCompositeMasked;   // refine のときだけ作る
    Microsoft::WRL::ComPtr<ID3D12Resource> m_mask;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_maskHeap;
    D3D12_CPU_DESCRIPTOR_HANDLE m_maskDsv{};
    u32  m_maskW = 0, m_maskH = 0;
    u64  m_maskBytes = 0;
    bool m_maskFailed = false;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_color, m_minmax, m_depth;
    LeveledTexture m_levels[3];   // 動的解像度の間だけ（color / minmax / depth）
    void ReleaseLevels();         // 段階の組を手放し、元の記述子の番号へ戻す
    reslevel::EndHook m_drsEnd{[this] { ReleaseLevels(); }};
    D3D12_RESOURCE_STATES m_colorState = D3D12_RESOURCE_STATE_COMMON, m_minmaxState = D3D12_RESOURCE_STATE_COMMON, m_depthState = D3D12_RESOURCE_STATE_COMMON;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_rtvHeap, m_dsvHeap;
    D3D12_CPU_DESCRIPTOR_HANDLE m_rtv{}, m_dsv{}, m_dsvRo{};
    u32 m_colorSrv = 0xFFFFFFFFu, m_minmaxSrv = 0xFFFFFFFFu, m_minmaxUav = 0xFFFFFFFFu;
    u32 m_baseSrv[3] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};   // 動的解像度の間、元の番号を覚えておく
    // 縁の画素のカウンタ（4B）と読み戻し（4 本のリング）
    Microsoft::WRL::ComPtr<ID3D12Resource> m_edge, m_edgeZero, m_edgeRb[4];
    D3D12_RESOURCE_STATES m_edgeState = D3D12_RESOURCE_STATE_COMMON;
    u32* m_edgeRbMapped[4] = {nullptr, nullptr, nullptr, nullptr};
    u32  m_edgeWrite = 0, m_edgeWritten = 0;
    bool m_edgeCounted = false;
    float m_edgePct = 0.0f;
    u32  m_edgeFramePixels = 0;
};

} // namespace dx12e::vfx
