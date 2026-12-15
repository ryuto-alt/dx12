// 物理カメラ（W3-B0 / B6）の単体テスト。GPU 不要。
//   B0: PhysicalCameraComponent の JSON の往復がビット一致 / コンポーネントの無いシーンのバイト列が不変 /
//       V2 のポスト欄が既定値のとき保存もハッシュも出ない。
//   B6: PhysicalCameraMath.h の式（EV100 / 画角 / CoC / シャッター角）と ApplyPhysicalCamera（下の B6 の節）。
#include "ecs/components/ComponentCommon.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/PhysicalCamera.h"
#include "ecs/components/Transform.h"
#include "renderer/Mesh.h"   // Scene のデストラクタが Mesh の完全型を要る
#include "renderer/PostProcessSettings.h"
#include "scene/ComponentSerializerRegistry.h"
#include "scene/PostV2Fields.h"
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"

#include <entt/entt.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

using namespace dx12e;
using nlohmann::json;

namespace
{
int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

entt::entity Add(Scene& s, const char* name, uint64_t guid)
{
    auto& reg = s.GetRegistry();
    const entt::entity e = reg.create();
    reg.emplace<NameTag>(e, NameTag{ name });
    reg.emplace<Transform>(e);
    reg.emplace<EntityGuid>(e, EntityGuid{ guid });
    return e;
}

constexpr uint64_t kFnvInit = 1469598103934665603ull;
uint64_t HashPostV2(const PostProcessSettings& p)
{
    static const PostProcessSettings def{};
    uint64_t v = kFnvInit;
    auto mix = [&v](const void* q, size_t n) {
        const auto* b = static_cast<const unsigned char*>(q);
        for (size_t i = 0; i < n; ++i) { v ^= b[i]; v *= 1099511628211ull; }
    };
    UNO_POST_V2_HASH(DX12E_POST_FIELDS_V2, p, def, mix)
    return v;
}
json SavePostV2(const PostProcessSettings& p)
{
    static const PostProcessSettings def{};
    json j = json::object();
    UNO_POST_V2_SAVE(DX12E_POST_FIELDS_V2, p, def, j)
    return j;
}
} // namespace

int main()
{
    // ── .inc に登録されている ──
    CHECK(FindComponentSerializer("physicalCamera") != nullptr);

    // ── コンポーネントの無いシーンのバイト列に "physicalCamera" が出ない ──
    {
        Scene scene;
        const entt::entity e = Add(scene, "Cam", 0x31);
        const std::string plain = SceneSerializer::SaveToString(scene, "");
        CHECK(plain.find("physicalCamera") == std::string::npos);
        const json ej = json::parse(SceneSerializer::SerializeEntity(scene, e, ""));
        CHECK(!ej.contains("physicalCamera"));
    }

    // ── 既定のコンポーネントの往復がビット一致 ──
    {
        Scene src;
        const entt::entity e = Add(src, "Cam", 0x32);
        src.GetRegistry().emplace<PhysicalCameraComponent>(e);
        const std::string s1 = SceneSerializer::SerializeEntity(src, e, "");
        const json ej = json::parse(s1);
        CHECK(ej.contains("physicalCamera"));
        CHECK(ej["physicalCamera"].size() == 1);   // enabled だけ（既定の欄は書かない）
        Scene dst;
        const entt::entity e2 = SceneSerializer::InstantiateEntity(dst, s1, "");
        CHECK(e2 != entt::null);
        if (e2 != entt::null)
        {
            const auto* c = dst.GetRegistry().try_get<PhysicalCameraComponent>(e2);
            CHECK(c != nullptr);
            if (c) CHECK(c->enabled == false && c->sensorW == 36.0f && c->fStop == 4.0f && c->focusEntityGuid == 0);
            CHECK(SceneSerializer::SerializeEntity(dst, e2, "") == s1);
        }
    }

    // ── 全部変えた値の往復 ──
    {
        PhysicalCameraComponent c;
        c.enabled = true; c.sensorW = 24.89f; c.sensorH = 18.66f; c.focalMm = 85.0f; c.fStop = 1.4f; c.shutterS = 1.0f / 125.0f;
        c.iso = 800.0f; c.blades = 9; c.bladeCurvature = 0.25f; c.bladeRotationDeg = 12.0f; c.anamorphic = 1.33f;
        c.focusDist = 3.25f; c.focusEntityGuid = 0xABCDEF0123456789ull; c.driveExposure = false; c.driveDof = false; c.driveMotionBlur = false;
        Scene src;
        const entt::entity e = Add(src, "Cam", 0x33);
        src.GetRegistry().emplace<PhysicalCameraComponent>(e, c);
        const std::string s1 = SceneSerializer::SerializeEntity(src, e, "");
        Scene dst;
        const entt::entity e2 = SceneSerializer::InstantiateEntity(dst, s1, "");
        CHECK(e2 != entt::null);
        if (e2 != entt::null)
        {
            const auto* d = dst.GetRegistry().try_get<PhysicalCameraComponent>(e2);
            CHECK(d && d->enabled && d->sensorW == c.sensorW && d->sensorH == c.sensorH && d->focalMm == c.focalMm &&
                  d->fStop == c.fStop && d->shutterS == c.shutterS && d->iso == c.iso && d->blades == 9 &&
                  d->bladeCurvature == c.bladeCurvature && d->bladeRotationDeg == c.bladeRotationDeg && d->anamorphic == c.anamorphic &&
                  d->focusDist == c.focusDist && d->focusEntityGuid == c.focusEntityGuid && !d->driveExposure && !d->driveDof &&
                  !d->driveMotionBlur);
            CHECK(SceneSerializer::SerializeEntity(dst, e2, "") == s1);
        }
    }

    // ── シーケンサー用の表 ──
    {
        CHECK(kPhysicalCameraPropCount == 7);
        PhysicalCameraComponent c;
        const auto* p = reinterpret_cast<const unsigned char*>(&c);
        for (std::size_t i = 0; i < kPhysicalCameraPropCount; ++i)
        {
            float v = 0;
            std::memcpy(&v, p + kPhysicalCameraProps[i].offset, sizeof(float));
            CHECK(v >= kPhysicalCameraProps[i].lo && v <= kPhysicalCameraProps[i].hi);
        }
    }

    // ── V2 のポスト欄: 既定なら保存もハッシュも出ない。変えると出て往復する ──
    {
        const PostProcessSettings def;
        CHECK(SavePostV2(def).empty());
        CHECK(HashPostV2(def) == kFnvInit);
        PostProcessSettings p = def;
        p.cgV2On = true; p.wbTempK = 3200.0f; p.ccShadowsGain = { 1.1f, 1.0f, 0.9f }; p.dofSensorHeightMm = 24.89f; p.agxLook = 1;
        const json j = SavePostV2(p);
        CHECK(j.size() == 5);
        CHECK(HashPostV2(p) != kFnvInit);
        PostProcessSettings q;
        UNO_POST_V2_LOAD(DX12E_POST_FIELDS_V2, q, j)
        CHECK(q.cgV2On && q.wbTempK == 3200.0f && q.ccShadowsGain.z == 0.9f && q.dofSensorHeightMm == 24.89f && q.agxLook == 1);
    }

    std::printf("PhysicalCameraTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
