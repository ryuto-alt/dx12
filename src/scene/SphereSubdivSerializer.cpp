// SphereSubdiv のシリアライザ登録（W1-C13）。ComponentSerializerList.inc の lane-C ブロックから呼ばれる。
//   JSON のキーは "sphereSubdiv" {slices, stacks}。従来値（16x16）のときは書かない＝旧シーンの diff を増やさない。
#include "scene/ComponentSerializerRegistry.h"

#include <nlohmann/json.hpp>

#include "ecs/components/SphereSubdiv.h"

namespace dx12e
{
namespace
{
bool SubHas(const entt::registry& r, entt::entity e)
{
    const SphereSubdiv* s = r.try_get<SphereSubdiv>(e);
    return s && (s->slices != 16u || s->stacks != 16u);
}

void SubSave(const entt::registry& r, entt::entity e, Archive& out)
{
    const SphereSubdiv& s = r.get<SphereSubdiv>(e);
    out.PutU32("slices", s.slices);
    out.PutU32("stacks", s.stacks);
}

void SubLoad(entt::registry& r, entt::entity e, Archive& in)
{
    SphereSubdiv s;
    in.GetU32("slices", s.slices);
    in.GetU32("stacks", s.stacks);
    // 極端な値でメッシュを作らない（既存の SpawnSphere の下限と、頂点数の上限）。
    if (s.slices < 3u) s.slices = 3u;
    if (s.stacks < 2u) s.stacks = 2u;
    if (s.slices > 256u) s.slices = 256u;
    if (s.stacks > 256u) s.stacks = 256u;
    s.applied = false;   // SpawnSphere は 16x16 で作ってある。次のフレーム境界で作り直す
    r.emplace_or_replace<SphereSubdiv>(e, s);
}

void SubRemove(entt::registry& r, entt::entity e) { r.remove<SphereSubdiv>(e); }
} // namespace

void RegisterSphereSubdivSerializer(std::vector<ComponentSerializer>& out)
{
    ComponentSerializer cs;
    cs.typeName = "sphereSubdiv";
    cs.has      = &SubHas;
    cs.save     = &SubSave;
    cs.load     = &SubLoad;
    cs.remove   = &SubRemove;
    out.push_back(cs);
}

} // namespace dx12e
