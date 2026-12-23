#pragma once

#include <directx/d3d12.h>
#include <wrl/client.h>

#include <utility>

#include "core/Types.h"

namespace dx12e
{
class GraphicsDevice;
class DescriptorHeap;
class CommandList;

// オフスクリーンのカラーレンダーターゲット。
// 自前の RTV（rtvHeap から確保）と SRV（srvHeap から確保）を持ち、
// シーンを一旦ここへ描いてからポストプロセスでサンプルする用途。
class RenderTarget
{
public:
    void Initialize(GraphicsDevice& device,
                    DescriptorHeap* rtvHeap,
                    DescriptorHeap* srvHeap,
                    u32 width, u32 height,
                    DXGI_FORMAT format,
                    const float clearColor[4]);

    // Initialize / Resize の前に呼ぶと、作るリソースの初期状態を変えられる（既定 RENDER_TARGET）。
    // 「前フレームの結果を読むだけで最初は描かない」RT（カメラのレンダーターゲット）を
    // PIXEL_SHADER_RESOURCE で作り、初回の読み取りで状態違反を出さないために使う。
    void SetInitialState(D3D12_RESOURCE_STATES s) { m_initialState = s; }

    // ウィンドウリサイズ時にリソースを作り直す（RTV ハンドル / SRV インデックスは再利用）。
    // ★古いリソースは即時に解放し、同じ SRV へ上書きする。呼ぶ側は WaitIdle 済み（フレーム外）であること。
    void Resize(GraphicsDevice& device, u32 width, u32 height);

    // 描画の記録中でも呼べる作り直し（WaitIdle 不要）。古いリソースと SRV はフェンス完了まで残し、新しい SRV を取る
    // ＝GetSrvIndex() の値が変わる。RTV は記録時に読まれるだけなので同じハンドルへ書き直す。
    // 同じ大きさなら何もしない。SRV が足りなければ false（元のまま使える）。
    bool ResizeDeferred(GraphicsDevice& device, u32 width, u32 height);

    // リソースだけ解放する（RTV / SRV のスロットは残す。再利用は Resize）。呼ぶ側は GPU が使い終えていること。
    void ReleaseResource() { m_resource.Reset(); }
    // リソースを呼び出し側へ渡して、この RT は空にする（RTV / SRV のスロットは残す）。GPU がまだ読んでいるかもしれない資源を
    // DeferredRelease へ回すための口（ReleaseResource は即時解放）。
    Microsoft::WRL::ComPtr<ID3D12Resource> DetachResource() { return std::move(m_resource); }
    bool HasResource() const { return m_resource != nullptr; }

    // 現在の状態から newState へ遷移（同一状態ならスキップ）。
    void Transition(CommandList& cmd, D3D12_RESOURCE_STATES newState);

    ID3D12Resource*             GetResource() const { return m_resource.Get(); }
    D3D12_CPU_DESCRIPTOR_HANDLE GetRtv()      const { return m_rtv; }
    u32                         GetSrvIndex() const { return m_srvIndex; }
    DXGI_FORMAT                 GetFormat()   const { return m_format; }
    u32                         GetWidth()    const { return m_width; }
    u32                         GetHeight()   const { return m_height; }
    D3D12_RESOURCE_STATES       GetState()    const { return m_state; }  // 生バリア用の現状態

private:
    void CreateResourceAndViews(GraphicsDevice& device, bool allocateViews);

    Microsoft::WRL::ComPtr<ID3D12Resource> m_resource;
    DescriptorHeap*             m_rtvHeap  = nullptr;
    DescriptorHeap*             m_srvHeap  = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE m_rtv{};
    u32                         m_srvIndex = 0xFFFFFFFFu;
    u32                         m_width    = 0;
    u32                         m_height   = 0;
    DXGI_FORMAT                 m_format   = DXGI_FORMAT_R8G8B8A8_UNORM;
    float                       m_clear[4] = {0, 0, 0, 1};
    D3D12_RESOURCE_STATES       m_state    = D3D12_RESOURCE_STATE_RENDER_TARGET;
    D3D12_RESOURCE_STATES       m_initialState = D3D12_RESOURCE_STATE_RENDER_TARGET;
};

} // namespace dx12e
