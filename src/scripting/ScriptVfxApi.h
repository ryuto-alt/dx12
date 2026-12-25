#pragma once
// Lua の fx:spawn（.uvfx を 1 回再生して、終わったら消す。当たりの時刻に関数を呼ぶ）。実装は ScriptVfxApi.cpp。
//   ScriptEngine の private を触るので friend（ScriptEngine.h）。★sol の後に include すること（ScriptEntityApi.h と同じ約束）。
#ifndef SOL_VERSION
#error "scripting/ScriptVfxApi.h は <sol/sol.hpp> の後に include すること"
#endif

#include "scripting/ScriptEngine.h"

namespace dx12e
{

class Entity;

struct ScriptVfxApi
{
    static bool SetTimeScale(ScriptEngine& se, const Entity& e, float s);
    static sol::object Spawn(ScriptEngine& se, sol::this_state ts, const sol::object& opts);   // Entity か nil（理由は警告ログ）
    static int  Preload(const sol::object& list);   // 名前か、名前の並び。受け付けた数を返す
    static void Begin(ScriptEngine& se);                          // Play の開始（ここから fx:spawn が使える）
    static void Tick(ScriptEngine& se, float dt);                 // 毎フレーム: 時刻を進め、当たりを呼び、終わったものを消す
    static void ReleaseOwner(ScriptEngine& se, entt::entity e);   // 所有者のスクリプトが消えた / 読み直された: 関数だけ外す（絵は最後まで出す）
    static void End(ScriptEngine& se);                            // Play の停止・lua_State を壊す前: エンティティごと片づける
};

} // namespace dx12e
