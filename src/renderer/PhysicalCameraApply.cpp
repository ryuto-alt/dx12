#include "renderer/PhysicalCameraApply.h"

namespace dx12e
{
void ApplyPhysicalCamera(PostProcessSettings& ppApplied, const entt::registry& reg, entt::entity activeCam,
                         const DirectX::XMFLOAT3& viewPos, float fps)
{
    (void)ppApplied; (void)reg; (void)activeCam; (void)viewPos; (void)fps;   // B0: 空の実装
}
} // namespace dx12e
