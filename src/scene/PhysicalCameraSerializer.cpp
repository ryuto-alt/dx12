// PhysicalCameraComponent のシリアライザ登録（W3-B0）。ComponentSerializerList.inc の lane-B ブロックから呼ばれる。
//   JSON のキーは "physicalCamera"。VfxComponentSerializer.cpp と同じ形。既定値のフィールドは書かない
//   （"enabled" だけは、空のオブジェクトにならないよう常に書く）。コンポーネントの無いエンティティは何も書かない。
#include "scene/ComponentSerializerRegistry.h"

#include <nlohmann/json.hpp>

#include "ecs/components/PhysicalCamera.h"

namespace dx12e
{
namespace
{
bool PcHas(const entt::registry& r, entt::entity e) { return r.all_of<PhysicalCameraComponent>(e); }

void PcSave(const entt::registry& r, entt::entity e, Archive& out)
{
    const PhysicalCameraComponent& c = r.get<PhysicalCameraComponent>(e);
    const PhysicalCameraComponent d{};
    out.PutBool("enabled", c.enabled);
    if (c.sensorW != d.sensorW)   out.PutF32("sensorW", c.sensorW);
    if (c.sensorH != d.sensorH)   out.PutF32("sensorH", c.sensorH);
    if (c.focalMm != d.focalMm)   out.PutF32("focalMm", c.focalMm);
    if (c.fStop != d.fStop)       out.PutF32("fStop", c.fStop);
    if (c.shutterS != d.shutterS) out.PutF32("shutterS", c.shutterS);
    if (c.iso != d.iso)           out.PutF32("iso", c.iso);
    if (c.blades != d.blades)     out.PutI32("blades", c.blades);
    if (c.bladeCurvature != d.bladeCurvature)       out.PutF32("bladeCurvature", c.bladeCurvature);
    if (c.bladeRotationDeg != d.bladeRotationDeg)   out.PutF32("bladeRotationDeg", c.bladeRotationDeg);
    if (c.anamorphic != d.anamorphic)               out.PutF32("anamorphic", c.anamorphic);
    if (c.focusDist != d.focusDist)                 out.PutF32("focusDist", c.focusDist);
    if (c.focusEntityGuid != d.focusEntityGuid)     out.PutU64("focusEntityGuid", c.focusEntityGuid);
    if (c.driveExposure != d.driveExposure)         out.PutBool("driveExposure", c.driveExposure);
    if (c.driveDof != d.driveDof)                   out.PutBool("driveDof", c.driveDof);
    if (c.driveMotionBlur != d.driveMotionBlur)     out.PutBool("driveMotionBlur", c.driveMotionBlur);
}

void PcLoad(entt::registry& r, entt::entity e, Archive& in)
{
    PhysicalCameraComponent c;
    in.GetBool("enabled", c.enabled);
    in.GetF32("sensorW", c.sensorW);
    in.GetF32("sensorH", c.sensorH);
    in.GetF32("focalMm", c.focalMm);
    in.GetF32("fStop", c.fStop);
    in.GetF32("shutterS", c.shutterS);
    in.GetF32("iso", c.iso);
    int32_t blades = c.blades;
    if (in.GetI32("blades", blades)) c.blades = blades;
    in.GetF32("bladeCurvature", c.bladeCurvature);
    in.GetF32("bladeRotationDeg", c.bladeRotationDeg);
    in.GetF32("anamorphic", c.anamorphic);
    in.GetF32("focusDist", c.focusDist);
    uint64_t guid = c.focusEntityGuid;
    if (in.GetU64("focusEntityGuid", guid)) c.focusEntityGuid = guid;
    in.GetBool("driveExposure", c.driveExposure);
    in.GetBool("driveDof", c.driveDof);
    in.GetBool("driveMotionBlur", c.driveMotionBlur);
    r.emplace_or_replace<PhysicalCameraComponent>(e, c);
}

void PcRemove(entt::registry& r, entt::entity e) { r.remove<PhysicalCameraComponent>(e); }
} // namespace

void RegisterPhysicalCameraSerializer(std::vector<ComponentSerializer>& out)
{
    ComponentSerializer cs;
    cs.typeName = "physicalCamera";
    cs.has      = &PcHas;
    cs.save     = &PcSave;
    cs.load     = &PcLoad;
    cs.remove   = &PcRemove;
    out.push_back(cs);
}

} // namespace dx12e
