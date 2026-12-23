#pragma once
// ScreenSpaceLightingPass - W3-C5 / LS-07 SSILVB（可視性ビットマスクの画面空間ライティング）。
//
// SsgiSettings::algorithm == 1 のとき、GTAO（SSAOPass）と SSGI（ScreenSpaceGiPass）の両方の代わりに働く。
//   ① Capture  … 不透明（と自己発光）まで描き終えた HDR 色を半分に縮めて次フレームへ残す。VFX・半透明・ポストは入らない。
//   ② Generate … 深度 + G-Buffer + 速度 + ①の色から、t8（可視率 / ベント法線 / 円錐の cos）と t17（照り返し / 色の分かった割合）を作る。
// 持ち主は ScreenSpaceGiPass（寿命・Resize・履歴の破棄・ホットリロードが同じ）。テクスチャと PSO は最初に使うときに作る
// （algorithm=0 のままなら VRAM も起動時間も増えない）。シェーダは shaders/screenspace/SSILVB.hlsl、式の写しは renderer/SsilvbMath.h。
#include <directx/d3d12.h>
#include <wrl/client.h>
#include <DirectXMath.h>
#include <array>
#include <memory>
#include <string>
#include <vector>

#include "core/Types.h"
#include "renderer/SsgiSettings.h"

namespace dx12e
{
class GraphicsDevice;
class DescriptorHeap;
class ConstantBuffer;
class CommandList;
class RenderTarget;
class Texture;

class ScreenSpaceLightingPass
{
public:
    static constexpr u32 kInvalid = 0xFFFFFFFFu;

    ScreenSpaceLightingPass();
    ~ScreenSpaceLightingPass();
    ScreenSpaceLightingPass(const ScreenSpaceLightingPass&) = delete;
    ScreenSpaceLightingPass& operator=(const ScreenSpaceLightingPass&) = delete;

    void Initialize(GraphicsDevice& device, DescriptorHeap* srvHeap, u32 width, u32 height, const std::wstring& shaderDir);
    // GPU が止まっているときに呼ぶこと（ApplyRenderResolution の約束と同じ）。次に使うときに作り直す。
    void Resize(u32 width, u32 height);
    void RecreatePipelines();
    // 時間の履歴と前フレームの色を捨て、ノイズの位相も 0 へ戻す（決定論の撮影はここから数え始める）。
    void InvalidateHistory();

    // PSO・テクスチャ・ノイズが揃っているか（無ければ作る）。false なら呼び出し側は従来の GTAO / SSGI で描く。
    bool Prepare(ID3D12GraphicsCommandList* cmd);

    struct Desc
    {
        const SsgiSettings* settings = nullptr;
        DirectX::XMFLOAT4X4 view{}, proj{};   // ジッタなし・非転置
        u32   depthSrv = kInvalid, gbufferSrv = kInvalid, velocitySrv = kInvalid;   // シェーダ可視ヒープの番号
        u32   frameIndex  = 0;
        u64   frameSerial = 0;                // 連続したフレームか（1 つでも飛んだら履歴を使わない）
        float clampScale  = 1.0f;             // 物理ライティング単位のとき 1 / kClassicUnitScale
    };
    // 深度・G-Buffer・速度は compute から読める状態で渡す。成功したら AoSrv / GiSrv が PIXEL | NON_PIXEL の読取状態。
    bool Generate(ID3D12GraphicsCommandList* cmd, const Desc& d);
    // sceneRT の状態は呼び出し側へ戻す（入口の状態のまま出る必要はない。RenderTarget が追跡する）。
    void Capture(CommandList& cmd, RenderTarget& sceneRT, const Desc& d);

    u32  AoSrv() const;
    u32  GiSrv() const;
    bool RanLastFrame() const { return m_ran; }
    void MarkIdle();          // 今フレームは使わない（履歴は続かない）
    u64  VramBytes() const { return m_vram; }

private:
    struct Tex
    {
        Microsoft::WRL::ComPtr<ID3D12Resource> res;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        u32 srv = 0, uav = 0;   // m_block からの相対番号（uav はミップの数だけ続く）
    };
    enum TexId : u32 { PrevColor = 0, ViewZ0, ViewZ1, ColorMips, Normal, TraceA, TraceB, HistA0, HistA1, HistB0, HistB1, OutAo, OutGi, TexCount };

    bool CreatePipelines();
    bool CreateTargets();
    bool EnsureStbn(ID3D12GraphicsCommandList* cmd);
    void ReleaseTargets();
    void To(ID3D12GraphicsCommandList* cmd, std::initializer_list<u32> ids, D3D12_RESOURCE_STATES next);
    u32  Srv(u32 id) const;
    u32  Uav(u32 id, u32 mip = 0) const;
    u32  FillConstants(const Desc& d, u32 slot);   // slot 0 = Generate / 1 = Capture
    void Bind(ID3D12GraphicsCommandList* cmd, u32 cbIndex);

    enum Pso : u32 { PsoCapture = 0, PsoPrep, PsoTrace, PsoTemporal, PsoSpatial, PsoUpsample, PsoCount };
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rs;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_pso[PsoCount];
    Tex m_tex[TexCount];
    std::unique_ptr<ConstantBuffer> m_cb;
    std::unique_ptr<Texture>        m_stbn;
    u32  m_stbnSrv = kInvalid;
    GraphicsDevice* m_device  = nullptr;
    DescriptorHeap* m_srvHeap = nullptr;
    std::wstring    m_shaderDir;
    u32  m_block = kInvalid;
    u32  m_width = 0, m_height = 0, m_halfW = 0, m_halfH = 0;
    u32  m_write = 0;             // 今フレームの履歴 / 視深度を書く側
    u32  m_phase = 0;
    u64  m_lastSerial  = 0;       // 履歴を書いたフレーム
    u64  m_colorSerial = 0;       // 色を残したフレーム
    std::array<i32, 4> m_histSize{};   // 履歴を書いたときの大きさ（フル w,h / ハーフ w,h）
    bool m_histValid = false, m_colorValid = false;
    bool m_psoFailed = false, m_stbnFailed = false, m_targetsOk = false, m_ran = false;
    u32  m_sceneSrv = kInvalid;
    u64  m_vram = 0;
    DirectX::XMFLOAT4X4 m_prevViewProj{};
    DirectX::XMFLOAT3 m_prevEye{}, m_prevFwd{};
    bool m_cut = false;   // このフレームでカメラが飛んだ（可視率と照り返しの履歴だけ切る。色の再投影は深度で照合するので使う）
};

} // namespace dx12e
