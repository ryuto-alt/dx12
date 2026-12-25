// VfxComponent のシリアライザ登録（W1-BD4）。ComponentSerializerList.inc の lane-B ブロックから呼ばれる。
//   JSON のキーは "vfx"。既定値のフィールドは書かない（既存のシーンの diff を増やさない）。
#include "scene/ComponentSerializerRegistry.h"

#include <nlohmann/json.hpp>

#include "ecs/components/VfxComponent.h"

namespace dx12e
{
namespace
{
bool VfxHas(const entt::registry& r, entt::entity e) { return r.all_of<VfxComponent>(e); }

void VfxSave(const entt::registry& r, entt::entity e, Archive& out)
{
    const VfxComponent& v = r.get<VfxComponent>(e);
    out.PutStr("asset", v.asset);
    if (!v.autoplay)         out.PutBool("autoplay", false);
    if (v.timeScale != 1.0f) out.PutF32("timeScale", v.timeScale);
    if (v.seed != 0)         out.PutU32("seed", v.seed);
    if (v.lights)            out.PutBool("lights", true);
    if (v.screen)            out.PutBool("screen", true);
}

void VfxLoad(entt::registry& r, entt::entity e, Archive& in)
{
    VfxComponent v;
    in.GetStr("asset", v.asset);
    in.GetBool("autoplay", v.autoplay);
    in.GetF32("timeScale", v.timeScale);
    in.GetU32("seed", v.seed);
    in.GetBool("lights", v.lights);
    in.GetBool("screen", v.screen);
    r.emplace_or_replace<VfxComponent>(e, std::move(v));
}

void VfxRemove(entt::registry& r, entt::entity e) { r.remove<VfxComponent>(e); }
} // namespace

void RegisterVfxComponentSerializer(std::vector<ComponentSerializer>& out)
{
    ComponentSerializer cs;
    cs.typeName = "vfx";
    cs.has      = &VfxHas;
    cs.save     = &VfxSave;
    cs.load     = &VfxLoad;
    cs.remove   = &VfxRemove;
    out.push_back(cs);
}

} // namespace dx12e
