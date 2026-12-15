#include "renderer/PhysicalCameraApply.h"

#include <entt/entity/registry.hpp>

#include "ecs/components/PhysicalCamera.h"
#include "renderer/PhysicalCameraMath.h"

#include <algorithm>

namespace dx12e
{
void ApplyPhysicalCamera(PostProcessSettings& pp, const entt::registry& reg, entt::entity activeCam,
                         const DirectX::XMFLOAT3& /*viewPos*/, float fps)
{
    if (activeCam == entt::null || !reg.valid(activeCam)) return;
    const auto* pc = reg.try_get<PhysicalCameraComponent>(activeCam);
    if (!pc || !pc->enabled) return;   // コンポーネントが無い / 無効 = 何もしない（従来と同じ）

    // 露出: モード 3（カメラ）を、既存の手動（モード 1）へ書き換える。式は PostProcess の手動と同じ（EV100 = 15 が露出 0 の基準）なので、
    // 同じ EV100 ならモード 1 とビット一致する。モード 3 以外のときは何も触らない。
    if (pc->driveExposure && pp.exposureMode == 3)
    {
        pp.exposureMode = 1;
        pp.ev100 = static_cast<float>(pcam::Ev100(pc->fStop, pc->shutterS, pc->iso));
    }

    // 被写界深度: F 値・焦点距離・センサ高・合焦距離。DoF の ON / OFF は人の設定のまま（ここでは入れない）。
    // 合焦のエンティティ指定（focusEntityGuid）は W3 では使わない（距離 focusDist のみ。エンティティへの合焦は従来の dofFocusName）。
    if (pc->driveDof)
    {
        pp.dofAperture = pc->fStop;
        pp.dofFocalLength = pc->focalMm;
        pp.dofSensorHeightMm = pc->sensorH;
        if (pc->focusDist > 0.0f) pp.dofFocusDist = pc->focusDist;
    }

    // モーションブラー: 強度 = シャッター秒 × fps（180 度 = 0.5）。ON / OFF は人の設定のまま。
    if (pc->driveMotionBlur && fps > 1.0f)
        pp.mbStrength = std::clamp(static_cast<float>(pcam::MotionBlurStrength(pc->shutterS, fps)), 0.0f, 3.0f);
}
} // namespace dx12e
