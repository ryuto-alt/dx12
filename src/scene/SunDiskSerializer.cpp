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

void SdSave(const entt::registry& r, entt::entity e, nlohmann::json& out)
{
    const SunDisk& s = r.get<SunDisk>(e);
    out = nlohmann::json::object();
    out["angularDiameterDeg"] = s.angularDiameterDeg;
    out["linkPenumbra"]       = s.linkPenumbra;
}

void SdLoad(entt::registry& r, entt::entity e, const nlohmann::json& in)
{
    SunDisk s;
    if (in.is_object())
    {
        if (in.contains("angularDiameterDeg") && in["angularDiameterDeg"].is_number()) s.angularDiameterDeg = in["angularDiameterDeg"].get<f32>();
        if (in.contains("linkPenumbra") && in["linkPenumbra"].is_boolean()) s.linkPenumbra = in["linkPenumbra"].get<bool>();
    }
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
