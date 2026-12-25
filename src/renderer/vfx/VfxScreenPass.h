#pragma once
// ===========================================================================
// UnoFX の画面の反応（.uvfx の screen[]）を、トーンマップ後の最終の絵へ掛けるパス（PostPostUber）。
//   表示の矩形を写し、揺れ・放射ぼけ・色ずれ・暗転・閃光を 1 枚で描き戻す。ゲームの UI とエディタの部品はこの後に描くので動かない。
//   使うコマまで GPU リソースを作らない。シェーダーは shaders/vfx/VfxScreen.hlsl。
// ===========================================================================
#include <directx/d3d12.h>
#include <wrl/client.h>

#include <map>

#include "core/Types.h"
#include "renderer/RenderStageHooks.h"
#include "renderer/vfx/VfxPsoQueue.h"
#include "renderer/vfx/VfxScreenState.h"

namespace dx12e::vfx
{

class ScreenPass
{
public:
    ScreenPass() = default;
    ~ScreenPass();
    ScreenPass(const ScreenPass&) = delete;
    ScreenPass& operator=(const ScreenPass&) = delete;

    // PSO が裏で作り終わるまでは何も掛けない（撮影では待つ）
    void Draw(StageCtx& ctx, const ScreenState& s);
    // その形式の PSO を作り始める（作り始めてあれば何もしない）。false = 作れない
    bool Prepare(ID3D12Device* dev, DXGI_FORMAT target);
    u64  VramBytes() const { return m_vram; }

private:
    bool Ensure(StageCtx& ctx, ID3D12Device* dev, const D3D12_RESOURCE_DESC& target, u32 w, u32 h);

    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rs;
    struct Pso { PsoQueue::Handle job; Microsoft::WRL::ComPtr<ID3D12PipelineState> pso; };
    std::map<DXGI_FORMAT, Pso> m_pso;   // 出力先の形式ごと（バックバッファ / 撮影用）
    Microsoft::WRL::ComPtr<ID3D12Resource> m_copy;   // 表示の矩形の写し
    DXGI_FORMAT m_copyFmt = DXGI_FORMAT_UNKNOWN;
    u32  m_w = 0, m_h = 0, m_srv = 0xFFFFFFFFu;
    u64  m_vram = 0;
    bool m_failed = false;
};

} // namespace dx12e::vfx
