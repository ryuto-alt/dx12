#include "renderer/vfx/VfxCoverage.h"

namespace dx12e::vfx
{
// IF の仮の本体（D3 が置き換える）。何も描かない。
bool DrawReactiveCoverage(StageCtx&, D3D12_CPU_DESCRIPTOR_HANDLE, float)
{
    return false;
}
}
