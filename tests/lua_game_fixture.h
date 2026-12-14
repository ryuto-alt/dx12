#pragma once
// ScriptEngine を GPU / ウィンドウ無しで動かすテスト用の足場（docs/LUA_POWERUP_PLAN.md §4.1 L1-0）。
//
// 一時プロジェクト（%TEMP%/luagame_*/assets, scripts）を作り、PathResolver をそこへ向け、
// Scene（registry だけ使う。cmdList / device は不要）+ EventBus + ScriptEngine を組む。
// input / camera / audio / physics は null で渡す（Lua の束縛は null でも登録できる）。
//
// ★Play() は Application の Play 開始（ApplicationScene.cpp EnterPlayMode）と同じ順序の写し:
//     Initialize → (WireScriptCallbacks 相当 = SetEventBus) → BeginPlay → LoadGameScript(OnStart あり) → OnPlayStart
//   Application は WireScriptCallbacks / LoadGameScript が Application のメンバなので共通関数にできなかった。
//   順序を変えるときは両方を直すこと。

#include "scripting/ScriptEngine.h"
#include "renderer/Mesh.h"   // Scene のメンバ unique_ptr<Mesh> の破棄に完全型が要る
#include "scene/Scene.h"
#include "scene/Entity.h"
#include "ecs/components/ComponentCommon.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"
#include <entt/entt.hpp>
#include "engine/core/EventBus.h"
#include "core/PathResolver.h"
#include "core/SafeRemove.h"
#include "core/vfs/Vfs.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

// 落ちたときの位置確認用（環境変数 LUAGAME_TRACE=1 で stderr に出す）
inline bool LuaGameTraceOn()
{
    static const bool on = [] {
        char* v = nullptr; std::size_t n = 0;
        const bool r = _dupenv_s(&v, &n, "LUAGAME_TRACE") == 0 && v != nullptr;
        std::free(v);
        return r;
    }();
    return on;
}
#define LG_TRACE(s) do { if (LuaGameTraceOn()) { std::fprintf(stderr, "[lua-game] %s\n", (s)); std::fflush(stderr); } } while (0)

namespace dx12e::test
{

class LuaGameHost
{
public:
    LuaGameHost()
    {
        static std::atomic<int> s_seq{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        m_base = std::filesystem::temp_directory_path();
        m_root = m_base / ("luagame_" + std::to_string(stamp) + "_" + std::to_string(s_seq++));
        std::filesystem::create_directories(m_root / "assets" / "components");
        std::filesystem::create_directories(m_root / "scripts");

        PathResolver::Initialize(false);
        PathResolver::SetProjectRoot(m_root.generic_string());

        LG_TRACE("ctor: Scene");
        m_scene = std::make_unique<Scene>();
        m_engine = std::make_unique<ScriptEngine>();
        m_engine->SetEventBus(&m_bus);
        // エディタ起動時と同じ: Play 前に 1 度 Initialize 済み（Attach が m_scene を使うため）
        m_engine->Initialize(m_scene.get(), nullptr, nullptr, nullptr, nullptr, PathResolver::AssetsDir());
        LG_TRACE("ctor: done");
    }

    ~LuaGameHost()
    {
        // ScriptEngine を先に壊す（Application と同じ順。LuaScript の env/self が死んだ state を触らない）
        m_engine.reset();
        m_scene.reset();
        std::error_code ec;
        saferm::RemoveAll(m_root, ec, m_base);   // 一時プロジェクトはテスト終了時に必ず消す
    }

    LuaGameHost(const LuaGameHost&) = delete;
    LuaGameHost& operator=(const LuaGameHost&) = delete;

    Entity AddEntity(const std::string& name)
    {
        auto& reg = m_scene->GetRegistry();
        const entt::entity e = reg.create();
        reg.emplace<NameTag>(e, NameTag{name});
        reg.emplace<Transform>(e);
        return Entity(e, &reg);
    }

    // assets/<scriptPath> に luaSource を書いて LuaScript を付ける。
    void Attach(Entity e, const std::string& scriptPath, const std::string& luaSource)
    {
        WriteAsset(scriptPath, luaSource);
        m_engine->AttachScriptToEntity(e.GetHandle(), scriptPath);
    }

    void WriteAsset(const std::string& scriptPath, const std::string& luaSource)
    {
        const std::filesystem::path p = m_root / "assets" / scriptPath;
        std::filesystem::create_directories(p.parent_path());
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        ofs << luaSource;
    }

    void LoadGameLua(const std::string& source)
    {
        std::ofstream ofs(m_root / "scripts" / "game.lua", std::ios::binary | std::ios::trunc);
        ofs << source;
    }

    void Play()
    {
        LG_TRACE("Play: Shutdown");
        m_engine->Shutdown();
        m_bus.Clear();
        LG_TRACE("Play: Initialize");
        m_engine->Initialize(m_scene.get(), nullptr, nullptr, nullptr, nullptr, PathResolver::AssetsDir());
        m_engine->SetEventBus(&m_bus);        // WireScriptCallbacks の代わり
        LG_TRACE("Play: BeginPlay");
        m_engine->BeginPlay();   // time / task / EventBus / AI のリセット。game.lua の OnStart より前
        LG_TRACE("Play: LoadGameScript");
        const std::string game = PathResolver::GameLuaPath();
        if (vfs::ExistsAbs(game))
        {
            m_engine->LoadScript(game);
            m_engine->CallOnStart();
        }
        LG_TRACE("Play: OnPlayStart");
        m_engine->OnPlayStart();
        LG_TRACE("Play: done");
    }

    void Step(int frames, float dt = 1.0f / 60.0f)
    {
        for (int i = 0; i < frames; ++i)
        {
            m_engine->CallOnUpdate(dt);
            m_engine->UpdateAttachedScripts(dt);
            m_engine->UpdateTriggers(dt);
            m_bus.Flush();
        }
    }

    // 成功なら結果の文字列、失敗なら "ERROR: ..."
    std::string Eval(const std::string& code)
    {
        std::string res, err;
        if (!m_engine->EvalLua(code, res, err)) return "ERROR: " + err;
        return res;
    }

    ScriptEngine& Engine() { return *m_engine; }
    Scene&        GetScene() { return *m_scene; }
    EventBus&     Bus() { return m_bus; }
    const std::filesystem::path& Root() const { return m_root; }

private:
    std::filesystem::path         m_base;
    std::filesystem::path         m_root;
    EventBus                      m_bus;
    std::unique_ptr<Scene>        m_scene;
    std::unique_ptr<ScriptEngine> m_engine;
};

} // namespace dx12e::test
