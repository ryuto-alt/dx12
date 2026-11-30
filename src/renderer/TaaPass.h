#pragma once

#include <directx/d3d12.h>
#include <wrl/client.h>
#include <DirectXMath.h>
#include <memory>
#include <string>

#include "core/Types.h"
#include "renderer/TaaSettings.h"

namespace dx12e
{
class GraphicsDevice;
class DescriptorHeap;
class RenderTarget;
class CommandList;

// TAA（テンポラルアンチエイリアス）の一切合切を持つ自己完結パス。
//   - 速度バッファ(R16G16_FLOAT)。深度プリパスを MRT 化して同時に書く RT。
//   - 履歴バッファ 2 枚（ping-pong）。TAA の出力がそのまま次フレームの履歴になる。
//   - 解決 PSO / デバッグ可視化 PSO / ハルトンジッタ列。
//
// 速度 RT と履歴を 1 クラスにまとめてあるのは、分けるとリサイズと状態遷移の同期漏れが
// 起きやすいため（MotionBlurPass / ContactShadowPass と同じ流儀）。
class TaaPass
{
public:
    // 速度バッファのフォーマット。ビューポートローカル UV 単位で「現UV - 前UV」を書く。
    // 1920px 幅で 1px/frame = 5.2e-4 UV。fp16 の相対精度 2^-11 で絶対誤差 0.0005px＝十分。
    // R16G16_SNORM は 1LSB = 0.06px 誤差になり履歴がズレ続けるので不可。
    static constexpr DXGI_FORMAT kVelocityFormat = DXGI_FORMAT_R16G16_FLOAT;

    ~TaaPass();   // W2-BD-B7: RCAS の保留（s_rcasOwner）を外す。unique_ptr<RenderTarget> の完全型は .cpp にある

    void Initialize(GraphicsDevice& device, DescriptorHeap* rtvHeap, DescriptorHeap* srvHeap,
                    u32 width, u32 height, DXGI_FORMAT historyFormat, DXGI_FORMAT debugRtFormat,
                    const std::wstring& shaderDir);

    // シェーダーホットリロード用。PSO のみ作り直す。
    void RecreatePipelines(GraphicsDevice& device);

    void Resize(GraphicsDevice& device, u32 width, u32 height);
    // W2-BD-B7: 内部解像度（速度 RT・入力）と表示解像度（TAAU の履歴・出力）を別々に指定する。Resize(w,h) は残す
    // （表示解像度の指定は変えない。TAAU の出力サイズは SetTaauOutput が毎フレーム同期する）。
    void Resize(GraphicsDevice& device, u32 renderW, u32 renderH, u32 outW, u32 outH);

    // 履歴を捨てる（リサイズ / シーンロード / Play↔Editor 遷移 / 初回）。
    // 忘れると「Play 開始直後に前のシーンが半透明で残る」という気味の悪いバグになる。
    void InvalidateHistory() { m_historyValid = false; m_v2Valid = false; }   // W2-BD-B2: v2 の履歴（色・深度・安定度）も捨てる

    bool IsReady() const { return m_velocityRT != nullptr; }
    bool IsResolveReady() const { return m_resolvePso != nullptr && m_history[0] != nullptr; }

    // ---- 速度バッファ + G-Buffer（深度プリパスの MRT）----
    // RTV0=速度RT / RTV1=G-Buffer / DSV=呼び出し側の深度 をバインドし、速度RTを 0 でクリアする。
    // 深度と G-Buffer のクリア/遷移は呼び出し側の責任（G-Buffer の所有は Application）。
    // ★ 速度 PSO は常に RTV 2 本で作られている。gbufferRtv を省略すると PSO 不一致になるので
    //   必ず有効なハンドルを渡すこと（00-COORDINATION §5.5）。
    void BeginVelocity(CommandList& cmd, D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                       D3D12_CPU_DESCRIPTOR_HANDLE gbufferRtv,
                       u32 vpLeft, u32 vpTop, u32 vpW, u32 vpH);
    // 速度RTを PIXEL_SHADER_RESOURCE へ遷移する。
    void EndVelocity(CommandList& cmd);
    u32  GetVelocitySrvIndex() const;
    // 仮想ジオメトリ P4: VG の G-Buffer パスが VG 画素の速度を上書きするために使う（クリアはしない。状態は呼び出し側が遷移する）
    RenderTarget* GetVelocityRT() const { return m_velocityRT.get(); }

