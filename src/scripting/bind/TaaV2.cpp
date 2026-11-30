// Lua の taa.v2.*（TAA v2 の設定を文字列キーで読み書きする束縛。W2-BD-B2）。
//   taa.v2.get(name) / taa.v2.set(name, value) / taa.v2.setMany{...} / taa.v2.names()
//   項目名は MCP の get_taa_v2 / set_taa_v2 と同一。登録は LuaBindList.inc の UNO_LUA_BIND(BindTaaV2)。
#include "scripting/LuaBindingRegistry.h"

#include "core/Logger.h"
#include "renderer/TaaSettings.h"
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
#define DX12E_TAAV2_BOOLS(B) B(reactiveEnabled) B(rcasEnabled)
#define DX12E_TAAV2_INTS(I) I(quality, 0, 1) I(disocclusionMode, 0, 1)
#define DX12E_TAAV2_FLOATS(F) \
    F(reactiveScale, 0.0f, 16.0f) F(reactiveThreshold, 0.0f, 1.0f) F(reactiveMax, 0.0f, 1.0f) \
    F(disoccRelDepth, 0.0f, 1.0f) F(velFeedbackPx, 0.1f, 256.0f) F(stableGammaMin, 0.1f, 4.0f) \
    F(stableFrames, 1.0f, 256.0f) F(mipBiasOffset, -2.0f, 1.0f) F(taauScale, 0.33f, 1.0f) F(rcasSharpness, 0.0f, 2.0f)

sol::object GetField(sol::state_view lua, const TaaV2& v, const std::string& name)
{
#define B(f) if (name == #f) return sol::make_object(lua, v.f);
#define I(f, lo, hi) if (name == #f) return sol::make_object(lua, static_cast<int>(v.f));
#define F(f, lo, hi) if (name == #f) return sol::make_object(lua, v.f);
    DX12E_TAAV2_BOOLS(B) DX12E_TAAV2_INTS(I) DX12E_TAAV2_FLOATS(F)
#undef B
#undef I
#undef F
    return sol::make_object(lua, sol::lua_nil);
}

bool SetField(TaaV2& v, const std::string& name, const sol::object& o)
{
#define B(f) if (name == #f) { if (o.is<bool>()) v.f = o.as<bool>(); else if (o.is<double>()) v.f = o.as<double>() != 0.0; else return false; return true; }
#define I(f, lo, hi) if (name == #f) { if (!o.is<double>()) return false; v.f = static_cast<u8>(std::clamp(static_cast<int>(o.as<double>()), lo, hi)); return true; }
#define F(f, lo, hi) if (name == #f) { if (!o.is<double>()) return false; v.f = std::clamp(static_cast<float>(o.as<double>()), lo, hi); return true; }
    DX12E_TAAV2_BOOLS(B) DX12E_TAAV2_INTS(I) DX12E_TAAV2_FLOATS(F)
#undef B
#undef I
#undef F
    return false;
}

sol::table Names(sol::state_view lua)
{
    sol::table t = lua.create_table();
    int i = 1;
#define N(f) t[i++] = #f;
#define N3(f, lo, hi) t[i++] = #f;
    DX12E_TAAV2_BOOLS(N) DX12E_TAAV2_INTS(N3) DX12E_TAAV2_FLOATS(N3)
#undef N
#undef N3
    return t;
}
} // namespace

void BindTaaV2(sol::state& lua, ScriptContext& ctx)
{
    Scene* const* sceneSlot = ctx.scene;
    sol::table taa = lua["taa"].valid() && lua["taa"].is<sol::table>() ? lua["taa"].get<sol::table>() : lua.create_named_table("taa");
    sol::table v2 = taa.create_named("v2");
    v2.set_function("get", [sceneSlot](const std::string& name, sol::this_state ts) -> sol::object {
        sol::state_view sv(ts);
        if (!*sceneSlot) return sol::make_object(sv, sol::lua_nil);
        return GetField(sv, (*sceneSlot)->GetTaaSettings().v2, name);
    });
    v2.set_function("set", [sceneSlot](const std::string& name, sol::object v) -> bool {
        if (!*sceneSlot) return false;
        if (SetField((*sceneSlot)->GetTaaSettings().v2, name, v)) return true;
        Logger::Warn("taa.v2.set: 不明または型違いの項目 \"{}\"（taa.v2.names() で一覧）", name);
        return false;
    });
    v2.set_function("setMany", [sceneSlot](sol::table t) -> int {
        if (!*sceneSlot) return 0;
        auto& v = (*sceneSlot)->GetTaaSettings().v2;
        int n = 0;
        for (auto& kv : t)
        {
            if (!kv.first.is<std::string>()) continue;
            const std::string key = kv.first.as<std::string>();
            if (SetField(v, key, kv.second)) ++n;
            else Logger::Warn("taa.v2.setMany: 不明または型違いの項目 \"{}\"", key);
        }
        return n;
    });
    v2.set_function("names", [](sol::this_state ts) -> sol::table {
        sol::state_view sv(ts);
        return Names(sv);
    });
}

} // namespace dx12e
