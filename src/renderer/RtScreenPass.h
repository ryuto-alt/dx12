#pragma once

#include <directx/d3d12.h>
#include <wrl/client.h>
#include <DirectXMath.h>
#include <memory>
#include <string>

#include "core/Types.h"
#include "graphics/Texture.h"
#include "renderer/RtSettings.h"

namespace dx12e
{
class GraphicsDevice;
class DescriptorHeap;
class RenderTarget;
class ConstantBuffer;
class GpuTimer;

// DXR 1.1 inline raytracing（RayQuery）を使うスクリーン空間パスをまとめたクラス。
//   ・RT サン影（Step 2）→ R8_UNORM。既存のコンタクトシャドウ枠(t11)へそのまま差し込む
//   ・RT-AO      （Step 3）→ R8_UNORM。既存の SSAO 枠(t8)へそのまま差し込む
//   ・RT デバッグ（Step 1）→ RG16F。dx12_render_debug の rt / rtDiff モードが表示する
//
// ★3 つを 1 クラスにまとめた理由は ScreenSpaceGiPass（SSR + SSGI）と同じ。
//   入力（深度 + TLAS）・ルートシグネチャ・cbuffer・フルスクリーン三角形 VS・
//   ライフサイクル（Resize / ホットリロード）が完全に共通で、分けると同期漏れの箇所が 3 倍になる。
//
// ★compute ではなくピクセルシェーダで走らせている（計画09 は cs_6_5 と書いているが変更した）。
//   DXR 1.1 の inline raytracing は任意のシェーダステージで使えて、ps_6_5 でコンパイルが
//   通ることを実測済み（ps_6_4 は "Opcode AllocateRayQuery not valid" で落ちる）。
//   PS にすると出力が RenderTarget（RTV+SRV を持つ既存クラス）のままで済み、
//   SSAO / ContactShadowPass と 1 バイトも違わない配線で t8 / t11 へ流し込める。
//   compute にすると UAV ディスクリプタと状態遷移が増えるだけで得が無い。
//
// ★RT 影と PCSS の関係（設計）
//   | RT 影 | PCSS | 何が起きるか |
//   |---|---|---|
//   | OFF | OFF | 従来の CSM 3x3 PCF のみ（導入前とビット一致） |
//   | OFF | ON  | CSM が可変ペナンブラになる（計画03 のまま） |
//   | ON  | OFF | 静的ジオメトリの影が RT（アクネ/peter-panning/カスケード境界なし）、
//   |     |     | スキンド/半透明は CSM の 3x3 PCF。両者は担当が排他なので min() で合成される |
//   | ON  | ON  | 上に加えてスキンド側だけ PCSS の半影が付く。**併用は正しく動く**。
//   |     |     | 見た目を揃えたいときは RtSettings::shadowSunAngle を
//   |     |     | atan(ShadowPcssSettings::lightTanAngle) に合わせること |
//   排他にしていないのは、RT 影がスキンドを担当できない（TLAS に入らない）ため。
//   PCSS を殺すとキャラの影だけ硬くなって不自然になる。
class RtScreenPass
{
public:
    // 影 / AO の出力フォーマット。SSAO / コンタクトシャドウと同じ（1=遮蔽なし）。
    static constexpr DXGI_FORMAT kMaskFormat  = DXGI_FORMAT_R8_UNORM;
    // デバッグ出力。 .r = RT のヒット距離(m) / .g = ラスタの距離(m)（どちらもミスは -1）
    static constexpr DXGI_FORMAT kDebugFormat = DXGI_FORMAT_R16G16_FLOAT;
    // アルベド可視化は RGB が要るので RG16F では足りない（kDebugFormat は流用できない）。
    static constexpr DXGI_FORMAT kAlbedoFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
    // 影デノイザ: トレース(x=可視率, y=遮蔽物までの距離)は RG16F、履歴(平均/2次モーメント/長さ/ビューZ)は RGBA16F。
    static constexpr DXGI_FORMAT kShadowTraceFormat = DXGI_FORMAT_R16G16_FLOAT;
    static constexpr DXGI_FORMAT kShadowHistFormat  = DXGI_FORMAT_R16G16B16A16_FLOAT;

    void Initialize(GraphicsDevice& device, DescriptorHeap* rtvHeap, DescriptorHeap* srvHeap,
                    u32 width, u32 height, const std::wstring& shaderDir);
    // シェーダーホットリロード用（PSO のみ作り直す）
    void RecreatePipelines(GraphicsDevice& device);
    void Resize(GraphicsDevice& device, u32 width, u32 height);

    bool IsReady() const { return m_psoShadow != nullptr; }

