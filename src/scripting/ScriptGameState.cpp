// ゲーム状態の永続化とライフサイクル（レーン G）。
//   - game.state … シーンを切り替えても残る Lua テーブル（Play の開始で空・Stop で捨てる）
//   - game.saveState / loadState / hasState / deleteState … セーブスロット（JSON・一時ファイル→置き換え）
//   - OnFixedUpdate / OnLateUpdate / OnContactEnter / Stay / Exit … 持っているスクリプトだけ呼ぶ
// 純ロジックは GameStateFile.h / ScriptCallbacks.h（tests/game_state_test.cpp）。
#include "scripting/LuaJson.h"   // sol2 の設定マクロもここで揃う（ScriptEngine.cpp と同じ）
#include "scripting/ScriptEngine.h"
#include "scripting/ScriptCallbacks.h"
#include "scripting/GameStateFile.h"
#include "scripting/ScriptBudget.h"
#include "scripting/ScriptSandbox.h"

#include "core/Logger.h"
#include "ecs/EditorFlags.h"
#include "ecs/components/LuaScript.h"
#include "physics/PhysicsSystem.h"
#include "scene/Entity.h"
#include "scene/Scene.h"

#include <entt/entt.hpp>

#include <string>
#include <tuple>
#include <vector>

namespace dx12e
{

namespace scriptcb
{
std::uint8_t ComputeMask(void* solEnvironment)
{
    if (!solEnvironment) return 0;
    auto& env = *static_cast<sol::environment*>(solEnvironment);
    // raw_get = このスクリプト自身が定義した関数だけ（game.lua のグローバルを拾わない）
    const auto has = [&env](const char* name) { return env.raw_get<sol::object>(name).get_type() == sol::type::function; };
    std::uint8_t m = 0;
    if (has("OnFixedUpdate"))  m |= FixedUpdate;
    if (has("OnLateUpdate"))   m |= LateUpdate;
    if (has("OnContactEnter")) m |= ContactEnter;
    if (has("OnContactStay"))  m |= ContactStay;
    if (has("OnContactExit"))  m |= ContactExit;
    return m;
}
} // namespace scriptcb

namespace
{
struct OwnerScope
{
    entt::entity& ref;
    entt::entity  prev;
    OwnerScope(entt::entity& r, entt::entity next) : ref(r), prev(r) { ref = next; }
    ~OwnerScope() { ref = prev; }
    OwnerScope(const OwnerScope&) = delete;
    OwnerScope& operator=(const OwnerScope&) = delete;
};

std::filesystem::path PathFromUtf8(const std::string& s)
{
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}
} // namespace

// ---------------------------------------------------------------------------
// game.state とセーブスロット
// ---------------------------------------------------------------------------

std::string ScriptEngine::GameStateDirPath() const
{
    return m_gameStateDirCb ? m_gameStateDirCb() : std::string();
}

bool ScriptEngine::CaptureGameState(std::string& err)
{
    if (!m_lua) { err = "Lua が初期化されていません"; return false; }
    sol::object g = (*m_lua)["game"];
    if (!g.is<sol::table>()) return true;   // game テーブルが無い（作り直しの途中など）。前の値を保つ
    sol::object st = g.as<sol::table>()["state"];
    if (st.get_type() != sol::type::table)
    {
        err = "game.state がテーブルではありません。game.state = {} のように、テーブルを入れてください";
        return false;
    }
    const luajson::EncodeResult r = luajson::ToJson(st);
    if (!r.ok)
    {
        err = "game.state に保存できない値があります: " + r.error;
        return false;
    }
    if (!r.skipped.empty())
    {
        std::string list;
        for (std::size_t i = 0; i < r.skipped.size() && i < 8; ++i)
        {
            if (!list.empty()) list += ", ";
            list += "game.state." + r.skipped[i];
        }
        if (r.skipped.size() > 8) list += " ほか " + std::to_string(r.skipped.size() - 8) + " 件";
        err = "game.state には数値・文字列・真偽・テーブルだけ入れられます（関数や Entity は不可）: " + list;
        return false;
    }
    m_gameStateText = r.value.dump();
    return true;
}

bool ScriptEngine::GameStateJsonText(std::string& out, std::string& err)
{
    if (m_lua && !CaptureGameState(err)) return false;
    out = m_gameStateText.empty() ? std::string("{}") : m_gameStateText;
    return true;
}

bool ScriptEngine::SetGameStateJsonText(const std::string& text, std::string& err)
{
    if (!m_lua) { err = "Lua が初期化されていません"; return false; }
    nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object())
    {
        err = "game.state に入れる値は JSON のオブジェクトにしてください";
        return false;
    }
    std::vector<std::string> warnings;
    sol::object st = luajson::FromJson(*m_lua, j, nullptr, &warnings);
    if (!st.is<sol::table>()) { err = "game.state を作れませんでした"; return false; }
    sol::object g = (*m_lua)["game"];
    if (!g.is<sol::table>()) { err = "Lua の game テーブルがありません"; return false; }
    g.as<sol::table>()["state"] = st;
    m_gameStateText = j.dump();
    for (const auto& w : warnings) Logger::Warn("game.state: {}", w);
    return true;
}

