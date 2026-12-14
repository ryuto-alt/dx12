#pragma once
// SunDiskQuery.h（W2-C9）: 「太陽」の SunDisk を引く口。太陽 = 無効でない最初の DirectionalLight（ApplicationRender.cpp の光の選び方と同じ）。
//   ヘッダだけ。ecs/Components.h を読む TU（ApplicationRender / ApplicationPathTracer / インスペクタ）だけが include する。
#include <entt/entity/registry.hpp>

#include "ecs/components/Lights.h"
#include <entt/entt.hpp>
#include "ecs/EditorFlags.h"
#include "ecs/components/SunDisk.h"

namespace dx12e
{

// 太陽のエンティティ（無ければ entt::null）。
inline entt::entity FindSunEntity(const entt::registry& reg)
{
    for (auto e : reg.view<const DirectionalLight>())
        if (!eflags::IsDisabled(reg, e)) return e;
    return entt::null;
}

// 太陽に SunDisk が付いていればそれ。無ければ nullptr（従来の太陽）。
inline const SunDisk* FindSunDisk(const entt::registry& reg)
{
    const entt::entity e = FindSunEntity(reg);
    return (e != entt::null) ? reg.try_get<SunDisk>(e) : nullptr;
}

} // namespace dx12e
