// ScriptEngine: 状態を保つホットリロード（E-04）と require（E-06）の実装。
// ScriptEngine.cpp の肥大化と、並行レーンとの衝突を避けるため別 TU に置く（D-10）。
//
// ★設計メモ（docs/LUA_POWERUP_PLAN.md E-04 / E-06、docs/SCRIPTING.md「ホットリロード」「require」）
//   preserve のときの「購読・タイマー・タスク」の扱い:
//     旧版の関数を握ったクロージャ（events:on のハンドラ・time.every のコールバック・task の中身）は、旧環境（_ENV）を
//     握ったまま残る。そのまま残すと、保存しても購読側だけ古いコードで動き続ける（「直したのに効かない」）。
//     そこで 2 通りに分ける:
//       - 新しい .lua に OnReload(self) がある  → 所有物（購読・タイマー・タスク）を全部解除してから OnReload を呼ぶ。
//                                                  張り直しは OnReload に書く（OnStart と同じ内容を書けばよい）。
//       - OnReload が無い                        → 所有物はそのまま残す（旧版のコードで動き続ける）。
//                                                  OnUpdate など、毎回 env から引く関数だけが新しい版になる。
//     どちらも self（hp など実行時の値）は残る。OnStart は呼ばない。
#pragma warning(push)
#pragma warning(disable: 4100 4189 4244 4267 4996)
#define SOL_ALL_SAFETIES_ON 1
#include <sol/sol.hpp>
#pragma warning(pop)
static_assert(SOL_IS_ON(SOL_SAFE_FUNCTION_CALLS), "sol2 の安全チェックが ON であること（他の TU と揃える）");

#include "scripting/ScriptEngine.h"
#include "scripting/ScriptBudget.h"
#include "scripting/ScriptCallbacks.h"
#include "scripting/ScriptRequire.h"
#include "scripting/ScriptSandbox.h"

