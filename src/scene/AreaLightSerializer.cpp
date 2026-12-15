// AreaLight のシリアライザ登録（W3-C4）。ComponentSerializerList.inc の lane-C ブロックから呼ばれる。
//   JSON のキーは "areaLight" {shape, color, intensity, width, height, barnDoorAngle, barnDoorLength, twoSided, castShadows,
//   visibleInReflections, rangeOverride}。付いていないエンティティには何も書かない（既存シーンのバイト列は不変）。
#include "scene/ComponentSerializerRegistry.h"

#include <string>

#include "ecs/components/AreaLight.h"

namespace dx12e
{
namespace
{
bool AlHas(const entt::registry& r, entt::entity e) { return r.try_get<AreaLight>(e) != nullptr; }

void AlSave(const entt::registry& r, entt::entity e, Archive& out)
{
    const AreaLight& a = r.get<AreaLight>(e);
    out.PutStr("shape", AreaLightShapeName(a.shape));
    const float c[3] = {a.color.x, a.color.y, a.color.z};
    out.PutF32s("color", c, 3);
    out.PutF32("intensity", a.intensity);
    out.PutF32("width", a.width);
    out.PutF32("height", a.height);
    out.PutF32("barnDoorAngle", a.barnDoorAngleDeg);
    out.PutF32("barnDoorLength", a.barnDoorLength);
    out.PutBool("twoSided", a.twoSided);
    out.PutBool("castShadows", a.castShadows);
    out.PutBool("visibleInReflections", a.visibleInReflections);
    out.PutF32("rangeOverride", a.rangeOverride);
}

void AlLoad(entt::registry& r, entt::entity e, Archive& in)
{
    AreaLight a;
    std::string shape;
    if (in.GetStr("shape", shape)) ParseAreaLightShape(shape.c_str(), a.shape);
    float c[3] = {a.color.x, a.color.y, a.color.z};
    if (in.GetF32s("color", c, 3)) a.color = {c[0], c[1], c[2]};
    in.GetF32("intensity", a.intensity);
    in.GetF32("width", a.width);
    in.GetF32("height", a.height);
    in.GetF32("barnDoorAngle", a.barnDoorAngleDeg);
    in.GetF32("barnDoorLength", a.barnDoorLength);
    in.GetBool("twoSided", a.twoSided);
    in.GetBool("castShadows", a.castShadows);
    in.GetBool("visibleInReflections", a.visibleInReflections);
    in.GetF32("rangeOverride", a.rangeOverride);
    a.intensity         = a.Intensity();
    a.width             = a.Width();
    a.height            = a.Height();
    a.barnDoorAngleDeg  = a.BarnAngleDeg();
    a.barnDoorLength    = a.BarnLength();
    a.rangeOverride     = AreaLight::Clean(a.rangeOverride, 0.0f, 1000.0f, 0.0f);
    r.emplace_or_replace<AreaLight>(e, a);
}

void AlRemove(entt::registry& r, entt::entity e) { r.remove<AreaLight>(e); }
} // namespace

void RegisterAreaLightSerializer(std::vector<ComponentSerializer>& out)
{
    ComponentSerializer cs;
    cs.typeName = "areaLight";
    cs.has      = &AlHas;
    cs.save     = &AlSave;
    cs.load     = &AlLoad;
    cs.remove   = &AlRemove;
    out.push_back(cs);
}

} // namespace dx12e
