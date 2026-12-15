// Lua の physicalCamera.*（物理カメラ PhysicalCameraComponent を、エンティティ名と文字列キーで読み書きする束縛。W3-B6）。
//   physicalCamera.get(name, key) / physicalCamera.set(name, key, value) / physicalCamera.names() / physicalCamera.ev100(name)
//   キー名は MCP の get_physical_camera / set_physical_camera と同じ。登録は LuaBindList.inc の UNO_LUA_BIND(BindPhysicalCamera)。
#include "scripting/LuaBindingRegistry.h"

#include "core/Logger.h"
#include "ecs/components/PhysicalCamera.h"
#include "renderer/PhysicalCameraMath.h"
#include "scene/Scene.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4244 4267 4996)
#define SOL_ALL_SAFETIES_ON 1
#include <sol/sol.hpp>
#pragma warning(pop)
static_assert(SOL_IS_ON(SOL_SAFE_FUNCTION_CALLS), "sol2 の安全チェックが ON であること（他の TU と揃える）");
#include <algorithm>
#include <string>

namespace dx12e
{
namespace
{
PhysicalCameraComponent* Find(Scene* scene, const std::string& name, bool create)
{
    if (!scene) return nullptr;
    Entity e = scene->FindEntity(name);
    if (!e.IsValid()) return nullptr;
    auto& reg = scene->GetRegistry();
    if (auto* c = reg.try_get<PhysicalCameraComponent>(e.GetHandle())) return c;
    return create ? &reg.emplace<PhysicalCameraComponent>(e.GetHandle()) : nullptr;
}
} // namespace

void BindPhysicalCamera(sol::state& lua, ScriptContext& ctx)
{
    Scene* const* sceneSlot = ctx.scene;
    sol::table t = lua.create_named_table("physicalCamera");
    t.set_function("get", [sceneSlot](const std::string& name, const std::string& key, sol::this_state ts) -> sol::object {
        sol::state_view sv(ts);
        const PhysicalCameraComponent* c = Find(*sceneSlot, name, false);
        if (!c) return sol::make_object(sv, sol::lua_nil);
        if (key == "enabled") return sol::make_object(sv, c->enabled);
        if (key == "driveExposure") return sol::make_object(sv, c->driveExposure);
        if (key == "driveDof") return sol::make_object(sv, c->driveDof);
        if (key == "driveMotionBlur") return sol::make_object(sv, c->driveMotionBlur);
        if (key == "blades") return sol::make_object(sv, c->blades);
        for (std::size_t i = 0; i < kPhysicalCameraPropCount; ++i)
            if (key == kPhysicalCameraProps[i].name)
                return sol::make_object(sv, *reinterpret_cast<const float*>(reinterpret_cast<const char*>(c) + kPhysicalCameraProps[i].offset));
        return sol::make_object(sv, sol::lua_nil);
    });
    t.set_function("set", [sceneSlot](const std::string& name, const std::string& key, sol::object v) -> bool {
        PhysicalCameraComponent* c = Find(*sceneSlot, name, true);
        if (!c) { Logger::Warn("physicalCamera.set: エンティティ \"{}\" が無い", name); return false; }
        auto b = [&](bool& dst) { if (v.is<bool>()) dst = v.as<bool>(); else if (v.is<double>()) dst = v.as<double>() != 0.0; else return false; return true; };
        if (key == "enabled") return b(c->enabled);
        if (key == "driveExposure") return b(c->driveExposure);
        if (key == "driveDof") return b(c->driveDof);
        if (key == "driveMotionBlur") return b(c->driveMotionBlur);
        if (!v.is<double>()) return false;
        const double d = v.as<double>();
        if (key == "blades") { c->blades = std::clamp(static_cast<int>(d), 3, 16); return true; }
        for (std::size_t i = 0; i < kPhysicalCameraPropCount; ++i)
            if (key == kPhysicalCameraProps[i].name)
            {
                *reinterpret_cast<float*>(reinterpret_cast<char*>(c) + kPhysicalCameraProps[i].offset) =
                    std::clamp(static_cast<float>(d), kPhysicalCameraProps[i].lo, kPhysicalCameraProps[i].hi);
                return true;
            }
        Logger::Warn("physicalCamera.set: 不明な項目 \"{}\"（physicalCamera.names() で一覧）", key);
        return false;
    });
    t.set_function("ev100", [sceneSlot](const std::string& name) -> double {
        const PhysicalCameraComponent* c = Find(*sceneSlot, name, false);
        return c ? pcam::Ev100(c->fStop, c->shutterS, c->iso) : 0.0;
    });
    t.set_function("names", [](sol::this_state ts) -> sol::table {
        sol::state_view sv(ts);
        sol::table n = sv.create_table();
        int i = 1;
        for (const char* k : { "enabled", "driveExposure", "driveDof", "driveMotionBlur", "blades" }) n[i++] = k;
        for (std::size_t j = 0; j < kPhysicalCameraPropCount; ++j) n[i++] = kPhysicalCameraProps[j].name;
        return n;
    });
}

} // namespace dx12e
