#pragma once
// ===========================================================================
// CombineLutPass — Combine-LUT（W3-B4）。32^3 RGBA16F の 3D テクスチャへ「白の補正 / 色温度 → グレーディング → トーンマップ →
// 表示の符号化」を焼く compute（shaders/post/CombineLut.hlsl）。uber（PostProcess.hlsl）が 1 回引くだけで使う。
//   ・設定のうち LUT の結果に効く欄（renderer/ColorPipeline.h の CombineLutKey）が変わったフレームだけ作り直す。
//     変わらないフレームは何も記録しない（GPU スコープも張らない）。露出は LUT の前で uber が掛けるので鍵に入らない。
//   ・PostProcess が所有する（PostProcess::Apply の中から Update を呼ぶ）。FeatureRegistry には載せない
//     （デバイス・ポスト設定へ触れる口が無いため）。
// ===========================================================================
#include <directx/d3d12.h>
#include <wrl/client.h>
#include <future>
#include <memory>
#include <string>
#include <vector>

#include "core/Types.h"
#include "renderer/PostProcessSettings.h"

namespace dx12e
{
class GraphicsDevice;
class DescriptorHeap;
class ConstantBuffer;
class GpuTimer;

class CombineLutPass
{
public:
    CombineLutPass();
    ~CombineLutPass();

    bool Initialize(GraphicsDevice& device, DescriptorHeap* srvHeap, const std::wstring& shaderDir, u32 frameCount);
    void RecreatePipelines(GraphicsDevice& device);
    bool IsReady() const { return m_pso != nullptr && m_lut != nullptr; }

    // この設定で LUT が要るなら、必要なときだけ作り直して SRV（PIXEL_SHADER_RESOURCE）を返す。要らない・未準備は ptr = 0。
    // cmd には srvHeap がバインド済みであること。slotHint = フレーム多重化 CB のスロット選択（frameIndex）。
    D3D12_GPU_DESCRIPTOR_HANDLE Update(ID3D12GraphicsCommandList* cmd, GpuTimer* timer, const PostProcessSettings& s, u32 frameIndex);

    // 計測・試験用: 作り直した回数
    u32 RegenCount() const { return m_regenCount; }

    // Uno DRT（トーンマッパ 7）の 65^3 の表。ピークが変わったら裏で作り直す（最初の 1 回だけは同期。%LOCALAPPDATA% のキャッシュがあれば読むだけ）。
    // 試験用: 表の作成の統計
    struct DrtStats { u32 builds = 0; u32 cacheHits = 0; double lastBuildMs = 0.0; };
    const DrtStats& GetDrtStats() const { return m_drtStats; }

private:
    bool UpdateDrt(ID3D12GraphicsCommandList* cmd, double peakNits, u32 frameIndex);   // 表の準備ができて GPU にあれば true
    void UploadDrt(ID3D12GraphicsCommandList* cmd, const std::vector<float>& table, u32 frameIndex);
    static constexpr u32 kMaxPerFrame = 4;   // PostProcess と同じ（メイン + プレビュー + 予備）

    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_pso;
    Microsoft::WRL::ComPtr<ID3D12Resource>      m_lut;      // 32^3 RGBA16F
    Microsoft::WRL::ComPtr<ID3D12Resource>      m_drtDummy; // 1^3（Uno DRT の表が無いときの t0）
    std::unique_ptr<ConstantBuffer>             m_cb;
    DescriptorHeap* m_srvHeap = nullptr;
    u32 m_block = 0;            // [0]=LUT SRV [1]=LUT UAV [2]=DRT SRV（ダミー）
    std::wstring m_shaderDir;
    u32 m_frameCount = 3;
    u32 m_lastFrameIndex = 0xFFFFFFFFu;
    u32 m_applyIndex = 0;
    u64 m_key = 0;
    bool m_valid = false;       // m_key の LUT が焼けている
    u32 m_regenCount = 0;

    // ---- Uno DRT の表 ----
    Microsoft::WRL::ComPtr<ID3D12Resource> m_drtTex;              // 65^3 RGBA16F（初めて要るときに作る）
    Microsoft::WRL::ComPtr<ID3D12Resource> m_drtUpload[3];        // フレーム多重化
    std::future<std::vector<float>> m_drtFuture;
    double m_drtHavePeak = 0.0;      // GPU にある表のピーク（0 = 無い）
    double m_drtBuildingPeak = 0.0;  // 作成中のピーク（0 = 無し）
    bool   m_drtResident = false;    // 表が PIXEL_SHADER_RESOURCE で GPU にある
    DrtStats m_drtStats;
};

} // namespace dx12e
