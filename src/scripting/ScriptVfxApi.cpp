// Lua の fx:spawn の実装（ScriptVfxApi.h）。
//   絵は VfxComponent を持つ普通のエンティティ（VfxSystem が描く）。ここは当たりの時刻と片づけだけを受け持つ。
//   時計は VfxSystem と同じ dt（vfx::Host::frameDt）× timeScale。GPU の結果は見ないので、画面外でも当たりは届く。
#pragma warning(push)
#pragma warning(disable: 4100 4189 4244 4267 4996)
#define SOL_ALL_SAFETIES_ON 1
#include <sol/sol.hpp>
#pragma warning(pop)
static_assert(SOL_IS_ON(SOL_SAFE_FUNCTION_CALLS), "sol2 の安全チェックが ON であること（他の TU と揃える）");

#include "scripting/ScriptVfxApi.h"

#include "core/Logger.h"
#include "core/vfs/Vfs.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"
#include "ecs/components/VfxComponent.h"
#include "renderer/vfx/VfxAsset.h"
#include "renderer/vfx/VfxAssetPath.h"
#include "renderer/vfx/VfxLayerMath.h"
#include "renderer/vfx/VfxRuntime.h"
#include "renderer/vfx/VfxTypes.h"
#include "scene/Scene.h"
#include "scripting/ScriptBudget.h"
#include "scripting/ScriptEntityApi.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dx12e
{
namespace
{
constexpr size_t kMaxShots = 256;   // 同時に再生できる数（粒子の統計の枠と同じ）

// 1 つの .uvfx から要るものだけ（Play の間は使い回す）
struct ShotAsset
{
    bool  loop = false;
    float duration = 0.0f;
    float tail = 0.0f;   // duration の後に粒子が残る秒数
    std::vector<vfx::EventDesc> events;
};

struct Shot
{
    entt::entity entity = entt::null;
    entt::entity owner = entt::null;   // fx:spawn を呼んだコンポーネント（null = game.lua）
    std::shared_ptr<const ShotAsset> asset;
    double time = 0.0;
    double end = -1.0;                 // この時刻で消す（負 = 消さない）
    bool   started = false;
    sol::main_protected_function onEvent;
};

struct Shots
{
    std::vector<Shot> list;
    std::unordered_map<std::string, std::shared_ptr<const ShotAsset>> assets;
    u32 serial = 0;
};

Shots* Of(const std::shared_ptr<void>& p) { return static_cast<Shots*>(p.get()); }

std::vector<u8> ReadBytes(const std::string& rel)
{
    const vfx::Host& h = vfx::Runtime::Get().GetHost();
    return h.readAsset ? h.readAsset(h.user, rel) : vfs::ReadAsset(rel);
}

std::shared_ptr<const ShotAsset> Load(Shots& s, const std::string& path, std::string& err)
{
    if (const auto it = s.assets.find(path); it != s.assets.end()) return it->second;
    const std::vector<u8> bytes = ReadBytes(path);
    if (bytes.empty()) { err = "ファイルを読めません: " + path; return nullptr; }
    const vfx::ParseResult pr = vfx::ParseUvfx(std::string(bytes.begin(), bytes.end()));
    if (!pr.ok) { err = path + ": " + pr.error; return nullptr; }
    auto a = std::make_shared<ShotAsset>();
    a->loop = pr.asset.loop;
    a->duration = pr.asset.duration;
    a->events = pr.asset.events;
    for (const vfx::EmitterDesc& em : pr.asset.emitters)
    {
        vfx::CompiledEmitter ce; std::string ceErr;
        if (vfx::CompileEmitter(em, ce, ceErr)) a->tail = (std::max)(a->tail, em.spawn.startDelay + ce.maxLife);
    }
    s.assets.emplace(path, a);
    return a;
}
} // namespace

void ScriptVfxApi::Begin(ScriptEngine& se)
{
    End(se);
    vfx::Runtime::Get().SetScreenAmount(1.0f);
    se.m_vfxShots = std::make_shared<Shots>();
}

void ScriptVfxApi::End(ScriptEngine& se)
{
    const std::shared_ptr<void> hold = std::move(se.m_vfxShots);   // 先に外す（Remove のフックから戻ってきても空）
    se.m_vfxShots.reset();
    Shots* s = Of(hold);
    if (!s || !se.m_scene) return;
    entt::registry& reg = se.m_scene->GetRegistry();
    for (const Shot& sh : s->list)
        if (reg.valid(sh.entity)) reg.destroy(sh.entity);   // Lua の OnDestroy は呼ばない（停止の後始末）
}

void ScriptVfxApi::ReleaseOwner(ScriptEngine& se, entt::entity e)
{
    if (Shots* s = Of(se.m_vfxShots); s && e != entt::null)
        for (Shot& sh : s->list)
            if (sh.owner == e) sh.onEvent = sol::lua_nil;
}

sol::object ScriptVfxApi::Spawn(ScriptEngine& se, sol::this_state ts, const sol::object& opts)
{
    sol::state_view lua(ts);
    const auto fail = [&](const std::string& why) -> sol::object
    {
        Logger::Warn("fx:spawn: {}", why);
        return sol::make_object(lua, sol::lua_nil);
    };
    Shots* s = Of(se.m_vfxShots);
    if (!s || !se.m_scene) return fail("Play 中だけ使えます");
    if (!opts.is<sol::table>()) return fail("表を渡してください（例: fx:spawn{ asset=\"p_torch\", x=0, y=1, z=0 }）");
    const sol::table t = opts.as<sol::table>();
    const std::string name = t.get_or("asset", std::string());
    if (name.empty()) return fail("asset（プリセット名か assets 相対の .uvfx）が要ります");
    if (name.find("..") != std::string::npos || name.find(':') != std::string::npos || name[0] == '/')
        return fail("asset は assets の中の相対パスで指定してください: " + name);
    if (s->list.size() >= kMaxShots) return fail("同時に再生できるのは " + std::to_string(kMaxShots) + " 個までです");
    const std::string path = vfx::ResolveAssetPath(name, ReadBytes);
    if (path.empty()) return fail("プリセットが見つかりません: " + name);
    std::string err;
    std::shared_ptr<const ShotAsset> a = Load(*s, path, err);
    if (!a) return fail(err);

    entt::registry& reg = se.m_scene->GetRegistry();
    const entt::entity e = reg.create();
    reg.emplace<NameTag>(e, NameTag{ t.get_or("name", "fx_" + vfx::AssetStem(path)) });
    Transform tf;
    tf.position = { t.get_or("x", 0.0f), t.get_or("y", 0.0f), t.get_or("z", 0.0f) };
    tf.rotation = { t.get_or("pitch", 0.0f), t.get_or("yaw", 0.0f), t.get_or("roll", 0.0f) };
    const float scale = t.get_or("scale", 1.0f);
    tf.scale = { scale, scale, scale };
    reg.emplace<Transform>(e, tf);
    VfxComponent vc;
    vc.asset = path;
    vc.timeScale = (std::max)(0.0f, t.get_or("timeScale", 1.0f));
    vc.seed = t.get_or("seed", (++s->serial) * 0x85EBCA6Bu);   // 続けて出しても同じ形にならない（出した順だけで決まる）
    vc.lights = t.get_or("lights", true);
    vc.screen = t.get_or("screen", true);
    reg.emplace<VfxComponent>(e, std::move(vc));

    Shot sh;
    sh.entity = e;
    sh.owner = se.m_currentOwner;
    if (!a->loop && a->duration > 0.0f) sh.end = static_cast<double>(a->duration) + a->tail;
    if (const sol::optional<double> life = t["life"]; life && *life >= 0.0) sh.end = *life;
    if (const sol::object fn = t["onEvent"]; fn.is<sol::function>()) sh.onEvent = fn.as<sol::function>();
    sh.asset = std::move(a);
    s->list.push_back(std::move(sh));
    return sol::make_object(lua, Entity(e, &reg));
}

bool ScriptVfxApi::SetTimeScale(ScriptEngine& se, const Entity& e, float s)
{
    if (!se.m_scene) return false;
    entt::registry& reg = se.m_scene->GetRegistry();
    VfxComponent* vc = reg.valid(e.GetHandle()) ? reg.try_get<VfxComponent>(e.GetHandle()) : nullptr;
    if (!vc) return false;
    vc->timeScale = std::isfinite(s) ? (std::max)(0.0f, s) : 1.0f;
    return true;
}

int ScriptVfxApi::Preload(const sol::object& list)
{
    std::vector<std::string> names;
    if (list.is<std::string>()) names.push_back(list.as<std::string>());
    else if (list.is<sol::table>())
        for (const auto& kv : list.as<sol::table>()) if (kv.second.is<std::string>()) names.push_back(kv.second.as<std::string>());
    int n = 0;
    for (const std::string& name : names)
    {
        const bool inside = !name.empty() && name.find("..") == std::string::npos && name.find(':') == std::string::npos && name[0] != '/';
        const std::string path = inside ? vfx::ResolveAssetPath(name, ReadBytes) : std::string();
        if (path.empty()) { Logger::Warn("fx:preload: プリセットが見つかりません: {}", name); continue; }
        vfx::Runtime::Get().RequestPreload({ path, true });
        ++n;
    }
    return n;
}

void ScriptVfxApi::Tick(ScriptEngine& se, float dt)
{
    const std::shared_ptr<void> hold = se.m_vfxShots;
    Shots* s = Of(hold);
    if (!s || s->list.empty() || !se.m_scene || !se.m_lua) return;
    entt::registry& reg = se.m_scene->GetRegistry();
    // 絵と同じ時計。決定論のコマ送り中は絵の時計が止まる（0）ので、そのときだけスクリプトの dt で当たりを進める
    const vfx::Host& host = vfx::Runtime::Get().GetHost();
    const float hostDt = host.frameDt ? host.frameDt(host.user) : 0.0f;
    const double base = hostDt > 0.0f ? hostDt : dt / vfx::Runtime::Get().ScreenTimeScale();   // 絵の時計は screen の timeScale で遅くならない

    struct Call { sol::main_protected_function fn; entt::entity entity, owner; vfx::EventDesc ev; DirectX::XMFLOAT3 pos; float radius; };
    std::vector<Call> calls;
    std::vector<entt::entity> done;
    for (Shot& sh : s->list)
    {
        const VfxComponent* vc = reg.valid(sh.entity) ? reg.try_get<VfxComponent>(sh.entity) : nullptr;
        if (!vc) { sh.entity = entt::null; continue; }   // スクリプトが先に消した: 残りの当たりは来ない
        const double t0 = sh.started ? sh.time : -1.0;
        sh.started = true;
        sh.time += (std::min)(base * (std::max)(0.0f, vc->timeScale), static_cast<double>(vfx::kMaxLiveDt));
        if (sh.onEvent.valid() && !sh.asset->events.empty())
        {
            const DirectX::XMMATRIX w = ComputeWorldMatrix(reg, sh.entity);
            const float scale = std::cbrt(std::fabs(DirectX::XMVectorGetX(DirectX::XMMatrixDeterminant(w))));
            for (const vfx::EventDesc& ev : sh.asset->events)
            {
                if (vfx::EventCount(sh.time, sh.asset->loop, sh.asset->duration, ev.t) <= vfx::EventCount(t0, sh.asset->loop, sh.asset->duration, ev.t)) continue;
                Call c{ sh.onEvent, sh.entity, sh.owner, ev, {}, ev.radius * scale };
                DirectX::XMStoreFloat3(&c.pos, DirectX::XMVector3Transform(DirectX::XMVectorSet(ev.offset[0], ev.offset[1], ev.offset[2], 1.0f), w));
                calls.push_back(std::move(c));
            }
        }
        if (sh.end >= 0.0 && sh.time >= sh.end) { done.push_back(sh.entity); sh.entity = entt::null; }
    }
    std::erase_if(s->list, [](const Shot& sh) { return sh.entity == entt::null; });

    // ここから Lua が走る（中で fx:spawn や scene:remove をしてもよい。s->list はもう回していない）
    static const std::string kLabel = "fx:spawn の onEvent";
    for (const Call& c : calls)
    {
        if (c.owner != entt::null && !reg.valid(c.owner)) continue;   // 先の当たりで所有者が消えた
        const entt::entity prevOwner = se.m_currentOwner;
        se.m_currentOwner = c.owner;
        {
            scriptbudget::Guard budget(se.m_lua->lua_state(), &kLabel, "fx.event");
            sol::table ev = se.m_lua->create_table();
            ev["name"] = c.ev.name;
            ev["x"] = c.pos.x; ev["y"] = c.pos.y; ev["z"] = c.pos.z;
            ev["radius"] = c.radius;
            if (reg.valid(c.entity)) ev["entity"] = Entity(c.entity, &reg);
            const auto r = c.fn(ev);
            if (!r.valid())
            {
                const sol::error err = r;
                se.ReportAsyncError("fx", c.owner, "fx:spawn の当たり「" + c.ev.name + "」: " + err.what());
            }
        }
        se.m_currentOwner = prevOwner;
    }
    for (const entt::entity e : done)
        if (reg.valid(e)) ScriptEntityApi::RemoveWithDescendants(*se.m_scene, Entity(e, &reg));
}

} // namespace dx12e