    struct GenerateDesc
    {
        D3D12_GPU_DESCRIPTOR_HANDLE depthSrv{};       // カメラ深度（R32_FLOAT・フル RT サイズ）
        // SSAO の結果（R8_UNORM・フル解像度）。RtSettings::aoCombineWithSsao 用。
        // ★常に有効なハンドルを渡すこと（型不一致でデバッグレイヤが落ちるため）。
        D3D12_GPU_DESCRIPTOR_HANDLE ssaoSrv{};
        // ssaoSrv が「本物の SSAO 結果」かどうか。false（＝白 1x1 ダミー）のときは
        // シェーダ側の min 合成を必ず切ること。1x1 テクスチャの範囲外 Load は 0 を返すので、
        // そのまま min すると画面が真っ黒になる（このリポジトリで何度も踏んでいる罠）。
        bool ssaoValid = false;
        D3D12_GPU_VIRTUAL_ADDRESS   tlas = 0;         // RaytracingScene::GetTlasAddress()
        DirectX::XMMATRIX view{};
        DirectX::XMMATRIX proj{};                     // ★ジッタなし
        // 深度を描いたときの viewProj（ジッタ付き）。影デノイザ V2 のトレースだけが位置の復元に使う（V1 は従来どおり proj）。
        DirectX::XMMATRIX viewProjJittered = DirectX::XMMatrixIdentity();
        DirectX::XMFLOAT3 cameraPos{0, 0, 0};
        DirectX::XMFLOAT3 lightDir{0, -1, 0};         // 太陽の進行方向（PerFrame と同じ）
        float zNear = 0.1f, zFar = 1000.0f;
        u32   vpLeft = 0, vpTop = 0, vpW = 0, vpH = 0;
        u32   frameIndex  = 0;
        float frameJitter = 0.0f;                     // TAA 有効時のみ非 0
        float debugRange  = 100.0f;
        // G-Buffer（xy=oct ワールド法線）。AO のレイ方向とデノイザの bilateral 重みに使う。
        // ★ssaoSrv と同じく、常に有効なハンドルを渡すこと（型不一致でデバッグレイヤが落ちる）。
        D3D12_GPU_DESCRIPTOR_HANDLE gbufferSrv{};
        // gbufferSrv が本物か。false なら AO は ddx/ddy 法線へフォールバックし、
        // デノイザの空間フィルタは丸ごとスキップする（重みが作れないため）。
        bool  gbufferValid = false;
        // このフレームの通し番号。★TAA の有無に関係なく必ず回すこと。
        // 止まっているとレイ方向が毎フレーム同じになり、デノイザが原理的に収束しない。
        u32   denoiseFrame = 0;
        // GeometryInfo テーブル（RaytracingScene::GetGeometryInfoAddress()）。
        // 0 なら バインドレスのヒット点情報は使えない。
        D3D12_GPU_VIRTUAL_ADDRESS geometryInfo = 0;
        // --- 影デノイザ ---
        // 速度バッファ（R16G16_FLOAT。現 UV - 前 UV。TaaPass::GetVelocitySrvIndex）。ptr==0 ならデノイズしない。
        D3D12_GPU_DESCRIPTOR_HANDLE velocitySrv{};
        // 通し番号（Application::m_perfTotalFrames）。履歴が「直前のフレーム」のものか判定する。
        u64   frameSerial = 0;
    };

    // 生成して SRV index を返す。未準備なら DescriptorHeap::kInvalidIndex。
    // 呼び出し側は深度を PIXEL_SHADER_RESOURCE へ遷移しておくこと。
    // 戻り時、出力 RT は PIXEL_SHADER_RESOURCE。RT/ビューポート/RootSig は呼び出し側で再設定すること。
    // RtSettings::shadowDenoise が true で G-Buffer と速度があれば、トレース → 時間蓄積 → 空間フィルタ。
    // timer が非 null ならデノイズ 2 パスを GpuTimer::RtShadowDenoise で挟む。
    // 影デノイザの時間蓄積の履歴を捨てる（決定論撮影の開始時。前の撮影の絵を次の撮影へ持ち越さない）。
    void InvalidateShadowHistory() { m_shHistAny = false; }
    u32 GenerateShadow(ID3D12GraphicsCommandList* cmd, const GenerateDesc& d, const RtSettings& s,
                       GpuTimer* timer = nullptr);
    // W2-C4: 直近の GenerateShadow の結果（最終出力 R8 の SRV）。frameSerial が一致したときだけ返す（無ければ kInvalidIndex）。
    //   LS-03 が RT の太陽影との min を取るために読む。戻り時の状態は PIXEL_SHADER_RESOURCE。
    u32 LastShadowSrv(u64 frameSerial) const
    { return (m_lastShadowSrv != 0xFFFFFFFFu && m_lastShadowSerial == frameSerial) ? m_lastShadowSrv : 0xFFFFFFFFu; }
    // W2-C4: LastShadowSrv を compute（CSPack の t4）が読めるよう PS|NON_PS へ遷移させる（フォワードの PS 読みもそのまま有効）。
    void MakeShadowComputeReadable(ID3D12GraphicsCommandList* cmd)
    { TransitionRt(cmd, PassShadow, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE); }
    u32 GenerateAo    (ID3D12GraphicsCommandList* cmd, const GenerateDesc& d, const RtSettings& s);
    u32 GenerateDebug (ID3D12GraphicsCommandList* cmd, const GenerateDesc& d);
    // バインドレス検証用: ヒット点のアルベドをそのまま出す（計画09 Step 5）。
    // Dynamic Resources 非対応 GPU / GeometryInfo 未構築なら kInvalidIndex。
    u32 GenerateAlbedo(ID3D12GraphicsCommandList* cmd, const GenerateDesc& d);
    bool SupportsBindlessHit() const { return m_dynamicResources && m_psoAlbedo != nullptr; }

private:
    // ★PassDebug までの番号は変えないこと（Run 内のフォーマット判定が依存している）。
    // PassShadow は影の最終出力(R8)。デノイザ ON のときは空間フィルタの出力先、OFF のときはトレースの出力先。
    // ★PassShadowTrace 以降は影デノイザ用で、初回使用時に確保する（RT 影が無いシーンでメモリを食わない）。
    enum PassIndex : u32 { PassShadow = 0, PassAo = 1, PassDebug = 2,
                           PassAoDenoise = 3, PassAlbedo = 4,
                           PassShadowTrace = 5, PassShadowHist0 = 6, PassShadowHist1 = 7,
                           PassCount = 8 };
    // Run が差し替えて使う入力（t5 / t7 / t8）と PSO。
    struct Extra
    {
        ID3D12PipelineState* pso = nullptr;
        D3D12_GPU_DESCRIPTOR_HANDLE shTrace{}, shHist{}, shVel{};
        float histValid = 0.0f, pixelAngle = 0.0f, maxN = 32.0f;
    };
    bool EnsureShadowTargets(GraphicsDevice& device);
    void TransitionRt(ID3D12GraphicsCommandList* cmd, PassIndex idx, D3D12_RESOURCE_STATES next);

