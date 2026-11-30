#pragma once
// ===========================================================================
// UnoFX のグローバルソートの GPU 側の取り決め（W2-D2）。VfxSystem と tests/vfx_sort_gpu_test.cpp が共有する（header-only）。
//   shaders/vfx/VfxSort.hlsl のルートシグネチャ・定数・構造体と一致させること。
//   ルート: [0] b0 = SortCB（8 DWORD）, [1] t0 = SortInst の表（root SRV）, [2] t1 = プール（root SRV）,
//           [3] u0 = キー（root UAV）, [4] u1 = メタ（root UAV。[0] 件数、[4..7] DRAW の引数）, [5] b1 = SimViewCB（root CBV）
//   各パスの間は、全 UAV（null リソース）バリア。meta の読み書きも順序付ける。
// ===========================================================================
#include <directx/d3d12.h>
#include <wrl/client.h>

#include "core/Types.h"
#include "renderer/vfx/VfxSort.h"

namespace dx12e::vfx
{

struct SortCB
{
    u32 a[4];   // x = N, y = k, z = j, w = インスタンスの数
    u32 b[4];   // x = 追記のスレッド数
};
static_assert(sizeof(SortCB) == 8 * 4, "SortCB は 8 DWORD");

// HLSL の SortInst（32B）。CSSortKeys が二分探索で引く
struct SortInstGpu
{
    u32 cum, base, limit, instIdx, priority, mode, pad0, pad1;
};
static_assert(sizeof(SortInstGpu) == 32, "SortInst は 32B");

inline constexpr u32 kSortRootConsts = 0, kSortRootInst = 1, kSortRootPool = 2, kSortRootKeys = 3, kSortRootMeta = 4, kSortRootView = 5;
inline constexpr u32 kSortMetaBytes = 32;       // u32 x 8（[0] 件数、[4..7] DRAW の引数）
inline constexpr u32 kSortMetaArgsOffset = 16;  // ExecuteIndirect の引数のオフセット

enum SortPsoIndex : u32 { kPsoKeys = 0, kPsoLocal, kPsoGlobal, kPsoMergeLocal, kPsoArgs, kSortPsoCount };

inline bool CreateSortRootSignature(ID3D12Device* dev, Microsoft::WRL::ComPtr<ID3D12RootSignature>& out)
{
    D3D12_ROOT_PARAMETER p[6]{};
    p[kSortRootConsts].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[kSortRootConsts].Constants.ShaderRegister = 0; p[kSortRootConsts].Constants.Num32BitValues = 8;
    p[kSortRootInst].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[kSortRootInst].Descriptor.ShaderRegister = 0;
    p[kSortRootPool].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[kSortRootPool].Descriptor.ShaderRegister = 1;
    p[kSortRootKeys].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; p[kSortRootKeys].Descriptor.ShaderRegister = 0;
    p[kSortRootMeta].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; p[kSortRootMeta].Descriptor.ShaderRegister = 1;
    p[kSortRootView].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[kSortRootView].Descriptor.ShaderRegister = 1;
    D3D12_ROOT_SIGNATURE_DESC d{};
    d.NumParameters = 6; d.pParameters = p;
    Microsoft::WRL::ComPtr<ID3DBlob> blob, err;
    if (FAILED(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err))) return false;
    return SUCCEEDED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&out)));
}

// 並べ替えの本体（Local -> Global / MergeLocal ...）を記録する。ルートシグネチャ・キー / メタの UAV は呼び出し側が先に束ねておくこと。
// pso[] は kPsoLocal / kPsoGlobal / kPsoMergeLocal を使う。各パスの後に keys への UAV バリアを入れる。
inline void RecordBitonicPasses(ID3D12GraphicsCommandList* cmd, ID3D12PipelineState* const* pso, ID3D12Resource* /*keys*/, u32 N)
{
    const std::vector<SortPass> plan = PlanSortPasses(N);
    D3D12_RESOURCE_BARRIER uav{};
    uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; uav.UAV.pResource = nullptr;  // keys と meta（Local が gMeta[0] を読み、Args が書く）の両方を順序付けるため全 UAV
    for (const SortPass& sp : plan)
    {
        SortCB cb{};
        cb.a[0] = N; cb.a[1] = sp.k; cb.a[2] = sp.j;
        if (sp.kind == SortPass::Local) cmd->SetPipelineState(pso[kPsoLocal]);
        else if (sp.kind == SortPass::Global) cmd->SetPipelineState(pso[kPsoGlobal]);
        else cmd->SetPipelineState(pso[kPsoMergeLocal]);
        cmd->SetComputeRoot32BitConstants(kSortRootConsts, 8, &cb, 0);
        const u32 groups = sp.kind == SortPass::Global ? (N / 2u + 255u) / 256u : N / kSortLocalSize;
        cmd->Dispatch(groups, 1, 1);
        cmd->ResourceBarrier(1, &uav);
    }
}

} // namespace dx12e::vfx
