#pragma once
// ===== UI v2: 形の層の GPU 側（PSO・アップロード・コールバックでの描画・GPU 時間の計測）=====
//
//   ImGuiManager が持つ。EnableUiV2() で Init、毎フレーム BeginFrame()（図形の配列を空にする）→ 描画 →
//   EndFrame() の ImGui::Render の後・RenderDrawData の前に BeginRender()、後に EndRender()。
//   ・図形のインスタンスは 1 フレーム分を 1 本の UPLOAD バッファ（フレームごとのリング）に積む。ヒープ・テクスチャは使わない（ルート SRV）。
//   ・コールバックから呼ばれる DrawBatch は、ImGui の ClipRect をシザーにして 1 バッチを 1 回の DrawInstanced で描く。
//     PSO・ルートシグネチャ・ビューポートは、直後の ImDrawCallback_ResetRenderState が ImGui 側で元に戻す。
//   ・GPU 時間はバッチごとのタイムスタンプ（直前の数フレーム前の結果を読む）。ui.v2 が OFF のときはこのクラスは作られない。
// ★セカンダリビューポート（引き出した OS 窓）では描かない（別のコマンドリストで走るため。仮想入力 / --background では multi-viewport は無効）。

#include <Windows.h>
#include <directx/d3d12.h>
#include <wrl/client.h>

#include <string>
#include <vector>

#include "core/Types.h"

struct ImDrawData;
struct ImVec4;

namespace dx12e::ui::v2
{

struct RendererStats
{
    u32    shapes = 0;          // 直近のフレームの図形の数
    u32    batches = 0;         // 同・バッチ（DrawInstanced）の数
    u32    overflow = 0;        // 上限を超えて捨てた図形の累計
    double gpuMs = -1.0;        // 形の層の GPU 時間（数フレーム前の値。計測できないとき -1）
    double cpuRecordMs = 0.0;   // 直近のフレームの BeginRender（アップロード）+ 全バッチの DrawBatch の CPU 時間
};

class Renderer
{
public:
    static Renderer& Get();

    // shaderDir は UiShapes_VS/PS.cso のあるフォルダ。queue は GPU のタイムスタンプ周波数の取得用（null なら GPU 時間は取らない）。
    bool Init(ID3D12Device* dev, ID3D12CommandQueue* queue, DXGI_FORMAT rtvFormat, const std::wstring& shaderDir, u32 framesInFlight);
    bool Ready() const { return m_pso != nullptr; }
    void Shutdown();

    // ImGui::Render の後・ImGui_ImplDX12_RenderDrawData の前。図形をアップロードし、コールバックが使う状態を設定する。
    void BeginRender(ID3D12GraphicsCommandList* cmd, const ImDrawData* dd);
    // RenderDrawData の後。GPU 時間の解決と、コールバックの無効化。
    void EndRender();

    // ShapeStore のフックから呼ばれる。
    static void DrawBatchHook(u32 batchIndex, const ImVec4& clipRect);

    const RendererStats& Stats() const { return m_stats; }
    u64 VramBytes() const;

private:
    void DrawBatch(u32 batchIndex, const ImVec4& clip);
    void ReadGpuTimes(u32 slot);

    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rs;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_pso;
    Microsoft::WRL::ComPtr<ID3D12Resource>      m_ring;
    u8*      m_ringMapped = nullptr;
    u32      m_slots = 0;
    u64      m_frame = 0;
    u32      m_slot = 0;

    // GPU 計測
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> m_qheap;
    Microsoft::WRL::ComPtr<ID3D12Resource>  m_qread;
    u64                                     m_tsFreq = 0;
    std::vector<u32>                        m_slotTimed;   // スロットごとに書いたバッチ数
    u32                                     m_timedThisFrame = 0;
    static constexpr u32 kMaxTimed = 256;

    // フレーム中の状態（BeginRender〜EndRender の間だけ有効）
    ID3D12GraphicsCommandList* m_cmd = nullptr;
    float  m_view[8] = {};
    float  m_dispPos[2] = {};
    float  m_scale[2] = {1, 1};
    float  m_fbW = 0, m_fbH = 0;
    D3D12_GPU_VIRTUAL_ADDRESS m_va = 0;
    u32    m_uploaded = 0;        // このフレームにアップロードした図形の数（バッチの範囲検査用）
    bool   m_warnedGuard = false; // 守りの警告は 1 回だけ
    double m_recordAccum = 0.0;

    RendererStats m_stats;
};

} // namespace dx12e::ui::v2