std::vector<std::string> ScriptEngine::ListGameStateSlots()
{
    const std::string dir = GameStateDirPath();
    if (dir.empty()) return {};
    return gamestate::ListSlots(PathFromUtf8(dir));
}

void ScriptEngine::ClearGameState()
{
    m_gameStateText.clear();
    if (!m_lua) return;
    sol::object g = (*m_lua)["game"];
    if (g.is<sol::table>()) g.as<sol::table>()["state"] = m_lua->create_table();
}

void ScriptEngine::RegisterGameStateBindings()
{
    auto& lua = *m_lua;
    sol::table game = lua.create_named_table("game");

    // シーン切替で Lua の state は作り直される。前の game.state は m_gameStateText（JSON）から戻す。
    sol::object st = sol::lua_nil;
    if (!m_gameStateText.empty())
    {
        nlohmann::json j = nlohmann::json::parse(m_gameStateText, nullptr, false);
        if (!j.is_discarded())
        {
            std::vector<std::string> warnings;
            st = luajson::FromJson(lua, j, nullptr, &warnings);
            for (const auto& w : warnings) Logger::Warn("game.state: {}", w);
        }
    }
    if (!st.is<sol::table>()) st = lua.create_table();
    game["state"] = st;

    // 戻り値は (true, nil) / (false, "理由")
    const auto ret = [](sol::this_state ts, bool ok, const std::string& why) -> std::tuple<bool, sol::object> {
        return { ok, ok ? sol::make_object(ts, sol::lua_nil) : sol::make_object(ts, why) };
    };

    game.set_function("saveState", [this, ret](const std::string& slot, sol::this_state ts) {
        std::string err;
        if (!gamestate::IsValidSlotName(slot, &err)) return ret(ts, false, err);
        const std::string dir = GameStateDirPath();
        if (dir.empty()) return ret(ts, false, "セーブの保存先が決まっていません");
        if (!CaptureGameState(err))
        {
            Logger::Error("[Lua] game.saveState(\"{}\") に失敗: {}", slot, err);
            return ret(ts, false, err);
        }
        const nlohmann::json state = nlohmann::json::parse(m_gameStateText, nullptr, false);
        if (!gamestate::SaveSlot(PathFromUtf8(dir), slot, state, err))
        {
            Logger::Error("[Lua] game.saveState(\"{}\") に失敗: {}", slot, err);
            return ret(ts, false, err);
        }
        return ret(ts, true, {});
    });
    game.set_function("loadState", [this, ret](const std::string& slot, sol::this_state ts) {
        std::string err;
        const std::string dir = GameStateDirPath();
        if (dir.empty()) return ret(ts, false, "セーブの保存先が決まっていません");
        nlohmann::json state;
        if (!gamestate::LoadSlot(PathFromUtf8(dir), slot, state, err))
        {
            Logger::Warn("[Lua] game.loadState(\"{}\") に失敗: {}", slot, err);
            return ret(ts, false, err);
        }
        if (!state.is_object())
        {
            err = "セーブファイルの state が壊れています（オブジェクトではありません）";
            Logger::Warn("[Lua] game.loadState(\"{}\") に失敗: {}", slot, err);
            return ret(ts, false, err);
        }
        if (!SetGameStateJsonText(state.dump(), err)) return ret(ts, false, err);
        return ret(ts, true, {});
    });
    game.set_function("hasState", [this](const std::string& slot) -> bool {
        const std::string dir = GameStateDirPath();
        return !dir.empty() && gamestate::HasSlot(PathFromUtf8(dir), slot);
    });
    game.set_function("deleteState", [this](const std::string& slot) -> bool {
        const std::string dir = GameStateDirPath();
        return !dir.empty() && gamestate::DeleteSlot(PathFromUtf8(dir), slot);
    });
}

