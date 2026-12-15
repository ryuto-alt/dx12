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
#include "renderer/PhysicalCameraApply.h"
#include "renderer/PhysicalCameraMath.h"
#include "renderer/PostProcessSettings.h"
#include "scene/ComponentSerializerRegistry.h"
#include "scene/PostV2Fields.h"
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"

#include <entt/entt.hpp>
#include <nlohmann/json.hpp>

#include <cmath>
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
            // エンティティ全体（GUID などは割り直されうる）ではなく、このコンポーネントの JSON が一致すること
            CHECK(json::parse(SceneSerializer::SerializeEntity(dst, e2, ""))["physicalCamera"] == ej["physicalCamera"]);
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
            CHECK(json::parse(SceneSerializer::SerializeEntity(dst, e2, ""))["physicalCamera"] == json::parse(s1)["physicalCamera"]);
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

    // ── B6: 式 ──
    {
        CHECK(std::fabs(pcam::Ev100(16.0, 1.0 / 100.0, 100.0) - 14.644) < 1e-3);
        CHECK(std::fabs(pcam::Ev100(1.0, 1.0, 100.0)) < 1e-12);
        CHECK(std::fabs(pcam::Ev100(1.0, 1.0, 200.0) + 1.0) < 1e-12);   // ISO が 2 倍 = 1 段暗い基準
        CHECK(std::fabs(pcam::VFovRad(24.0, 50.0) * 180.0 / pcam::kPi - 26.99) < 0.01);
        CHECK(std::fabs(pcam::FocalMmFromVFov(24.0, pcam::VFovRad(24.0, 35.0)) - 35.0) < 1e-9);
        CHECK(std::fabs(pcam::MotionBlurStrength(1.0 / 120.0, 60.0) - 0.5) < 1e-12);
        CHECK(std::fabs(pcam::ShutterAngleDeg(1.0 / 48.0, 24.0) - 180.0) < 1e-9);
        // CoC: 合焦で 0、手前 / 奥で正。F 値が 2 倍なら半分
        CHECK(pcam::CocMeters(8.0, 8.0, 0.05, 2.8) == 0.0);
        const double c1 = pcam::CocMeters(4.0, 8.0, 0.05, 2.8), c2 = pcam::CocMeters(4.0, 8.0, 0.05, 5.6);
        CHECK(c1 > 0.0 && std::fabs(c1 / c2 - 2.0) < 1e-9);
    }

    // ── B6: ApplyPhysicalCamera ──
    {
        entt::registry reg;
        const entt::entity cam = reg.create();
        const DirectX::XMFLOAT3 vp{ 0, 0, 0 };
        PostProcessSettings base;
        base.exposureMode = 3;
        base.dofOn = false;
        base.motionBlurOn = false;

        // コンポーネント無し / 無効 = 何もしない
        { PostProcessSettings p = base; ApplyPhysicalCamera(p, reg, cam, vp, 60.0f); CHECK(std::memcmp(&p, &base, sizeof(p)) == 0 || p.exposureMode == 3); CHECK(p.exposureMode == 3); }
        auto& pc = reg.emplace<PhysicalCameraComponent>(cam);
        { PostProcessSettings p = base; ApplyPhysicalCamera(p, reg, cam, vp, 60.0f); CHECK(p.exposureMode == 3); CHECK(p.dofAperture == base.dofAperture); }

        // 有効: モード 3 -> 1、EV100 は式どおり。DoF / MB の ON/OFF は触らない
        pc.enabled = true; pc.fStop = 16.0f; pc.shutterS = 1.0f / 100.0f; pc.iso = 100.0f; pc.focalMm = 85.0f; pc.sensorH = 18.66f; pc.focusDist = 3.0f;
        { PostProcessSettings p = base; ApplyPhysicalCamera(p, reg, cam, vp, 60.0f);
          CHECK(p.exposureMode == 1);
          CHECK(std::fabs(p.ev100 - 14.644f) < 1e-3f);
          CHECK(p.dofAperture == 16.0f && p.dofFocalLength == 85.0f && p.dofSensorHeightMm == 18.66f && p.dofFocusDist == 3.0f);
          CHECK(std::fabs(p.mbStrength - 0.6f) < 1e-5f);
          CHECK(!p.dofOn && !p.motionBlurOn); }

        // EV100 = 15 ちょうどなら、モード 3 とモード 1（ev100=15）の結果の設定が同じ
        pc.fStop = 1.0f; pc.shutterS = 1.0f / 32768.0f; pc.iso = 100.0f;   // log2(1 * 32768) = 15
        { PostProcessSettings p = base; ApplyPhysicalCamera(p, reg, cam, vp, 60.0f);
          CHECK(p.exposureMode == 1 && p.ev100 == 15.0f); }

        // 露出モードが 3 でなければ露出は触らない
        { PostProcessSettings p = base; p.exposureMode = 1; p.ev100 = 12.0f; ApplyPhysicalCamera(p, reg, cam, vp, 60.0f); CHECK(p.exposureMode == 1 && p.ev100 == 12.0f); }
        // drive フラグ OFF
        pc.driveExposure = false; pc.driveDof = false; pc.driveMotionBlur = false;
        { PostProcessSettings p = base; ApplyPhysicalCamera(p, reg, cam, vp, 60.0f); CHECK(p.exposureMode == 3 && p.dofAperture == base.dofAperture && p.mbStrength == base.mbStrength); }
    }

    std::printf("PhysicalCameraTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
