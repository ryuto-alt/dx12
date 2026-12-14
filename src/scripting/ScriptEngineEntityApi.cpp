// ScriptEngine: Entity / Scene に足す Lua API の実装（E-12 / E-17。ScriptEntityApi.h）。
//   scene:entityById / findAll / instantiate、entity:getScript / send / setParent / getParent / children / destroy
// ScriptEngine.cpp の usertype から 1 行ずつ呼ばれる。ScriptEngine.cpp を太らせないための別 TU（D-10）。
#pragma warning(push)
#pragma warning(disable: 4100 4189 4244 4267 4996)
#define SOL_ALL_SAFETIES_ON 1
#include <sol/sol.hpp>
#pragma warning(pop)
static_assert(SOL_IS_ON(SOL_SAFE_FUNCTION_CALLS), "sol2 の安全チェックが ON であること（他の TU と揃える）");

#include "scripting/ScriptEntityApi.h"
#include "scripting/ScriptPayload.h"
#include "scripting/ScriptBudget.h"
#include "scripting/ScriptSandbox.h"

#include "core/AssetRelPath.h"
#include "core/Logger.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Tag.h"
#include "ecs/components/Transform.h"
#include <entt/entt.hpp>
#include "ecs/EditorFlags.h"
#include "editor/TransformMath.h"   // xform::Reparent（ワールド位置を保つ親替え。ヘッダオンリー）
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"

#include <algorithm>
#include <deque>
#include <set>
#include <unordered_set>

namespace dx12e
{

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

// ---- entity:send の配信待ち ----
struct Message
{
    entt::entity target = entt::null;
    std::string  name;
    std::vector<payload::Value> args;
};
struct MsgQueue
{
    std::deque<Message> q;
    bool flushing = false;
};
MsgQueue& GetMsg(std::shared_ptr<void>& slot)
{
    if (!slot) slot = std::make_shared<MsgQueue>();
    return *static_cast<MsgQueue*>(slot.get());
}

// ---- scene:instantiate の待ち ----
struct InstReq
{
    std::uint32_t id = 0;
    std::string   path;
    DirectX::XMFLOAT3 pos{0, 0, 0};
    DirectX::XMFLOAT3 rot{0, 0, 0};
    bool hasPos = false, hasRot = false;
    entt::entity owner = entt::null;   // 要求したコンポーネント（コールバックの所有者）
};
struct InstQueue
{
    std::vector<InstReq> q;
    std::uint32_t next = 1;
};
InstQueue& GetInst(std::shared_ptr<void>& slot)
{
    if (!slot) slot = std::make_shared<InstQueue>();
    return *static_cast<InstQueue*>(slot.get());
}

constexpr const char* kInstCbKey = "dx12e.inst.cbs";
constexpr std::size_t kMaxQueuedPerFrame = 4096;   // send / instantiate の待ち行列の上限（無限に積んでメモリを使い切らない）

// 配信中フラグの RAII（例外・早期 return でも必ず戻す）
struct FlushScope
{
    bool& flag;
    explicit FlushScope(bool& f) : flag(f) { flag = true; }
    ~FlushScope() { flag = false; }
    FlushScope(const FlushScope&) = delete;
    FlushScope& operator=(const FlushScope&) = delete;
};

bool ReadVec(const sol::object& v, DirectX::XMFLOAT3& dst)
{
    if (v.is<DirectX::XMFLOAT3>()) { dst = v.as<DirectX::XMFLOAT3>(); return true; }
    if (!v.is<sol::table>()) return false;
    const sol::table t = v.as<sol::table>();
    const sol::optional<float> nx = t["x"], ny = t["y"], nz = t["z"];
    const sol::optional<float> i1 = t[1],   i2 = t[2],   i3 = t[3];
    dst.x = nx ? *nx : (i1 ? *i1 : 0.0f);
    dst.y = ny ? *ny : (i2 ? *i2 : 0.0f);
    dst.z = nz ? *nz : (i3 ? *i3 : 0.0f);
    return true;
}

// "components/Health.lua" に "Health" / "Health.lua" / "components/Health.lua" が当たる
bool ScriptNameMatches(const std::string& path, const std::string& name)
{
    if (name.empty()) return true;
    if (path == name) return true;
    std::string base = path;
    if (const std::size_t s = base.find_last_of("/\\"); s != std::string::npos) base = base.substr(s + 1);
    if (base == name) return true;
    if (base.size() > 4 && base.compare(base.size() - 4, 4, ".lua") == 0 && base.substr(0, base.size() - 4) == name) return true;
    return false;
}

} // namespace

