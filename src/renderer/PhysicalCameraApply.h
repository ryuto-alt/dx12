#pragma once
// ===========================================================================
// ApplyPhysicalCamera（W3-B0 / B6）: アクティブなカメラの PhysicalCameraComponent を、描画用のポスト設定の写しへ反映する。
//   描画用の写し（ppApplied）にだけ書く。シーンの設定（GetPostSettings()）は書き換えない（ApplyPostOverrides と同じ流儀）。
//   B0 では何もしない実装。中身は B6。呼び出しは ApplicationRender.cpp の ppApplied を作った直後の 1 か所。
//   計画書の `const Scene&` は、Renderer が Scene をリンクしないため `const entt::registry&` にした。
// ===========================================================================
#include <DirectXMath.h>
#include <entt/entity/fwd.hpp>

#include "renderer/PostProcessSettings.h"

namespace dx12e
{
void ApplyPhysicalCamera(PostProcessSettings& ppApplied, const entt::registry& reg, entt::entity activeCam,
                         const DirectX::XMFLOAT3& viewPos, float fps);
} // namespace dx12e