#include "core/Logger.h"
#include "core/vfs/Vfs.h"
#include "ecs/components/EntityRefs.h"
#include "ecs/components/LuaScript.h"
#include <entt/entt.hpp>
#include "scene/Entity.h"
#include "scene/Scene.h"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace dx12e
{

namespace
{

// ScriptEngine.cpp の OwnerScope の写し（あちらは無名名前空間）
struct OwnerScope
{
    entt::entity& ref;
    entt::entity  prev;
    OwnerScope(entt::entity& r, entt::entity next) : ref(r), prev(r) { ref = next; }
    ~OwnerScope() { ref = prev; }
    OwnerScope(const OwnerScope&) = delete;
    OwnerScope& operator=(const OwnerScope&) = delete;
};

// ScriptEngine.cpp の InjectScriptProps の 1 項目版（宣言プロパティを self へ注入する）
void InjectOneProp(sol::table& self, entt::registry& reg, const ScriptPropDef& def, const LuaScript& ls)
{
    const ScriptProp* ov = nullptr;
    for (const auto& p : ls.props)
        if (p.name == def.name) { ov = &p; break; }
    switch (def.type)
    {
    case ScriptPropType::Float:  self[def.name] = ov ? ov->num : def.def.num; break;
    case ScriptPropType::Int:    self[def.name] = static_cast<int>(ov ? ov->num : def.def.num); break;
    case ScriptPropType::Bool:   self[def.name] = ov ? ov->b : def.def.b; break;
    case ScriptPropType::String: self[def.name] = ov ? ov->str : def.def.str; break;
    case ScriptPropType::Vec3:
    case ScriptPropType::Color:  self[def.name] = ov ? ov->vec : def.def.vec; break;
    case ScriptPropType::Entity:
    {
        const ScriptProp& src = ov ? *ov : def.def;
        self[def.name] = Entity(ResolveEntityRef(reg, src.guid, src.str), &reg);
        break;
    }
    }
}

// self の現在の値が、宣言された型と合っているか（型が変わったプロパティは既定値で入れ直す）
bool PropTypeMatches(const sol::object& cur, ScriptPropType t)
{
    switch (t)
    {
    case ScriptPropType::Float:
    case ScriptPropType::Int:    return cur.get_type() == sol::type::number;
    case ScriptPropType::Bool:   return cur.get_type() == sol::type::boolean;
    case ScriptPropType::String: return cur.get_type() == sol::type::string;
    case ScriptPropType::Vec3:
    case ScriptPropType::Color:
    case ScriptPropType::Entity: return cur.get_type() == sol::type::userdata;
    }
    return true;
}

bool ReadDiskFile(const std::filesystem::path& p, std::string& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// assets/scripting.json
// ---------------------------------------------------------------------------
void ScriptEngine::ReloadScriptingConfig()
{
    m_scriptCfg = ScriptingConfig{};
    const std::vector<std::uint8_t> bytes = vfs::ReadAsset(kScriptingConfigPath);
    if (bytes.empty()) return;   // 無い = 既存プロジェクト（restart・追加の探索先なし）
    std::string err;
    if (!ParseScriptingConfig(std::string(bytes.begin(), bytes.end()), m_scriptCfg, err))
        Logger::Warn("assets/scripting.json: {}", err);
    if (m_require) m_require->ResetNameCache();   // 探索先が変わったかもしれない（名前 → ファイルの記憶を捨てる）
}

bool ScriptEngine::PollFileChange(std::unordered_map<std::string, int64_t>& baseline,
                                  std::unordered_map<std::string, FileStamp>& pending,
                                  const std::string& key, const std::string& rel)
{
    namespace fs = std::filesystem;
    const fs::path p = luasandbox::PathFromUtf8(AssetsRoot()) / luasandbox::PathFromUtf8(rel);
    std::error_code ec;
    const auto t = fs::last_write_time(p, ec);
    if (ec) return false;   // pak 運用 / 編集中の一時的な消失は黙って見送る
    const std::uintmax_t sz = fs::file_size(p, ec);
    if (ec || sz == 0) return false;   // 0 バイトは「読めない」（保存の途中）。旧版のまま、pending も進めない

    FileStamp cur;
    cur.mtime = static_cast<int64_t>(t.time_since_epoch().count());
    cur.size  = static_cast<int64_t>(sz);
    const auto [it, inserted] = baseline.try_emplace(key, cur.mtime);
    if (inserted) return false;   // 初見は基準を作るだけ
    if (it->second == cur.mtime) { pending.erase(key); return false; }

    const auto pe = pending.find(key);
    if (pe != pending.end() && pe->second == cur)
    {
        it->second = cur.mtime;   // 2 回続けて同じ = 書き終わった
        pending.erase(pe);
        return true;
    }
    pending[key] = cur;   // 変わったのを 1 回見た。次のポーリングでも同じなら適用
    return false;
}

const std::string& ScriptEngine::GetReloadError(const std::string& scriptPath) const
{
    static const std::string kNone;
    const auto it = m_reloadErrors.find(scriptPath);
    return it == m_reloadErrors.end() ? kNone : it->second;
}

std::vector<std::string> ScriptEngine::LoadedModules() const
{
    return m_require ? m_require->LoadedModules() : std::vector<std::string>{};
}

// ---------------------------------------------------------------------------
// require（E-06）
// ---------------------------------------------------------------------------
void ScriptEngine::RegisterRequireBinding()
{
    luasandbox::RequireConfig cfg;
    cfg.searchRoots = [this]() {
        std::vector<std::string> roots = { "modules/", "lib/" };
        roots.insert(roots.end(), m_scriptCfg.modulePaths.begin(), m_scriptCfg.modulePaths.end());
        return roots;
    };
    // プロジェクトの外へ出る（シンボリックリンクなど）ものは断る。配布ゲーム（pak）の中なら常に中。
    cfg.existsModule = [this](const std::string& rel) {
        return AssetPathStaysInside(rel) && vfs::Exists(rel);
    };
    cfg.readModule = [this](const std::string& rel, std::string& out) {
        if (!AssetPathStaysInside(rel) || !vfs::Exists(rel)) return false;
        const std::vector<std::uint8_t> b = vfs::ReadAsset(rel);
        out.assign(b.begin(), b.end());
        return true;
    };
    cfg.onRequire = [this](const std::string& moduleRel, const std::string& requirerModule) {
        OnModuleRequired(moduleRel, requirerModule);
    };
    m_require = std::make_unique<luasandbox::RequireHost>(*m_lua, std::move(cfg));
}

void ScriptEngine::OnModuleRequired(const std::string& moduleRel, const std::string& requirerModule)
{
    if (!requirerModule.empty())
    {
        m_moduleDeps[moduleRel].insert(requirerModule);   // モジュールどうし（B が変われば B を使う A も作り直す）
    }
    else if (m_currentOwner != entt::null && m_scene)
    {
        // コンポーネントの Lua（トップレベル / OnStart / イベントハンドラ…）から呼ばれた
        auto& reg = m_scene->GetRegistry();
        if (reg.valid(m_currentOwner))
            if (const auto* ls = reg.try_get<LuaScript>(m_currentOwner))
                if (!ls->scriptPath.empty()) m_moduleUsers[moduleRel].insert(ls->scriptPath);
    }
    // 更新検知の基準（初めて見たときだけ。pak では stat できないので省く）
    if (!vfs::InGameMode() && m_moduleMtimes.find(moduleRel) == m_moduleMtimes.end())
    {
        std::error_code ec;
        const auto t = std::filesystem::last_write_time(
            luasandbox::PathFromUtf8(AssetsRoot()) / luasandbox::PathFromUtf8(moduleRel), ec);
        if (!ec) m_moduleMtimes[moduleRel] = static_cast<int64_t>(t.time_since_epoch().count());
    }
}

void ScriptEngine::CollectChangedModules(std::unordered_map<std::string, bool>& changed)
{
    if (!m_require || vfs::InGameMode()) return;
    // 見る対象は「これまでに require されたことのある全モジュール」（m_moduleMtimes のキー）。
    // 読み込み済み（LoadedModules）だけだと、初回に構文エラーで読み込めなかったモジュールを直して保存しても検知できない。
    std::vector<std::string> seen;
    seen.reserve(m_moduleMtimes.size());
    for (const auto& kv : m_moduleMtimes) seen.push_back(kv.first);

    std::vector<std::string> order;            // 変わったモジュール（依存される側が先）
    std::unordered_set<std::string> inOrder;
    for (const std::string& m : seen)
        if (PollFileChange(m_moduleMtimes, m_modulePending, m, m) && inOrder.insert(m).second) order.push_back(m);
    if (order.empty()) return;

    // それを require している別のモジュールも読み直す（推移的に。幅優先なので依存される側が先）
    for (std::size_t i = 0; i < order.size(); ++i)
    {
        const auto it = m_moduleDeps.find(order[i]);
        if (it == m_moduleDeps.end()) continue;
        for (const std::string& d : it->second)
            if (inOrder.insert(d).second) order.push_back(d);
    }

    std::unordered_set<std::string> reloadPaths;
    for (const std::string& m : order)
    {
        // 旧い値を残したまま読み直す。成功したときだけキャッシュを差し替え、失敗したら旧版を使い続ける
        std::string err;
        luasandbox::RequireHost::ReloadResult rr;
        {
            const std::string label = m;
            scriptbudget::Guard budget(m_lua->lua_state(), &label, "load", &label);
            rr = m_require->Reload(m, err);
        }
        const auto users = m_moduleUsers.find(m);
        if (rr == luasandbox::RequireHost::ReloadResult::Failed)
        {
            const std::string msg = luasandbox::DescribeError(err);
            Logger::Error("Lua モジュールの読み直しに失敗しました（旧版のまま動かし続けます）: {}: {}", m, msg);
            m_lastError = msg;
            if (users != m_moduleUsers.end())
                for (const std::string& p : users->second)
                    m_reloadErrors[p] = "モジュール " + m + " の読み直しに失敗（旧版で動作中）: " + msg;
            continue;   // 使っているコンポーネントは作り直さない（作り直すと新しい版を要求して落ちる）
        }
        if (users != m_moduleUsers.end()) reloadPaths.insert(users->second.begin(), users->second.end());
        Logger::Info("Lua モジュールが書き換わりました: {}", m);
    }
    for (const std::string& p : reloadPaths) changed[p] = true;
}

// ---------------------------------------------------------------------------
// 状態を保つホットリロード（E-04）
// ---------------------------------------------------------------------------
bool ScriptEngine::ReloadScriptPreserving(entt::entity e)
{
    if (!m_scene || !m_lua) return false;
    auto& reg = m_scene->GetRegistry();
    if (!reg.valid(e)) return false;
    LuaScript* lsp = reg.try_get<LuaScript>(e);
    // まだ初期化前 / エラーで止まっている / パス無し: 引き継ぐ状態が無いので作り直し（呼び出し側が ReloadScript）
    if (!lsp || !lsp->env || !lsp->self || !lsp->started || lsp->loadError || lsp->scriptPath.empty()) return false;

    sol::state& lua = *m_lua;
    const std::string path = lsp->scriptPath;
    const std::uint32_t ownerId = static_cast<std::uint32_t>(entt::to_integral(e));
    const std::shared_ptr<sol::table> selfPtr = std::static_pointer_cast<sol::table>(lsp->self);

    // ファイルの中身（VFS。エディタではディスク）
    std::string text;
    {
        const std::vector<std::uint8_t> bytes = vfs::ReadAsset(path);
        if (!bytes.empty()) text.assign(bytes.begin(), bytes.end());
        else ReadDiskFile(luasandbox::PathFromUtf8(AssetsRoot()) / luasandbox::PathFromUtf8(path), text);
        // 読めない / 0 バイト（保存の途中）は「読めない」と同じ扱い。旧版のまま動かし続ける
        if (text.empty())
        {
            const std::string msg = "ファイルを読めない（空 / 保存の途中の可能性）: " + path;
            m_reloadErrors[path] = msg;
            m_lastError = msg;
            Logger::Error("Luaエラー（ホットリロード, entity={}）: {}", ownerId, msg);
            return true;   // 旧版のまま
        }
    }

    const std::vector<ScriptPropDef> oldSchema = GetPropertySchema(path);   // 値コピー（再解析で参照が無効になる）
    InvalidatePropertySchema(path);

    // 1) 新しい環境で .lua を再実行して新しい関数定義を得る。self は旧 self をそのまま見せる。
    auto newEnv = std::make_shared<sol::environment>(lua, sol::create, lua.globals());
    (*newEnv)["self"] = *selfPtr;

    std::size_t subsBefore = 0;
    if (const auto it = m_ownedSubs.find(ownerId); it != m_ownedSubs.end()) subsBefore = it->second.ids.size();

    // このリロードで新しく作られたタイマー / タスクだけを後で取り消せるように、現在の id を控える（購読の subsBefore と同じ考え方）
    sol::optional<sol::table> ownMark;
    {
        sol::protected_function mk = (*m_lua)["__owner_mark"];   // ★lua["..."] と書かない（グローバル公開 API の検査に当たる。これは内部関数）
        if (mk.valid())
        {
            sol::protected_function_result mr = mk();
            if (mr.valid() && mr.get_type() == sol::type::table) ownMark = mr.get<sol::table>();
        }
    }
    auto cancelNewTimersAndTasks = [&]() {
        if (!ownMark) return;
        sol::protected_function c = (*m_lua)["__owner_cancel_since"];
        if (c.valid()) c(ownerId, *ownMark);
    };

    std::string failure;
    {
        OwnerScope scope(m_currentOwner, e);   // トップレベルで張られたものもこのコンポーネントのもの
        scriptbudget::Guard budget(lua.lua_state(), &path, "load");   // 処理時間は "load"（トップレベル。require したモジュールの分も含む）
        auto result = lua.safe_script(text, *newEnv, sol::script_pass_on_error, "@" + path);
        if (!result.valid())
        {
            sol::error err = result;
            failure = luasandbox::DescribeError(err.what());
        }
    }
    if (!failure.empty())
    {
        // 構文 / 実行時エラー: 旧版をそのまま動かし続ける。直して保存すれば次の保存で適用される。
        // トップレベルが途中まで張った購読は取り消す（旧版の分が残るので二重になる）。
        if (const auto it = m_ownedSubs.find(ownerId); it != m_ownedSubs.end())
            while (it->second.ids.size() > subsBefore)
            {
                if (m_eventBus) m_eventBus->Off(it->second.ids.back());
                it->second.ids.pop_back();
            }
        cancelNewTimersAndTasks();   // 途中まで作ったタイマー / タスクも取り消す（旧版の分は残る）
        m_propSchemaCache[path] = oldSchema;   // 壊れたファイルを再解析した結果（空）で Inspector を空にしない
        m_reloadErrors[path] = failure;
        m_lastError = failure;
        Logger::Error("Luaエラー（ホットリロード, entity={} path={}）旧版のまま動かし続けます: {}", ownerId, path, failure);
        return true;
    }

    // 2) 宣言プロパティの差分（追加は既定値 / 削除は除去 / 型が変わったものは既定値で入れ直し）
    const std::vector<ScriptPropDef>& newSchema = GetPropertySchema(path);
    {
        sol::table selfT = *selfPtr;
        const LuaScript* cur = reg.valid(e) ? reg.try_get<LuaScript>(e) : nullptr;
        if (!cur) return true;   // トップレベルで自分を消した
        for (const ScriptPropDef& def : newSchema)
        {
            const sol::object v = selfT[def.name];
            if (v.get_type() == sol::type::lua_nil || !PropTypeMatches(v, def.type))
                InjectOneProp(selfT, reg, def, *cur);
        }
        for (const ScriptPropDef& old : oldSchema)
        {
            bool still = false;
            for (const ScriptPropDef& d : newSchema) if (d.name == old.name) { still = true; break; }
            if (!still) selfT[old.name] = sol::lua_nil;
        }
    }

    // 3) 購読・タイマー・タスクの扱い（ファイル冒頭の設計メモ）
    sol::object onReloadObj = newEnv->raw_get<sol::object>("OnReload");
    const bool hasOnReload = onReloadObj.get_type() == sol::type::function;
    if (hasOnReload)
    {
        ReleaseOwned(e);   // 旧版が張った分とトップレベルで張った分をまとめて解除。OnReload が張り直す
    }
    else if (const auto it = m_ownedSubs.find(ownerId); it != m_ownedSubs.end())
    {
        // 旧版の購読は残す。トップレベルが新しく張った分だけ取り消す（残すと旧版の分と二重になる）
        while (it->second.ids.size() > subsBefore)
        {
            if (m_eventBus) m_eventBus->Off(it->second.ids.back());
            it->second.ids.pop_back();
        }
        cancelNewTimersAndTasks();   // タイマー / タスクも同じ（旧版の分は残し、トップレベルが新しく作った分だけ取り消す）
    }

    // 4) 環境の付け替え（OnStart は呼ばない。次の UpdateAttachedScripts から新しい OnUpdate が呼ばれる）
    LuaScript* cur = reg.valid(e) ? reg.try_get<LuaScript>(e) : nullptr;
    if (!cur) return true;
    {
        // 新しい版に、旧版にあった OnUpdate / OnStart が無いと、黙って動かなくなる。気づけるよう警告する
        auto* oldEnv = cur->env ? static_cast<sol::environment*>(cur->env.get()) : nullptr;
        for (const char* fnName : { "OnUpdate", "OnStart" })
        {
            const bool had = oldEnv && oldEnv->raw_get<sol::object>(fnName).get_type() == sol::type::function;
            const bool has = newEnv->raw_get<sol::object>(fnName).get_type() == sol::type::function;
            if (had && !has)
                Logger::Warn("ホットリロード: {} の新しい版に {} がありません（旧版にはありました。消し忘れでなければ追加してください）", path, fnName);
        }
    }
    cur->env       = newEnv;
    cur->cbMask    = scriptcb::ComputeMask(newEnv.get());   // 新しい版が持つ OnFixedUpdate / OnLateUpdate / OnContact*
    NoteCallbackMask(cur->cbMask);
    cur->loadError = false;
    cur->errorMessage.clear();
    m_reloadErrors.erase(path);
    m_lastError.clear();
    if (const auto it = m_ownedSubs.find(ownerId); it != m_ownedSubs.end()) it->second.env = newEnv.get();

    // 5) OnReload(self)
    if (hasOnReload)
    {
        sol::protected_function fn = onReloadObj;
        OwnerScope scope(m_currentOwner, e);
        scriptbudget::Guard budget(lua.lua_state(), &path, "OnReload");
        auto r = fn(*selfPtr);
        if (!r.valid())
        {
            sol::error err = r;
            const std::string msg = luasandbox::DescribeError(err.what());
            m_lastError = msg;
            Logger::Error("Luaエラー（OnReload, entity={}）: {}", ownerId, msg);
            // 方針 A: OnReload のエラーでは loadError を立てない。新しい版の OnUpdate などは動き続け、
            // 次の保存も（restart に落ちて self を失わず）引き続き preserve で適用できる。
            // エラーは MCP の get_script_errors（reloadFailed）と Inspector に出す。
            m_reloadErrors[path] = "OnReload でエラー（新しい版は動作中・張り直しが済んでいない可能性）: " + msg;
        }
        if (const auto it = m_ownedSubs.find(ownerId); it != m_ownedSubs.end())
            if (const auto* now = reg.valid(e) ? reg.try_get<LuaScript>(e) : nullptr)
                it->second.env = now->env.get();
    }
    Logger::Info("LuaScript reloaded (state preserved): entity={} path={}{}", ownerId, path,
                 hasOnReload ? " (OnReload)" : "");
    return true;
}

} // namespace dx12e