// ---------------------------------------------------------------------------
// scene:entityById / findAll
// ---------------------------------------------------------------------------
sol::object ScriptEntityApi::EntityById(ScriptEngine& se, sol::this_state ts, std::uint32_t id)
{
    sol::state_view L(ts);
    if (!se.m_scene) return sol::make_object(L, sol::lua_nil);
    entt::registry& reg = se.m_scene->GetRegistry();
    const entt::entity h = static_cast<entt::entity>(id);
    if (!reg.valid(h)) return sol::make_object(L, sol::lua_nil);   // 世代が違う（削除済みで id が再利用された）ものも弾く
    return sol::make_object(L, Entity(h, &reg));
}

sol::table ScriptEntityApi::FindAll(ScriptEngine& se, sol::this_state ts, const std::string& key)
{
    sol::state_view L(ts);
    sol::table out = L.create_table();
    if (!se.m_scene || key.empty()) return out;
    entt::registry& reg = se.m_scene->GetRegistry();
    std::unordered_set<entt::entity> seen;
    int i = 1;
    for (auto [e, nt] : reg.view<NameTag>().each())
        if (nt.name == key && seen.insert(e).second) out[i++] = Entity(e, &reg);
    for (auto [e, tg] : reg.view<Tag>().each())
        if (std::find(tg.tags.begin(), tg.tags.end(), key) != tg.tags.end() && seen.insert(e).second)
            out[i++] = Entity(e, &reg);
    return out;
}

// ---------------------------------------------------------------------------
// scene:instantiate
// ---------------------------------------------------------------------------
std::uint32_t ScriptEntityApi::Instantiate(ScriptEngine& se, sol::this_state ts, const std::string& path, sol::variadic_args va)
{
    sol::state_view L(ts);
    std::string norm;
    if (const auto pe = ValidateAssetRelPath(path, &norm, /*strict*/ true); pe != AssetRelPathError::None)
        throw sol::error("scene:instantiate: パスが使えない: " + path + "（" + AssetRelPathErrorText(pe) + "）");
    if (norm.size() < 8 || norm.compare(norm.size() - 7, 7, ".prefab") != 0)
        throw sol::error("scene:instantiate: .prefab のパスを指定する: " + path);

    InstReq req;
    req.path  = norm;
    req.owner = se.m_currentOwner;
    sol::function cb;
    // 位置は 1 番目、向きは 2 番目（nil で飛ばせる）。関数はどこにあってもコールバック。
    int index = 0;
    for (auto a : va)
    {
        sol::object o = a;
        const int i = index++;
        if (o.get_type() == sol::type::function) { cb = o.as<sol::function>(); continue; }
        DirectX::XMFLOAT3 v{};
        if (!ReadVec(o, v)) continue;
        if (i == 0)      { req.pos = v; req.hasPos = true; }
        else if (i == 1) { req.rot = v; req.hasRot = true; }
    }
    InstQueue& q = GetInst(se.m_instQueue);
    if (q.q.size() >= kMaxQueuedPerFrame)
        throw sol::error("scene:instantiate: 1 フレームに頼めるのは " + std::to_string(kMaxQueuedPerFrame) + " 件まで: " + path);
    req.id = q.next++;
    if (cb.valid())
    {
        sol::object cur = L.registry()[kInstCbKey];
        sol::table cbs;
        if (cur.get_type() == sol::type::table) cbs = cur.as<sol::table>();
        else { cbs = L.create_table(); L.registry()[kInstCbKey] = cbs; }
        cbs[req.id] = cb;
    }
    q.q.push_back(std::move(req));
    return q.q.back().id;
}

