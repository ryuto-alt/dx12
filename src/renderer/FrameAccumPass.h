#pragma once
// 時間をかけて描く撮影（screenshot_final の accumulate）で、線形の色を N 枚ぶん平均する compute 1 本。撮影のとき以外は作らない。
#include <directx/d3d12.h>
#include <wrl/client.h>
#include <string>

#include "core/Types.h"

namespace dx12e
{
class GraphicsDevice;
class DescriptorHeap;

class FrameAccumPass
{
public:
    ~FrameAccumPass();
    // src = シーン HDR（読み取り状態）を k 枚目（0 始まり）として平均へ混ぜる。戻りは平均の SRV の番号（読み取り状態。失敗は kInvalidIndex と err）
    u32 Add(GraphicsDevice& device, ID3D12GraphicsCommandList* cmd, DescriptorHeap& heap, const std::wstring& shaderDir,
            u32 srcSrv, u32 w, u32 h, u32 k, std::string& err);

private:
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rs;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_pso;
    Microsoft::WRL::ComPtr<ID3D12Resource>      m_mean;   // RGBA32F
    DescriptorHeap* m_heap = nullptr;
    u32 m_srv = 0xFFFFFFFFu, m_uav = 0xFFFFFFFFu, m_w = 0, m_h = 0;
};

} // namespace dx12e
