#pragma once
// 光の格子（.uvfx の layers[].light）: 焼いた立体 1 つにつき 1 枚の RGBA16F を compute で作る。中身と式は shaders/vfx/VfxLightGrid.hlsl、読む側は fx/FxVolumeLight.hlsli。
//   LayerRenderer が 1 つ持つ。使うレイヤーが現れるまで何も作らない。1 フレームに 1 回だけ作り、副ビューも同じものを読む。
#include <directx/d3d12.h>
#include <wrl/client.h>

#include <map>
#include <vector>

#include "core/Types.h"
#include "renderer/vfx/VfxPsoQueue.h"
#include "renderer/vfx/VfxLightGridMath.h"

namespace dx12e
{
class DescriptorHeap;
}
namespace dx12e::vfx
{

class LightGrid
{
public:
    struct Job
    {
        u64      key = 0;
        GridDims dims;
        float    ext[3] = {1, 1, 1};   // 箱の大きさ（ローカル m）
        float    dir[3] = {0, 1, 0};   // 光の来る方（ローカル、長さ 1）
        D3D12_GPU_VIRTUAL_ADDRESS cb = 0;
        bool     bricks = false;       // .uvol 版 2
        bool     around = false;       // まわりの灯りがある（半分の格子に、届いた光の色を焼く）
    };
    ~LightGrid();
    // 使えなければ（シェーダーが無い、メモリ不足）false。以後は呼んでも何もしない。
    //   初回は PSO を裏で作り始める。wait = false なら、出来るまで false を返し、その間は Pending() が true
    bool Ready(ID3D12Device* dev, bool wait);
    bool Pending() const { return m_job && !m_ready && !m_failed; }
    void Build(ID3D12GraphicsCommandList* cmd, ID3D12Device* dev, DescriptorHeap& heap, const std::vector<Job>& jobs, u32 frame);
    u32  Srv(u64 key, u32 frame) const;   // このフレームに作ったもの。無ければ 0xFFFFFFFF
    u32  AroundSrv(u64 key, u32 frame) const;   // まわりの灯りの格子。このフレームに灯りが無ければ 0xFFFFFFFF
    void Trim(u32 frame);                 // しばらく使っていないものを返す
    u64  VramBytes() const { return m_vram; }

private:
    using Res = Microsoft::WRL::ComPtr<ID3D12Resource>;
    struct Tex { Res res; u32 srv = 0xFFFFFFFFu; u32 uav[kLightGridMips] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu}; u64 bytes = 0; };
    struct Grid { Tex tex, around; GridDims dims; u32 frame = 0, aroundFrame = 0; };
    struct Work { Tex dens, sweep, cone; GridDims dims; u32 frame = 0; };
    bool Create(ID3D12Device* dev, DescriptorHeap& heap, Tex& t, u32 x, u32 y, u32 z, u32 mips, DXGI_FORMAT fmt, const wchar_t* name);
    void Drop(Tex& t);
    void CreatePsos(ID3D12Device* dev);

    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rs;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_pso[7];
    std::map<u64, Grid> m_grids;
    std::vector<Work>   m_works;
    DescriptorHeap*     m_heap = nullptr;
    u64  m_vram = 0;
    PsoQueue::Handle m_job;
    bool m_ready = false, m_failed = false;
};

} // namespace dx12e::vfx