bool ScriptEngine::HasPendingInstantiates() const
{
    return m_instQueue && !static_cast<const InstQueue*>(m_instQueue.get())->q.empty();
}

int ScriptEngine::ProcessPendingInstantiates()
{
    if (!m_instQueue || !m_scene || !m_lua) return 0;
    std::vector<InstReq> reqs;
    reqs.swap(GetInst(m_instQueue).q);
    entt::registry& reg = m_scene->GetRegistry();
    sol::state& lua = *m_lua;
    int n = 0;
    for (const InstReq& r : reqs)
    {
        std::vector<entt::entity> all;
        const entt::entity root = SceneSerializer::InstantiatePrefab(*m_scene, ResolveAssetPath(r.path), m_assetsDir, &all);
        if (root != entt::null && reg.valid(root))
        {
            ++n;
            if (auto* tf = reg.try_get<Transform>(root))
            {
                if (r.hasPos) tf->position = r.pos;
                if (r.hasRot) { tf->rotation = r.rot; tf->useQuaternion = false; }
            }
        }
        else
        {
            Logger::Warn("scene:instantiate に失敗しました（プレハブを読めない）: {}", r.path);
        }

        // コールバック cb(entity)。失敗時は cb(nil, 理由)
        sol::object curCbs = lua.registry()[kInstCbKey];
        if (curCbs.get_type() != sol::type::table) continue;
        sol::table cbs = curCbs.as<sol::table>();
        sol::object cbObj = cbs[r.id];
        cbs[r.id] = sol::lua_nil;
        if (cbObj.get_type() != sol::type::function) continue;
        sol::protected_function fn = cbObj;
        const bool ownerAlive = r.owner != entt::null && reg.valid(r.owner) && reg.all_of<LuaScript>(r.owner);
        OwnerScope scope(m_currentOwner, ownerAlive ? r.owner : entt::null);
        const std::string label = "scene:instantiate のコールバック";
        // 処理時間は所有者のスクリプト（無ければ label）の "instantiate" に計上する
        const std::string* profScript = &label;
        std::string ownerScript;
        if (ownerAlive) { ownerScript = reg.get<LuaScript>(r.owner).scriptPath; if (!ownerScript.empty()) profScript = &ownerScript; }
        scriptbudget::Guard budget(lua.lua_state(), &label, "instantiate", profScript);
        sol::protected_function_result res = (root != entt::null && reg.valid(root))
            ? fn(Entity(root, &reg))
            : fn(sol::lua_nil, std::string("プレハブを読めない: ") + r.path);
        if (!res.valid())
        {
            sol::error err = res;
            Logger::Error("Luaエラー（scene:instantiate のコールバック）: {}", luasandbox::DescribeError(err.what()));
        }
    }
    return n;
}

// ---------------------------------------------------------------------------
// entity:getScript / send
// ---------------------------------------------------------------------------
sol::object ScriptEntityApi::GetScript(ScriptEngine& se, sol::this_state ts, Entity& e, const sol::optional<std::string>& name)
{
    sol::state_view L(ts);
    if (!se.m_scene || !e.IsValid()) return sol::make_object(L, sol::lua_nil);
    LuaScript* ls = se.m_scene->GetRegistry().try_get<LuaScript>(e.GetHandle());
    if (!ls || !ls->self || !ls->env || ls->loadError) return sol::make_object(L, sol::lua_nil);   // まだ OnStart 前 / 付いていない / 読み込み失敗
    if (name && !ScriptNameMatches(ls->scriptPath, *name)) return sol::make_object(L, sol::lua_nil);
    return sol::make_object(L, *static_cast<sol::table*>(ls->self.get()));
}

