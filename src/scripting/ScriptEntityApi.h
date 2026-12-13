#pragma once
// Entity / Scene に足す Lua API の実装（docs/LUA_POWERUP_PLAN.md E-12 / E-17。実装は ScriptEngineEntityApi.cpp）。
//
//   scene:entityById(id)                      数値 id → Entity（世代つき。無効・不明なら nil）
//   scene:findAll(名前またはタグ)             名前が一致、またはタグを持つ全エンティティ（Entity の配列）
//   scene:instantiate(path, pos?, rot?, cb?)  プレハブの生成（フレーム境界で実体化。cb(entity) で受け取る）→ 要求の番号
//   entity:getScript(name?)                   そのエンティティの Lua コンポーネントの self（name は "Health" など。無ければ nil）
//   entity:send(name, ...)                    相手の OnMessage(self, name, ...) を、同じフレームの中でキュー経由で呼ぶ
//   entity:setParent(parent|nil, keepWorld?)  親子付け（既定はワールド位置を保つ）
//   entity:getParent() / entity:children()
//   entity:destroy(delay?)                    破棄（delay 秒後も可）。scene:remove(e) と同じ後始末
//
// ScriptEngine の private を触るので friend（ScriptEngine.h）。ScriptEngine.cpp の usertype から 1 行で呼ばれる。
// ★sol の後に include すること（ScriptPayload.h と同じ約束）。

#ifndef SOL_VERSION
#error "scripting/ScriptEntityApi.h は <sol/sol.hpp> の後に include すること"
#endif

#include "scene/Entity.h"
#include "scripting/ScriptEngine.h"

#include <cstdint>
#include <string>

namespace dx12e
{

struct ScriptEntityApi
{
    static sol::object   EntityById(ScriptEngine& se, sol::this_state ts, std::uint32_t id);
    static sol::table    FindAll(ScriptEngine& se, sol::this_state ts, const std::string& key);
    static std::uint32_t Instantiate(ScriptEngine& se, sol::this_state ts, const std::string& path, sol::variadic_args va);

    static sol::object   GetScript(ScriptEngine& se, sol::this_state ts, Entity& e, const sol::optional<std::string>& name);
    static bool          Send(ScriptEngine& se, Entity& e, const std::string& name, sol::variadic_args va);
    static bool          SetParent(ScriptEngine& se, Entity& e, const sol::object& parent, sol::optional<bool> keepWorld);
    static sol::object   GetParent(ScriptEngine& se, sol::this_state ts, Entity& e);
    static sol::table    Children(ScriptEngine& se, sol::this_state ts, Entity& e);
    static void          Destroy(ScriptEngine& se, Entity& e, const sol::object& delay);
    // e と全子孫を、子 → 親の順に Scene::Remove する（各エンティティの OnDestroy が呼ばれる）。Scene::Remove 自体は変えない。
    static void          RemoveWithDescendants(Scene& scene, Entity e);
};

} // namespace dx12e
