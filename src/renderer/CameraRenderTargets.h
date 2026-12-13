#pragma once
// ===========================================================================
// CameraRenderTargetPool — カメラ（CameraRenderTarget）の出力先になる、名前付きオフスクリーン RT の置き場。
//
// 1 本 = HDR シーン RT + LDR 出力 RT + 深度 + 専用の b1。LDR 出力（トーンマップ + ガンマ済み）が
// 材質のテクスチャ "rt:<name>" として貼られる。描くのは Application::RenderCameraRenderTargets
// （主ビューの後。ViewDesc を詰めて RenderView を呼ぶだけ）。
//
// ★状態の契約: LDR 出力は PIXEL_SHADER_RESOURCE で作り、描くときだけ RENDER_TARGET に遷移して戻す
//   （RenderView の出口）。つまり主ビューが読む瞬間（フレームの頭〜主ビュー）は必ず PIXEL_SHADER_RESOURCE。
//   読むのは「前フレームまでに描かれた絵」＝ 1 フレーム遅れ。自分自身を映すカメラ（テレビがテレビを映す入れ子）も
//   同じ理由で落ちない（その RT を描いている間だけ、その RT を参照する材質は黒に差し替える）。
// ★資源の作成 / 作り直し / 解放は Sync() だけ（Run ループのフレーム外。必要なときだけ waitIdle を呼ぶ）。
//   スロット数は camrt::kMaxTargets で固定。RTV / DSV / SRV のスロットは初回に 1 度だけ確保し、
//   解放しても返さない（再利用）ので、SRV ヒープを食い尽くさない（最大 8 本 x SRV 2 個）。
// ===========================================================================
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <directx/d3d12.h>
#include <wrl/client.h>

#include "core/Types.h"
#include "graphics/Buffer.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/RenderTarget.h"
#include "renderer/CameraRenderTargetLogic.h"

namespace dx12e
{

class GraphicsDevice;

class CameraRenderTargetPool
{
public:
    static constexpr DXGI_FORMAT kHdrFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;   // Application の kSceneColorFormat と同じ
    static constexpr DXGI_FORMAT kLdrFormat = DXGI_FORMAT_R8G8B8A8_UNORM;

    struct Slot
    {
        bool        used = false;
        std::string name;
        u32         width = 0, height = 0;
        u32         generation = 0;           // 資源を作る / 作り直す / 捨てるたびに増える
        std::unique_ptr<RenderTarget>   hdr;  // HDR シーン RT（RenderView の sceneColor）
        std::unique_ptr<RenderTarget>   ldr;  // LDR 出力（材質が読む。PIXEL_SHADER_RESOURCE で置く）
        Microsoft::WRL::ComPtr<ID3D12Resource> depth;
        D3D12_CPU_DESCRIPTOR_HANDLE     dsv{};
        std::unique_ptr<ConstantBuffer> frameCB;   // このビュー専用の b1
        bool        viewsReady = false;       // RTV / DSV / SRV を確保済みか

        // Sync が毎フレーム更新する要求
        bool enabled = false;
        u32  every = 1;
        u32  owner = 0;                       // 描くカメラの entity id
        // 実行時の数字
        u32  counter = 0;                     // 間引き用
        u64  renderedCount = 0;               // これまでに描いた回数
        u64  lastRenderedFrame = 0;           // 最後に描いたフレーム番号（Application の通し番号）

        bool Ready() const { return used && ldr && ldr->HasResource() && hdr && hdr->HasResource() && depth; }
    };

    CameraRenderTargetPool();
    ~CameraRenderTargetPool();
    CameraRenderTargetPool(const CameraRenderTargetPool&) = delete;
    CameraRenderTargetPool& operator=(const CameraRenderTargetPool&) = delete;

    void Initialize(GraphicsDevice& device, DescriptorHeap* srvHeap);
    // 全スロットの資源を捨てる（waitIdle は呼び出し側が渡す）。終了時 / シーン切替時。
    void ReleaseAll(const std::function<void()>& waitIdle);
    void ReleaseSlot(u32 index, const std::function<void()>& waitIdle);   // 1 本だけ捨てる（持ち主のカメラが消えた）

    // 要求列（カメラ 1 台 = 1 要求）へスロットを合わせる。資源を壊す・作り直すときだけ waitIdle を呼ぶ。
    // 戻り値 true = 構成が変わった（Version が進んだ）。
    bool Sync(const std::vector<camrt::Request>& requests, const std::function<void()>& waitIdle);

    Slot*       Find(const std::string& name);          // Ready() なスロット。無ければ nullptr
    Slot*       At(u32 i)       { return i < camrt::kMaxTargets ? &m_slots[i] : nullptr; }
    const Slot* At(u32 i) const { return i < camrt::kMaxTargets ? &m_slots[i] : nullptr; }
    int         IndexOf(const std::string& name) const;
    u32         Version() const { return m_version; }   // 構成（作成 / 大きさ変更 / 解放）が変わるたびに増える
    u32         UsedCount() const;
    u32         DroppedLastSync() const { return m_dropped; }   // 上限超えで落ちた要求の数（診断用）

private:
    void CreateResources(Slot& s, u32 w, u32 h);
    void DestroyResources(Slot& s);

    GraphicsDevice* m_device = nullptr;
    DescriptorHeap* m_srvHeap = nullptr;
    std::unique_ptr<DescriptorHeap> m_rtvHeap;   // 専用（共有の offscreen RTV ヒープを食わない）
    std::unique_ptr<DescriptorHeap> m_dsvHeap;
    Slot m_slots[camrt::kMaxTargets];
    u32  m_version = 1;
    u32  m_dropped = 0;
};

} // namespace dx12e