// ---------------------------------------------------------------------------
// ライフサイクルのコールバック
// ---------------------------------------------------------------------------

void ScriptEngine::NoteCallbackMask(std::uint8_t mask)
{
    if (mask & scriptcb::FixedUpdate) m_cbAnyFixed = true;
    if (mask & scriptcb::LateUpdate)  m_cbAnyLate  = true;
    if ((mask & scriptcb::AnyContact) && m_physics)
    {
        if (mask & scriptcb::ContactStay) m_cbAnyStay = true;
        m_physics->SetScriptContactsEnabled(true, m_cbAnyStay);
    }
}

void ScriptEngine::CallComponentCallback(std::uint8_t bit, const char* fname, f32 dt)
{
    if (!m_lua || !m_scene) return;
    auto& reg = m_scene->GetRegistry();
    // 先に写してから回す（コールバックの中で scene:remove されても反復が崩れない。UpdateAttachedScripts と同じ流儀）
    std::vector<entt::entity> targets;
    for (auto [e, ls] : reg.view<LuaScript>().each())
        if (ls.cbMask & bit) targets.push_back(e);

    for (const entt::entity e : targets)
    {
        if (!reg.valid(e) || !reg.all_of<LuaScript>(e)) continue;
        auto& ls = reg.get<LuaScript>(e);
        if (!ls.enabled || ls.loadError || !ls.started || ls.scriptPath.empty()) continue;
        if (eflags::IsDisabled(reg, e)) continue;
        auto* env  = static_cast<sol::environment*>(ls.env.get());
        auto* self = static_cast<sol::table*>(ls.self.get());
        if (!env || !self) continue;
        sol::object fnObj = env->raw_get<sol::object>(fname);
        if (fnObj.get_type() != sol::type::function) continue;
        sol::protected_function fn = fnObj;
        const std::string path = ls.scriptPath;   // コールバックの中で自分が消されても Guard が指すものを残す
        OwnerScope owner(m_currentOwner, e);
        scriptbudget::Guard budget(m_lua->lua_state(), &path, fname);
        auto r = fn(*self, dt);
        if (!r.valid())
        {
            sol::error err = r;
            m_lastError = luasandbox::DescribeError(err.what());
            Logger::Error("Luaエラー（{}, entity={}）: {}", fname, static_cast<u32>(e), m_lastError);
            if (auto* now = reg.valid(e) ? reg.try_get<LuaScript>(e) : nullptr)
            {
                now->loadError = true; now->errorMessage = m_lastError;
            }
        }
    }
}

namespace
{
// game.lua のグローバル関数 name(dt) を呼ぶ。エラーなら関数を外して 1 回だけ報告する（固定ステップは 1 フレームに数回走る）。
void CallGlobalLifecycle(sol::state& lua, const char* name, float dt, std::string& lastError, std::string& globalError,
                         const std::string& scriptPath, entt::entity& currentOwner)
{
    sol::object fo = lua[name];
    if (fo.get_type() != sol::type::function) return;
    sol::protected_function fn = fo;
    OwnerScope owner(currentOwner, entt::null);   // game.lua は所有者なし
    scriptbudget::Guard budget(lua.lua_state(), &scriptPath, name);
    auto r = fn(dt);
    if (!r.valid())
    {
        sol::error err = r;
        lastError = luasandbox::DescribeError(err.what());
        globalError = lastError;
        Logger::Error("Luaエラー（{}）: {}", name, lastError);
        lua[name] = sol::lua_nil;
        Logger::Warn("game.lua の {} をエラーのため止めました（game.lua を保存すると再開します）", name);
    }
}
} // namespace