    // ---- 解決 ----
    // sceneSrv（トーンマップ前の HDR）を履歴と合成して新しい履歴 RT へ書き、その SRV index を返す。
    // 未準備なら DescriptorHeap::kInvalidIndex（呼び出し側は入力をそのまま使うこと）。
    // depthSrv は事前に PIXEL_SHADER_RESOURCE へ遷移しておくこと。
    // invViewProjT / prevViewProjT はどちらも「ジッタなし」行列の転置。
    // ★#16: シーンは RT 全面に描かれるので、可視サブ矩形の UV は要らなくなった。
    u32 Resolve(CommandList& cmd,
                D3D12_GPU_DESCRIPTOR_HANDLE sceneSrv,
                D3D12_GPU_DESCRIPTOR_HANDLE depthSrv,
                const DirectX::XMFLOAT4X4& invViewProjT,
                const DirectX::XMFLOAT4X4& prevViewProjT,
                u32 sceneW, u32 sceneH,
                const TaaSettings& s);

    // ---- W2-BD-B2: TAA v2（quality=1。compute）----
    // ReactiveMaskFeature が BeforeTemporal で毎フレーム呼ぶ。srv = R8 のリアクティブ（valid=false なら読まない）。
    // depth = 深度のリソース（入口の状態は PIXEL_SHADER_RESOURCE のみ。v2 の CS が読むときだけ NON_PIXEL を足し、終わったら戻す）。
    // 値は次の Resolve で 1 回使うと捨てる（呼ばれないフレームは valid=false / depth=null になる＝v2 は使えず V1 へ縮退）。
    void SetReactive(D3D12_GPU_DESCRIPTOR_HANDLE srv, bool valid, ID3D12Resource* depth)
    {
        m_reactiveSrv = srv; m_reactiveValid = valid; m_v2Depth = depth;
    }
    // v2 の履歴（RGBA16F x2 + prevZ R16F x2）の VRAM（TAAU は表示解像度。RCAS の出力を含む）。作られていなければ 0。
    u64 V2VramBytes() const;
    bool V2Active() const { return m_v2Valid; }

    // ---- W2-BD-B7: TAAU（履歴を表示解像度で持つ時間方向アップスケール）+ RCAS ----
    // TaaSettings::upscaler == Taau のとき、Resolve は TaaV2Taau_CS で表示解像度の絵（OutW x OutH）を返す。
    // 呼び出し側（AppAccess::TaauResolveCapable）が毎フレーム SetTaauOutput で表示解像度を渡す（同じ値なら何もしない）。
    bool TaauReady() const { return m_taauPso != nullptr; }
    void SetTaauOutput(u32 w, u32 h);
    u32  OutW() const { return m_taauW; }
    u32  OutH() const { return m_taauH; }
    // 直近の Resolve が TAAU だったか / RCAS が掛かったか（get_taau_stats 用）。
    bool LastResolveTaau() const { return m_lastTaau; }
    bool LastRcasApplied() const { return m_lastRcas; }
    // RCAS（Rcas.hlsl）。Resolve は RCAS の出力テクスチャの SRV を返し、書き込み自体は RcasFeature が AfterUpscale で行う
    // （GpuTimer::Upscale の区間を Taa と重ねないため）。RcasFeature が居ない環境（試験）では Resolve の中で即座に書く。
    //   RcasPending … Resolve が RCAS の出力を返したが、まだ書いていない。
    //   RecordRcas  … 履歴（TAAU の出力）を鮮鋭化して RCAS の出力へ書く。書いたら pending を下ろす。
    bool RcasPending() const { return m_rcasPending; }
    void RecordRcas(ID3D12GraphicsCommandList* cmd);
    static TaaPass* PendingRcasOwner() { return s_rcasOwner; }                 // RcasFeature が読む
    static void SetRcasFeatureAlive(bool alive) { s_rcasFeatureAlive = alive; }  // RcasFeature の生存を知らせる