bool ScriptEntityApi::Send(ScriptEngine& se, Entity& e, const std::string& name, sol::variadic_args va)
{
    if (!se.m_scene || !e.IsValid()) return false;
    if (!se.m_scene->GetRegistry().all_of<LuaScript>(e.GetHandle())) return false;
    Message m;
    m.target = e.GetHandle();
    m.name   = name;
    for (auto a : va)
    {
        sol::object o = a;
        payload::Value v;
        std::string why;
        if (!payload::Capture(o, v, why))
            throw sol::error("entity:send(\"" + name + "\"): 引数が送れない: " + why);
        m.args.push_back(std::move(v));
    }
    MsgQueue& mq = GetMsg(se.m_msgQueue);
    if (mq.q.size() >= kMaxQueuedPerFrame)
        throw sol::error("entity:send(\"" + name + "\"): 1 フレームに送れるメッセージは " + std::to_string(kMaxQueuedPerFrame) + " 件まで（送り合いが止まっていない可能性）");
    mq.q.push_back(std::move(m));
    return true;
}

void ScriptEngine::FlushMessages()
{
    if (!m_msgQueue || !m_lua || !m_scene) return;
    MsgQueue& q = GetMsg(m_msgQueue);
    if (q.flushing) return;   // 配信中の send は外側のループが続けて配信する（再入しない）
    FlushScope flushScope(q.flushing);
    entt::registry& reg = m_scene->GetRegistry();
    sol::state& lua = *m_lua;
    int delivered = 0;
    while (!q.q.empty())
    {
        if (++delivered > 4096)
        {
            Logger::Warn("entity:send が止まりません（メッセージを送り合っている可能性）。残りを捨てます");
            q.q.clear();
            break;
        }
        Message m = std::move(q.q.front());
        q.q.pop_front();
        if (!reg.valid(m.target)) continue;
        LuaScript* ls = reg.try_get<LuaScript>(m.target);
        if (!ls || !ls->env || !ls->self || ls->loadError || !ls->enabled || eflags::IsDisabled(reg, m.target)) continue;
        auto* env  = static_cast<sol::environment*>(ls->env.get());
        auto* self = static_cast<sol::table*>(ls->self.get());
        sol::object fnObj = env->raw_get<sol::object>("OnMessage");   // raw_get: game.lua のグローバルを拾わない
        const std::string path = ls->scriptPath;
        if (fnObj.get_type() != sol::type::function)
        {
            static std::set<std::string> warned;
            if (warned.insert(path).second)
                Logger::Warn("entity:send(\"{}\"): {} に OnMessage(self, name, ...) がありません（メッセージは捨てました）", m.name, path);
            continue;
        }
        sol::protected_function fn = fnObj;
        sol::table selfCopy = *self;
        std::vector<sol::object> args;
        args.reserve(m.args.size());
        for (const payload::Value& v : m.args) args.push_back(payload::Push(sol::state_view(lua), v, &reg));

        OwnerScope scope(m_currentOwner, m.target);   // OnMessage の中で張った購読・タイマーはこのコンポーネントのもの
        const std::string label = path + " OnMessage";
        scriptbudget::Guard budget(lua.lua_state(), &label, "OnMessage", &path);   // 処理時間は受け手のスクリプトの "OnMessage"
        sol::protected_function_result r = fn(selfCopy, m.name, sol::as_args(args));
        if (!r.valid())
        {
            sol::error err = r;
            m_lastError = luasandbox::DescribeError(err.what());
            Logger::Error("Luaエラー（OnMessage \"{}\", entity={}）: {}", m.name,
                          static_cast<std::uint32_t>(entt::to_integral(m.target)), m_lastError);
        }
    }
}

// ---------------------------------------------------------------------------
// 親子・破棄
// ---------------------------------------------------------------------------
bool ScriptEntityApi::SetParent(ScriptEngine& se, Entity& e, const sol::object& parent, sol::optional<bool> keepWorld)
{
    if (!se.m_scene || !e.IsValid()) return false;
    entt::entity np = entt::null;
    if (parent.is<Entity>())
    {
        const Entity p = parent.as<Entity>();
        if (!p.IsValid()) return false;
        np = p.GetHandle();
    }
    else if (parent.get_type() != sol::type::lua_nil && parent.get_type() != sol::type::none)
    {
        throw sol::error("entity:setParent: 親は Entity か nil（親なし）を渡す");
    }
    return xform::Reparent(se.m_scene->GetRegistry(), e.GetHandle(), np, keepWorld.value_or(true));   // 循環・Transform 無しは false
}

