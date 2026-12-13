#pragma once

#include <directx/d3d12.h>
#include <wrl/client.h>

#include <utility>
#include <vector>

#include "core/Types.h"

namespace dx12e
{

class GraphicsDevice;

// ---------------------------------------------------------------------------
// PipelineStateBuilder  (Builder パターン)
// ---------------------------------------------------------------------------
class PipelineStateBuilder
{
public:
    PipelineStateBuilder();

    PipelineStateBuilder& SetRootSignature(ID3D12RootSignature* rs);
    PipelineStateBuilder& SetVertexShader(const void* bytecode, SIZE_T size);
    PipelineStateBuilder& SetPixelShader(const void* bytecode, SIZE_T size);
    PipelineStateBuilder& SetInputLayout(const D3D12_INPUT_ELEMENT_DESC* elements, u32 count);
    PipelineStateBuilder& SetRenderTargetFormat(DXGI_FORMAT format);
    // MRT（複数レンダーターゲット）版。深度プリパスの DepthVelocityGBuffer モード用。
    // count は 0..8。既存の SetRenderTargetFormat（1本 or 0本）は温存してあるので、
    // 従来の呼び出し側は一切影響を受けない。
    PipelineStateBuilder& SetRenderTargetFormats(u32 count, const DXGI_FORMAT* formats);
    PipelineStateBuilder& SetDepthStencilFormat(DXGI_FORMAT format);
    PipelineStateBuilder& SetDepthEnabled(bool enabled);
    PipelineStateBuilder& SetDepthWrite(bool enabled);  // 深度テストは残しつつ書き込みのみ制御（半透明オーバーレイ用）
    PipelineStateBuilder& SetAlphaBlendEnabled(bool enabled);
    PipelineStateBuilder& SetAdditiveBlendEnabled(bool enabled);  // 加算合成（発光パーティクル用）
    PipelineStateBuilder& SetCullMode(D3D12_CULL_MODE mode);
    PipelineStateBuilder& SetDepthBias(i32 bias, f32 slopeScaledBias);
    PipelineStateBuilder& SetDepthFunc(D3D12_COMPARISON_FUNC func);  // 深度比較関数（プリパス併用で LESS_EQUAL 等）
    // 深度クリップ（既定 ON）。OFF は pancaking 用: ニア / ファーの外の頂点を捨てずに深度 [0,1] へ押し付ける（W1-C6）。
    PipelineStateBuilder& SetDepthClip(bool enabled);

    Microsoft::WRL::ComPtr<ID3D12PipelineState> Build(GraphicsDevice& device);

private:
    friend class PipelineStateBatch;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC m_desc{};
};

// ---------------------------------------------------------------------------
// PipelineState
// ---------------------------------------------------------------------------
class PipelineState
{
public:
    void Initialize(GraphicsDevice& device, PipelineStateBuilder& builder);

    ID3D12PipelineState* Get() const { return m_pso.Get(); }
    void Set(Microsoft::WRL::ComPtr<ID3D12PipelineState> pso) { m_pso = std::move(pso); }

private:
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_pso;
};

// ---------------------------------------------------------------------------
// PipelineStateBatch: 互いに独立した PSO をまとめて複数スレッドで作る（起動時間の短縮）。
//   CreateGraphicsPipelineState はデバイスに対してスレッドセーフで、ドライバのコンパイルは並列に走る。
//   キャッシュの無い初回起動では PSO 1 本が約 0.8 秒かかり、直列だと数秒になる。
//   Add した時点の builder の中身（シェーダのバイトコードは写して持つ。入力レイアウト・ルートシグネチャは Run が終わるまで
//   生きていること）を持つので、呼び出し側は builder もシェーダの変数も続けて書き換えて / 捨ててよい。
//   Run は全部作り終えてから戻る（失敗は最初の例外を再送出）。
// ---------------------------------------------------------------------------
class PipelineStateBatch
{
public:
    void Add(PipelineState& dst, const PipelineStateBuilder& builder);
    void Run(GraphicsDevice& device);
    size_t Size() const { return m_jobs.size(); }

private:
    struct Job
    {
        PipelineState*       dst;
        PipelineStateBuilder builder;
        std::vector<uint8_t> vs, ps;   // シェーダのバイトコードの写し（builder の desc がここを指す）
    };
    std::vector<Job> m_jobs;
};

} // namespace dx12e