    // ---- デバッグ可視化 ----
    // 現在バインドされている RT（バックバッファ想定）へ速度バッファを塗る。
    // 静止時に全面 (0.5,0.5,0.5) の均一グレーになるのが「ジッタが正しく除去されている」証拠。
    // ★これだけは**表示側**の矩形を受け取る（バックバッファへ描くため）。
    void DrawVelocityDebug(CommandList& cmd,
                           D3D12_GPU_DESCRIPTOR_HANDLE velocitySrv,
                           u32 vpLeft, u32 vpTop, u32 vpW, u32 vpH, float scale);

    // ---- ジッタ ----
    // ハルトン列を1つ進めて、現フレームの NDC ジッタを返す。ラスタライズする投影行列に
    // clip 空間の平行移動として後乗算すること（proj * XMMatrixTranslation(jx, jy, 0)）。
    DirectX::XMFLOAT2 NextJitterNdc(u32 sampleCount, u32 vpW, u32 vpH, float jitterScale);
    void ResetJitter() { m_jitterIndex = 0; }

    // ラディカル逆関数（ハルトン列）。出典: https://alextardif.com/TAA.html
    static float Halton(u32 i, u32 b);

private:
    void CreateResolveRootSignature(GraphicsDevice& device);
    void CreateDebugRootSignature(GraphicsDevice& device);

    // ---- W2-BD-B2: v2 ----
    struct V2Tex
    {
        Microsoft::WRL::ComPtr<ID3D12Resource> res;
        u32 srv = 0xFFFFFFFFu, uav = 0xFFFFFFFFu;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    };
    u32  ResolveV2(CommandList& cmd, D3D12_GPU_DESCRIPTOR_HANDLE sceneSrv, D3D12_GPU_DESCRIPTOR_HANDLE depthSrv,
                   const DirectX::XMFLOAT4X4& invViewProjT, const DirectX::XMFLOAT4X4& prevViewProjT, const TaaSettings& s, bool taau);
    bool EnsureV2Textures(u32 w, u32 h);
    bool EnsureRcasOut();
    void CreateRcasPipeline(GraphicsDevice& device);
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_taauPso;      // TaaV2Taau_CS（m_v2RootSig を共有）
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rcasRootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_rcasPso;
    u32   m_taauW = 0, m_taauH = 0;       // TAAU の出力（表示解像度）。0 = 未指定
    bool  m_lastTaau = false, m_lastRcas = false;
    bool  m_rcasPending = false;
    float m_rcasCon = 1.0f;
    static inline TaaPass* s_rcasOwner = nullptr;
    static inline bool s_rcasFeatureAlive = false;
    void ReleaseV2Textures();
    void CreateV2Pipeline(GraphicsDevice& device);
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_v2RootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_v2Pso;
    V2Tex m_v2Hist[2];     // RGBA16F（a = 安定度）
    V2Tex m_v2PrevZ[2];    // R16F（線形深度）
    V2Tex m_rcasOut;       // W2-BD-B7: RCAS の出力（RGBA16F。表示解像度。履歴ではない）
    u32   m_v2Write = 0;
    bool  m_v2Valid = false;
    u32   m_v2W = 0, m_v2H = 0;
    ID3D12Device* m_dev = nullptr;
    D3D12_GPU_DESCRIPTOR_HANDLE m_reactiveSrv{};
    bool  m_reactiveValid = false;
    ID3D12Resource* m_v2Depth = nullptr;
    DirectX::XMFLOAT2 m_lastJitterNdc{0.0f, 0.0f};

    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_resolveRootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_resolvePso;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_debugRootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_debugPso;

    std::unique_ptr<RenderTarget> m_velocityRT;   // R16G16_FLOAT（現UV - 前UV）
    std::unique_ptr<RenderTarget> m_history[2];   // ping-pong。m_historyWrite が今フレームの書き先
    u32  m_historyWrite  = 0;
    bool m_historyValid  = false;

    u32 m_width  = 0;
    u32 m_height = 0;
    u32 m_jitterIndex = 0;

    DescriptorHeap* m_srvHeap = nullptr;   // 履歴/速度 SRV の GPU ハンドル解決用

    DXGI_FORMAT  m_historyFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
    DXGI_FORMAT  m_debugRtFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    std::wstring m_shaderDir;
};

} // namespace dx12e