sol::object ScriptEntityApi::GetParent(ScriptEngine& se, sol::this_state ts, Entity& e)
{
    sol::state_view L(ts);
    if (!se.m_scene || !e.IsValid()) return sol::make_object(L, sol::lua_nil);
    entt::registry& reg = se.m_scene->GetRegistry();
    const Transform* tf = reg.try_get<Transform>(e.GetHandle());
    if (!tf || tf->parent == entt::null || !reg.valid(tf->parent)) return sol::make_object(L, sol::lua_nil);
    // ヒエラルキーのフォルダ（整理専用）はスクリプトからは見えない: フォルダの上の、最初のフォルダでない親を返す
    const entt::entity p = eflags::EffectiveParent(reg, e.GetHandle());
    if (p == entt::null) return sol::make_object(L, sol::lua_nil);
    return sol::make_object(L, Entity(p, &reg));
}

sol::table ScriptEntityApi::Children(ScriptEngine& se, sol::this_state ts, Entity& e)
{
    sol::state_view L(ts);
    sol::table out = L.create_table();
    if (!se.m_scene || !e.IsValid()) return out;
    entt::registry& reg = se.m_scene->GetRegistry();
    std::vector<std::pair<int, entt::entity>> kids;
    const bool anyFolder = eflags::AnyOf<EditorFolder>(reg);
    for (auto [c, tf] : reg.view<Transform>().each())
    {
        if (tf.parent == e.GetHandle())
        {
            if (anyFolder && eflags::Self<EditorFolder>(reg, c)) continue;   // フォルダ自身は返さない（中身は下で拾う）
            kids.emplace_back(tf.siblingOrder, c);
        }
        else if (anyFolder && tf.parent != entt::null && !eflags::Self<EditorFolder>(reg, c)
                 && eflags::EffectiveParent(reg, c) == e.GetHandle())
            kids.emplace_back(tf.siblingOrder, c);   // フォルダの中の子は、フォルダを飛ばして e の子として返す
    }
    std::stable_sort(kids.begin(), kids.end(), [](const auto& a, const auto& b) {
        if (a.first != b.first) return a.first < b.first;
        return entt::to_integral(a.second) < entt::to_integral(b.second);
    });
    int i = 1;
    for (const auto& k : kids) out[i++] = Entity(k.second, &reg);
    return out;
}

void ScriptEntityApi::RemoveWithDescendants(Scene& scene, Entity e)
{
    if (!e.IsValid()) return;
    entt::registry& reg = scene.GetRegistry();
    // 子孫を集める（幅優先。循環があっても seen で止める）。消すのは後ろから＝子 → 親の順
    std::vector<entt::entity> order{ e.GetHandle() };
    std::unordered_set<entt::entity> seen{ e.GetHandle() };
    for (std::size_t i = 0; i < order.size(); ++i)
        for (auto [c, tf] : reg.view<Transform>().each())
            if (tf.parent == order[i] && seen.insert(c).second) order.push_back(c);
    for (auto it = order.rbegin(); it != order.rend(); ++it)
        if (reg.valid(*it)) scene.Remove(Entity(*it, &reg));   // OnDestroy の中で先に消されたものは飛ばす
}

void ScriptEntityApi::Destroy(ScriptEngine& se, Entity& e, const sol::object& delayObj)
{
    float delay = 0.0f;
    if (delayObj.valid() && delayObj.get_type() != sol::type::lua_nil && delayObj.get_type() != sol::type::none)
    {
        if (delayObj.get_type() != sol::type::number)
            throw sol::error("entity:destroy(delay): delay は秒数（数値）を渡す");
        delay = delayObj.as<float>();
    }
    if (!se.m_scene || !e.IsValid()) return;
    if (delay <= 0.0f)
    {
        RemoveWithDescendants(*se.m_scene, e);   // scene:remove(e) と同じ（子孫も。OnDestroy → 所有物の解除 → 破棄）
        return;
    }
    if (!se.m_lua) return;
    sol::protected_function later = (*se.m_lua)["__destroy_later"];   // ScriptCallStyle の隣（bind/CallStyle.cpp）で定義
    if (later.valid()) later(e, delay);
}

} // namespace dx12e
