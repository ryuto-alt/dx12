#include "scripting/ScriptEngineBindCommon.h"
#include "scripting/ScriptVfxApi.h"
#include "scripting/debugger/LuaDebugger.h"   // D4: Lua デバッガ（エラーで止まる / ブレークポイント）
#include "scripting/debugger/LuaDebuggerStore.h"
#include "ecs/components/AudioSource.h"
#include "ecs/components/Brain.h"
#include "ecs/components/EntityRefs.h"
#include "ecs/components/Lights.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/Sprite2D.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include "ecs/components/UIImage.h"
#include "ecs/components/UIRect.h"
#include "ecs/components/UiTween.h"

namespace dx12e
{

namespace {


// 宣言スキーマ + インスタンス値を self テーブルへ注入する。
// インスタンスに override が無いプロパティは既定値を使う。これで
// スクリプト側は self.<name> でプロパティを読める（Unity の serialized field 相当）。
void InjectScriptProps(sol::table& self,
                       entt::registry& reg,
                       const std::vector<ScriptPropDef>* schema,
                       const LuaScript& ls)
{
    if (!schema) return;
    for (const auto& def : *schema)
    {
        // インスタンスの override を名前で探す
        const ScriptProp* ov = nullptr;
        for (const auto& p : ls.props)
            if (p.name == def.name) { ov = &p; break; }

        switch (def.type)
        {
        case ScriptPropType::Float:
            self[def.name] = ov ? ov->num : def.def.num; break;
        case ScriptPropType::Int:
            self[def.name] = static_cast<int>(ov ? ov->num : def.def.num); break;
        case ScriptPropType::Bool:
            self[def.name] = ov ? ov->b : def.def.b; break;
        case ScriptPropType::String:
            self[def.name] = ov ? ov->str : def.def.str; break;
        case ScriptPropType::Vec3:
        case ScriptPropType::Color:
            self[def.name] = ov ? ov->vec : def.def.vec; break;
        case ScriptPropType::Entity:
        {
            // 参照先を解決して Entity を注入（self.<name>:isValid() で確認できる）。
            // ★guid が正、名前はフォールバック。スクリプトから見えるものは変わらない
            //   （注入されるのは今までどおり Entity ハンドルで、名前は返らない）。
            const ScriptProp& src = ov ? *ov : def.def;
            entt::entity re = ResolveEntityRef(reg, src.guid, src.str);
            self[def.name] = Entity(re, &reg);   // 未解決でも invalid な Entity を入れる
            break;
        }
        }
    }
}

// シーン切替の計測（loadprof::Tracking 中だけ）: compile だけの時間を測る。luaL_loadbufferx を 1 回余分に走らせて捨てる
// （safe_script は compile と実行が一体で分けられないため）。計測していないときは何もしない＝挙動は変わらない。
static void MeasureLuaCompile(lua_State* L, const char* data, size_t size, const std::string& chunk)
{
    if (!loadprof::Tracking().load(std::memory_order_relaxed)) return;
    loadprof::ScopedTrackedTimer t(loadprof::Slot::LuaCompile);
    if (luaL_loadbufferx(L, data, size, chunk.c_str(), "t") == 0) lua_pop(L, 1);
    else lua_pop(L, 1);
}

// LuaScript コンポーネントに env / self を構築し、OnStart を呼ぶ。
// 失敗時は loadError を true に、Logger::Error を出す。
// 戻り値: 成功 true
bool InitializeLuaScriptInstance(sol::state& lua,
                                  entt::registry& reg,
                                  entt::entity e,
                                  LuaScript& ls,
                                  const std::string& assetsDir,
                                  std::string& lastError,
                                  const std::vector<ScriptPropDef>* schema)
{
    namespace fs = std::filesystem;
    fs::path abs = fs::path(assetsDir) / ls.scriptPath;

    auto env = std::make_shared<sol::environment>(lua, sol::create, lua.globals());

    // スクリプトの読み込み（トップレベル）と OnStart の実行時間の上限。超えたら loadError で止める
    scriptbudget::Guard budget(lua.lua_state(), &ls.scriptPath, "OnStart");

    // self テーブルを作る
    auto self = std::make_shared<sol::table>(lua.create_table());
    (*self)["entity"]  = static_cast<u32>(e);
    const auto* tag = reg.try_get<NameTag>(e);
    (*self)["name"]   = tag ? tag->name : std::string{};
    auto* tf = reg.try_get<Transform>(e);
    if (tf) (*self)["transform"] = tf;
    (*self)["enabled"] = ls.enabled;

    // 公開プロパティを注入（スクリプト本体実行前 → OnStart/トップレベルから参照可）
    InjectScriptProps(*self, reg, schema, ls);

    (*env)["self"] = *self;

    // VFS 経由で読む（ゲームモード: pak から復号。エディタ: ディスクから読む）。
    // 空のときはディスクの safe_script_file にフォールバック。
    // ★チャンク名は "@<scriptPath>"（エラー位置が components/Door.lua:12: になる。E-01）。
    auto vfsBytes = vfs::ReadAsset(ls.scriptPath);
    std::string diskText;
    const bool  fromDisk = vfsBytes.empty() && ReadWholeFile(abs.string(), diskText);
    if (!(vfsBytes.empty() && !fromDisk))
        MeasureLuaCompile(lua.lua_state(), fromDisk ? diskText.data() : reinterpret_cast<const char*>(vfsBytes.data()),
                          fromDisk ? diskText.size() : vfsBytes.size(), "@" + ls.scriptPath);
    auto scriptLoadTimer = std::make_unique<loadprof::ScopedTrackedTimer>(loadprof::Slot::LuaScriptLoad);
    auto result = (vfsBytes.empty() && !fromDisk)
        ? lua.safe_script_file(abs.string(), *env, sol::script_pass_on_error)   // 読めない: 標準のエラー文にする
        : lua.safe_script(fromDisk ? diskText : std::string(vfsBytes.begin(), vfsBytes.end()),
                          *env, sol::script_pass_on_error, "@" + ls.scriptPath);
    scriptLoadTimer.reset();
    if (!result.valid())
    {
        sol::error err = result;
        lastError = luasandbox::DescribeError(err.what());
        Logger::Error("Luaエラー（スクリプト読み込み, entity={} path={}）: {}",
                      static_cast<u32>(e), ls.scriptPath, lastError);
        ls.loadError = true; ls.errorMessage = lastError;
        return false;
    }

    ls.env       = env;
    ls.self      = self;
    ls.loadError = false; ls.errorMessage.clear();

    // OnStart(self) を呼ぶ。
    // 必ず raw_get（フォールバック無し）で「このスクリプト自身が定義した関数」だけを見る。
    // (*env)["OnStart"] だと env の __index フォールバック経由で lua.globals() まで辿り、
    // game.lua のグローバル OnStart/OnUpdate を self 引数で誤呼び出ししてしまう。
    sol::object fnObj = env->raw_get<sol::object>("OnStart");

    // ★どちらも無いコンポーネントは「読めてはいるが何もしない」。
    //   よくある原因は module テーブル形式（local M = {} ... function M.OnUpdate() ... return M）で、
    //   この形式だと raw_get が env 直下を見るので関数が見つからず、エラーも出ないまま
    //   黙って動かないコンポーネントが出来上がる。気付けないので必ず警告を出す。
    if (fnObj.get_type() != sol::type::function
        && env->raw_get<sol::object>("OnUpdate").get_type() != sol::type::function)
    {
        Logger::Warn("LuaScript [{}] に OnStart / OnUpdate がありません（このコンポーネントは"
                     "何もしません）。module テーブルを return する形式ではなく、"
                     "トップレベルに function OnUpdate(self, dt) と書いてください",
                     ls.scriptPath);
    }

    if (fnObj.get_type() == sol::type::function)
    {
        sol::protected_function fn = fnObj;
        auto r = fn(*self);
        if (!r.valid())
        {
            sol::error err = r;
            lastError = luasandbox::DescribeError(err.what());
            Logger::Error("Luaエラー（OnStart, entity={}）: {}",
                          static_cast<u32>(e), lastError);
            ls.loadError = true; ls.errorMessage = lastError;
            return false;
        }
    }
    ls.started = true;
    ls.cbMask  = scriptcb::ComputeMask(env.get());   // OnFixedUpdate / OnLateUpdate / OnContact*（OnStart で定義されたものも含めて 1 回だけ調べる）
    return true;
}

} // namespace

ScriptEngine::ScriptEngine() = default;
ScriptEngine::~ScriptEngine()
{
    Shutdown();
    // AiSystem に渡した「Lua の行動を呼ぶ口」は this を握っている。先に外す
    if (m_aiSystem) m_aiSystem->SetActionInvoker(nullptr);
}

bool ScriptEngine::AssetPathStaysInside(const std::string& rel) const
{
    if (vfs::InGameMode()) return true;
    std::filesystem::path p;
    std::string why;
    return luasandbox::ResolveInsideRoot(luasandbox::PathFromUtf8(AssetsRoot()), rel, p, why);
}

std::string ScriptEngine::AssetsRoot() const
{
    const std::string& r = PathResolver::AssetsDir();
    return r.empty() ? m_assetsDir : r;
}

void ScriptEngine::Initialize(Scene* scene, InputSystem* input, Camera* camera,
                               AudioSystem* audio, PhysicsSystem* physics,
                               const std::string& assetsDir)
{
    // 別の Scene へ向け直すときは、古い registry はもう無いかもしれないので触らず接続だけ忘れる
    if (m_scene != scene) { m_connectedReg = nullptr; m_connectedScene = nullptr; }
    else                  DisconnectRegistrySignals();
    m_scene     = scene;
    m_input     = input;
    m_camera    = camera;
    m_audio     = audio;
    m_physics   = physics;
    m_assetsDir = assetsDir;

    // Lua のメモリの上限（既定 512MB。環境変数 DX12_LUA_MEMORY_MB か SetLuaMemoryLimitMB で変えられる）。
    // 上限を超える確保は失敗し、Lua の「not enough memory」エラーになる（エディタは落ちない）。
    m_require.reset();   // require のキャッシュは古い state の中（先に捨てる）
    m_msgQueue.reset();  m_instQueue.reset();
    m_moduleUsers.clear(); m_moduleDeps.clear(); m_moduleMtimes.clear(); m_modulePending.clear(); m_scriptPending.clear();
    m_reloadErrors.clear();
    ReloadScriptingConfig();   // assets/scripting.json（hotReload / modulePaths）
    if (m_lua)
    {
        // Shutdown を通らずに作り直す場合も game.state を引き継ぐ（Shutdown 済みなら m_lua は無い）
        std::string gsErr;
        if (!CaptureGameState(gsErr)) Logger::Error("{}（前に控えた game.state を残します）", gsErr);
    }
    if (m_lua) luadbg::Debugger::Instance().DetachState(m_lua->lua_state());   // D4: デバッガは古い state から手を離す
    m_lua.reset();   // 古い state を先に捨てる（アロケーターの計数が古い state の解放で狂わないように）
    if (m_budgetOn) { scriptbudget::Uninstall(); m_budgetOn = false; }
    m_luaMem = std::make_unique<luasandbox::MemoryLimit>();
    {
        std::size_t mb = m_luaMemoryLimitMB;
        char* env = nullptr;
        std::size_t envLen = 0;
        if (_dupenv_s(&env, &envLen, "DX12_LUA_MEMORY_MB") == 0 && env)
        {
            const long v = std::strtol(env, nullptr, 10);
            if (v >= 16 && v <= 65536) mb = static_cast<std::size_t>(v);
            std::free(env);
        }
        m_luaMem->limit = mb * 1024u * 1024u;
        m_luaMem->onExceeded = [mb](const luasandbox::MemoryLimit&) {
            Logger::Error("スクリプトのメモリが上限を超えました（上限 {} MB）。確保を断ったので、スクリプトは「not enough memory」で止まります。"
                          "巨大なテーブルや文字列を作り続けていないか確認してください（上限は環境変数 DX12_LUA_MEMORY_MB で変えられます）", mb);
        };
    }
    m_lua = std::make_unique<sol::state>(sol::default_at_panic, &luasandbox::LimitedAlloc, m_luaMem.get());
    // coroutine: Lua 5.4 では独立ライブラリなので明示的に開かないと
    // coroutine.create / yield が一切使えない。これが無いと「n 秒待ってから次」を
    // 素直に書けず、time.after のネスト地獄になる（カットシーン・敵の行動シーケンス）。
    // prelude の task.spawn / wait() がこの上に乗っている。
    // ★io / os / package / debug は開かない（Lua から OS のコマンドを実行できてしまうため）。
    //   ファイルの読み書きは代わりの fs.*（プロジェクト内だけ。ScriptSandbox.h）を使う。
    m_lua->open_libraries(sol::lib::base, sol::lib::math, sol::lib::string,
                          sol::lib::table, sol::lib::coroutine);
    luasandbox::ApplySandbox(*m_lua);   // dofile / loadfile / string.dump を消し、load をテキストだけに
    {
        luasandbox::FsConfig cfg;
        cfg.readAsset = [this](const std::string& rel, std::vector<std::uint8_t>& out) {
            if (!AssetPathStaysInside(rel)) return false;
            if (!vfs::Exists(rel)) return false;
            out = vfs::ReadAsset(rel);
            return true;
        };
        cfg.existsAsset = [this](const std::string& rel) {
            if (!AssetPathStaysInside(rel)) return false;
            if (vfs::Exists(rel)) return true;
            std::error_code ec;
            return !vfs::InGameMode() && std::filesystem::is_directory(luasandbox::PathFromUtf8(AssetsRoot()) / luasandbox::PathFromUtf8(rel), ec);
        };
        cfg.listAsset = [this](const std::string& relDir) {
            std::vector<std::string> names;
            if (vfs::InGameMode()) return names;   // pak には一覧が無い（配布ゲームでは assets の列挙はできない）
            if (!relDir.empty() && !AssetPathStaysInside(relDir)) return names;
            std::error_code ec;
            const auto dir = luasandbox::PathFromUtf8(AssetsRoot()) / luasandbox::PathFromUtf8(relDir);
            for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            {
                const auto st = it->symlink_status(ec);
                if (ec || st.type() == std::filesystem::file_type::symlink) { ec.clear(); continue; }
                const std::u8string u = it->path().filename().u8string();
                std::string n(u.size(), '\0');
                for (std::size_t i = 0; i < u.size(); ++i) n[i] = static_cast<char>(u[i]);
                if (std::filesystem::is_directory(st)) n.push_back('/');
                names.push_back(std::move(n));
            }
            return names;
        };
        cfg.savesRoot = []() { return save::SaveService::Get().Dir(); };
        luasandbox::RegisterFs(*m_lua, std::move(cfg));
    }
    RegisterRequireBinding();   // require（assets/modules/・assets/lib/・scripting.json の modulePaths。プロジェクトの中だけ）
    // 実行時間の上限（無限ループでエディタが固まらないように）。監視スレッド方式で、普段はフックを張らない。
    // coroutine.resume / wrap を包むので、prelude（task / time / Sequence）より前に呼ぶ
    scriptbudget::Install(m_lua->lua_state());   // 監視スレッド（普段は負荷ゼロ）を起動。Shutdown / 再 Initialize で Uninstall
    m_budgetOn = true;
    // D4 Lua デバッガ: sol2 の既定のエラーハンドラ（traceback）を、エラーで止まれる版へ差し替える（ホストが無ければ traceback だけで従来どおり）。
    //   ブレークポイントの無い間はフックを張らない（普段の負荷はゼロ）。docs/LUA_DEBUGGER.md
    {
        lua_State* dbgL = m_lua->lua_state();
        lua_pushcfunction(dbgL, &luadbg::Debugger::ErrorHandler);
        sol::protected_function::set_default_handler(sol::stack::pop<sol::object>(dbgL));
        luadbg::Debugger::Instance().AttachState(dbgL);
        luadbg::SyncProject(luadbg::Debugger::Instance(), PathResolver::BaseDir());   // .uno/debugger.json（プロジェクトを替えたときだけ読む）
    }

    RegisterBindings();
    LoadPrelude();
    ApplyDualCallStyle(*m_lua);   // mod.f(...) と mod:f(...) のどちらでも呼べるようにする（prelude の後）

    // 新しい lua_State なので所有物の記録も空から（古い id は古い state のものだった）
    m_ownedSubs.clear();
    m_currentOwner = entt::null;
    m_ownerUsed    = false;
    ConnectRegistrySignals();   // LuaScript の削除で OnDestroy + 所有物の解除（Shutdown で必ず外す）

    Logger::Info("ScriptEngine initialized");
}

// ---------------------------------------------------------------------------
// 物理ハードウェア（docs/HARDWARE.md）
// ---------------------------------------------------------------------------
void ScriptEngine::SetHardware(hw::HardwareSystem* hardware)
{
    m_hardware = hardware;
    m_hwKeys.clear();
    if (!hardware) return;
    // Application::ApplyHardwareActionBindings が ActionMap へ付けたバインドと同じ並び（GetActionBindings の順）。
    for (const hw::HwActionBinding& b : hardware->GetActionBindings())
        m_hwKeys.emplace_back(b.device, b.channel);
}

namespace
{
int MouseIndex(int vk) { return vk == 1 ? 0 : vk == 2 ? 1 : vk == 4 ? 2 : -1; }
bool MouseButtonNow(const InputSystem* in, int idx)
{
    if (!in) return false;
    if (idx == 1) return in->IsRightMouseDown();
    if (vinput::Enabled()) return false;   // 仮想入力モードでは実マウスを見ない
    return (GetAsyncKeyState(idx == 0 ? VK_LBUTTON : VK_MBUTTON) & 0x8000) != 0;
}
} // namespace

float ScriptEngine::ActionAxis(int axis) const { return m_input ? m_input->PadAxisValue(axis) : 0.0f; }
float ScriptEngine::ActionAxisPrev(int axis) const { return m_input ? m_input->PadAxisPrev(axis) : 0.0f; }

void ScriptEngine::PollActionInput()
{
    for (int i = 0; i < 3; ++i)
    {
        m_mouseDownPrev[i] = m_mouseDownNow[i];
        m_mouseDownNow[i]  = MouseButtonNow(m_input, i);
    }
    m_deviceChangedThisFrame = m_input && m_input->DeviceChangedThisFrame();
    if (!m_deviceChangedThisFrame) return;
    const std::string dev = inputbind::DeviceName(m_input->LastDevice());
    if (m_eventBus)
    {
        EngineEvent ev;
        ev.name = "OnInputDeviceChanged";
        ev.set("device", dev);
        m_eventBus->Emit(ev);
    }
    sol::protected_function fn = (*m_lua)["OnInputDeviceChanged"];
    if (!fn.valid()) return;
    OwnerScope noOwner(m_currentOwner, entt::null);
    scriptbudget::Guard budget(m_lua->lua_state(), &m_globalScriptPath, "OnInputDeviceChanged");
    auto r = fn(dev);
    if (!r.valid())
    {
        sol::error err = r;
        Logger::Error("Luaエラー（OnInputDeviceChanged）: {}", luasandbox::DescribeError(err.what()));
    }
}

bool ScriptEngine::ActionKeyDown(int key) const
{
    if (inputbind::IsPadButtonKey(key)) return m_input && m_input->AnyPadButtonDown(inputbind::PadButtonMask(key));
    if (inputbind::IsPadAxisKey(key))
    {
        const float s = inputbind::PadAxisPositive(key) ? 1.0f : -1.0f;
        return ActionAxis(inputbind::PadAxisOf(key)) * s >= 0.5f;
    }
    if (key < 256)
    {
        const int mi = MouseIndex(key);
        if (mi >= 0) return m_mouseDownNow[mi];
    }
    if (key < kHwKeyBase) return m_input && m_input->IsKeyDown(key);   // IsKeyDown は 256 未満だけ受ける
    const size_t i = static_cast<size_t>(key - kHwKeyBase);
    return m_hardware && i < m_hwKeys.size() && m_hardware->Down(m_hwKeys[i].first, m_hwKeys[i].second);
}

bool ScriptEngine::ActionKeyPressed(int key) const
{
    if (inputbind::IsPadButtonKey(key)) return m_input && m_input->AnyPadButtonPressed(inputbind::PadButtonMask(key));
    if (inputbind::IsPadAxisKey(key))
    {
        const float s = inputbind::PadAxisPositive(key) ? 1.0f : -1.0f;
        const int a = inputbind::PadAxisOf(key);
        return ActionAxis(a) * s >= 0.5f && !(ActionAxisPrev(a) * s >= 0.5f);
    }
    if (key < 256)
    {
        const int mi = MouseIndex(key);
        if (mi >= 0) return m_mouseDownNow[mi] && !m_mouseDownPrev[mi];
    }
    if (key < kHwKeyBase) return m_input && m_input->IsKeyPressed(key);
    const size_t i = static_cast<size_t>(key - kHwKeyBase);
    return m_hardware && i < m_hwKeys.size() && m_hardware->Pressed(m_hwKeys[i].first, m_hwKeys[i].second);
}

namespace
{
// Lua の hw.device(name) が返すハンドル。名前だけ持ち、値は呼ぶたびに HardwareSystem へ聞く
// （Application が設定を作り直しても、ハンドルを握ったスクリプトが古い状態を見ない）。
struct LuaHwDevice
{
    std::string                name;
    hw::HardwareSystem* const* sys = nullptr;   // ScriptEngine::m_hardware を指す（エンジンの寿命内）
    hw::HardwareSystem* S() const { return sys ? *sys : nullptr; }
};
} // namespace

void ScriptEngine::RegisterHardwareBindings()
{
    auto& lua = *m_lua;

    // ★メンバ変数でなく sol::property で露出するので、Lua からは h.connected（h:connected() ではない）。
    lua.new_usertype<LuaHwDevice>("HwDevice",
        sol::no_constructor,
        "name", sol::readonly(&LuaHwDevice::name),
        "connected", sol::property([](const LuaHwDevice& h) {
            return h.S() && h.S()->IsConnected(h.name);
        }),
        "get", [](const LuaHwDevice& h, const std::string& ch) -> double {
            return h.S() ? h.S()->Get(h.name, ch) : 0.0;
        },
        "raw", [](const LuaHwDevice& h, const std::string& ch) -> double {
            return h.S() ? h.S()->GetRaw(h.name, ch) : 0.0;
        },
        "down", [](const LuaHwDevice& h, const std::string& ch) -> bool {
            return h.S() && h.S()->Down(h.name, ch);
        },
        "pressed", [](const LuaHwDevice& h, const std::string& ch) -> bool {
            return h.S() && h.S()->Pressed(h.name, ch);
        },
        "released", [](const LuaHwDevice& h, const std::string& ch) -> bool {
            return h.S() && h.S()->Released(h.name, ch);
        },
        "set", [](const LuaHwDevice& h, const std::string& ch, double v) -> bool {
            return h.S() && h.S()->Set(h.name, ch, v);
        }
    );

    sol::table hwt = lua.create_named_table("hw");
    hwt.set_function("device", [this](const std::string& name) {
        return LuaHwDevice{name, &m_hardware};
    });
    hwt.set_function("list", [this](sol::this_state ts) {
        sol::state_view sv(ts);
        sol::table out = sv.create_table();
        if (!m_hardware) return out;
        int i = 1;
        for (const hw::HwDeviceInfo& d : m_hardware->ListDevices())
        {
            sol::table t = sv.create_table();
            t["name"]      = d.name;
            t["connected"] = d.connected;
            t["port"]      = d.port;
            out[i++] = t;
        }
        return out;
    });
}

void ScriptEngine::RegisterBindings()
{
    // 本体は ScriptEngineBind*.cpp へ移した(並列コンパイルのため)。登録の順序は元のまま。
    RegisterBindingsCore();
    RegisterBindingsScene();
    RegisterBindingsGame();
    RegisterGameStateBindings();    // ScriptGameState.cpp（game.state / saveState …）
    RegisterBindingsFx();
    RegisterBindingsDebugDraw();    // D5: ScriptEngineBindDebugDraw.cpp

    RegisterPhysicsBindings();      // ScriptEngineBindPhysics.cpp
    RegisterEventsBinding();        // ScriptEngineBindEventsNet.cpp
    RegisterNetworkBindings();      // 同上
    RegisterNavBindings();
    RegisterAiBindings();

    Logger::Info("Lua bindings registered");
}

// nav グローバルの登録は ScriptEngineAi.cpp（ナビ / 群衆 / Brain の Lua API をまとめた TU）。

void ScriptEngine::LoadPrelude()
{
    // 高レベルゲームスクリプトAPI（プランナー/AI 向け）。
    // ここで定義した関数/テーブルはグローバルなので、各アタッチスクリプトの
    // 環境フォールバック(lua.globals())経由で参照できる。
    // 詳細リファレンス: docs/SCRIPTING.md
    static const char* kPrelude = R"LUA(
-- ============================================================
--  Uno Engine - High-level scripting helpers (auto-loaded)
--  低レベルAPI(scene/input/transform...)を包んだ簡単API。
-- ============================================================

-- エンジン内部の関数は prelude の中の local に取り込み、グローバルからは消す（スクリプトから偽のエラーを積ませない）
local __script_error, __co_traceback = __script_error, __co_traceback

-- キー名 -> エンジンのキー定数
local KEYS = setmetatable({
  UP=KEY_UP, DOWN=KEY_DOWN, LEFT=KEY_LEFT, RIGHT=KEY_RIGHT,
  SPACE=KEY_SPACE, SHIFT=KEY_SHIFT, TAB=KEY_TAB,
  ENTER=KEY_ENTER, ESC=KEY_ESCAPE, ESCAPE=KEY_ESCAPE,
}, {
  -- ★以前はここが 16 件の素のテーブルで、載っていない名前は **黙って false** だった。
  --   KEY_A..KEY_Z / KEY_0..KEY_9 は全部グローバルにあるのに、
  --   keyDown("R")（リロード）/ keyDown("F")（調べる）/ keyDown("1") / 小文字の keyDown("w")
  --   が何も言わずに反応しない。charge.new("R", ...) も永久に溜まらない。
  --   グローバルの KEY_<大文字> を引くフォールバックを足して、素直な書き方を通す。
  __index = function(t, name)
    if type(name) ~= "string" then return nil end
    local k = _G["KEY_" .. name:upper()]
    if type(k) == "number" then rawset(t, name, k); return k end
    return nil
  end
})
function keyDown(name)    local k = KEYS[name]; return k ~= nil and input:isKeyDown(k)    end
function keyPressed(name) local k = KEYS[name]; return k ~= nil and input:isKeyPressed(k) end

-- ===== gamepad: Xbox コントローラー簡易API（pad 省略時は 0 = 1台目）=====
-- padDown("A")/padPressed("RB")/padReleased("LB") はボタン名文字列で判定。
-- padStick("left"|"right", pad?) はスティックの (x, y) を2値で返す（デッドゾーン適用済み）。
-- padTrigger("left"|"right", pad?) は 0..1 のアナログ値。
-- padVibrate(low, high, seconds?, pad?) は振動（low=強モーター/high=弱モーター、共に0..1）。
--   seconds を渡すとその秒数だけ鳴って自動停止、省略時は手動で padVibrate(0,0) するまで鳴り続ける。
local PAD_BUTTONS = {
  A=PAD_A, B=PAD_B, X=PAD_X, Y=PAD_Y,
  LB=PAD_LB, RB=PAD_RB, BACK=PAD_BACK, START=PAD_START,
  LSTICK=PAD_LSTICK, RSTICK=PAD_RSTICK,
  DPAD_UP=PAD_DPAD_UP, DPAD_DOWN=PAD_DPAD_DOWN, DPAD_LEFT=PAD_DPAD_LEFT, DPAD_RIGHT=PAD_DPAD_RIGHT,
}
function padConnected(pad) return input:isPadConnected(pad or 0) end
function padDown(name, pad)     local b = PAD_BUTTONS[name]; return b ~= nil and input:isPadButtonDown(pad or 0, b) end
function padPressed(name, pad)  local b = PAD_BUTTONS[name]; return b ~= nil and input:isPadButtonPressed(pad or 0, b) end
function padReleased(name, pad) local b = PAD_BUTTONS[name]; return b ~= nil and input:isPadButtonReleased(pad or 0, b) end
function padStick(side, pad)
  pad = pad or 0
  if side == "right" then return input:getPadRightStickX(pad), input:getPadRightStickY(pad) end
  return input:getPadLeftStickX(pad), input:getPadLeftStickY(pad)
end
function padTrigger(side, pad)
  pad = pad or 0
  if side == "right" then return input:getPadRightTrigger(pad) end
  return input:getPadLeftTrigger(pad)
end
function padVibrate(low, high, seconds, pad)
  pad = pad or 0
  if seconds then input:setPadVibrationTimed(pad, low, high, seconds)
  else input:setPadVibration(pad, low, high) end
end
)LUA" R"LUA(
-- ===== events: 疎結合のイベントバス =====
-- どのコンポーネントからでも events:on("name", fn) で購読、events:emit("name", data) で発火。
-- events:on は購読IDを返す。個別解除は events:off(id)、全消去は events:clear()。
-- Trigger の EmitEvent アクション（C++ 側）もこの emit を呼ぶ。Play 開始時に clear される。
-- 実体は C++ EventBus への薄いバインド（RegisterEventsBinding で登録済み）。
-- 旧・純 Lua 実装（events = { _h = {} } ...）はここから削除した。

-- ===== time: タイマー（C++ 側 time.now/dt/setScale 等に追加する純 Lua 部分）=====
-- time.after(sec, fn) -> id   sec 秒後に fn を1回呼ぶ
-- time.every(sec, fn) -> id   sec 秒ごとに fn を繰り返し呼ぶ
-- time.cancel(id)             どちらも解除
-- タイマーはスケール済み時間で進む(setScale(0) 中は止まる)。Play 開始でクリア。
-- ★所有者: コンポーネントの中で呼んだ time.after / every は、そのコンポーネントのものになる。
--   エンティティの削除・コンポーネントのリロード・Play 停止で自動的に止まり、
--   コンポーネントを無効にしている間は進まない（有効に戻すと続きから）。
--   opts.global = true を渡すと所有者なし（従来どおり Play 停止まで走り続ける）。game.lua から呼んだものも所有者なし。
time._timers, time._nextId = {}, 1
function time.after(sec, fn, opts)
  local id = time._nextId; time._nextId = id + 1
  local owner; if not (opts and opts.global) then owner = __owner() end
  time._timers[id] = { left = sec, fn = fn, owner = owner }
  return id
end
function time.every(sec, fn, opts)
  local id = time._nextId; time._nextId = id + 1
  local owner; if not (opts and opts.global) then owner = __owner() end
  time._timers[id] = { left = sec, interval = sec, fn = fn, owner = owner }
  return id
end
function time.cancel(id) time._timers[id] = nil end

-- エンティティキー解決: self テーブル(.name) / 名前文字列 / 数値id を受け付ける。
-- キーは名前を優先(イベントで target 名を渡す既存の流儀と噛み合う)。同名エンティティは同一時計になる点に注意。
local function _timeKey(e)
  if type(e) == "table" then return e.name or tostring(e.entity) end
  return e
end

-- ===== time.video: 共有ビデオ時計 =====
-- ステージ全体に1本流れる"動画時間"。ギミックは video.localTime(self) を t にして動きを t の
-- 純関数で書く(決定論タイムライン)。矢が刺さったら video.skip(target, ±sec) でその対象の
-- オフセットだけを動かす = 先送り/巻き戻し。skip は残り時間も自動で消費する(skipCost 倍率、
-- 「先送りすると制限時間が減る」ルールの実装。0 でコスト無し)。
time.video = { _active = false, _t = 0, _dur = 0, _consumed = 0, _skipCost = 1.0, _offsets = {} }
function time.video.start(duration, opts)
  local v = time.video
  v._active, v._t, v._dur, v._consumed = true, 0, duration or 0, 0
  v._skipCost = (opts and opts.skipCost) or 1.0
  v._offsets = {}
end
function time.video.stop() time.video._active = false end
function time.video.active() return time.video._active end
function time.video.now() return time.video._t end
function time.video.duration() return time.video._dur end
function time.video.remaining()
  local v = time.video
  if not v._active then return math.huge end
  local r = v._dur - v._t - v._consumed
  return r > 0 and r or 0
end
function time.video.finished() return time.video._active and time.video.remaining() <= 0 end
function time.video.setOffset(e, off) time.video._offsets[_timeKey(e)] = off end
function time.video.getOffset(e) return time.video._offsets[_timeKey(e)] or 0 end
function time.video.skip(e, amount)
  local v = time.video
  local k = _timeKey(e)
  v._offsets[k] = (v._offsets[k] or 0) + amount
  v._consumed = v._consumed + math.abs(amount) * v._skipCost
  return v._offsets[k]
end
function time.video.localTime(e) return time.video._t + time.video.getOffset(e) end

-- ===== 個別時計: エンティティ単位の独立クロック =====
-- 共有ビデオ時計と無関係に、オブジェクトごとに進む・止まる・スキップできる時計。
-- 初アクセスで t=0 から開始。scaleEntity(e, 0)=そのオブジェクトだけ停止、負値=逆再生。
time._ent = {}
local function _entClock(e)
  local k = _timeKey(e)
  local c = time._ent[k]
  if not c then c = { t = 0, scale = 1 }; time._ent[k] = c end
  return c
end
function time.localTime(e) return _entClock(e).t end
function time.skipEntity(e, amount) local c = _entClock(e); c.t = c.t + amount; return c.t end
function time.scaleEntity(e, s) _entClock(e).scale = s end
function time.getEntityScale(e) return _entClock(e).scale end
function time.resetEntity(e) time._ent[_timeKey(e)] = nil end

-- ===== charge: 押しっぱなしチャージ計測（弓を引く等）=====
-- local c = charge.new("E", { max = 2.0, rate = 1.0 })
-- OnUpdate で c:update() を呼ぶ。c:charging()/c:ratio() でゲージ表示、
-- 離した瞬間 c:released() がチャージ量を返す(それ以外は nil)。
charge = {}
charge.__index = charge
function charge.new(key, opts)
  opts = opts or {}
  return setmetatable({
    key = key, max = opts.max or 2.0, rate = opts.rate or 1.0,
    realtime = opts.realtime or false,   -- true: ポーズ中も実時間で溜まる
    v = 0, _charging = false, _released = false,
  }, charge)
end
function charge:update()
  local dt = self.realtime and time.realDt() or time.dt()
  self._released = false
  if keyDown(self.key) then
    self._charging = true
    self.v = math.min(self.v + dt * self.rate, self.max)
  elseif self._charging then
    self._charging = false
    self._released = true
  end
end
function charge:charging() return self._charging end
function charge:value() return self.v end
function charge:ratio() return self.max > 0 and (self.v / self.max) or 0 end
function charge:released()
  if not self._released then return nil end
  self._released = false
  local v = self.v
  self.v = 0
  return v
end

-- ===== task: コルーチンで「待てる」処理を書く =====
-- 使い方:
--   task.spawn(function()
--     door:open(); wait(1.5)
--     say("誰かいる…"); waitUntil(function() return player.inRoom end)
--     lightsOut()
--   end)
-- time.after のコールバック地獄を置き換えるためのもの。Play 開始でリセットされる。
task = {}
task._list, task._nextId = {}, 1

-- 1 タスクを 1 回だけ進める。戻り値: まだ生きていれば true。
function task._step(id, t)
  local ok, res
  local prevOwner = __owner_swap(t.owner)   -- タスクの中で張った購読・タイマーはこのタスクの所有者のもの
  if not t.started then
    t.started = true
    ok, res = coroutine.resume(t.co, table.unpack(t.args, 1, t.args.n))
  else
    ok, res = coroutine.resume(t.co)
  end
  __owner_swap(prevOwner)
  if not ok then
    -- エラーの位置が分かるよう traceback をつけ、所有者のスクリプト名つきでログに出す（E-10）。
    -- ★traceback の作成やログが失敗しても（pcall で包む）、タスクの片づけは必ず行う。
    local okTb, tb = pcall(__co_traceback, t.co, tostring(res))
    pcall(__script_error, "task", okTb and tb or tostring(res), t.owner)
    task._list[id] = nil
    return false
  end
  if coroutine.status(t.co) == "dead" then
    task._list[id] = nil
    return false
  end
  -- wait/waitFrames/waitUntil が yield したもの。それ以外の yield は「次フレームまで待つ」
  if type(res) == "table" then t.wt, t.wf, t.wp = res.t, res.f, res.p
  else t.wt, t.wf, t.wp = nil, nil, nil end
  return true
end

-- fn をコルーチンとして開始する。戻り値は cancel 用の id。
-- ★最初の wait までは「その場で」走る（Unity の StartCoroutine と同じ）。
--   次フレームまで待たせると task.spawn(function() door:open() ... end) が
--   1 フレーム遅れて開く、という直感に反する挙動になるため。
--
-- ★所有者: コンポーネントの中で spawn したタスクは、そのコンポーネントのものになる
--   （エンティティの削除・リロード・Play 停止で止まり、無効にしている間は進まない）。
--   task.spawnGlobal は所有者なし（game.lua から spawn したものも所有者なし）。
local function _spawnTask(owner, fn, ...)
  local id = task._nextId
  task._nextId = id + 1
  local t = { co = coroutine.create(fn), args = table.pack(...), started = false, owner = owner }
  task._list[id] = t
  task._step(id, t)
  return id
end
function task.spawn(fn, ...) return _spawnTask(__owner(), fn, ...) end
function task.spawnGlobal(fn, ...) return _spawnTask(nil, fn, ...) end
function task.cancel(id) task._list[id] = nil end
function task.alive(id) return task._list[id] ~= nil end
function task.count() local n = 0; for _ in pairs(task._list) do n = n + 1 end; return n end
function task.cancelAll() task._list = {} end

-- ↓ この3つは task.spawn の中（＝コルーチン内）からだけ呼べる。
function wait(sec)        coroutine.yield({ t = sec or 0 }) end
function waitFrames(n)    coroutine.yield({ f = n or 1 }) end
function waitUntil(pred)  coroutine.yield({ p = pred }) end

function task._tick(dt)
  -- スナップショットしてから回す（コルーチン内で spawn/cancel されても安全）
  local ids = {}
  for id in pairs(task._list) do ids[#ids + 1] = id end
  for _, id in ipairs(ids) do
    local t = task._list[id]
    if t then
      -- 所有者が消えた → 捨てる / コンポーネントが無効 → 止める（待ち時間も進めない）
      local st = t.owner and __owner_state(t.owner) or 0
      if st == 2 then task._list[id] = nil
      elseif st == 0 then
        local ready
        if t.wt then t.wt = t.wt - dt; ready = (t.wt <= 0)
        elseif t.wf then t.wf = t.wf - 1; ready = (t.wf <= 0)
        elseif t.wp then
          local prevOwner = __owner_swap(t.owner)
          local ok, v = pcall(t.wp)
          __owner_swap(prevOwner)
          ready = (ok and v) and true or false
        else ready = true end

        if ready then
          t.wt, t.wf, t.wp = nil, nil, nil
          task._step(id, t)
        end
      end
    end
  end
end

-- 所有者（エンティティの整数 id）の time.after / every / task を全部捨てる（C++ の ReleaseOwned が呼ぶ）
function __owner_cancel(owner)
  for id, t in pairs(time._timers) do
    if t.owner == owner then time._timers[id] = nil end
  end
  for id, t in pairs(task._list) do
    if t.owner == owner then task._list[id] = nil end
  end
end

-- ホットリロード（preserve）用: このリロードで新しく作られたタイマー / タスクだけを取り消す（id は単調増加）
function __owner_mark() return { t = time._nextId, k = task._nextId } end
function __owner_cancel_since(owner, mark)
  for id, t in pairs(time._timers) do
    if id >= mark.t and t.owner == owner then time._timers[id] = nil end
  end
  for id, t in pairs(task._list) do
    if id >= mark.k and t.owner == owner then task._list[id] = nil end
  end
end

function __time_reset()
  task._list, task._nextId = {}, 1
  time._timers, time._nextId = {}, 1
  -- time.video はメソッドも入っているテーブルなので丸ごと差し替えず状態フィールドだけ戻す
  local v = time.video
  v._active, v._t, v._dur, v._consumed, v._skipCost = false, 0, 0, 0, 1.0
  v._offsets = {}
  time._ent = {}
  if __anim_reset then __anim_reset() end   -- Tween / Flicker も Play 開始でクリア
end
function __time_tick(dt)
  -- Tween / Flicker（演出レイヤ）を進める。既存の毎フレームフックに1行ぶら下げるだけ。
  if __anim_tick then __anim_tick(dt) end

  -- コルーチンのタスクを進める。wait(0) / waitFrames(1) はどちらも「次のフレームで再開」。
  task._tick(dt)

  -- ビデオ時計・個別時計を進める
  if time.video._active then time.video._t = time.video._t + dt end
  for _, c in pairs(time._ent) do c.t = c.t + dt * c.scale end

  -- タイマー: スナップショットしてから回す(fn 内で after/cancel されても安全)
  local ids = {}
  for id in pairs(time._timers) do ids[#ids + 1] = id end
  for _, id in ipairs(ids) do
    local t = time._timers[id]
    if t then
      local st = t.owner and __owner_state(t.owner) or 0
      if st == 2 then time._timers[id] = nil          -- 所有者が消えた
      elseif st == 0 then                              -- 1 = 所有コンポーネントが無効: 進めない
        t.left = t.left - dt
        while time._timers[id] == t and t.left <= 0 do   -- fn の中で所有者が消えて（取り除かれて）も回り続けない
          local prevOwner = __owner_swap(t.owner)
          local ok, err = xpcall(t.fn, function(m) return __traceback(m) end)   -- __traceback は C++ の関数オブジェクト（userdata）なので Lua 関数で包む
          __owner_swap(prevOwner)
          if not ok then pcall(__script_error, "timer", tostring(err), t.owner) end
          if t.interval and t.interval > 0 then t.left = t.left + t.interval
          else time._timers[id] = nil; t = nil end
        end
      end
    end
  end
end

local function d2xz(ax, az, bx, bz) local dx, dz = ax-bx, az-bz; return dx*dx + dz*dz end

)LUA" R"LUA(
-- ===== Actor: 名前付きエンティティの薄いラッパー =====
Actor = {}
Actor.__index = Actor

-- actor(name, { speed=, solid="Wall1" or {"Wall1","Wall2"}, half=0.5 })
function actor(name, opts)
  opts = opts or {}
  local a = setmetatable({}, Actor)
  a.name   = name
  a.speed  = opts.speed or 5
  a.half   = opts.half  or 0.5
  a.solids = opts.solid or {}
  if type(a.solids) == "string" then a.solids = { a.solids } end
  local p = a:pos()
  a.x, a.y, a.z = p.x, p.y, p.z
  return a
end

function Actor:entity()
  local e = scene:findEntity(self.name)
  if e and e:isValid() then return e end
  return nil
end
function Actor:valid() return self:entity() ~= nil end

function Actor:pos()
  local e = self:entity()
  if e then return e.transform.position end
  return Vec3.new(0, 0, 0)
end

function Actor:setPos(x, y, z)
  self.x, self.y, self.z = x, y, z
  local e = self:entity()
  if e then e.transform.position = Vec3.new(x, y, z) end
end

-- (nx,nz) が solid 相手の箱と重なるか（AABB, XZ平面。box=半径0.5×scale）
function Actor:_blocked(nx, nz)
  for _, sname in ipairs(self.solids) do
    local s = scene:findEntity(sname)
    if s and s:isValid() then
      local sp, ss = s.transform.position, s.transform.scale
      if math.abs(nx - sp.x) < (self.half + 0.5*ss.x)
         and math.abs(nz - sp.z) < (self.half + 0.5*ss.z) then
        return true
      end
    end
  end
  return false
end

-- WASD(既定) / "Arrows" で見下ろし移動。solid に当たったら軸ごと停止(=壁沿いスライド)
function Actor:moveTopDown(dt, scheme)
  scheme = scheme or "WASD"
  local mv = self.speed * dt
  local dx, dz = 0, 0
  if scheme == "Arrows" then
    if keyDown("UP")   then dz = dz + mv end
    if keyDown("DOWN") then dz = dz - mv end
    if keyDown("LEFT") then dx = dx - mv end
    if keyDown("RIGHT")then dx = dx + mv end
  else
    if keyDown("W") then dz = dz + mv end
    if keyDown("S") then dz = dz - mv end
    if keyDown("A") then dx = dx - mv end
    if keyDown("D") then dx = dx + mv end
  end
  if dx ~= 0 and not self:_blocked(self.x + dx, self.z) then self.x = self.x + dx end
  if dz ~= 0 and not self:_blocked(self.x, self.z + dz) then self.z = self.z + dz end
  self:setPos(self.x, self.y, self.z)
end

-- 相手(Actor)に届いたか（XZ距離 < radius）
function Actor:reached(other, radius)
  radius = radius or 1.0
  local a, b = self:pos(), other:pos()
  return d2xz(a.x, a.z, b.x, b.z) < radius * radius
end

-- ===== カメラ追従（見下ろし）=====
-- cameraFollow(target, { name="GameCamera", height=13, back=8, pitch=55 })
function cameraFollow(target, opts)
  opts = opts or {}
  local cam = scene:findEntity(opts.name or "GameCamera")
  if not (cam and cam:isValid()) then return end
  local p = target:pos()
  cam.transform.position = Vec3.new(p.x, opts.height or 13, p.z - (opts.back or 8))
  cam.transform.rotation = Vec3.new(opts.pitch or 55, 0, 0)
end

-- ===== シーン遷移（フェード付きの分かりやすい別名）=====
function goToScene(path, dur) fadeToScene(path, dur or 0.6) end
function win(dur)  nextScene() end

-- ===== 汎用ユーティリティ =====
function clamp(v, lo, hi) if v < lo then return lo elseif v > hi then return hi else return v end end
function lerp(a, b, t)    return a + (b - a) * t end
-- 角度の最短差（度）。-180..180 を返す。カメラ/向きの補間に使う。
function angleDelta(from, to)
  local d = (to - from) % 360
  if d > 180 then d = d - 360 end
  return d
end

-- ===== 三人称トレイルカメラ（キーボードTPS向け・マウス不要）=====
-- cameraTPS(target, { name="MainCamera", dist=10, height=6, pitch=26, yaw=<度>, follow=0.1 })
--   target: Actor（:pos() を持つ）または {x=,y=,z=} のテーブル。
--   yaw   : カメラを置きたい方位（度）。プレイヤーの向きを毎フレーム渡すと背後に回り込む。
--   follow: yaw 追従の補間率 0..1（小さいほどゆっくり背後に回る＝トレイル感）。1=即時。
--   カメラ方位の状態は target._camYaw に保持する（target はテーブルである必要あり）。
function cameraTPS(target, opts)
  opts = opts or {}
  local cam = scene:findEntity(opts.name or "MainCamera")
  if not (cam and cam:isValid()) then return end
  local p = (type(target) == "table" and target.pos) and target:pos() or target
  local px, py, pz = p.x, (p.y or 0), p.z
  local dist   = opts.dist   or 10
  local height = opts.height or 6
  local pitch  = opts.pitch  or 26
  local goal   = opts.yaw    or 0
  local follow = opts.follow or 1.0
  local cy = target._camYaw or goal
  -- 大きな方向転換ほど速く背後へ回り込み、小さな調整はゆっくり（滑らか＋素早い狙い直し）
  local delta = angleDelta(cy, goal)
  local t = clamp(follow + (math.abs(delta) / 180) * 0.35, follow, 1)
  cy = cy + delta * t
  if type(target) == "table" then target._camYaw = cy end
  local ry = math.rad(cy)
  local fx, fz = math.sin(ry), math.cos(ry)
  -- プレイヤーの背後 dist、上 height に置き、向き(yaw)＋見下ろし(pitch)でプレイヤーを捉える。
  -- エンジンは rotation.y を yaw、-rotation.x を pitch として描画カメラへ同期する。
  cam.transform.position = Vec3.new(px - fx * dist, py + height, pz - fz * dist)
  cam.transform.rotation = Vec3.new(pitch, cy, 0)
end

-- ===== ロックオン三人称カメラ（ボス戦/デュエル向け・マウス不要）=====
-- カメラを「プレイヤー → ターゲット」軸に固定し、プレイヤーの背後からターゲットを捉える。
-- これにより WASD をこのカメラ基準にすれば「向きが変わっても操作が狂わない」。
-- cameraLockOn(playerPos, targetPos, { name="MainCamera", dist=9, height=5, pitch=18, smooth })
--   playerPos / targetPos: {x=,y=,z=}（Vec3 でも可）。
--   smooth: 角度補間率 0..1（省略=即時）。近接時のジッタ抑制に 0.2〜0.5 程度。
--   state : smooth を使うなら yaw 状態を持つテーブルを渡す（state._lockYaw に保持）。
-- 戻り値: カメラ方位 yaw（度）。WASD のワールド方向はこの yaw から作る。
function cameraLockOn(playerPos, targetPos, opts, state)
  opts = opts or {}
  local dx = targetPos.x - playerPos.x
  local dz = targetPos.z - playerPos.z
  local yaw
  if math.abs(dx) < 1e-4 and math.abs(dz) < 1e-4 then
    yaw = (state and state._lockYaw) or 0   -- 重なった時は前回の向きを維持
  else
    yaw = math.deg(math.atan(dx, dz))        -- player→target 方位（forward=+Z で yaw0）
  end
  if state then
    local prev = state._lockYaw or yaw
    local s = opts.smooth or 1.0
    local step = angleDelta(prev, yaw) * clamp(s, 0, 1)
    local maxStep = opts.maxStep or 9      -- 度/フレーム上限（近接時の急回転を抑える保険）
    if step >  maxStep then step =  maxStep end
    if step < -maxStep then step = -maxStep end
    yaw = prev + step
    state._lockYaw = yaw
  end
  local cam = scene:findEntity(opts.name or "MainCamera")
  if cam and cam:isValid() then
    local dist   = opts.dist   or 9
    local height = opts.height or 5
    local pitch  = opts.pitch  or 18
    local ry = math.rad(yaw)
    local fx, fz = math.sin(ry), math.cos(ry)
    cam.transform.position = Vec3.new(playerPos.x - fx * dist,
                                      (playerPos.y or 0) + height,
                                      playerPos.z - fz * dist)
    cam.transform.rotation = Vec3.new(pitch, yaw, 0)
  end
  return yaw
end
)LUA"
R"LUA(

-- ============================================================
--  FX: ド派手パーティクルプリセット（fx:burst / fx:ring を包む）
--  どのゲームスクリプトからも FX.explosion(...) 等で呼べる。
--  色は 0..1、intensity>1 で HDR 白熱 → ブルームで光る。
-- ============================================================
FX = {}

-- 爆発（撃破など）: 白熱フラッシュ + fbm火球 + 光筋火花 + 拡大リング + 遮蔽煙
function FX.explosion(x, y, z, scale, r, g, b)
  scale = scale or 1.0
  r = r or 1.0; g = g or 0.45; b = b or 0.12
  -- 白熱フラッシュ（スター閃光・一瞬）
  fx:burst{ x=x, y=y, z=z, count=1, kind="star", size=1.6*scale, sizeEnd=0.0, life=0.12,
            r=1, g=0.95, b=0.85, intensity=16 }
  -- 火球（fbm炎・温度ランプ・カール乱流・明滅）
  fx:burst{ x=x, y=y, z=z, count=math.floor(16*scale), spread=1, speed=6*scale, speedVar=0.5,
            kind="fire", size=0.7*scale, sizeEnd=0.1, life=0.55, lifeVar=0.35,
            r=r*1.3, g=g*1.2, b=b, rEnd=r*0.6, gEnd=g*0.3, bEnd=b*0.15,
            intensity=5, gravity=-4, drag=2.2, up=0.6, turbStrength=2.5, turbFreq=1.2, flicker=0.5 }
  -- 飛び散る火花（速度ストレッチ＝光の筋）
  fx:burst{ x=x, y=y, z=z, count=math.floor(16*scale), spread=1, speed=16*scale, speedVar=0.5,
            kind="spark", size=0.12*scale, sizeEnd=0.0, life=0.4, lifeVar=0.4,
            r=1, g=0.95, b=0.7, intensity=10, drag=1.5, stretch=5, gravity=-7 }
  -- 衝撃波リング（単一粒子で拡大）
  fx:burst{ x=x, y=y, z=z, count=1, kind="ring", size=3.2*scale, sizeEnd=3.2*scale, life=0.45,
            r=1, g=0.8, b=0.5, intensity=5 }
  -- 乱流煙（α前乗算＝遮蔽でボリューム感。カールでうねる）
  fx:burst{ x=x, y=y, z=z, count=math.floor(10*scale), spread=0.7, speed=2.2*scale, speedVar=0.4,
            kind="smoke", size=0.6*scale, sizeEnd=1.8*scale, life=1.1, lifeVar=0.4,
            r=0.16, g=0.15, b=0.17, intensity=1, drag=1.2, turbStrength=2.5, turbFreq=0.7, up=0.3 }
end

-- 衝撃波リング（ノヴァ等）: 単一粒子の拡大リング + 放射状の光筋
function FX.shockwave(x, y, z, count, speed, r, g, b)
  r = r or 0.6; g = g or 1.0; b = b or 1.0
  local rad = (speed or 16) * 0.3
  fx:burst{ x=x, y=y, z=z, count=1, kind="ring", size=rad, sizeEnd=rad, life=0.5,
            r=r, g=g, b=b, intensity=7 }
  fx:ring{ x=x, y=y, z=z, count=count or 24, speed=speed or 16, speedVar=0.0,
           kind="spark", size=0.3, sizeEnd=0.0, life=0.4, lifeVar=0.1,
           r=r, g=g, b=b, intensity=6, drag=1.2, stretch=3 }
end

-- 着弾火花（小さく速い・速度ストレッチで筋に）
function FX.spark(x, y, z, count, r, g, b)
  fx:burst{ x=x, y=y, z=z, count=count or 6, spread=1, speed=11, speedVar=0.5,
            kind="spark", size=0.13, sizeEnd=0.0, life=0.3, lifeVar=0.4,
            r=r or 0.6, g=g or 0.95, b=b or 1.0, intensity=9, drag=2, stretch=4 }
end

-- 立ち上る軌跡/オーラ点（1粒ずつ毎フレーム呼ぶ用）
function FX.trail(x, y, z, r, g, b)
  fx:burst{ x=x, y=y, z=z, count=1, spread=0.4, dy=1, speed=1.5, speedVar=0.5,
            kind="spark", size=0.2, sizeEnd=0.0, life=0.45, lifeVar=0.3,
            r=r or 1, g=g or 0.9, b=b or 0.4, intensity=5, gravity=2, drag=1, stretch=1.5 }
end

-- レベルアップ超新星: 白熱フラッシュ + 金リング + 火球 + 金火花 + 画面パルス
function FX.supernova(x, y, z, scale)
  scale = scale or 1.0
  fx:burst{ x=x, y=y, z=z, count=1, kind="star", size=2.4*scale, sizeEnd=0.0, life=0.16,
            r=1, g=0.95, b=0.8, intensity=20 }
  fx:burst{ x=x, y=y, z=z, count=1, kind="ring", size=5.0*scale, sizeEnd=5.0*scale, life=0.7,
            r=1, g=0.85, b=0.35, intensity=8 }
  fx:burst{ x=x, y=y, z=z, count=math.floor(40*scale), spread=1, speed=9*scale, speedVar=0.5,
            kind="fire", size=0.55*scale, sizeEnd=0.08, life=0.8, lifeVar=0.4,
            r=1, g=0.9, b=0.5, rEnd=1, gEnd=0.45, bEnd=0.12,
            intensity=7, gravity=-3, drag=1.5, up=0.5, turbStrength=2.0, flicker=0.4 }
  -- 伸びる金の火花
  fx:burst{ x=x, y=y, z=z, count=math.floor(30*scale), spread=1, speed=18*scale, speedVar=0.5,
            kind="spark", size=0.12, sizeEnd=0.0, life=0.6, lifeVar=0.4,
            r=1, g=0.9, b=0.4, intensity=9, drag=1.2, stretch=5, gravity=-6 }
  fx:pulse(0.8)
end

-- ヒット時の画面パルス（クロマ + 放射ブラー）
function FX.hit(amount) fx:pulse(amount or 0.5) end

-- 連続ビーム（レーザー/エネルギー線）。毎フレーム呼ぶ用（点線にならない一本線）
function FX.beam(x0, y0, z0, x1, y1, z1, r, g, b, width, kind, intensity)
  fx:beam{ x0=x0, y0=y0, z0=z0, x1=x1, y1=y1, z1=z1,
           width=width or 0.4, kind=kind or "energy",
           r=r or 0.4, g=g or 0.9, b=b or 1.0, intensity=intensity or 7, life=0.06 }
end

-- 稲妻ビーム（始点→終点をギザギザの放電で繋ぐ）
function FX.lightning(x0, y0, z0, x1, y1, z1, r, g, b, width)
  fx:beam{ x0=x0, y0=y0, z0=z0, x1=x1, y1=y1, z1=z1,
           width=width or 0.6, kind="electric",
           r=r or 0.6, g=g or 0.8, b=b or 1.0, intensity=8, life=0.06 }
end

-- 動的火柱（噴き上がり→うねり→崩れをシェーダがアニメ。火の粉/閃光/地面リング/煙つき）
function FX.pillar(x, y, z, height, radius, r, g, b)
  height = height or 6.0; radius = radius or 1.2
  r = r or 1.0; g = g or 0.5; b = b or 0.15
  fx:beam{ x0=x, y0=y, z0=z, x1=x, y1=y+height, z1=z, width=radius, kind="fire",
           r=r, g=g, b=b, intensity=7, life=0.7 }
  fx:burst{ x=x, y=y+0.3, z=z, count=24, spread=0.45, dy=1, speed=height*1.1, speedVar=0.5,
            kind="spark", size=0.16, sizeEnd=0.0, life=0.8, lifeVar=0.4,
            r=1, g=0.85, b=0.45, intensity=9, gravity=-2.5, drag=0.5, turbStrength=3.0, stretch=2.5 }
  fx:burst{ x=x, y=y+0.4, z=z, count=1, kind="star", size=radius*1.7, sizeEnd=0.0, life=0.12,
            r=1, g=0.9, b=0.7, intensity=14 }
  fx:burst{ x=x, y=0.1, z=z, count=1, kind="ring", size=radius*3.2, sizeEnd=radius*3.2, life=0.45,
            r=r, g=g*0.7, b=b*0.4, intensity=5 }
  fx:burst{ x=x, y=0.1, z=z, count=1, kind="glow", size=radius*2.6, sizeEnd=radius*2.6, life=0.3,
            r=r, g=g*0.7, b=b*0.5, intensity=4 }
  fx:burst{ x=x, y=y+height*0.6, z=z, count=6, spread=0.4, speed=2, kind="smoke",
            size=radius*0.9, sizeEnd=radius*2.4, life=1.2, r=0.2, g=0.18, b=0.18,
            intensity=1, turbStrength=2.5, up=0.5 }
end

-- ============================================================
--  統一 VFX API（コード自前 と Effekseer を両立させる窓口）
--  ゲームは vfx.play("name", x,y,z[,scale]) を呼ぶだけ。
--  既定は下のコードプリセット（エディタ不要＝Claude/コードのみで完結）。
--  将来 Effekseer 実体（.efkefc）が登録されれば、同じ名前でそちらを再生する。
--  エンジン(C++)側は vfx._efk[name] に再生関数を差し込むだけで上書きできる。
-- ============================================================
vfx = vfx or {}
vfx._code = {}   -- name -> function(x,y,z,scale)  （コード自前プリセット）
vfx._efk  = {}   -- name -> function(x,y,z,scale)  （Effekseer 実体。engine が hook）
function vfx.register(name, fn) vfx._code[name] = fn end
function vfx.play(name, x, y, z, scale)
  scale = scale or 1.0
  local e = vfx._efk[name]          -- Effekseer 実体があれば最優先
  if e then return e(x, y, z, scale) end
  local c = vfx._code[name]         -- 無ければコードプリセット
  if c then return c(x, y, z, scale) end
end
-- 既定コードプリセット（FX.* を名前で引けるように）
vfx.register("explosion", function(x,y,z,s) FX.explosion(x,y,z,s) end)
vfx.register("supernova", function(x,y,z,s) FX.supernova(x,y,z,s) end)
vfx.register("spark",     function(x,y,z,s) FX.spark(x,y,z, math.floor(8*(s or 1))) end)
vfx.register("hit",       function(x,y,z,s) FX.hit(0.6) end)

-- ============================================================
--  uifx: ゲーム内UI(UIRect持ちエンティティ)の定番演出ワンライナー集
--  対象 e は Entity でも エンティティID(ボタンイベントの e.source)でも可。
--  実体は scene:tweenUi の組み合わせ（エンジン改修なしの純 Lua）。
-- ============================================================
uifx = {}

-- ボタンを押した感（一瞬膨らんで戻る）。s=膨らみ倍率
function uifx.punch(e, s, dur)
  s = s or 1.15; dur = dur or 0.22
  scene:tweenUi(e, { scale=s,   duration=dur*0.35, easing="out" })
  scene:tweenUi(e, { scale=1.0, duration=dur*0.65, delay=dur*0.35, easing="back" })
end

-- 色フラッシュ（既定=白く光る。1超え=輝き。ダメージ赤は uifx.flash(e, 3, 0.3, 0.3)）
function uifx.flash(e, r, g, b, dur)
  r = r or 2.5; g = g or 2.5; b = b or 2.5; dur = dur or 0.3
  scene:tweenUi(e, { color={r,g,b}, duration=dur*0.25, easing="out" })
  scene:tweenUi(e, { color={1,1,1}, duration=dur*0.75, delay=dur*0.25, easing="out" })
end

-- 振動（ダメージ/エラー通知）。amp=px
function uifx.shake(e, amp, dur)
  scene:tweenUi(e, { shake=amp or 10, duration=dur or 0.4 })
end

-- 赤フラッシュ + 振動（被ダメの定番セット）
function uifx.hit(e, amp)
  uifx.flash(e, 3, 0.35, 0.35, 0.35)
  uifx.shake(e, amp or 8, 0.35)
end

-- ぽよんと登場（0 からバウンドで等倍へ）
function uifx.bounceIn(e, dur)
  dur = dur or 0.5
  scene:tweenUi(e, { scale=0.01, alpha=0, duration=0.01 })
  scene:tweenUi(e, { scale=1.0,  alpha=1, duration=dur, delay=0.02, easing="bounce" })
end

-- ぺしゃんこ→開く（フリップ風の注目演出。結果表示やカード公開に）
function uifx.flipIn(e, dur)
  dur = dur or 0.4
  scene:tweenUi(e, { scaleY=0.01, alpha=0, duration=0.01 })
  scene:tweenUi(e, { scaleY=1.0,  alpha=1, duration=dur, delay=0.02, easing="back" })
end

-- 縮んで消える（ポップアップを閉じる）
function uifx.popOut(e, dur)
  scene:tweenUi(e, { scale=0.01, alpha=0, duration=dur or 0.25, easing="in" })
end

-- フェードイン / アウト
function uifx.fadeIn(e, dur)  scene:tweenUi(e, { alpha=1, duration=dur or 0.3 }) end
function uifx.fadeOut(e, dur) scene:tweenUi(e, { alpha=0, duration=dur or 0.3 }) end

-- ステージャー（リスト項目の順次入場。間隔の相場は 0.05〜0.10 秒）。
-- list = Entity/ID の配列、fn は関数(e, delay) か uifx の関数名文字列。
-- 例: uifx.stagger({item1, item2, item3}, 0.07, uifx.slideInLeft)
--     uifx.stagger(items, 0.06, function(e, d) scene:tweenUi(e, {alpha=1, duration=0.3, delay=d}) end)
function uifx.stagger(list, step, fn, ...)
  step = step or 0.07
  for i, e in ipairs(list) do fn(e, (i - 1) * step, ...) end
end

-- 方向スライド入場（delay 対応 = stagger と組み合わせる）。dist=px
function uifx.slideInLeft(e, delay, dist, dur)
  dist = dist or 80; dur = dur or 0.35; delay = delay or 0
  scene:tweenUi(e, { alpha=0, duration=0.01, delay=delay })
  scene:tweenUi(e, { dx=-dist, duration=0.01, delay=delay })
  scene:tweenUi(e, { dx=dist, alpha=1, duration=dur, delay=delay + 0.02, easing="expo" })
end
function uifx.slideInRight(e, delay, dist, dur)
  dist = dist or 80; dur = dur or 0.35; delay = delay or 0
  scene:tweenUi(e, { alpha=0, duration=0.01, delay=delay })
  scene:tweenUi(e, { dx=dist, duration=0.01, delay=delay })
  scene:tweenUi(e, { dx=-dist, alpha=1, duration=dur, delay=delay + 0.02, easing="expo" })
end
function uifx.slideInUp(e, delay, dist, dur)   -- 下から上がってくる
  dist = dist or 60; dur = dur or 0.35; delay = delay or 0
  scene:tweenUi(e, { alpha=0, duration=0.01, delay=delay })
  scene:tweenUi(e, { dy=dist, duration=0.01, delay=delay })
  scene:tweenUi(e, { dy=-dist, alpha=1, duration=dur, delay=delay + 0.02, easing="expo" })
end
function uifx.popIn(e, delay, dur)             -- ぽんと出る（stagger 対応版 bounceIn）
  dur = dur or 0.35; delay = delay or 0
  scene:tweenUi(e, { scale=0.01, alpha=0, duration=0.01, delay=delay })
  scene:tweenUi(e, { scale=1.0,  alpha=1, duration=dur, delay=delay + 0.02, easing="back" })
end

-- 数字ロール（スコア/所持金のカウントアップ）。fmt 例: "%d" "%05d" "%.1f"
function uifx.countTo(e, to, dur, fmt)
  scene:tweenUi(e, { countTo=to, countFmt=fmt or "%d", duration=dur or 0.6, easing="expo" })
end

-- ゲージをなめらかに増減（fill は絶対目標値 0..1）
function uifx.fillTo(e, v, dur, easing)
  scene:tweenUi(e, { fill=v, duration=dur or 0.35, easing=easing or "out" })
end

-- ゴーストバー付きダメージ（front=本体バー ghost=背後の白/黄バー。格ゲー/アクションの定番。
-- 本体は即落ち、ゴーストが遅れて追従して「削られた量」を見せる）
function uifx.damageBar(front, ghost, v, ghostDelay)
  scene:tweenUi(front, { fill=v, duration=0.08, easing="out" })
  scene:tweenUi(ghost, { fill=v, duration=0.45, delay=ghostDelay or 0.35, easing="out" })
end

-- 注目のゆらぎ（通知バッジ等を左右にクイックに振る）
function uifx.wiggle(e, deg, dur)
  deg = deg or 8; dur = dur or 0.4
  scene:tweenUi(e, { rotate=-deg,  duration=dur*0.2, easing="out" })
  scene:tweenUi(e, { rotate=deg,   duration=dur*0.3, delay=dur*0.2, easing="inOut" })
  scene:tweenUi(e, { rotate=0,     duration=dur*0.5, delay=dur*0.5, easing="elastic" })
end

-- ハートビート（2 連パルス。クールダウン完了/低 HP 警告のワンショット）
function uifx.heartbeat(e, s, dur)
  s = s or 1.12; dur = dur or 0.5
  scene:tweenUi(e, { scale=s,   duration=dur*0.15, easing="out" })
  scene:tweenUi(e, { scale=1.0, duration=dur*0.15, delay=dur*0.15, easing="in" })
  scene:tweenUi(e, { scale=s,   duration=dur*0.2,  delay=dur*0.35, easing="out" })
  scene:tweenUi(e, { scale=1.0, duration=dur*0.45, delay=dur*0.55, easing="out" })
end
)LUA"
R"LUA(

-- ============================================================
--  Tween: 汎用プロパティ補間（Godot の tween_property 相当）
--  target[prop] を to まで duration 秒かけて動かすだけ。target は Lua テーブルでも
--  usertype（Light / Transform / self）でも可。数値と 3 要素（色/ベクトル）の両方を補間する。
--  「演出ごとの専用 API」を増やさずに、時間変化はこの 1 本で賄うのが方針。
--    Tween(target, prop, to, duration, { ease=, delay=, loop=, pingpong=, onComplete= }) -> id
--    stopTween(id) / Anim.clear()
--  時間はスケール済み dt で進む（time.setScale(0) で止まる）。Play 開始で全部クリア。
--  注: self.transform を直接 tween する場合は、対象エンティティが補間中に消えないこと。
-- ============================================================
Ease = {
  linear    = function(t) return t end,
  inQuad    = function(t) return t * t end,
  outQuad   = function(t) return 1 - (1 - t) * (1 - t) end,
  inOutQuad = function(t) if t < 0.5 then return 2*t*t else return 1 - ((-2*t + 2)^2) / 2 end end,
  inCubic   = function(t) return t * t * t end,
  outCubic  = function(t) return 1 - (1 - t)^3 end,
  inOutSine = function(t) return -(math.cos(math.pi * t) - 1) / 2 end,
  outBack   = function(t)
    local c1 = 1.70158
    return 1 + (c1 + 1) * (t - 1)^3 + c1 * (t - 1)^2
  end,
  outBounce = function(t)
    local n, d = 7.5625, 2.75
    if t < 1/d then return n*t*t
    elseif t < 2/d then t = t - 1.5/d;   return n*t*t + 0.75
    elseif t < 2.5/d then t = t - 2.25/d;  return n*t*t + 0.9375
    else t = t - 2.625/d; return n*t*t + 0.984375 end
  end,
}

Anim = { _list = {}, _next = 1 }

-- 値を {x,y,z} の3要素へ正規化する。数値/非対応なら nil（= スカラー補間へ）。
local function _triple(v)
  local tv = type(v)
  if tv == "table" then
    local x, y, z = v.x or v[1], v.y or v[2], v.z or v[3]
    if type(x) == "number" and type(y) == "number" and type(z) == "number" then
      return { x, y, z }
    end
  elseif tv == "userdata" then
    local ok, x = pcall(function() return v.x end)
    if ok and type(x) == "number" then return { x, v.y, v.z } end
  end
  return nil
end

local function _applyTween(tw, k)
  local f, t = tw.from, tw.to
  if tw.n == 1 then
    tw.target[tw.prop] = f[1] + (t[1] - f[1]) * k
  else
    local x = f[1] + (t[1] - f[1]) * k
    local y = f[2] + (t[2] - f[2]) * k
    local z = f[3] + (t[3] - f[3]) * k
    -- 元が usertype(Vec3) なら Vec3、テーブルなら配列/名前つき両対応のテーブルで返す
    if tw.mk then tw.target[tw.prop] = Vec3.new(x, y, z)
    else tw.target[tw.prop] = { x, y, z, x = x, y = y, z = z } end
  end
end

function Tween(target, prop, to, duration, opts)
  opts = opts or {}
  if target == nil or prop == nil then return nil end
  local cur = target[prop]
  local from, dest, n, mk
  local ct = _triple(cur)
  if ct then
    local tt = _triple(to)
    if not tt then local v = tonumber(to) or 0; tt = { v, v, v } end
    from, dest, n, mk = ct, tt, 3, (type(cur) == "userdata")
  else
    from, dest, n, mk = { tonumber(cur) or 0 }, { tonumber(to) or 0 }, 1, false
  end

  -- loop: true=無限 / 数値=総再生回数 / 省略=1回
  local loops = 0
  if opts.loop == true then loops = -1
  elseif type(opts.loop) == "number" then loops = math.max(0, math.floor(opts.loop) - 1) end

  local id = Anim._next
  Anim._next = id + 1
  Anim._list[id] = {
    target = target, prop = prop, from = from, to = dest, n = n, mk = mk,
    dur = math.max(duration or 0.3, 0.0001),
    t = -(opts.delay or 0),
    -- ★名前が Ease に無ければ黙って outQuad へ落ちる（tweenUi の easing とは別の語彙で、
    --   共通なのは "linear" だけ）。無言で違うカーブになるのが一番困るので警告を出す。
    ease = (function()
      local n = opts.ease or "outQuad"
      local f = Ease[n]
      if not f then
        logWarn("Tween: 未知の ease 名 '" .. tostring(n) .. "' です。outQuad を使います。"
             .. "使えるのは linear/inQuad/outQuad/inOutQuad/inCubic/outCubic/inOutSine/outBack/outBounce"
             .. "（scene:tweenUi の easing とは別の語彙です）")
        f = Ease.outQuad
      end
      return f
    end)(),
    loops = loops, pingpong = (opts.pingpong == true),
    onComplete = opts.onComplete, _back = false,
  }
  return id
end

function stopTween(id) if id ~= nil then Anim._list[id] = nil end end
function Anim.clear() Anim._list, Anim._next = {}, 1 end

-- ============================================================
--  Flicker: Quake 由来の lightstyle 文字列で明滅させる
--  1 文字 = 1/10 秒（hz で変更可）。'a'=消灯 / 'm'=通常(1.0) / 'z'≒2.08 倍。
--  ロウソク・蛍光灯・故障灯・雷が、この文字列 1 本で全部書ける（実装コスト最小・表現力最大）。
--    Flicker(light, "candle")            プリセット
--    Flicker(light, "mmnmmommonqnmmo")   生の lightstyle
--    stopFlicker(light)                  元の明るさへ戻す
-- ============================================================
LIGHT_STYLES = {
  normal      = "m",
  candle      = "mmmaaaammmaaammmabcdefaaaammmmabcdefmmmaaaa",
  fluorescent = "mmamammmmammamamaaamammma",
  broken      = "mmnmmommommnonmmonqnmmo",
  pulse       = "abcdefghijklmnopqrstuvwxyzyxwvutsrqponmlkjihgfedcba",
  storm       = "maaaaaaaaaaaaaaazzaaaaaaaaaammaaaaaaaaaaazzzaaaaaa",
  strobe      = "mamamamamama",
  slowStrobe  = "aaaaaaaazzzzzzzz",
  gentle      = "jklmnopqrstuvwxyzyxwvutsrqponmlkj",
}

Flick = { _list = {} }

function Flicker(light, style, hz)
  if not (light and light.isValid and light:isValid()) then return nil end
  local s = LIGHT_STYLES[style or "candle"] or style
  if type(s) ~= "string" or #s == 0 then s = LIGHT_STYLES.candle end
  local key = light.id
  local prev = Flick._list[key]
  Flick._list[key] = {
    light = light, style = s, hz = hz or 10,
    base = prev and prev.base or light.intensity, t = 0,
  }
  return light
end

function stopFlicker(light)
  if not light then return end
  local fl = Flick._list[light.id]
  if not fl then return end
  Flick._list[light.id] = nil
  fl.light.intensity = fl.base
end

-- __time_tick / __time_reset からぶら下がる駆動部（C++ 側の更新フックはそのまま）
function __anim_reset()
  Anim._list, Anim._next = {}, 1
  Flick._list = {}
  Lighting._hour = nil
end

function __anim_tick(dt)
  local dead
  for id, tw in pairs(Anim._list) do
    tw.t = tw.t + dt
    if tw.t >= 0 then
      local k, fin = tw.t / tw.dur, false
      if k >= 1 then k, fin = 1, true end
      local ok, err = pcall(_applyTween, tw, tw.ease(k))
      if not ok then
        logWarn("Tween エラー (" .. tostring(tw.prop) .. "): " .. tostring(err))
        dead = dead or {}; dead[#dead + 1] = id
      elseif fin then
        if tw.pingpong and not tw._back then
          tw._back = true
          tw.from, tw.to = tw.to, tw.from
          tw.t = 0
        elseif tw.loops ~= 0 then
          tw.loops = tw.loops - 1        -- -1 は減っても 0 にならない = 無限ループ
          if tw._back then tw._back = false; tw.from, tw.to = tw.to, tw.from end
          tw.t = 0
        else
          dead = dead or {}; dead[#dead + 1] = id
          if tw.onComplete then
            local ok2, err2 = pcall(tw.onComplete)
            if not ok2 then logWarn("Tween onComplete エラー: " .. tostring(err2)) end
          end
        end
      end
    end
  end
  if dead then for _, id in ipairs(dead) do Anim._list[id] = nil end end

  for _, fl in pairs(Flick._list) do
    fl.t = fl.t + dt
    local i = (math.floor(fl.t * fl.hz) % #fl.style) + 1
    local c = string.byte(fl.style, i) - 97      -- 'a' = 0
    if c < 0 then c = 0 end
    fl.light.intensity = fl.base * (c / 12.0)    -- 'm'(=12) で等倍
  end
end
)LUA"
R"LUA(

-- ============================================================
--  Lighting: 時間帯と定番のライティング演出
--  新しいシーン設定は増やさず、既存の DirectionalLight(太陽) と post を叩くだけ。
-- ============================================================
Lighting = {}
Lighting.dayColor       = { 1.00, 0.97, 0.92 }
Lighting.duskColor      = { 1.00, 0.46, 0.18 }
Lighting.nightColor     = { 0.40, 0.52, 0.85 }
Lighting.dayIntensity   = 3.0
Lighting.nightIntensity = 0.35
Lighting.dayAmbient     = 0.30
Lighting.nightAmbient   = 0.05
Lighting.duskAmbient    = 0.12   -- 地平線での環境光。昼側/夜側どちらから来てもこの値＝継ぎ目が出ない

-- hour(0..24) → 太陽の向き / 色 / 強度 / 環境光。上の定数を書き換えれば作風ごと変わる。
-- 日の出/日の入り（6時/18時）をまたぐ瞬間に絵が飛ばないよう、地平線で強度 0・環境光
-- duskAmbient に揃えてある（昼夜の切替はここで連続になる）。
-- 戻り: dx, dy, dz, r, g, b, intensity, ambient
function Lighting.sample(hour)
  local h = (hour or 12) % 24
  local a = (h - 6) / 12 * math.pi          -- 6時=東の地平線 / 12時=天頂 / 18時=西の地平線
  local sx, sy, sz = -math.cos(a), math.sin(a), 0.35
  local night = (sy <= 0)
  if night then sx, sy, sz = -sx, -sy, -sz end   -- 夜は月（太陽の反対側）を光源にする
  local len = math.sqrt(sx*sx + sy*sy + sz*sz)
  local t = clamp((sy / len) / 0.35, 0, 1)       -- 地平線=0 → 20度ほど昇れば 1
  t = t * t * (3 - 2 * t)                        -- smoothstep（薄明の立ち上がりを滑らかに）
  local lo = night and Lighting.nightColor or Lighting.duskColor
  local hi = night and Lighting.nightColor or Lighting.dayColor
  local imax = night and Lighting.nightIntensity or Lighting.dayIntensity
  local amb1 = night and Lighting.nightAmbient or Lighting.dayAmbient
  return -sx/len, -sy/len, -sz/len,
         lerp(lo[1], hi[1], t), lerp(lo[2], hi[2], t), lerp(lo[3], hi[3], t),
         imax * t,
         lerp(Lighting.duskAmbient, amb1, t)
end

function Lighting.sun() return scene:sun() end
function Lighting.timeOfDay() return Lighting._hour or 12 end

-- 時刻を即反映（太陽が無いシーンでは時刻だけ覚えて何もしない）
function Lighting.setTimeOfDay(hour)
  Lighting._hour = (hour or 12) % 24
  local sun = scene:sun()
  if not sun then return nil end
  local dx, dy, dz, r, g, b, i, amb = Lighting.sample(Lighting._hour)
  sun:setDirection(dx, dy, dz)
  sun:setColor(r, g, b)
  sun.intensity = i
  sun.ambient   = amb
  return sun
end

-- 「時刻」を Tween の対象にするためのプロキシ（__newindex で setTimeOfDay を呼ぶ）。
-- これで時間帯の変化も汎用 Tween 1 本で済む＝専用の補間器を足さない。
Lighting._tod = setmetatable({}, {
  __index    = function(_, k) if k == "hour" then return Lighting.timeOfDay() end end,
  __newindex = function(_, k, v) if k == "hour" then Lighting.setTimeOfDay(v) end end,
})

-- hour まで duration 秒かけて時間を進める（既定は最短方向。opts.forward=true で必ず前進）
function Lighting.tweenTimeOfDay(hour, duration, opts)
  opts = opts or {}
  local from = Lighting.timeOfDay()
  local d = ((hour or 12) - from) % 24
  if d > 12 and not opts.forward then d = d - 24 end
  return Tween(Lighting._tod, "hour", from + d, duration or 3.0,
               { ease = opts.ease or "inOutQuad", delay = opts.delay,
                 onComplete = opts.onComplete })
end

-- 雷の閃光: 太陽を一瞬だけ白く強くして戻す（既定は 2 連フラッシュ）
-- opts: { power=6, color={r,g,b}, times=2, gap=0.09, dur=0.06 }
function Lighting.lightningFlash(opts)
  opts = opts or {}
  local sun = scene:sun()
  if not sun then return end
  local bc = sun.color
  local bi, br, bg, bb, ba = sun.intensity, bc.x, bc.y, bc.z, sun.ambient
  local col   = opts.color or { 0.85, 0.90, 1.00 }
  local power = opts.power or 6
  local times = opts.times or 2
  local gap   = opts.gap or 0.09
  local dur   = opts.dur or 0.06
  local function restore()
    local s = scene:sun()
    if not s then return end
    s.intensity = bi; s:setColor(br, bg, bb); s.ambient = ba
  end
  for k = 0, times - 1 do
    local at = k * (dur + gap)
    time.after(at, function()
      local s = scene:sun()
      if not s then return end
      s.intensity = bi * power
      s:setColor(col[1], col[2], col[3])
      s.ambient = ba + 0.25
    end)
    time.after(at + dur, restore)
  end
end

-- 画面の暗転 / 復帰（露出を落とすだけ。ライトを全部触らないので確実＆安い）
function Lighting.fadeToBlack(sec, onDone)
  post.set("exposureOn", true)
  return Tween(Post, "exposure", 0.0, sec or 1.0, { ease = "inQuad", onComplete = onDone })
end
function Lighting.fadeFromBlack(sec, onDone)
  post.set("exposureOn", true)
  post.set("exposure", 0.0)
  return Tween(Post, "exposure", 1.0, sec or 1.0, { ease = "outQuad", onComplete = onDone })
end

-- ライトを min..max で往復させる（呼吸・鼓動・魔法陣）。hz = 往復の回数/秒
function Lighting.pulse(light, hz, min, max)
  if not (light and light.isValid and light:isValid()) then return nil end
  min = min or 0.4
  max = max or ((light.intensity > 0) and light.intensity or 2.0)
  light.intensity = min
  return Tween(light, "intensity", max, 0.5 / (hz or 1.0),
               { ease = "inOutSine", loop = true, pingpong = true })
end

-- 色 / 明るさをなめらかに変える（状態表現のワンライナー）
function Lighting.tweenColor(light, r, g, b, dur, opts)
  if not light then return nil end
  opts = opts or {}
  return Tween(light, "color", { r, g, b }, dur or 0.5,
               { ease = opts.ease or "outQuad", onComplete = opts.onComplete })
end
function Lighting.tweenIntensity(light, v, dur, opts)
  if not light then return nil end
  opts = opts or {}
  return Tween(light, "intensity", v, dur or 0.5,
               { ease = opts.ease or "outQuad", onComplete = opts.onComplete })
end

-- post / ssao の糖衣。Tween の対象にできる（Post.bloom = 0.8 のようにも書ける）
Post = setmetatable({}, {
  __index    = function(_, k) return post.get(k) end,
  __newindex = function(_, k, v) post.set(k, v) end,
})
Ssao = setmetatable({}, {
  __index    = function(_, k) return ssao.get(k) end,
  __newindex = function(_, k, v) ssao.set(k, v) end,
})

-- 名前 / Entity / self から Light プロキシを引く近道。無ければ nil。
function findLight(x)
  if x == nil then return nil end
  local e = x
  if type(x) == "string" then e = scene:findEntity(x)
  elseif type(x) == "table" then e = scene:findEntity(x.name or "") end
  if not (e and e.isValid and e:isValid()) then return nil end
  return e:light()
end
)LUA";

    auto r = m_lua->safe_script(kPrelude, sol::script_pass_on_error, "=prelude");
    if (!r.valid())
    {
        sol::error err = r;
        Logger::Error("ScriptEngine の初期化スクリプト（prelude）でエラー: {}", err.what());
    }
    // prelude が local に取り込んだので、グローバルからは消す（スクリプトから ReportAsyncError を叩かせない）
    (*m_lua)["__script_error"]  = sol::lua_nil;
    (*m_lua)["__co_traceback"]  = sol::lua_nil;
}

void ScriptEngine::SetScreenSize(int w, int h)
{
    if (!m_lua) return;
    (*m_lua)["SCREEN_W"] = w;
    (*m_lua)["SCREEN_H"] = h;
}

std::string ScriptEngine::ResolveAssetPath(const std::string& path) const
{
    if (path.empty()) return path;
    // 絶対パス判定: "C:/..." / "C:\..." / "/..." はそのまま
    const bool hasDrive = path.size() >= 2 && path[1] == ':';
    if (hasDrive || path[0] == '/' || path[0] == 0x5C) return path;
    if (m_assetsDir.empty()) return path;
    std::string base = m_assetsDir;
    if (base.back() != '/' && base.back() != 0x5C) base.push_back('/');
    return base + path;
}

bool ShouldLog(LogThrottle& t, const std::string& key, double sec)
{
    const auto now = std::chrono::steady_clock::now();
    if (key == t.key && std::chrono::duration<double>(now - t.at).count() < sec)
    {
        ++t.suppressed;
        return false;
    }
    t.pendingSuppressed = t.suppressed;
    t.suppressed = 0;
    t.key = key;
    t.at  = now;
    return true;
}

std::string ThrottleSuffix(LogThrottle& t)
{
    if (t.pendingSuppressed <= 0) return {};
    const std::string s = "（同じエラーを " + std::to_string(t.pendingSuppressed) + " 回省略）";
    t.pendingSuppressed = 0;
    return s;
}

void ScriptEngine::LoadScript(const std::string& filePath)
{
    // VFS 経由で読む（ゲームモード: pak 復号。エディタ/disk: ルーズファイル）。
    auto b = vfs::ReadAssetAbs(filePath);
    m_globalScriptPath = filePath;   // 実行時間の上限で止めたときにファイル名を出すため
    scriptbudget::Guard budget(m_lua->lua_state(), &m_globalScriptPath, "load");
    std::string diskText;
    const bool  fromDisk = b.empty() && ReadWholeFile(filePath, diskText);
    if (b.empty() && !fromDisk)
    {
        // 読めない。★safe_script_file に任せると絶対パス（= ユーザー名）がエラー文に出るので、相対のチャンク名で自前の文にする
        const std::string chunk = GameScriptChunkName(filePath);   // "@scripts/game.lua"
        m_lastError = "ファイルを読めない: " + (chunk.empty() ? chunk : chunk.substr(1));
        m_globalError = m_lastError;
        Logger::Error("Luaエラー（スクリプト読み込み）: {}", m_lastError);
        return;
    }
    MeasureLuaCompile(m_lua->lua_state(), fromDisk ? diskText.data() : reinterpret_cast<const char*>(b.data()),
                      fromDisk ? diskText.size() : b.size(), GameScriptChunkName(filePath));
    auto scriptLoadTimer = std::make_unique<loadprof::ScopedTrackedTimer>(loadprof::Slot::LuaScriptLoad);
    auto result = m_lua->safe_script(fromDisk ? diskText : std::string(b.begin(), b.end()), sol::script_pass_on_error,
                                     GameScriptChunkName(filePath));
    scriptLoadTimer.reset();
    if (!result.valid())
    {
        sol::error err = result;
        m_lastError = luasandbox::DescribeError(err.what());
        m_globalError = m_lastError;
        Logger::Error("Luaエラー（スクリプト読み込み）: {}", m_lastError);
    }
    else
    {
        m_lastError.clear();
        m_globalError.clear();
        Logger::Info("Lua script loaded: {}", filePath);
    }
}

void ScriptEngine::LoadScriptFromString(const std::string& code, const std::string& chunkName)
{
    scriptbudget::Guard budget(m_lua->lua_state(), &m_globalScriptPath, "load");
    // chunkName は Lua の規約どおり（"@file" = ファイル名 / "=name" = そのまま）。空なら "=string"。
    auto result = m_lua->safe_script(code, sol::script_pass_on_error, chunkName.empty() ? std::string("=string") : chunkName);
    if (!result.valid())
    {
        sol::error err = result;
        m_lastError = luasandbox::DescribeError(err.what());
        Logger::Error("Luaエラー（文字列スクリプト読み込み）: {}", m_lastError);
    }
    else
    {
        m_lastError.clear();
    }
}

void ScriptEngine::CallOnStart()
{
    sol::protected_function fn = (*m_lua)["OnStart"];
    if (fn.valid())
    {
        OwnerScope noOwner(m_currentOwner, entt::null);   // game.lua は所有者なし（購読・タイマー・タスクは Play 停止まで残る）
        scriptbudget::Guard budget(m_lua->lua_state(), &m_globalScriptPath, "OnStart");
        auto result = fn();
        if (!result.valid())
        {
            sol::error err = result;
            m_lastError = luasandbox::DescribeError(err.what());
            m_globalError = m_lastError;
            Logger::Error("Luaエラー（OnStart）: {}", m_lastError);
        }
        else
        {
            m_lastError.clear();
        }
    }
}

bool ScriptEngine::CallGlobalFunction(const std::string& fn, const std::vector<EngineEvent::Value>& args, std::string& err)
{
    if (!m_lua) { err = "Lua が初期化されていない"; return false; }
    sol::state& lua = *m_lua;
    // "A.b.c" は入れ子のテーブルをたどる
    std::vector<std::string> parts;
    for (std::size_t b = 0; b <= fn.size();)
    {
        const std::size_t e = fn.find('.', b);
        parts.push_back(fn.substr(b, e == std::string::npos ? std::string::npos : e - b));
        if (e == std::string::npos) break;
        b = e + 1;
    }
    if (parts.empty() || parts.back().empty()) { err = "関数名が空"; return false; }
    sol::table cur = lua.globals();
    for (std::size_t i = 0; i + 1 < parts.size(); ++i)
    {
        sol::object o = cur[parts[i]];
        if (!o.is<sol::table>()) { err = "グローバルの \"" + parts[i] + "\" がテーブルではない(" + fn + ")"; return false; }
        cur = o.as<sol::table>();
    }
    sol::protected_function f = cur[parts.back()];
    if (!f.valid()) { err = "Lua の関数 \"" + fn + "\" が無い"; return false; }
    std::vector<sol::object> luaArgs;
    for (const EngineEvent::Value& v : args)
    {
        if (const double* d = std::get_if<double>(&v)) luaArgs.push_back(sol::make_object(lua, *d));
        else if (const bool* b = std::get_if<bool>(&v)) luaArgs.push_back(sol::make_object(lua, *b));
        else if (const std::string* s = std::get_if<std::string>(&v)) luaArgs.push_back(sol::make_object(lua, *s));
    }
    const std::string budgetLabel = "Sequence: " + fn;
    OwnerScope noOwner(m_currentOwner, entt::null);   // グローバル関数は所有者なし
    scriptbudget::Guard budget(lua.lua_state(), &budgetLabel, "sequence");
    sol::protected_function_result r = f(sol::as_args(luaArgs));
    if (!r.valid())
    {
        sol::error e = r;
        err = e.what();
        Logger::Error("Luaエラー（Sequence イベント {}）: {}", fn, err);
        return false;
    }
    return true;
}

void ScriptEngine::CallOnUpdate(f32 dt)
{
    // time API を進める(Play ループで毎フレーム1回、UpdateAttachedScripts より先に呼ばれる)。
    // 以降スクリプトへ渡る dt は全てスケール済み(m_timeDt)になる。
    scriptprofile::NextFrame();   // スクリプト別の処理時間（E-08）。1 フレームの合計を平均へ畳む
    m_timeUnscaledDt = dt;
    m_timeDt         = dt * m_timeScale;
    m_timeUnscaled  += dt;
    m_timeElapsed   += m_timeDt;
    ++m_timeFrame;
    { sol::table tm = (*m_lua)["time"]; if (tm.valid()) tm["scale"] = m_clockTimeScale; }   // D5: time.scale（読み取り）
    {
        sol::protected_function tick = (*m_lua)["__time_tick"];
        if (tick.valid())
        {
            bool tripped = false;
            {
                // 所有者の復元は prelude の __owner_swap（Lua 側）だけに頼らない。
                // 予算超過のフックエラーはコルーチンの途中で抜けるので、Lua 側の復元が走らず所有者が漏れる。
                OwnerScope noOwner(m_currentOwner, entt::null);
                const std::string tickLabel = "time / task（wait・time.after）";
                scriptbudget::Guard budget(m_lua->lua_state(), &tickLabel, "timer");
                auto r = tick(m_timeDt);
                if (!r.valid())
                {
                    sol::error err = r;
                    Logger::Error("Luaエラー（time timer）: {}", err.what());
                }
                tripped = budget.Tripped();
            }
            if (tripped)
            {
                m_currentOwner = entt::null;   // 中断された Lua が所有者を差し替えたまま抜けた分を確実に戻す
                // 戻らないタスク / タイマーが毎フレーム期限まで居座らないよう、全部捨てる
                m_lastError = "スクリプトが長時間戻らないため止めました: time / task（実行中のタスクとタイマーを全て止めました）";
                Logger::Error("{}", m_lastError);
                m_lua->safe_script("task._list = {}; time._timers = {}", sol::script_pass_on_error);
            }
        }
    }

    ScriptVfxApi::Tick(*this, dt);   // fx:spawn の当たりと片づけ（絵と同じく time.setScale は掛けない）

    PollActionInput();   // マウスボタンの前フレーム値と、最後に使ったデバイスの変化の通知（OnInputDeviceChanged）

    sol::protected_function fn = (*m_lua)["OnUpdate"];
    if (fn.valid())
    {
        OwnerScope noOwner(m_currentOwner, entt::null);   // game.lua は所有者なし
        scriptbudget::Guard budget(m_lua->lua_state(), &m_globalScriptPath, "OnUpdate");
        auto result = fn(m_timeDt);
        if (!result.valid())
        {
            sol::error err = result;
            m_lastError = luasandbox::DescribeError(err.what());
            m_globalError = m_lastError;   // game.lua 由来のエラー（m_lastError は別のコンポーネントのエラーで上書きされるので別に持つ）
            if (vfs::InGameMode())
            {
                // 配布ゲームでは止めない（一時的なエラーで画面が固まるより、動き続けるほうがよい）。
                // 代わりに同じ文言のログは 1 秒に 1 回まで。
                if (ShouldLog(m_globalUpdateLog, m_lastError, 1.0))
                    Logger::Error("Luaエラー（OnUpdate）: {}{}", m_lastError, ThrottleSuffix(m_globalUpdateLog));
            }
            else
            {
                Logger::Error("Luaエラー（OnUpdate）: {}", m_lastError);
                // 毎フレーム同じエラーを吐き続けない（60 回/秒でログが埋まる）。1 回出したらこの OnUpdate だけ止める。
                // エディタ / Play 中のみ。game.lua を保存し直す（Shutdown→Initialize→再読込）と OnUpdate が定義し直されて再開する（E-10）。
                // 予算超過（Tripped）のときも同じ（毎フレーム期限いっぱいまで固まらない）。
                (*m_lua)["OnUpdate"] = sol::lua_nil;
                m_globalUpdateStopped = true;
                Logger::Warn("game.lua の OnUpdate をエラーのため止めました（game.lua を保存すると再開します）");
            }
        }
        else
        {
            // ★成功したら消す。これが無いと一度でもエラーを出した後は
            //   スクリプトを直してホットリロードしてもツールバーの「⚠ Lua Error」が
            //   点きっぱなしになり、**本当に壊れているのか分からなくなる**
            //   （＝以後この警告を誰も信用しなくなる）。
            m_lastError.clear();
            m_globalError.clear();   // 配布ゲームで止めずに続けたあと、直って（または一時的だったので）成功したら消す
        }
    }
}

void ScriptEngine::AttachScriptToEntity(entt::entity e, const std::string& scriptPath)
{
    auto& reg = m_scene->GetRegistry();
    if (!reg.valid(e)) return;
    // 低10: スクリプトのパスは assets の中の相対パスだけ（絶対パス・.. ・ドライブ指定は断る）
    std::string normScriptPath;
    if (const auto pe = scriptPath.empty() ? AssetRelPathError::None : ValidateAssetRelPath(scriptPath, &normScriptPath, false);
        pe != AssetRelPathError::None)
    {
        const std::string msg = "スクリプトのパスは assets の中の相対パスで指定する（" + std::string(AssetRelPathErrorText(pe)) + "）: " + scriptPath;
        m_lastError = msg;
        Logger::Error("Luaエラー（AttachScriptToEntity）: {}", msg);
        return;
    }

    LuaScript* existing = reg.try_get<LuaScript>(e);
    if (existing)
    {
        CallOnDestroy(e);                          // 差し替え前のスクリプトの OnDestroy(self)
        if (!reg.valid(e)) return;                 // OnDestroy の中でエンティティが消されていたら
        ReleaseOwned(e);                           // 差し替え前のスクリプトの購読・タイマー・タスクを解除
        existing = reg.try_get<LuaScript>(e);
        if (!existing) return;
        existing->scriptPath = scriptPath;
        existing->enabled    = true;
        existing->env.reset();
        existing->self.reset();
        existing->started    = false;
        existing->loadError  = false;
        existing->errorMessage.clear();
    }
    else
    {
        LuaScript ls;
        ls.scriptPath = scriptPath;
        reg.emplace<LuaScript>(e, std::move(ls));
    }
    Logger::Info("LuaScript attached: entity={} path={}",
                 static_cast<u32>(e), scriptPath);
}

void ScriptEngine::DetachScriptFromEntity(entt::entity e)
{
    auto& reg = m_scene->GetRegistry();
    if (!reg.valid(e) || !reg.all_of<LuaScript>(e)) return;
    reg.remove<LuaScript>(e);
    Logger::Info("LuaScript detached: entity={}", static_cast<u32>(e));
}

const std::vector<ScriptPropDef>& ScriptEngine::GetPropertySchema(const std::string& scriptPath)
{
    auto it = m_propSchemaCache.find(scriptPath);
    if (it != m_propSchemaCache.end()) return it->second;

    std::vector<ScriptPropDef> defs;
    ParsePropertySchema(scriptPath, defs);
    auto res = m_propSchemaCache.emplace(scriptPath, std::move(defs));
    return res.first->second;
}

void ScriptEngine::InvalidatePropertySchema(const std::string& scriptPath)
{
    m_propSchemaCache.erase(scriptPath);
}

void ScriptEngine::ParsePropertySchema(const std::string& scriptPath,
                                       std::vector<ScriptPropDef>& out)
{
    out.clear();
    if (!m_lua || scriptPath.empty()) return;

    namespace fs = std::filesystem;
    fs::path abs = fs::path(m_assetsDir) / scriptPath;

    // VFS 経由でスクリプトを読む。空ならディスクにフォールバック。
    auto vfsCode = vfs::ReadAsset(scriptPath);
    std::string code;
    if (!vfsCode.empty())
    {
        code.assign(vfsCode.begin(), vfsCode.end());
    }
    else
    {
        std::ifstream ifs(abs.string(), std::ios::binary);
        if (!ifs) return;
        std::stringstream ss; ss << ifs.rdbuf();
        code = ss.str();
    }

    // "properties" を含まないスクリプト（旧来のコントローラ等）は実行しない＝副作用ゼロ。
    if (code.find("properties") == std::string::npos) return;

    // 独立した環境で実行し properties テーブルだけ読む。エンジン API(scene/fx/net 等)は
    // 意図的に見せない: この解析はエディタ中(Play 外)にも走るため、トップレベルで
    // エンジン API を呼ぶスクリプトを本物のグローバルへフォールバックさせると、
    // 未初期化サブシステム経由のネイティブクラッシュを踏み得る。純関数ライブラリと
    // スカラー定数(KEY_* 等)だけを写した砂箱で実行し、それ以外の呼び出しは
    // Lua エラー → 下の警告ログに落とす。
    sol::environment env(*m_lua, sol::create);
    {
        static const char* kSafeLibs[] = { "math", "string", "table", "pairs", "ipairs",
                                           "tostring", "tonumber", "type", "select", "next",
                                           "unpack", "rawget", "rawset", "setmetatable",
                                           "getmetatable", "error", "pcall" };
        sol::table g = m_lua->globals();
        for (const char* k : kSafeLibs)
        {
            sol::object o = g[k];
            if (o.valid()) env[k] = o;
        }
        // 数値/文字列/bool のグローバル定数(KEY_A 等)はそのまま見せる
        for (auto& [key, value] : g)
        {
            const sol::type t = value.get_type();
            if (t == sol::type::number || t == sol::type::string || t == sol::type::boolean)
                env[key] = value;
        }
        env["print"] = [](sol::variadic_args va) {
            std::string line;
            for (auto v : va)
            {
                if (!line.empty()) line += "\t";
                line += v.get<sol::object>().is<std::string>()
                        ? v.get<std::string>() : std::string("(non-string)");
            }
            Logger::Info("[lua properties] {}", line);
        };
    }
    scriptbudget::Guard budget(m_lua->lua_state(), &scriptPath, "load");   // トップレベルが戻らなくてもエディタが固まらない
    auto r = m_lua->safe_script(code, env, sol::script_pass_on_error, "@" + scriptPath);
    if (!r.valid())
    {
        sol::error err = r;
        Logger::Warn("スクリプトの properties 解析に失敗（{}）: {}", scriptPath, err.what());
        return;
    }

    sol::object propsObj = env["properties"];
    if (!propsObj.is<sol::table>()) return;
    sol::table props = propsObj.as<sol::table>();

    auto getStr = [](sol::table& t, const char* key, const std::string& dflt) -> std::string {
        sol::object o = t[key];
        return o.is<std::string>() ? o.as<std::string>() : dflt;
    };
    auto typeFromStr = [](const std::string& s) -> ScriptPropType {
        if (s == "int")    return ScriptPropType::Int;
        if (s == "bool")   return ScriptPropType::Bool;
        if (s == "string") return ScriptPropType::String;
        if (s == "vec3")   return ScriptPropType::Vec3;
        if (s == "color")  return ScriptPropType::Color;
        if (s == "entity") return ScriptPropType::Entity;
        return ScriptPropType::Float;
    };
    auto readVec = [](const sol::object& o, DirectX::XMFLOAT3 dflt) -> DirectX::XMFLOAT3 {
        if (o.is<sol::table>())
        {
            sol::table a = o.as<sol::table>();
            return { a.get_or(1, dflt.x), a.get_or(2, dflt.y), a.get_or(3, dflt.z) };
        }
        return dflt;
    };

    for (std::size_t i = 1; ; ++i)
    {
        sol::object item = props[i];
        if (!item.valid()) break;
        if (!item.is<sol::table>()) continue;
        sol::table t = item.as<sol::table>();

        ScriptPropDef d;
        d.name = getStr(t, "name", std::string{});
        if (d.name.empty()) continue;
        d.type  = typeFromStr(getStr(t, "type", "float"));
        d.label = getStr(t, "label", d.name);
        d.def.name = d.name;
        d.def.type = d.type;

        sol::object dv = t["default"];
        switch (d.type)
        {
        case ScriptPropType::Float:
        case ScriptPropType::Int:
            d.def.num = dv.is<double>() ? dv.as<double>() : 0.0; break;
        case ScriptPropType::Bool:
            d.def.b = dv.is<bool>() ? dv.as<bool>() : false; break;
        case ScriptPropType::String:
            d.def.str = dv.is<std::string>() ? dv.as<std::string>() : std::string{}; break;
        case ScriptPropType::Vec3:
            d.def.vec = readVec(dv, {0.0f, 0.0f, 0.0f}); break;
        case ScriptPropType::Color:
            d.def.vec = readVec(dv, {1.0f, 1.0f, 1.0f}); break;
        case ScriptPropType::Entity:
            d.def.str = dv.is<std::string>() ? dv.as<std::string>() : std::string{}; break;
        }

        sol::object mn = t["min"], mx = t["max"];
        if (mn.is<double>() && mx.is<double>())
        {
            d.hasRange = true;
            d.minVal = static_cast<float>(mn.as<double>());
            d.maxVal = static_cast<float>(mx.as<double>());
        }

        out.push_back(std::move(d));
    }
}

void ScriptEngine::ReloadScript(entt::entity e)
{
    auto& reg = m_scene->GetRegistry();
    if (!reg.valid(e) || !reg.all_of<LuaScript>(e)) return;
    // 旧 self の OnDestroy を呼び、旧 env が張った購読・タイマー・タスクを解除する（二重にならないように）
    CallOnDestroy(e);
    if (!reg.valid(e) || !reg.all_of<LuaScript>(e)) return;   // OnDestroy の中で消された
    ReleaseOwned(e);
    auto& ls = reg.get<LuaScript>(e);
    ls.env.reset();
    ls.self.reset();
    ls.started   = false;
    ls.loadError = false;
    ls.errorMessage.clear();
    m_reloadErrors.erase(ls.scriptPath);       // 作り直しなら旧版も捨てるので preserve の失敗は解消
    InvalidatePropertySchema(ls.scriptPath);   // ファイルが書き換わった可能性 → 再解析
    // 旧 self が握っていた UDP ソケットを今すぐ手放させる（作り直しの OnStart で同じ port を bind し直せるように）
    if (m_lua) m_lua->collect_garbage();
    Logger::Info("LuaScript reload queued: entity={}", static_cast<u32>(e));
    // 実際の再構築は UpdateAttachedScripts のループで行う
}

int ScriptEngine::ReloadChangedScripts()
{
    if (!m_scene || !m_lua) return 0;
    namespace fs = std::filesystem;
    auto& reg  = m_scene->GetRegistry();
    auto  view = reg.view<LuaScript>();

    // 1) 使用中の scriptPath ごとに 1 回だけ mtime を見る（同じ .lua を複数エンティティが使う）。
    std::unordered_map<std::string, bool> changed;   // scriptPath → 書き換わったか
    for (auto e : view)
    {
        const auto& ls = view.get<LuaScript>(e);
        if (ls.scriptPath.empty() || changed.count(ls.scriptPath)) continue;

        // pak 運用（封印ランタイム）・編集中の一時的な消失・0 バイト（保存の途中）は「読めない」= 旧版のまま見送る。
        // 変わったのを見たら、次のポーリングでも mtime とサイズが同じ（書き終わった）ときだけ適用する。
        changed.emplace(ls.scriptPath, PollFileChange(m_scriptMtimes, m_scriptPending, ls.scriptPath, ls.scriptPath));
    }
    // 1.5) require したモジュールが書き換わっていたら、キャッシュを捨て、それを使うコンポーネントも書き換わった扱いにする（E-06）
    CollectChangedModules(changed);

    // 2) 書き換わった .lua を使うエンティティを作り直す。
    //    ReloadScript が loadError を落とすので、エラーで死んでいたスクリプトも保存だけで復活する。
    //    ★view を回しながら ReloadScript を呼ばない（OnDestroy が scene:remove / spawn すると反復が壊れる）。
    //    対象を先に写し、回すたびに生きているか引き直す。OnDestroy を 1 つの時間予算にまとめる。
    std::vector<entt::entity> targets;
    for (auto e : view)
    {
        const auto& ls = view.get<LuaScript>(e);
        auto it = changed.find(ls.scriptPath);
        if (it == changed.end() || !it->second) continue;
        targets.push_back(e);
    }
    int n = 0;
    // hotReload = "preserve": self を残して関数だけ差し替える。できない状態のものは従来どおり作り直しへ回す。
    // ★ReloadScriptPreserving は自前の Guard（トップレベル "load" / "OnReload"）で処理時間を数えるので、
    //   外側の OnDestroy の Guard の中では呼ばない（入れ子だと全部 OnDestroy に計上されてしまう）。
    if (GetHotReloadMode() == HotReloadMode::Preserve)
    {
        std::vector<entt::entity> rest;
        for (auto e : targets)
        {
            if (!reg.valid(e) || !reg.all_of<LuaScript>(e)) continue;
            if (ReloadScriptPreserving(e)) ++n;
            else rest.push_back(e);
        }
        targets.swap(rest);
    }
    {
        const std::string label = "OnDestroy（ホットリロード）";
        scriptbudget::Guard budget(m_lua->lua_state(), &label, "OnDestroy");
        for (auto e : targets)
        {
            if (!reg.valid(e) || !reg.all_of<LuaScript>(e)) continue;
            ReloadScript(e);   // 実際の再構築は次の UpdateAttachedScripts
            ++n;
        }
    }
    if (n > 0) Logger::Info("Lua ホットリロード: {} 個のコンポーネントを{}", n,
                            GetHotReloadMode() == HotReloadMode::Preserve ? "差し替えます（状態を保つ）" : "作り直します");
    return n;
}

int ScriptEngine::ReloadAllScripts(const std::string& onlyPath)
{
    if (!m_scene || !m_lua) return 0;
    auto& reg = m_scene->GetRegistry();

    // ★mtime の基準も捨てる。ReloadChangedScripts は「初見は基準を作るだけ」なので、
    //   ここで消しておかないと、リロード後に同じファイルをもう一度編集したときの
    //   1 回目の変更を取りこぼす。
    if (onlyPath.empty()) { m_scriptMtimes.clear(); m_scriptPending.clear(); }
    else                  { m_scriptMtimes.erase(onlyPath); m_scriptPending.erase(onlyPath); }
    // 全部やり直すときは require のキャッシュも捨てる（モジュールも読み直す。依存の記録は次の require で作り直す）
    if (onlyPath.empty() && m_require)
    {
        m_require->InvalidateAll();
        m_moduleMtimes.clear();
        m_modulePending.clear();
    }

    // ★view を回しながら ReloadScript を呼ばない（OnDestroy が scene:remove / spawn すると反復が壊れる）。先に写す。
    std::vector<entt::entity> targets;
    for (auto [e, ls] : reg.view<LuaScript>().each())
    {
        if (ls.scriptPath.empty()) continue;
        if (!onlyPath.empty() && ls.scriptPath != onlyPath) continue;
        targets.push_back(e);
    }
    int n = 0;
    {
        const std::string label = "OnDestroy（強制リロード）";
        scriptbudget::Guard budget(m_lua->lua_state(), &label, "OnDestroy");
        for (auto e : targets)
        {
            if (!reg.valid(e) || !reg.all_of<LuaScript>(e)) continue;
            ReloadScript(e);   // 実際の再構築は次の UpdateAttachedScripts
            ++n;
        }
    }
    if (n > 0) Logger::Info("Lua 強制リロード: {} 個のコンポーネントを作り直します", n);
    return n;
}

std::vector<ScriptEngine::ScriptError> ScriptEngine::CollectScriptErrors()
{
    std::vector<ScriptError> out;
    if (!m_scene) return out;
    auto& reg  = m_scene->GetRegistry();
    auto  view = reg.view<LuaScript>();
    for (auto e : view)
    {
        const auto& ls = view.get<LuaScript>(e);
        if (!ls.loadError) continue;
        const auto* tag = reg.try_get<NameTag>(e);
        ScriptError se{ static_cast<u32>(e), tag ? tag->name : std::string{}, ls.scriptPath, ls.errorMessage };
        // E-10: エラー文から位置と traceback を取り出す（チャンク名が @<相対パス> なので file はそのままファイル名）
        const scripterr::Info info = scripterr::Parse(ls.errorMessage);
        se.file = info.file;
        se.line = info.line;
        for (const auto& fr : info.stack) se.stack.push_back(fr.text);
        out.push_back(std::move(se));
    }
    // L2 統合: 状態を保つホットリロード（preserve）の失敗。旧版が動き続けるので loadError は立たないが、
    // 「保存したのに反映されていない」ことを get_script_errors / Inspector / ツールバーへ出す。
    // 同じ .lua を使うエンティティのうち最初の 1 つに代表させる（file / line はエラー文から）。
    for (const auto& [path, msg] : m_reloadErrors)
    {
        for (auto e : view)
        {
            if (view.get<LuaScript>(e).scriptPath != path) continue;
            const auto* tag = reg.try_get<NameTag>(e);
            ScriptError se{ static_cast<u32>(e), tag ? tag->name : std::string{}, path, msg };
            const scripterr::Info info = scripterr::Parse(msg);
            se.file = info.file.empty() ? path : info.file;
            se.line = info.line;
            for (const auto& fr : info.stack) se.stack.push_back(fr.text);
            se.reloadFailed = true;
            out.push_back(std::move(se));
            break;
        }
    }
    return out;
}

void ScriptEngine::ReportAsyncError(const char* kind, entt::entity owner, const std::string& message)
{
    AsyncError ae;
    ae.kind    = kind ? kind : "";
    ae.message = message;
    if (owner != entt::null && m_scene)
    {
        auto& reg = m_scene->GetRegistry();
        if (reg.valid(owner))
        {
            ae.entity = static_cast<std::uint32_t>(entt::to_integral(owner));
            if (const auto* ls = reg.try_get<LuaScript>(owner)) ae.script = ls->scriptPath;
        }
    }
    // 同じエラー（毎フレーム出るタイマーなど）は、ログは 1 秒に 1 回まで・一覧にも重ねて積まない（traceback で埋めない）
    const std::string key = ae.kind + "\x1f" + ae.script + "\x1f" + ae.message;
    if (ShouldLog(m_asyncLog, key, 1.0))
        Logger::Error("Luaエラー（{}{}{}）: {}{}", ae.kind, ae.script.empty() ? "" : ", ", ae.script, ae.message, ThrottleSuffix(m_asyncLog));
    if (!m_asyncErrors.empty())
    {
        const AsyncError& last = m_asyncErrors.back();
        if (last.kind == ae.kind && last.script == ae.script && last.entity == ae.entity && last.message == ae.message) return;
    }
    if (m_asyncErrors.size() >= kMaxAsyncErrors) m_asyncErrors.erase(m_asyncErrors.begin());
    m_asyncErrors.push_back(std::move(ae));
}

bool ScriptEngine::HasScriptErrors() const
{
    if (!m_scene) return false;
    auto& reg  = m_scene->GetRegistry();
    auto  view = reg.view<LuaScript>();
    for (auto e : view)
    {
        const auto& ls = view.get<LuaScript>(e);
        if (ls.loadError) return true;
        if (!m_reloadErrors.empty() && m_reloadErrors.count(ls.scriptPath)) return true;   // preserve リロードの失敗
    }
    return false;
}

bool ScriptEngine::CheckLuaSyntax(const std::string& code, std::string& err)
{
    if (!m_lua) { err = "lua state not initialized"; return false; }
    // load はコンパイルするだけで実行しない(副作用なし)。構文エラーだけ拾える。
    sol::load_result lr = m_lua->load(code, "=syntax-check");
    if (lr.valid()) return true;
    sol::error e = lr;
    err = luasandbox::DescribeError(e.what());
    return false;
}

bool ScriptEngine::EvalLua(const std::string& code, std::string& resultStr, std::string& err)
{
    resultStr.clear();
    err.clear();
    if (!m_lua) { err = "lua state not initialized"; return false; }
    // 関数で包んで実行する: code が文でも式(return 込み)でも受け付けたいのと、
    // 戻り値を C++ 側では protected_function_result の多値インデックスに頼らず、
    // Lua 自身の tostring() で文字列化してから受け取ることで sol2 の型変換を単純にする。
    const std::string wrapped =
        "local __eval_fn = function()\n" + code + "\nend\n"
        "local __r = { __eval_fn() }\n"
        "if #__r > 0 then return tostring(__r[1]) end\n"
        "return nil\n";
    // 無限ループで固まらないよう実行時間に上限を付ける（超えたらエラーで止める）
    const std::string budgetLabel = "eval_lua";
    OwnerScope noOwner(m_currentOwner, entt::null);   // 評価で張った購読・タイマーは所有者なし。中断されても所有者を残さない
    scriptbudget::Guard budget(m_lua->lua_state(), &budgetLabel, "eval");
    sol::protected_function_result result = m_lua->safe_script(wrapped, sol::script_pass_on_error, "=eval_lua");
    if (!result.valid())
    {
        sol::error e = result;
        err = luasandbox::DescribeError(e.what());
        return false;
    }
    sol::optional<std::string> s = result;
    if (s) resultStr = *s;
    return true;
}

std::vector<std::string> ScriptEngine::GetCompletions(const std::string& line)
{
    std::vector<std::string> out;
    if (!m_lua) return out;

    // 行末の補完対象トークンを切り出す(識別子と . : で構成される末尾部分)。
    // 例: "log(time.vi" → token="time.vi" → base="time", partial="vi"
    size_t start = line.size();
    while (start > 0)
    {
        const char c = line[start - 1];
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == ':') --start;
        else break;
    }
    const std::string token = line.substr(start);
    const size_t sepPos = token.find_last_of(".:");
    const std::string basePath = (sepPos == std::string::npos) ? "" : token.substr(0, sepPos);
    const std::string partial  = (sepPos == std::string::npos) ? token : token.substr(sepPos + 1);
    if (basePath.empty() && partial.empty()) return out;

    auto collect = [&](sol::table t) {
        for (auto& kv : t)
        {
            if (!kv.first.is<std::string>()) continue;
            std::string key = kv.first.as<std::string>();
            if (key.rfind("__", 0) == 0) continue;                       // メタ/内部キー
            if (basePath.empty() && key.rfind('_', 0) == 0) continue;    // 内部グローバル(_timers 等)
            if (!partial.empty() && key.rfind(partial, 0) != 0) continue;
            out.push_back(std::move(key));
        }
    };

    if (basePath.empty())
    {
        collect(m_lua->globals());
    }
    else
    {
        // basePath を . : で分割して globals からテーブルを辿る(userdata は末端のみ対応)
        sol::object cur = m_lua->globals();
        size_t p = 0;
        while (p <= basePath.size())
        {
            const size_t q = basePath.find_first_of(".:", p);
            const std::string part = basePath.substr(p, (q == std::string::npos ? basePath.size() : q) - p);
            if (part.empty()) return out;
            if (cur.get_type() != sol::type::table) return out;   // 途中に userdata が挟まる形は非対応
            cur = cur.as<sol::table>()[part];
            if (q == std::string::npos) break;
            p = q + 1;
        }
        if (cur.get_type() == sol::type::table)
        {
            collect(cur.as<sol::table>());
        }
        else if (cur.get_type() == sol::type::userdata)
        {
            // usertype(scene/input/physics 等)はメソッドがメタテーブルに入っている
            sol::object mt = cur.as<sol::userdata>()[sol::metatable_key];
            if (mt.get_type() == sol::type::table) collect(mt.as<sol::table>());
        }
    }

    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

void ScriptEngine::ClearBlackboard()
{
    m_blackboard.clear();
    ClearGameState();   // game.state も Play の開始で空にする
    // Play を押し直したら新しいプレイ＝プレイ時間も 0 から（save.playTime）。
    save::SaveService::Get().ResetSession();
}

// Play 開始時の「前の Play の持ち越しを消す」部分（E-02）。
// ★順序: Initialize → WireScriptCallbacks → BeginPlay → LoadGameScript(game.lua の OnStart) → OnPlayStart。
//   以前はこの掃除が OnPlayStart の冒頭にあり、game.lua の OnStart で張った events:on / time.every /
//   task.spawn / ai.brain / time.setScale が直後に全部消えていた。game.lua の OnStart より**前**に済ませる。
void ScriptEngine::ConnectRegistrySignals()
{
    DisconnectRegistrySignals();
    if (!m_scene) return;
    entt::registry& reg = m_scene->GetRegistry();
    reg.on_destroy<LuaScript>().connect<&ScriptEngine::OnLuaScriptDestroyed>(this);
    reg.on_update<LuaScript>().connect<&ScriptEngine::OnLuaScriptReplaced>(this);
    m_connectedReg = &reg;
    // ユーザーの OnDestroy は on_destroy の中では走らせない。Scene::Remove の destroy 直前（まだ何も消えていない）で呼ぶ。
    Scene* sc = m_scene;
    sc->SetOnBeforeRemove([this, sc](entt::entity e) { if (m_scene == sc && m_connectedScene == sc) OnBeforeRemove(e); });
    m_connectedScene = sc;
}

void ScriptEngine::DisconnectRegistrySignals()
{
    if (m_connectedScene) m_connectedScene->SetOnBeforeRemove(nullptr);
    m_connectedScene = nullptr;
    if (!m_connectedReg) return;
    m_connectedReg->on_destroy<LuaScript>().disconnect<&ScriptEngine::OnLuaScriptDestroyed>(this);
    m_connectedReg->on_update<LuaScript>().disconnect<&ScriptEngine::OnLuaScriptReplaced>(this);
    m_connectedReg = nullptr;
}

// LuaScript が消える（エンティティの削除 / DetachScriptFromEntity / registry の直接 destroy / Clear）直前に呼ばれる。
// ★所有物の解除だけ。ユーザーの Lua（OnDestroy）はここで走らせない:
//   破棄の途中（storage が動いている最中）に OnDestroy が scene:remove / spawn を呼ぶと再入して壊れるため。
//   OnDestroy は OnBeforeRemove / ReloadScript / DestroyAllScripts など「何も消していない」入口で呼ぶ。
void ScriptEngine::OnLuaScriptDestroyed(entt::registry& /*reg*/, entt::entity e)
{
    ReleaseOwned(e);
}

// Play 中の Undo などで LuaScript が丸ごと差し替わった（emplace_or_replace）とき、旧 env の所有物が残らないようにする。
// patch（Inspector の値編集など）では env が変わらないので何もしない。OnDestroy は呼ばない（旧インスタンスは既に無い）。
void ScriptEngine::OnLuaScriptReplaced(entt::registry& reg, entt::entity e)
{
    auto it = m_ownedSubs.find(static_cast<std::uint32_t>(entt::to_integral(e)));
    if (it == m_ownedSubs.end() || !it->second.env) return;
    const auto* ls = reg.try_get<LuaScript>(e);
    const void* cur = ls ? ls->env.get() : nullptr;
    if (it->second.env != cur) ReleaseOwned(e);
}

void ScriptEngine::StampOwnerEnv(entt::entity e)
{
    if (!m_scene) return;
    auto& reg = m_scene->GetRegistry();
    if (!reg.valid(e)) return;
    auto it = m_ownedSubs.find(static_cast<std::uint32_t>(entt::to_integral(e)));
    if (it == m_ownedSubs.end() || it->second.env) return;
    if (const auto* ls = reg.try_get<LuaScript>(e)) it->second.env = ls->env.get();
}

ScriptEngine::OwnedSubs& ScriptEngine::OwnedFor(entt::entity owner)
{
    auto& os = m_ownedSubs[static_cast<std::uint32_t>(entt::to_integral(owner))];
    if (!os.env && m_scene)
    {
        auto& reg = m_scene->GetRegistry();
        if (reg.valid(owner))
            if (const auto* ls = reg.try_get<LuaScript>(owner)) os.env = ls->env.get();   // 初期化の途中は null（StampOwnerEnv が埋める）
    }
    return os;
}

void ScriptEngine::OnBeforeRemove(entt::entity e)
{
    CallOnDestroy(e);
}

void ScriptEngine::CallOnDestroy(entt::entity e)
{
    if (!m_lua || !m_scene) return;   // Shutdown 済み（lua_State が無い）
    auto& reg = m_scene->GetRegistry();
    if (!reg.valid(e)) return;
    if (std::find(m_destroyStack.begin(), m_destroyStack.end(), e) != m_destroyStack.end()) return;   // OnDestroy の再入

    // env / self を持っているスクリプトだけ（OnStart まで行った・行きかけたもの）
    auto* ls = reg.try_get<LuaScript>(e);
    if (!ls) return;
    auto* env  = static_cast<sol::environment*>(ls->env.get());
    auto* self = static_cast<sol::table*>(ls->self.get());
    if (!env || !self) return;
    sol::object fnObj = env->raw_get<sol::object>("OnDestroy");   // raw_get: game.lua のグローバルを拾わない
    if (fnObj.get_type() != sol::type::function) return;

    // OnDestroy の中で scene:remove(自分) されると LuaScript ごと消えるので、ls / env には触らず値で持つ
    sol::protected_function fn = fnObj;
    sol::table selfCopy = *self;
    const std::string label = ls->scriptPath;

    m_destroyStack.push_back(e);
    {
        OwnerScope scope(m_currentOwner, entt::null);   // OnDestroy で張ったものは所有しない（消えるので）
        scriptbudget::Guard budget(m_lua->lua_state(), &label, "OnDestroy");
        auto r = fn(selfCopy);
        if (!r.valid())
        {
            sol::error err = r;
            Logger::Error("Luaエラー（OnDestroy, entity={}）: {}",
                          static_cast<u32>(e), luasandbox::DescribeError(err.what()));
        }
    }
    auto pos = std::find(m_destroyStack.rbegin(), m_destroyStack.rend(), e);
    if (pos != m_destroyStack.rend()) m_destroyStack.erase(std::next(pos).base());

    // 同じインスタンスに 2 回目を呼ばない（一括呼び出しの途中で、先に呼んだ別コンポーネントの OnDestroy が
    // このエンティティを scene:remove すると、Remove のフックから再び来る）。env はこの後すぐ捨てられるので、関数だけ外す。
    if (reg.valid(e))
        if (auto* ls2 = reg.try_get<LuaScript>(e))
            if (auto* env2 = static_cast<sol::environment*>(ls2->env.get()))
                env2->raw_set("OnDestroy", sol::lua_nil);
}

void ScriptEngine::ReleaseOwned(entt::entity e)
{
    if (!m_lua || !m_scene) return;   // Shutdown 済み（lua_State が無い）
    ScriptVfxApi::ReleaseOwner(*this, e);

    // 1) 購読
    const std::uint32_t ownerId = static_cast<std::uint32_t>(entt::to_integral(e));
    auto it = m_ownedSubs.find(ownerId);
    if (it != m_ownedSubs.end())
    {
        if (m_eventBus)
            for (std::uint32_t id : it->second.ids) m_eventBus->Off(id);
        m_ownedSubs.erase(it);
    }

    // 2) タイマー・タスク（Lua 側。内部関数だけでユーザーのコードは走らない）
    if (m_ownerUsed)
    {
        sol::protected_function cancel = (*m_lua)["__owner_cancel"];
        if (cancel.valid()) cancel(ownerId);
    }
}

void ScriptEngine::BeginPlay()
{
    m_msgQueue.reset();    // 前の Play の entity:send / scene:instantiate の持ち越しを捨てる
    m_instQueue.reset();
    ScriptVfxApi::Begin(*this);
    m_ownedSubs.clear();
    m_currentOwner = entt::null;
    m_ownerUsed    = false;
    scriptprofile::Reset();   // Play ごとに処理時間の集計を取り直す
    m_asyncErrors.clear();    // タスク / タイマー / イベントのエラー履歴も Play ごとに取り直す
    m_globalUpdateStopped = false;
    m_globalError.clear();
    // 任意コールバック（OnFixedUpdate / OnLateUpdate / OnContact*）を持つスクリプトの記憶を捨てる（OnPlayStart で調べ直す）
    m_cbAnyFixed = m_cbAnyLate = m_cbAnyStay = false;
    if (m_physics) m_physics->SetScriptContactsEnabled(false, false);

    // time API リセット（経過時間/フレーム/スケール/Lua タイマー）
    m_timeElapsed = 0.0; m_timeUnscaled = 0.0;
    m_timeScale = 1.0f; m_timeDt = 0.0f; m_timeUnscaledDt = 0.0f; m_timeFrame = 0;
    if (m_lua)
    {
        sol::protected_function reset = (*m_lua)["__time_reset"];
        if (reset.valid()) reset();
    }

    // イベントバスの購読をクリア（前回 Play のリスナーが残らないように）
    if (m_eventBus) m_eventBus->Clear();

    // ゲーム AI の中身（群衆のエージェント / Brain の状態）を捨てる。
    // ★この後の OnStart で brain:action(...) や nav.agentAdd が呼ばれるので、必ずその前に空にする。
    if (m_aiSystem) m_aiSystem->Clear();
}

void ScriptEngine::OnPlayStart()
{
    auto& reg = m_scene->GetRegistry();

    // （time / EventBus / AI のリセットは BeginPlay へ移した。game.lua の OnStart の後に消さないため）

    // パーティクル放出器のランタイム状態を初期化（playOnStart で放出 ON/OFF を決める）
    {
        auto peView = reg.view<ParticleEmitter>();
        for (auto e : peView)
        {
            auto& emitter = peView.get<ParticleEmitter>(e);
            for (auto& pe : emitter.layers)
            {
                pe._active    = pe.playOnStart;
                pe._age       = 0.0f;
                pe._emitAccum = 0.0f;
            }
        }
    }
    // 連番アニメ(フリップブック)の再生位置を初期化。
    // ★これが無いと、エディタで放置していた分だけ _animT が進んだまま Play に入る。
    //   Application::Update はエディタ中もプレビュー再生で _animT を足し続けているので、
    //   単発(animMode=1)の爆発スプライトは「Play した瞬間もう終わっている」＝最終フレームで
    //   静止し、isSpriteAnimDone も初回フレームから true になる。
    //   Stop 側はシーンを JSON から作り直すので直る＝Stop→Play を素早く繰り返すと直り、
    //   放置してから Play すると壊れる、という一番たちの悪い出方をしていた。
    for (auto [e, sp] : reg.view<Sprite2D>().each())  sp._animT  = 0.0f;
    for (auto [e, img] : reg.view<UIImage>().each())  img._animT = 0.0f;
    for (auto [e, mr] : reg.view<MeshRenderer>().each()) mr._animT = 0.0f;

    // Trigger のランタイム状態を初期化
    {
        auto trView = reg.view<Trigger>();
        for (auto e : trView)
        {
            auto& tr = trView.get<Trigger>(e);
            tr._wasInside = false;
            tr._firedOnce = false;
        }
    }

    auto view = reg.view<LuaScript>();
    for (auto e : view)
    {
        auto& ls = view.get<LuaScript>(e);
        ls.env.reset();
        ls.self.reset();
        ls.started   = false;
        ls.loadError = false;
        // ★errorMessage も消す。残すと、直したあとの Play でも Inspector と
        //   get_script_errors に前回のエラー文が出続けて「まだ壊れている」と誤読させる。
        ls.errorMessage.clear();
        if (ls.scriptPath.empty()) continue;
        const auto& schema = GetPropertySchema(ls.scriptPath);
        OwnerScope scope(m_currentOwner, e);   // OnStart で張る購読・タイマー・タスクはこのコンポーネントのもの
        InitializeLuaScriptInstance(*m_lua, reg, e, ls, m_assetsDir, m_lastError, &schema);
        StampOwnerEnv(e);   // 初期化中に張った分へ env を控える（LuaScript の差し替えの検出用）
        if (reg.valid(e)) if (const auto* now = reg.try_get<LuaScript>(e)) NoteCallbackMask(now->cbMask);
    }
    FlushMessages();   // OnStart の中で entity:send されたメッセージ
    Logger::Info("ScriptEngine: OnPlayStart done");
}

void ScriptEngine::CloseAllUdpSockets()
{
    for (auto& w : m_udpSockets)
        if (auto sk = w.lock()) sk->Close();
    m_udpSockets.clear();
}

void ScriptEngine::DestroyAllScripts()
{
    if (!m_scene) return;
    auto& reg  = m_scene->GetRegistry();
    auto  view = reg.view<LuaScript>();
    // OnDestroy(self) を呼び、購読・タイマー・タスクを解除してから env / self を捨てる。
    // OnDestroy の中で scene:remove / spawn されても反復が崩れないよう、先に写して、回すたびに引き直す。
    std::vector<entt::entity> es(view.begin(), view.end());
    if (m_lua)
    {
        // 全体で 1 つの時間予算（3 秒 × 本数にならない。入れ子の Guard は外側の期限を共有する）
        const std::string label = "OnDestroy（一括）";
        scriptbudget::Guard budget(m_lua->lua_state(), &label, "OnDestroy");
        for (auto e : es) CallOnDestroy(e);
    }
    for (auto e : es)
        if (reg.valid(e) && reg.all_of<LuaScript>(e)) ReleaseOwned(e);
    for (auto e : view)   // OnDestroy の中で増えたコンポーネントも含めて env を捨てる
    {
        auto& ls = view.get<LuaScript>(e);
        ls.env.reset();
        ls.self.reset();
        ls.started   = false;
        // loadError は残して Inspector に見せる
    }
    m_ownedSubs.clear();
}

void ScriptEngine::OnPlayStop()
{
    auto& reg = m_scene->GetRegistry();
    // 進行中の AnimShaderParam を捨てる。残したまま Play を止めると、シーンを作り直した
    // 直後に途中の値が書かれて「止めた瞬間の絵が焼き付く」。
    m_shaderTweens.Clear();
    (void)reg;
    ClearGameState();   // game.state は Stop で捨てる（エディタの状態を汚さない）
    ScriptVfxApi::End(*this);
    DestroyAllScripts();   // 全コンポーネントの OnDestroy → 所有物の解除 → env / self を捨てる
    m_msgQueue.reset();    // 配信待ちのメッセージ / 生成待ちのプレハブは Play と一緒に捨てる（シーンは作り直される）
    m_instQueue.reset();
    // Play 中に登録された Lua ハンドラ（sol::function を保持）を EventBus から除去する。
    // Lua state がここで無効化されるため、残留ハンドラが後続 Flush/Emit で呼ばれると UAF になる。
    // Application::EnterEditorMode でも Clear を呼ぶが、OnPlayStop 経路を一本化して確実に除去する。
    CloseAllUdpSockets();   // Lua state は Play をまたいで生きるので GC を待たずに閉じる（次の Play で同じ port を bind できる）
    if (m_splitReq) m_splitReq->Reset();   // 画面分割は Play 1 回ごとに解除
    if (m_eventBus) m_eventBus->Clear();
    if (m_aiSystem) m_aiSystem->Clear();
    ClearAiLua();
    Logger::Info("ScriptEngine: OnPlayStop done");
}

void ScriptEngine::UpdateAttachedScripts(f32 dt)
{
    auto& reg = m_scene->GetRegistry();

    // ★エンティティ一覧を先に写してから回す。
    //   OnUpdate の中で scene:remove(other) を呼ぶ（弾が当たった敵を消す等）と、
    //   反復中の storage が swap_and_pop で詰め替わる。entt の単一型ビューは
    //   末尾→先頭へ走るので、「まだ今フレーム走っていない手前の要素」を消すと
    //   **もう走り終えた末尾の要素がその位置へ降りてきて再訪される**＝
    //   無関係な別キャラの OnUpdate が同フレームに 2 回走る（移動が 2 倍進む、
    //   弾が 2 発出る、ダメージが二重に入る）。
    //   同ファイルの UpdateTriggers は既に「列挙中の再入を避けるため」溜めてから
    //   消す流儀にしてあり、こちらだけ揃っていなかった。
    std::vector<entt::entity> targets;
    {
        auto view = reg.view<LuaScript>();
        targets.reserve(view.size());
        for (auto e : view) targets.push_back(e);
    }

    // 物理が溜めた接触（OnContactEnter / Stay / Exit）を、OnUpdate より前に配る
    DispatchContacts();

    for (auto e : targets)
    {
        // 写した後に消えている可能性があるので、毎回引き直す（get より先に確認する）。
        if (!reg.valid(e) || !reg.all_of<LuaScript>(e)) continue;
        auto& ls = reg.get<LuaScript>(e);
        if (!ls.enabled) continue;
        if (ls.loadError) continue;
        if (ls.scriptPath.empty()) continue;
        if (eflags::IsDisabled(reg, e)) continue;   // 無効（インスペクタの「有効」OFF）: OnUpdate を回さない

        // この間に走る Lua（OnStart / OnUpdate と、その中で張るもの）の所有者はこのコンポーネント
        OwnerScope ownerScope(m_currentOwner, e);

        // env 未構築（Play 中に Attach された or Reload された） → 初期化
        if (!ls.env || !ls.started)
        {
            const auto& schema = GetPropertySchema(ls.scriptPath);
            const bool initOk = InitializeLuaScriptInstance(*m_lua, reg, e, ls, m_assetsDir, m_lastError, &schema);
            // OnStart の中で scene:remove(self) されると ls は無効（reg 側で引き直す）
            if (reg.valid(e) && reg.all_of<LuaScript>(e))
            {
                StampOwnerEnv(e);
                NoteCallbackMask(reg.get<LuaScript>(e).cbMask);
            }
            if (!initOk) continue;
            if (!reg.valid(e) || !reg.all_of<LuaScript>(e)) continue;
        }

        auto* env  = static_cast<sol::environment*>(ls.env.get());
        auto* self = static_cast<sol::table*>(ls.self.get());
        if (!env || !self) continue;

        // self.transform のポインタを最新化（コンポーネントが再配置される場合に備える）
        if (auto* tf = reg.try_get<Transform>(e))
            (*self)["transform"] = tf;
        (*self)["enabled"] = ls.enabled;

        // 最後に使ったデバイスが変わったフレームだけ、持っているスクリプトに OnInputDeviceChanged(self, dev) を呼ぶ
        if (m_deviceChangedThisFrame && m_input)
        {
            sol::object dObj = env->raw_get<sol::object>("OnInputDeviceChanged");
            if (dObj.get_type() == sol::type::function)
            {
                sol::protected_function dfn = dObj;
                scriptbudget::Guard dbudget(m_lua->lua_state(), &ls.scriptPath, "OnInputDeviceChanged");
                auto dr = dfn(*self, std::string(inputbind::DeviceName(m_input->LastDevice())));
                if (!dr.valid())
                {
                    sol::error err = dr;
                    Logger::Error("Luaエラー（OnInputDeviceChanged, entity={}）: {}",
                                  static_cast<u32>(e), luasandbox::DescribeError(err.what()));
                }
                if (!reg.valid(e) || !reg.all_of<LuaScript>(e)) continue;
            }
        }

        // raw_get = フォールバック無し。globals の game.lua 製 OnUpdate を誤って拾わない
        sol::object fnObj = env->raw_get<sol::object>("OnUpdate");
        if (fnObj.get_type() != sol::type::function) continue;
        sol::protected_function fn = fnObj;
        // 1 回の OnUpdate の実行時間の上限（無限ループでエディタごと固まらないように）。
        // 超えたら下の !valid() の経路で loadError になり、このスクリプトは止まる
        scriptbudget::Guard budget(m_lua->lua_state(), &ls.scriptPath, "OnUpdate");
        auto result = fn(*self, dt * m_timeScale);   // time.setScale がコンポーネントにも効く
        if (!result.valid())
        {
            sol::error err = result;
            m_lastError = luasandbox::DescribeError(err.what());
            Logger::Error("Luaエラー（OnUpdate, entity={}）: {}",
                          static_cast<u32>(e), m_lastError);
            // OnUpdate の中で自分を scene:remove したときは LuaScript がもう無い（ls は無効）
            if (auto* now = reg.valid(e) ? reg.try_get<LuaScript>(e) : nullptr)
            {
                now->loadError = true; now->errorMessage = m_lastError;
            }
        }
    }
    FlushMessages();   // entity:send で積まれたメッセージを、同じフレームの中で配信する
}

// SetShaderParam / AnimShaderParam の名前が引けなかったときの説明。
// ★Stay アクションは毎フレーム撃たれるので、同じ組み合わせでは 1 回しか出さない。
//   出さないとログが埋まって他のエラーが見えなくなる。
static void WarnShaderParamMiss(const entt::registry& reg, entt::entity target,
                                const std::string& name, const char* action)
{
    static std::set<std::string> warned;
    const std::string key = std::to_string(static_cast<u32>(target)) + "/" + name + "/" + action;
    if (!warned.insert(key).second) return;

    const std::vector<shaderparams::Param> avail = ListShaderParams(reg, target);
    std::string list;
    for (const shaderparams::Param& p : avail)
    {
        if (!list.empty()) list += ", ";
        list += p.name;
    }
    if (list.empty())
        list = "(このエンティティにカスタムシェーダーが割り当てられていないか、"
               "シェーダーが自由枠に変数を宣言していません)";

    Logger::Warn("Trigger {}: パラメーター \"{}\" が見つかりません。使える名前: {}",
                 action, name, list);
}

void ScriptEngine::UpdateTriggers(f32 dt)
{
    if (!m_scene || !m_lua) return;
    auto& reg = m_scene->GetRegistry();

    // 進行中の AnimShaderParam を進める。★アクションの評価より先に回す＝
    //   同じフレームで新しく積まれたトゥイーンが 1 フレームぶん飛ばされない。
    m_shaderTweens.Update(reg, dt);

    std::vector<entt::entity> toDestroy;

    // 1 アクションを実行する
    auto exec = [&](entt::entity self, entt::entity defaultTarget, const TriggerAction& a)
    {
        // guid が正、名前はフォールバック（旧データ / guid の指す先が消えている場合）。
        entt::entity at = (a.targetGuid == 0 && a.target.empty())
                            ? defaultTarget
                            : ResolveEntityRef(reg, a.targetGuid, a.target);

        switch (static_cast<TriggerActionType>(a.type))
        {
        case TriggerActionType::Enable:
            if (at != entt::null) if (auto* ls = reg.try_get<LuaScript>(at)) ls->enabled = true;
            break;
        case TriggerActionType::Disable:
            if (at != entt::null) if (auto* ls = reg.try_get<LuaScript>(at)) ls->enabled = false;
            break;
        case TriggerActionType::Destroy:
            if (at != entt::null) toDestroy.push_back(at);
            break;
        case TriggerActionType::Move:
            if (at != entt::null) if (auto* tf = reg.try_get<Transform>(at))
            { tf->position.x += a.vec.x; tf->position.y += a.vec.y; tf->position.z += a.vec.z; }
            break;
        // ★str にレイヤー名を書くと【そのレイヤーだけ】を鳴らす/止める。
        //   空なら従来どおり全レイヤーが対象。
        //   これで「松明の煙は出しっぱなしで、火の粉だけイベントで弾けさせる」ができる。
        //   名前が無いレイヤーは "Layer 1" / "Layer 2"（1 始まり）でも指せる。
        case TriggerActionType::PlayEffect:
            if (at != entt::null) if (auto* em = reg.try_get<ParticleEmitter>(at))
            {
                auto fire = [](ParticleLayer& l) { l._active = true; l._age = 0.0f; l._emitAccum = 0.0f; };
                if (a.str.empty()) { for (auto& l : em->layers) fire(l); }
                else if (ParticleLayer* l = em->FindLayer(a.str)) fire(*l);
                else Logger::Warn("PlayEffect: レイヤー '{}' が見つかりません", a.str);
            }
            break;
        case TriggerActionType::StopEffect:
            if (at != entt::null) if (auto* em = reg.try_get<ParticleEmitter>(at))
            {
                if (a.str.empty()) { for (auto& l : em->layers) l._active = false; }
                else if (ParticleLayer* l = em->FindLayer(a.str)) l->_active = false;
                else Logger::Warn("StopEffect: レイヤー '{}' が見つかりません", a.str);
            }
            break;
        case TriggerActionType::PlaySound:
            // ★AudioSource::spatial を見る。既定が true なうえ Inspector は spatial のときだけ
            //   Min/Max 距離を出すのに、ここは常に 2D で鳴らしていた＝距離減衰も定位も効かず、
            //   しかも警告も出ない（playOnStart 以外で AudioSource を鳴らす唯一の経路がこれ）。
            if (at != entt::null) if (auto* as = reg.try_get<AudioSource>(at))
            {
                if (m_audio && !as->clipPath.empty())
                {
                    if (as->spatial && reg.all_of<Transform>(at))
                    {
                        DirectX::XMFLOAT3 wp;
                        DirectX::XMStoreFloat3(&wp, ComputeWorldMatrix(reg, at).r[3]);
                        m_audio->PlaySFXSpatial(as->clipPath, wp.x, wp.y, wp.z,
                                                as->minDistance, as->maxDistance,
                                                as->volume, as->loop, as->bus, as->priority);
                    }
                    else
                    {
                        m_audio->PlaySFXTracked(as->clipPath, as->loop, as->volume, as->bus, as->priority);
                    }
                }
            }
            break;
        case TriggerActionType::LoadScene:
            if (!a.str.empty() && m_loadSceneCb) m_loadSceneCb(a.str);
            break;
        case TriggerActionType::FadeToScene:
            // 型は指定しない(-1)＝「トランジション」窓で選んだプロジェクトの既定プリセットで切り替える。
            // 既定は「暗転 0.6 秒」なので、プリセットを触っていなければ従来と同じ絵になる。
            // num（秒）が 0 のときも既定へ倒す＝プリセットの秒がそのまま効く。
            if (!a.str.empty() && m_transitionCb)
                m_transitionCb(a.str, -1, a.num > 0.0 ? static_cast<float>(a.num) : 0.0f);
            break;
        case TriggerActionType::SetProperty:
            if (at != entt::null && !a.str.empty()) if (auto* ls = reg.try_get<LuaScript>(at))
            {
                if (ls->self)
                {
                    auto* tbl = static_cast<sol::table*>(ls->self.get());
                    (*tbl)[a.str] = a.num;
                }
            }
            break;
        // ★カスタムシェーダーの名前付きパラメーターを動かす。名前(str)の解決は
        //   ListShaderParams() 一本 = Inspector のコンボが出す候補と同じものを見るので、
        //   UI で選べた名前は必ずここで見つかる。
        case TriggerActionType::SetShaderParam:
            if (at != entt::null && !a.str.empty())
            {
                if (!m_shaderTweens.SetNow(reg, at, a.str, static_cast<f32>(a.num)))
                    WarnShaderParamMiss(reg, at, a.str, "SetShaderParam");
            }
            break;
        case TriggerActionType::AnimShaderParam:
            if (at != entt::null && !a.str.empty())
            {
                // num = 開始値 / vec.x = 終了値 / vec.y = 秒数 / vec.z = イージング
                const f32 dur  = (a.vec.y > 0.0f) ? a.vec.y : 0.0f;
                const int easeI = std::clamp(static_cast<int>(a.vec.z), 0,
                                             static_cast<int>(ShaderTweenEase::Count) - 1);
                // Stay は毎フレーム発火するので「同じ指示なら積み直さない」で走らせ続ける。
                const bool keep = (a.when == static_cast<int>(TriggerWhen::Stay));
                if (!m_shaderTweens.Start(reg, at, a.str, static_cast<f32>(a.num), a.vec.x,
                                          dur, static_cast<ShaderTweenEase>(easeI), keep))
                    WarnShaderParamMiss(reg, at, a.str, "AnimShaderParam");
            }
            break;
        case TriggerActionType::EmitEvent:
            if (!a.str.empty() && m_eventBus)
            {
                // フレーム末の Flush で配信（列挙中の再入を避けるため Post）。
                EngineEvent ev;
                ev.name   = a.str;
                ev.source = self;            // Trigger を持つエンティティ
                ev.other  = defaultTarget;   // 反応した対象エンティティ
                ev.set("value", a.num);
                if (!a.target.empty()) ev.set("target", a.target);
                m_eventBus->Post(std::move(ev));
            }
            break;
        }
    };

    auto view = reg.view<Trigger, Transform>();
    for (auto e : view)
    {
        auto& tr = view.get<Trigger>(e);
        if (tr._firedOnce) continue;

        const DirectX::XMMATRIX w = ComputeWorldMatrix(reg, e);

        // 反応対象。guid が正、名前はフォールバック、どちらも空なら "Player" の暗黙指定。
        const std::string targetName = tr.filter.empty() ? std::string("Player") : tr.filter;
        entt::entity te = ResolveEntityRef(reg, tr.filterGuid, targetName);

        bool inside = false;
        if (te != entt::null && reg.all_of<Transform>(te))
        {
            DirectX::XMMATRIX tw = ComputeWorldMatrix(reg, te);
            DirectX::XMFLOAT3 tp;
            DirectX::XMStoreFloat3(&tp, tw.r[3]);
            // ★判定は collider::TriggerBoxContains / TriggerSphereContains（物理と同じ「ローカル + スケール」の規約）。
            //   対象の点を Trigger のワールド行列の逆でローカルへ引いて半幅と比べるので、Trigger の回転・
            //   親のスケール・負スケールが全部効く（以前は「ワールド位置 + offset を軸平行の箱」で比べていて、
            //   回した箱は回らず、負スケールは常に外、親のスケールは無視だった）。
            if (tr.shape == static_cast<int>(TriggerShape::Sphere))
                inside = collider::TriggerSphereContains(tr.radius, tr.offset, w, tp);
            else
                inside = collider::TriggerBoxContains(tr.halfExtents, tr.offset, w, tp);
        }

        const bool enter = inside && !tr._wasInside;
        const bool exit  = !inside && tr._wasInside;
        tr._wasInside = inside;

        for (const auto& a : tr.actions)
        {
            const bool fire =
                (a.when == static_cast<int>(TriggerWhen::Enter) && enter) ||
                (a.when == static_cast<int>(TriggerWhen::Exit)  && exit)  ||
                (a.when == static_cast<int>(TriggerWhen::Stay)  && inside);
            if (fire) exec(e, te, a);
        }

        if (tr.once && enter) tr._firedOnce = true;
    }

    for (auto d : toDestroy)
        if (reg.valid(d)) m_scene->Remove(Entity(d, &reg));
}

void ScriptEngine::Shutdown()
{
    // シーン切替で Lua の state を作り直す前に、game.state を JSON で控える（次の Initialize が戻す）。入れられない値があれば名指しで報告
    if (m_lua)
    {
        std::string gsErr;
        if (!CaptureGameState(gsErr)) Logger::Error("{}（前に控えた game.state を残します）", gsErr);
    }
    // registry へ繋いだ on_destroy を外す。lua_State を壊したあとに LuaScript が消えても、ここへは来ない
    //（OnDestroy は呼ばない: 終了処理では Lua を走らせない）。購読 id は EventBus::Clear で消える。
    DisconnectRegistrySignals();
    m_ownedSubs.clear();
    m_currentOwner = entt::null;
    m_destroyStack.clear();
    m_globalUpdateStopped = false;   // 作り直した state で game.lua を読み直すので OnUpdate は再開する
    m_globalError.clear();

    // Lua state リセット前に EventBus を Clear して、Lua ラムダ（sol::function を
    // キャプチャした購読ハンドラ）の dangling 参照を防ぐ。
    if (m_eventBus) m_eventBus->Clear();
    if (m_splitReq) m_splitReq->Reset();   // シーン切替でも画面分割は解除

    // ★★ECS の中に残っている Lua 参照を【lua_State を壊す前に】全部落とす。
    //   これを忘れると、あとで registry が壊れたときに LuaScript のデストラクタが
    //   もう無い lua_State へ luaL_unref を撃って ACCESS_VIOLATION で落ちる。
    //
    //   2026-09-09 に配布ゲームで実際に踏んだ: Application::Shutdown は
    //   m_scriptEngine.reset()（= ここ）を先に、m_scene.reset() を後に行う。
    //   ゲームは Play を抜けずに終了する（OnPlayStop を通らない）ので、
    //   env/self を握ったままの LuaScript が死んだ state を触り、
    //   【タイトルの EXIT でも設定パネルの終了ボタンでも、終了のたびに】
    //   クラッシュレポートが出ていた。
    //   ★直し方は「Scene を先に壊す」でもよいが、Shutdown の破棄順は
    //     GPU リソースの依存で組んであるので動かしたくない。参照を落とす側にした。
    //     ここに置けば Play 停止・シーン切替（Shutdown→Initialize）の経路も
    //     まとめて守れる（OnPlayStop と同じ操作なので二重に呼んでも無害）。
    if (m_scene)
    {
        auto& reg = m_scene->GetRegistry();
        for (auto [e, ls] : reg.view<LuaScript>().each())
        {
            ls.env.reset();     // sol::environment
            ls.self.reset();    // sol::table
            ls.started = false;
            // loadError / errorMessage は残す（Inspector に見せるため）
        }
        // tweenUi の onComplete は sol::function をキャプチャした std::function。
        // 中身だけ捨てる（コンポーネントごと消すと進行中の視覚値まで飛ぶ）。
        for (auto [e, ts] : reg.view<UITweenState>().each())
            for (auto& tw : ts.tweens) tw.onComplete = nullptr;
    }

    m_propSchemaCache.clear();
    m_scriptMtimes.clear();   // 次の Play で mtime の基準を取り直す
    m_scriptPending.clear(); m_modulePending.clear();
    // Brain の行動（sol::protected_function）も lua_State より先に捨てる。AiSystem の状態も
    // ここで空にする（行動の番号が、もう無い Lua 関数を指さないように）。
    if (m_aiSystem) m_aiSystem->Clear();
    ClearAiLua();
    CloseAllUdpSockets();   // Lua の GC を待たず閉じる
    ScriptVfxApi::End(*this);
    m_require.reset();      // require のキャッシュは lua_State の中。state より先に壊す
    m_msgQueue.reset();
    m_instQueue.reset();
    m_moduleUsers.clear(); m_moduleDeps.clear(); m_moduleMtimes.clear();
    m_reloadErrors.clear();
    if (m_lua)
    {
        luadbg::Debugger::Instance().DetachState(m_lua->lua_state());   // D4
        m_lua.reset();
        if (m_budgetOn) { scriptbudget::Uninstall(); m_budgetOn = false; }
        Logger::Info("ScriptEngine shutdown");
    }
}

} // namespace dx12e
