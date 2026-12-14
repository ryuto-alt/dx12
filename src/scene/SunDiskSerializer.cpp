// SunDisk のシリアライザ登録（W2-C9）。ComponentSerializerList.inc の lane-C ブロックから呼ばれる。
//   JSON のキーは "sunDisk" {angularDiameterDeg, linkPenumbra}。
#include "scene/ComponentSerializerRegistry.h"

#include <nlohmann/json.hpp>

#include "ecs/components/SunDisk.h"

namespace dx12e
{
namespace
{
bool SdHas(const entt::registry& r, entt::entity e) { return r.try_get<SunDisk>(e) != nullptr; }

void SdSave(const entt::registry& r, entt::entity e, Archive& out)
{
    const SunDisk& s = r.get<SunDisk>(e);
    out.PutF32("angularDiameterDeg", s.angularDiameterDeg);
    out.PutBool("linkPenumbra", s.linkPenumbra);
}

void SdLoad(entt::registry& r, entt::entity e, Archive& in)
{
    SunDisk s;
    in.GetF32("angularDiameterDeg", s.angularDiameterDeg);
    in.GetBool("linkPenumbra", s.linkPenumbra);
    s.angularDiameterDeg = std::clamp(s.angularDiameterDeg == s.angularDiameterDeg ? s.angularDiameterDeg : 0.5357f, SunDisk::kMinDeg, SunDisk::kMaxDeg);
    r.emplace_or_replace<SunDisk>(e, s);
}

void SdRemove(entt::registry& r, entt::entity e) { r.remove<SunDisk>(e); }
} // namespace

void RegisterSunDiskSerializer(std::vector<ComponentSerializer>& out)
{
    ComponentSerializer cs;
    cs.typeName = "sunDisk";
    cs.has      = &SdHas;
    cs.save     = &SdSave;
    cs.load     = &SdLoad;
    cs.remove   = &SdRemove;
    out.push_back(cs);
}

} // namespace dx12e