    void CreateRootSignature(GraphicsDevice& device);
    // 3 パス共通の実行本体（CB を書いて全画面三角形を 1 枚描く）。
    u32  Run(ID3D12GraphicsCommandList* cmd, const GenerateDesc& d, const RtSettings& s,
             PassIndex pass, const Extra* extra = nullptr);

    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoShadow;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoAo;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoDebug;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoAoDenoise;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoAlbedo;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoShadowTrace;      // RG16F 出力のトレース
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoShadowTemporal;   // RGBA16F
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoShadowSpatial;    // R8
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoShadowHistResample;   // 動的解像度: 段階が変わった直後に影の履歴を今の大きさへ写す
    // W2-CF7: 影デノイザ V2（RtSettings::shadowDenoiseV2。hitT を渡すトレース + STBN）。
    // .cso が無い（ビルドし忘れ）/ STBN を読めないときは null / false のまま = V1 で描く。
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoShadowTraceV2;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoShadowTemporalV2;   // 1 画素より細い影を破線にしない版
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoShadowSpatialV2;
    // STBN vec2（R8G8_UNORM Texture2DArray 64x64x32）。トレース / 空間フィルタの t8（速度のスロット）へ貼る。初回の V2 使用時に 1 度だけ作る。
    bool EnsureStbn(ID3D12GraphicsCommandList* cmd);
    std::unique_ptr<Texture> m_stbn;
    u32  m_stbnSrvIndex = 0xFFFFFFFFu;
    bool m_stbnTried    = false;

    std::unique_ptr<RenderTarget>   m_rt[PassCount];
    std::unique_ptr<ConstantBuffer> m_paramCB;   // kFrameCount × PassCount 個
    // RenderTarget の内部状態を使わず自前で追跡する（native cmd で遷移するため。
    // ContactShadowPass / SSAOPass と同じ理由）。
    D3D12_RESOURCE_STATES m_rtState[PassCount] = {};

    // デノイズパスが読む「生 AO」の GPU ハンドル。GenerateAo がトレース直後に詰める。
    D3D12_GPU_DESCRIPTOR_HANDLE m_rawAoSrv{};
    DescriptorHeap* m_rtvHeap = nullptr;   // 影デノイザの RT を遅延確保するために覚えておく
    DescriptorHeap* m_srvHeap = nullptr;   // 生 AO の SRV index → GPU ハンドル変換用
    // SM 6.6 Dynamic Resources（ResourceDescriptorHeap[]）が使えるか。
    // ルートシグネチャのフラグとシェーダ側の分岐が必ず一致していなければならない。
    bool m_dynamicResources = false;

    // --- 影デノイザの履歴（ピンポン）---
    u32  m_shHistWrite = 0;               // 次に書く側（0 or 1）。読む側は 1 - m_shHistWrite
    bool m_shHistAny   = false;           // 履歴が有効な中身を持つか
    u32  m_lastShadowSrv = 0xFFFFFFFFu;   // W2-C4: LastShadowSrv 用
    u64  m_lastShadowSerial = 0;
    u32  GenerateShadowImpl(ID3D12GraphicsCommandList* cmd, const GenerateDesc& d, const RtSettings& s, GpuTimer* timer);
    u64  m_shLastSerial = 0;            // 最後に履歴を書いたフレームの通し番号
    DirectX::XMFLOAT3 m_shLastLightDir{0, -1, 0};
    bool m_shTargetsFailed = false;
    GraphicsDevice* m_device = nullptr;

    u32 m_width  = 0;
    u32 m_height = 0;
    std::wstring m_shaderDir;
};

} // namespace dx12e
