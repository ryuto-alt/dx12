#include "renderer/vfx/VfxCoverage.h"

#include "renderer/vfx/VfxSystem.h"

namespace dx12e::vfx
{
// VFX（UnoFX）の被覆を反応マスクへ MAX で足す（K8。マスクを作るのは PI-03 の ReactiveMaskFeature だけで、ここは呼ばれて描くだけ）。
//   全解像度の組 = ソート済みの列を小さな PS で描く（α: min(α * scale, 0.9)、加算: min(luma(rgb) * scale, 0.9)）。
//   半解像度の組 = 1 - T を合成と同じ nearest-depth でアップサンプルして書く。
//   VFX が無い / 今フレーム描いていないときは false を返し、何も記録しない。
bool DrawReactiveCoverage(StageCtx& ctx, D3D12_CPU_DESCRIPTOR_HANDLE r8Rtv, float reactiveScale)
{
    VfxSystem* sys = VfxSystem::Active();
    return sys ? sys->DrawCoverage(ctx, r8Rtv, reactiveScale) : false;
}
}
