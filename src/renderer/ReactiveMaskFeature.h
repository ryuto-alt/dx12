#pragma once
// ReactiveMaskFeature（W2-BD-B2 / PI-03）: TAA v2 / TAAU / DLSS 用のリアクティブマスク（R8）を差分方式で作る IRenderFeature。
//   BeforeParticles    : シーン色を R11G11B10 の pre へ写す（ReactiveCopy.hlsl）
//   BeforeTemporal     : (ポストの中 = PostFX の内数) post と pre の差から R8 を書き（ReactiveMask.hlsl）、VFX の被覆を MAX で重ねる（vfx::DrawReactiveCoverage）
//                        そのあと TaaPass::SetReactive でマスクと深度の口を渡す
//   BeforeShadows      : quality>=1 の TAA native のとき、ミップバイアス（mipBiasOffset）を ctx.SetTexMipBias で足す（DLSS のフレームは呼ばない）
//   生成するのは「TAA / TAAU / DLSS のどれかが有効・主ビュー・粒子（旧系 / UnoFX）が 1 つ以上」のフレームだけ。それ以外はスコープも記録されない。
//   半透明のメッシュ（sortKey==3）は BeforeParticles より前に描かれるのでマスクに入らない（仕様。docs/API_REFERENCE.md）。
#include "renderer/RenderStageHooks.h"
#include "renderer/TaaSettings.h"

namespace dx12e
{
class TaaPass;

// ホスト（Application）がフレームごとに答える。AppAccess::ReactiveBindHost（mcp/ApplicationMcpLaneB.cpp）が結線する。
struct ReactiveFrame
{
    bool    taaEnabled = false;       // TAA の設定が有効で、パスが準備済み・透視ビュー
    bool    dlss = false;             // 今フレーム DLSS で描く
    bool    taau = false;             // 今フレーム TAAU で描く
    bool    particlesAlive = false;   // 旧系の粒子 / UnoFX の生きているインスタンスが 1 つ以上
    bool    distortDrawn = false;     // 旧系の歪みを描いた
    D3D12_GPU_DESCRIPTOR_HANDLE distortSrv{};
    TaaV2   v2{};
    TaaPass* taa = nullptr;
};
struct ReactiveHost
{
    void* user = nullptr;
    bool (*query)(void* user, ReactiveFrame& out) = nullptr;
};
void SetReactiveHost(const ReactiveHost& h);   // 空の ReactiveHost で解除

struct ReactiveStats
{
    u64  recordedFrames = 0;     // マスクを書いたフレーム数
    u64  copyRecorded = 0;       // pre のコピーを記録した回数
    u32  width = 0, height = 0;
    u64  vramBytes = 0;
    bool maskReady = false;      // 直近のフレームでマスクを書いた（BeforeTemporal の前まで true）
    bool coverageDrawn = false;  // 直近に VFX の被覆が描かれた
};

class ReactiveMaskFeature : public IRenderFeature
{
public:
    // 他の機能（TAA v2 / TAAU）が読む R8 の SRV。マスクが無いフレームは ptr==0。
    static D3D12_GPU_DESCRIPTOR_HANDLE Srv();
    static ReactiveStats Stats();
};

} // namespace dx12e
