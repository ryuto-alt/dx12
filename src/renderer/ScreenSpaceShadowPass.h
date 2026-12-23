#pragma once
// ScreenSpaceShadowPass - W2-C4 / LS-03 波面方式の画面空間の影（太陽 + ローカル光 3 灯）。
//
// ContactShadowSettings::mode == 1 のとき ContactShadowPass の代わりに働く。流れ:
//   ① ContactShadowPass::Generate が mode 1 のとき、入力（深度・行列・灯）を Stage() へ預けて何も描かない。
//   ② RT の画面パスの直後に AppAccess::ScreenSpaceShadowRun（RQ-C17）が Run() を呼ぶ。灯ごとに 8 区画のディスパッチ
//      （ScreenShadowMath）で R8 を作り、最後の 1 パス（CSPack）で RGBA8 に詰める（R = min(太陽, RT の太陽影) / GBA = ローカル光）。
//   ③ AfterDepthPrepass の機能（MakeScreenSpaceShadowFeature）が、詰めた SRV を ContactShadowWriter::Provide() で t11 へ差し込む。
//      フォワードは無改造（t11 の合成のまま）。t11 の中身を書くのは CSPack だけ。
#include <directx/d3d12.h>
#include <wrl/client.h>
#include <DirectXMath.h>
#include <memory>
#include <string>

#include "core/Types.h"
#include "graphics/ResolutionLevels.h"   // unique_ptr<LeveledTexture>
#include "renderer/ContactShadowSettings.h"
#include "renderer/ContactShadowPass.h"

namespace dx12e
{
class GraphicsDevice;
class DescriptorHeap;
class ConstantBuffer;

class ScreenSpaceShadowPass
{
public:
    static constexpr u32 kInvalid = 0xFFFFFFFFu;
    static constexpr u32 kLights  = 4;   // 太陽 + ローカル 3

    ScreenSpaceShadowPass();
    ~ScreenSpaceShadowPass();

    void Initialize(GraphicsDevice& device, DescriptorHeap* srvHeap, u32 width, u32 height, const std::wstring& shaderDir);
    void RecreatePipelines(GraphicsDevice& device);
    void Resize(GraphicsDevice& device, u32 width, u32 height);
    bool IsReady() const { return m_psoSweep != nullptr && m_psoPack != nullptr && m_resourcesOk; }

    // ContactShadowPass::Generate（mode 1）が預ける今フレームの入力。
    struct Frame
    {
        bool                         valid = false;
        D3D12_GPU_DESCRIPTOR_HANDLE  depthSrv{};
        ContactShadowSettings        settings{};
        DirectX::XMFLOAT4X4          view{}, proj{};
        DirectX::XMFLOAT3            lightDir{0, -1, 0};   // 太陽の進行方向（ワールド）
        u32                          vpLeft = 0, vpTop = 0, vpW = 0, vpH = 0;
        u32                          frameIndex = 0;
        bool                         sunEnabled = true;
        ContactLocalLight            locals[3]{};
        u32                          localCount = 0;
    };
    void Stage(const Frame& f);
    const Frame& Staged() const { return m_frame; }

    // 預けた入力で 8 区画 x 灯数を掃き、RGBA8 へ詰める。戻り値は詰めた SRV（m_srvHeap 内の番号）。失敗は kInvalid。
    // depth は PIXEL_SHADER_RESOURCE で渡し、同じ状態で返す。rtSunSrv は RT の太陽影（R8）の SRV 番号（無ければ kInvalid）。
    // 結果は「保留」にも入る（Provide する機能が受け取る）。
    u32 Run(ID3D12GraphicsCommandList* cmd, ID3D12Resource* depth, u32 rtSunSrv);

    // 保留（今フレームの Run の結果）。AfterDepthPrepass の機能が Take して Provide する。
    static bool HasPending();
    static u32  TakePending();
    static void ClearPending();

    u64 VramBytes() const;
    // 直近の Run が掃いた灯の数と、予算のため灯を減らしたか（太陽だけへの縮退）。
    u32  LastLights() const { return m_lastLights; }
    bool LastDegraded() const { return m_lastDegraded; }

private:
    void CreateTargets(GraphicsDevice& device);
    void ReleaseTargets();
    void Transition(ID3D12GraphicsCommandList* cmd, ID3D12Resource* res, D3D12_RESOURCE_STATES& state, D3D12_RESOURCE_STATES next);

    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rsSweep, m_rsPack;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoSweep, m_psoPack;
    Microsoft::WRL::ComPtr<ID3D12Resource>      m_mask[kLights];   // 灯ごとの R8
    Microsoft::WRL::ComPtr<ID3D12Resource>      m_packed;          // RGBA8
    std::unique_ptr<LeveledTexture>             m_levels[kLights + 1];   // 動的解像度の間だけ（マスク 4 + 詰め）。記述子は [0] がまとめて持つ
    D3D12_RESOURCE_STATES m_maskState[kLights]{};
    D3D12_RESOURCE_STATES m_packedState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    std::unique_ptr<ConstantBuffer> m_lightCB;
    DescriptorHeap* m_srvHeap = nullptr;
    GraphicsDevice* m_device  = nullptr;
    u32  m_block = 0xFFFFFFFFu;   // [0..3] マスクの UAV / [4..7] マスクの SRV / [8] 詰めの UAV / [9] 詰めの SRV
    u32  m_width = 0, m_height = 0;
    bool m_resourcesOk = false;
    u32  m_lastLights = 0;
    bool m_lastDegraded = false;
    std::wstring m_shaderDir;
    Frame m_frame;
};

} // namespace dx12e
