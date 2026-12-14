#include "editor/undo/GuidIndex.h"
#include "editor/undo/EntityRef.h"
#include "editor/UndoCore.h"

#include <random>
#include <unordered_map>

#include <entt/entt.hpp>

#include "ecs/components/EntityGuid.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"

namespace dx12e
{

static_assert(static_cast<entt::entity>(0xFFFFFFFFu) == static_cast<entt::entity>(entt::null),
              "EntityRef::hint の既定値は entt::null と同じでなければならない");

namespace
{
// ctx に置く実体。信号の受け口もここ（接続は registry の寿命と同じ。切断はしない: ctx が先に消えても
// registry の破棄中に信号は出ない）。
struct GuidIndexImpl
{
    std::unordered_map<u64, entt::entity> map;

    void OnSet(entt::registry& reg, entt::entity e)
    {
        const auto* g = reg.try_get<EntityGuid>(e);
        if (g && g->value != 0) map[g->value] = e;
    }
    void OnDestroy(entt::registry& reg, entt::entity e)
    {
        const auto* g = reg.try_get<EntityGuid>(e);
        if (!g || g->value == 0) return;
        const auto it = map.find(g->value);
        if (it != map.end() && it->second == e) map.erase(it);
    }
};

GuidIndexImpl& ImplOf(entt::registry& reg)
{
    if (auto* p = reg.ctx().find<GuidIndexImpl>()) return *p;
    auto& impl = reg.ctx().emplace<GuidIndexImpl>();
    reg.on_construct<EntityGuid>().connect<&GuidIndexImpl::OnSet>(impl);
    reg.on_update<EntityGuid>().connect<&GuidIndexImpl::OnSet>(impl);
    reg.on_destroy<EntityGuid>().connect<&GuidIndexImpl::OnDestroy>(impl);
    for (auto [e, g] : reg.view<const EntityGuid>().each())
        if (g.value != 0) impl.map[g.value] = e;
    return impl;
}
} // namespace

void GuidIndex::Rebuild(entt::registry& reg)
{
    auto& impl = ImplOf(reg);
    impl.map.clear();
    const auto& pool = reg.storage<EntityGuid>();
    impl.map.reserve(pool.size());
    for (auto [e, g] : reg.view<const EntityGuid>().each())
        if (g.value != 0) impl.map[g.value] = e;
}

entt::entity GuidIndex::Find(entt::registry& reg, u64 guid)
{
    if (guid == 0) return entt::null;
    auto& impl = ImplOf(reg);
    const auto it = impl.map.find(guid);
    if (it != impl.map.end())
    {
        const entt::entity e = it->second;
        if (reg.valid(e))
        {
            const auto* g = reg.try_get<EntityGuid>(e);
            if (g && g->value == guid) return e;
        }
        impl.map.erase(it);   // 古い（信号の外で書き換わった / 消えた）
    }
    // 索引に無い: EntityGuid::value の直接代入で遅れている場合に備えて 1 回だけ走査する。
    for (auto [e, g] : reg.view<const EntityGuid>().each())
        if (g.value == guid) { impl.map[guid] = e; return e; }
    return entt::null;
}

void GuidIndex::Note(entt::registry& reg, u64 guid, entt::entity e)
{
    if (guid == 0 || e == entt::null) return;
    ImplOf(reg).map[guid] = e;
}

size_t GuidIndex::Count(entt::registry& reg) { return ImplOf(reg).map.size(); }

u64 GuidIndex::Ensure(entt::registry& reg, entt::entity e)
{
    if (e == entt::null || !reg.valid(e)) return 0;
    if (const auto* g = reg.try_get<EntityGuid>(e); g && g->value != 0) return g->value;
    // 保存しないエンティティ（NameTag と Transform の両方を持たない。保存は BuildSceneJson がこの 2 つで拾う）には振らない。
    if (!reg.all_of<NameTag, Transform>(e)) return 0;
    static std::mt19937_64 rng{ std::random_device{}() };
    u64 v = 0;
    while (v == 0) v = rng();
    if (auto* g = reg.try_get<EntityGuid>(e)) g->value = v;
    else reg.emplace<EntityGuid>(e, EntityGuid{ v });
    Note(reg, v, e);
    return v;
}

// ── EntityRef ──
entt::entity EntityRef::Resolve(entt::registry& reg) const
{
    if (guid == 0)
    {
        if (hint != entt::null && reg.valid(hint)) return hint;
        hint = entt::null;
        return entt::null;
    }
    if (hint != entt::null && reg.valid(hint))
    {
        const auto* g = reg.try_get<EntityGuid>(hint);
        if (g && g->value == guid) return hint;
    }
    hint = GuidIndex::Find(reg, guid);
    return hint;
}

EntityRef MakeRef(entt::registry& reg, entt::entity e)
{
    EntityRef r;
    if (e == entt::null || !reg.valid(e)) { r.hint = e; return r; }
    r.guid = GuidIndex::Ensure(reg, e);
    r.hint = e;
    return r;
}

EntityRef AdoptRef(entt::registry& reg, entt::entity e, u64 want)
{
    if (e == entt::null || !reg.valid(e)) return EntityRef{};
    if (want != 0)
    {
        auto* g = reg.try_get<EntityGuid>(e);
        if (!g)                     reg.emplace<EntityGuid>(e, EntityGuid{ want });
        else if (g->value != want)  g->value = want;
        GuidIndex::Note(reg, want, e);
    }
    return MakeRef(reg, e);
}

EntityRef MakeRef(entt::registry* reg, entt::entity e)
{
    if (reg) return MakeRef(*reg, e);
    EntityRef r;
    r.hint = e;
    return r;
}

bool ClearUndoIfIdBound(UndoSystem& undo, std::initializer_list<const char*> extraNames)
{
    bool bound = RawIdCommandTag::Count().load() > 0;
    if (!bound && extraNames.size() > 0)
    {
        auto hit = [&](const std::vector<std::string>& names)
        {
            for (const auto& n : names)
                for (const char* x : extraNames)
                    if (x && n == x) return true;
            return false;
        };
        bound = hit(undo.RecentUndoNames(~size_t(0))) || hit(undo.RecentRedoNames(~size_t(0)));
    }
    if (bound) undo.Clear();
    return bound;
}

} // namespace dx12e