void ScriptEngine::CallFixedUpdate(f32 dt)
{
    if (!m_lua || !m_scene) return;
    CallGlobalLifecycle(*m_lua, "OnFixedUpdate", dt, m_lastError, m_globalError, m_globalScriptPath, m_currentOwner);
    if (m_cbAnyFixed) CallComponentCallback(scriptcb::FixedUpdate, "OnFixedUpdate", dt);
}

void ScriptEngine::CallLateUpdate(f32 dt)
{
    if (!m_lua || !m_scene) return;
    CallGlobalLifecycle(*m_lua, "OnLateUpdate", m_timeDt, m_lastError, m_globalError, m_globalScriptPath, m_currentOwner);
    if (m_cbAnyLate) CallComponentCallback(scriptcb::LateUpdate, "OnLateUpdate", dt * m_timeScale);
}

void ScriptEngine::DeliverContact(int kind, entt::entity self, entt::entity other,
                                  const DirectX::XMFLOAT3& point, const DirectX::XMFLOAT3& normal, f32 impulse)
{
    if (!m_lua || !m_scene) return;
    auto& reg = m_scene->GetRegistry();
    if (!reg.valid(self) || !reg.valid(other) || !reg.all_of<LuaScript>(self)) return;
    const std::uint8_t bit  = kind == 0 ? scriptcb::ContactEnter : kind == 1 ? scriptcb::ContactStay : scriptcb::ContactExit;
    const char*        name = kind == 0 ? "OnContactEnter"       : kind == 1 ? "OnContactStay"       : "OnContactExit";
    auto& ls = reg.get<LuaScript>(self);
    if (!(ls.cbMask & bit) || !ls.enabled || ls.loadError || !ls.started) return;
    if (eflags::IsDisabled(reg, self)) return;
    auto* env  = static_cast<sol::environment*>(ls.env.get());
    auto* tbl  = static_cast<sol::table*>(ls.self.get());
    if (!env || !tbl) return;
    sol::object fnObj = env->raw_get<sol::object>(name);
    if (fnObj.get_type() != sol::type::function) return;
    sol::protected_function fn = fnObj;

    sol::table contact = m_lua->create_table();
    contact["point"]   = point;
    contact["normal"]  = normal;
    contact["impulse"] = impulse;

    const std::string path = ls.scriptPath;
    OwnerScope owner(m_currentOwner, self);
    scriptbudget::Guard budget(m_lua->lua_state(), &path, name);
    auto r = fn(*tbl, Entity(other, &reg), contact);
    if (!r.valid())
    {
        sol::error err = r;
        m_lastError = luasandbox::DescribeError(err.what());
        Logger::Error("Luaエラー（{}, entity={}）: {}", name, static_cast<u32>(self), m_lastError);
        if (auto* now = reg.valid(self) ? reg.try_get<LuaScript>(self) : nullptr)
        {
            now->loadError = true; now->errorMessage = m_lastError;
        }
    }
}

void ScriptEngine::DispatchContacts()
{
    if (!m_physics || !m_scene || !m_lua || !m_physics->ScriptContactsEnabled()) return;
    const auto list = m_physics->DrainScriptContacts();
    for (const auto& c : list)
    {
        const int kind = c.kind == PhysicsSystem::ScriptContact::Kind::Enter ? 0
                       : c.kind == PhysicsSystem::ScriptContact::Kind::Stay  ? 1 : 2;
        const DirectX::XMFLOAT3 n   = c.normal;                       // a → b
        const DirectX::XMFLOAT3 neg = { -n.x, -n.y, -n.z };            // b → a
        // 受け取る側から見た法線は「相手から自分へ」の向き（着地した箱の法線は上向き）
        DeliverContact(kind, c.a, c.b, c.point, neg, c.impulse);
        DeliverContact(kind, c.b, c.a, c.point, n, c.impulse);
    }
}

} // namespace dx12e
