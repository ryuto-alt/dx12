// 面光源 AreaLight（W3-C4 / LS-06）の単体テスト。GPU 不要。
//   ・詰め込み（AreaLightPacking.h）: 欄の読み替え / range の式 / V1 の縮退 / 基底 / バーンドア
//   ・保存: "areaLight" の往復、既定の欄の丸め、AreaLight の無いシーンの保存に何も出ない、設定の指紋が不変
//   ・LTC の表の DDS の読み込み（assets/engine/ltc/ltc_ggx_v2.dds）
#include "ecs/components/AreaLight.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"
#include "renderer/AreaLightPacking.h"
#include "renderer/LtcTables.h"
#include "renderer/ShadingSettings.h"
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include "renderer/Mesh.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace dx12e;
using namespace dx12e::arealight;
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
bool Near(float a, float b, float eps = 1.0e-4f) { return std::fabs(a - b) <= eps; }

AreaLight MakeRect()
{
    AreaLight a;
    a.shape = AreaLightShape::Rect;
    a.color = {1.0f, 0.5f, 0.25f};
    a.intensity = 8.0f;
    a.width = 2.0f; a.height = 1.0f;
    a.barnDoorAngleDeg = 60.0f; a.barnDoorLength = 0.3f;
    return a;
}
} // namespace

int main()
{
    // ---- 基底 ----
    {
        const Basis b = MakeBasis({1, 2, 3}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1});
        CHECK(Near(b.forward.z, 1.0f) && Near(b.right.x, 1.0f));
        CHECK(Near(b.up.y, 1.0f) || Near(b.up.y, -1.0f));
        // 縮退した軸（forward と right が平行）でも直交基底になる
        const Basis d = MakeBasis({0, 0, 0}, {0, 0, 1}, {0, 1, 0}, {0, 0, 1});
        const f32 dot = d.forward.x * d.right.x + d.forward.y * d.right.y + d.forward.z * d.right.z;
        CHECK(Near(dot, 0.0f));
        CHECK(Near(d.right.x * d.right.x + d.right.y * d.right.y + d.right.z * d.right.z, 1.0f));
    }

    // ---- 詰め込み: 矩形 ----
    {
        const AreaLight a = MakeRect();
        const Basis b = MakeBasis({0, 3, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1});
        const auto g = PackAreaLight(a, b);
        CHECK(g.type == kLightTypeRect);
        CHECK(Near(g.cosOuter, 0.0f) && Near(g.sinOuter, 1.0f));   // 半角 90° のスポットとしてカリング
        CHECK(Near(g.cosInner, 1.0f));                             // 半幅
        CHECK(Near(g.cookieTanOuter, 0.5f));                       // 半高（片面は正）
        CHECK(Near(g.color.x, 8.0f) && Near(g.color.y, 4.0f) && Near(g.color.z, 2.0f));
        CHECK(Near(g.cookieStrength, 0.3f));
        CHECK(Near(g.iesIndex, 60.0f * 0.017453292519943295f, 1.0e-5f));
        CHECK(g.shadowIndex < 0.0f && g.cookieIndex < 0.0f && g.contactChannel < 0.0f);
        CHECK(g.range > 0.0f && g.range <= kShadowlessRangeMax + 1.0e-4f);   // 影の無い灯は短く切る
        const Unpacked u = UnpackForTest(g);
        CHECK(u.shape == AreaLightShape::Rect && Near(u.halfWidth, 1.0f) && Near(u.halfHeight, 0.5f) && !u.twoSided);
        AreaLight two = a; two.twoSided = true;
        CHECK(UnpackForTest(PackAreaLight(two, b)).twoSided);
    }
    // ---- 円盤 / チューブ ----
    {
        AreaLight d; d.shape = AreaLightShape::Disk; d.width = 1.0f;
        const Basis b = MakeBasis({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1});
        const auto gd = PackAreaLight(d, b);
        CHECK(gd.type == kLightTypeDisk && Near(gd.cosInner, 0.5f) && gd.iesIndex < 0.0f && gd.cookieStrength == 0.0f);
        CHECK(Near(d.Area(), 3.14159265f * 0.25f, 1.0e-4f));
        AreaLight t; t.shape = AreaLightShape::Tube; t.width = 2.0f; t.height = 0.1f;
        const auto gt = PackAreaLight(t, b);
        CHECK(gt.type == kLightTypeTube && Near(gt.cosInner, 1.0f) && Near(gt.sourceRadius, 0.05f));
        CHECK(Near(t.Area(), 2.0f * 3.14159265f * 0.05f * 2.0f, 1.0e-4f));
        CHECK(IsAreaType(gd.type) && IsAreaType(gt.type) && !IsAreaType(0.0f) && !IsAreaType(1.0f));
    }
    // ---- range の式 sqrt(L A / E_min) ----
    {
        // 影のある灯: 上限はシーンの上限。L = 4、A = 1、E_min = 0.01 -> 20
        CHECK(Near(PackRange(4.0f, 1.0f, 0.7f, true, 0.0f), 20.0f, 1.0e-3f));
        // 影の無い灯は shadowlessRangeMax（既定 4m）で切る
        CHECK(Near(PackRange(4.0f, 1.0f, 0.7f, false, 0.0f), 4.0f, 1.0e-3f));
        // 暗い灯でも、灯の大きさ（半対角の 2 倍）より小さくしない
        CHECK(PackRange(0.0001f, 1.0f, 0.7f, true, 0.0f) >= 1.4f - 1.0e-4f);
        // rangeOverride が最優先（シーンの上限まで）
        CHECK(Near(PackRange(4.0f, 1.0f, 0.7f, false, 7.0f), 7.0f));
        CHECK(Near(PackRange(4.0f, 1.0f, 0.7f, false, 1.0e6f), kSceneRangeMax));
        // 面積に比例して広がる（L·A の平方根）
        CHECK(PackRange(1.0f, 4.0f, 0.1f, true, 0.0f) > PackRange(1.0f, 1.0f, 0.1f, true, 0.0f));
    }
    // ---- V1 の縮退（中心のスポット）----
    {
        const AreaLight a = MakeRect();
        const Basis b = MakeBasis({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1});
        const auto g = PackAreaLightAsSpotV1(a, b);
        CHECK(g.type == 1.0f);
        CHECK(Near(g.cosOuter, std::cos(89.0f * 0.017453292519943295f)));
        CHECK(Near(g.cosInner, std::cos(18.0f * 0.017453292519943295f)));
        CHECK(g.iesIndex < 0.0f && g.cookieStrength == 0.0f && g.sourceRadius == 0.0f);
        CHECK(g.color.x > 0.0f);
    }
    // ---- バーンドア ----
    {
        f32 lo, hi;
        BarnClipAxis(1.0f, 0.0f, 1.0f, 1.0f, 0.0f, lo, hi);   // 板の長さ 0 は絞らない
        CHECK(Near(lo, -1.0f) && Near(hi, 1.0f));
        // 板が法線から 0 度（まっすぐ）で長いと、点の真下から見える範囲は半幅以内で左右対称
        BarnClipAxis(1.0f, 0.0f, 2.0f, 0.0f, 1.0f, lo, hi);
        CHECK(Near(lo, -hi) && hi <= 1.0f + 1.0e-5f && hi > 0.0f);
        // 板が開くほど見える範囲が広い（90° に近づくと絞らない）
        f32 lo1, hi1, lo2, hi2;
        BarnClipAxis(1.0f, 0.0f, 2.0f, 0.2f, 1.0f, lo1, hi1);
        BarnClipAxis(1.0f, 0.0f, 2.0f, 1.2f, 1.0f, lo2, hi2);
        CHECK(hi2 >= hi1 - 1.0e-6f);
        // 点を横へ動かすと、片側が詰まる
        f32 lo3, hi3;
        BarnClipAxis(1.0f, 0.8f, 2.0f, 0.3f, 1.0f, lo3, hi3);
        CHECK(lo3 >= -1.0f && hi3 <= 1.0f);
    }
    // ---- 保存の往復 ----
    {
        Scene src;
        auto& reg = src.GetRegistry();
        const entt::entity e = reg.create();
        reg.emplace<NameTag>(e, NameTag{"Light"});
        reg.emplace<Transform>(e);
        reg.emplace<EntityGuid>(e, EntityGuid{0x77});
        AreaLight a = MakeRect();
        a.shape = AreaLightShape::Tube; a.twoSided = true; a.castShadows = true; a.visibleInReflections = false; a.rangeOverride = 6.0f;
        reg.emplace<AreaLight>(e, a);
        const json ej = json::parse(SceneSerializer::SerializeEntity(src, e, ""));
        CHECK(ej.contains("areaLight"));
        Scene dst;
        const entt::entity e2 = SceneSerializer::InstantiateEntity(dst, ej.dump(), "");
        CHECK(e2 != entt::null);
        if (e2 != entt::null)
        {
            const auto* b = dst.GetRegistry().try_get<AreaLight>(e2);
            CHECK(b != nullptr);
            if (b)
            {
                CHECK(b->shape == AreaLightShape::Tube && b->twoSided && b->castShadows && !b->visibleInReflections);
                CHECK(Near(b->intensity, 8.0f) && Near(b->width, 2.0f) && Near(b->height, 1.0f));
                CHECK(Near(b->color.y, 0.5f) && Near(b->barnDoorAngleDeg, 60.0f) && Near(b->barnDoorLength, 0.3f));
                CHECK(Near(b->rangeOverride, 6.0f));
            }
        }
        // 範囲外・NaN は丸める
        json bad = ej;
        bad["areaLight"]["width"] = -5.0f;
        bad["areaLight"]["intensity"] = 1.0e12f;
        bad["areaLight"]["barnDoorAngle"] = 400.0f;
        Scene d3;
        const entt::entity e3 = SceneSerializer::InstantiateEntity(d3, bad.dump(), "");
        const auto* c = e3 != entt::null ? d3.GetRegistry().try_get<AreaLight>(e3) : nullptr;
        CHECK(c && c->width >= AreaLight::kMinSize && c->intensity <= AreaLight::kMaxIntensity && c->barnDoorAngleDeg <= 90.0f);
        // AreaLight の無いシーンの保存に "areaLight" は出ない（既存シーンのバイト列は不変）
        Scene plain;
        const entt::entity p = plain.GetRegistry().create();
        plain.GetRegistry().emplace<NameTag>(p, NameTag{"X"});
        plain.GetRegistry().emplace<Transform>(p);
        plain.GetRegistry().emplace<EntityGuid>(p, EntityGuid{0x78});
        CHECK(SceneSerializer::SaveToString(plain, "").find("areaLight") == std::string::npos);
    }
    // ---- 設定: 面光源の欄は構造体の大きさとバイト列を変えない ----
    {
        const ShadingSettings s{};
        CHECK(s.areaLightsMode == 0 && s.maxLtcLights == 0);   // 既定 0 = LTC / 16 灯
        const unsigned char* raw = reinterpret_cast<const unsigned char*>(&s);
        bool padZero = true;
        for (size_t i = offsetof(ShadingSettings, areaLightsMode); i < offsetof(ShadingSettings, _pad) + sizeof(s._pad); ++i)
            padZero = padZero && raw[i] == 0;
        CHECK(padZero);   // 旧 _pad[3] と同じバイト列（すべて 0）
    }
    // ---- LTC の表の DDS ----
    {
        std::ifstream f(std::string(DX12_TEST_ASSETS_DIR) + "engine/ltc/ltc_ggx_v2.dds", std::ios::binary);
        CHECK(f.good());
        std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        LtcDdsView v;
        CHECK(ParseLtcDds(bytes, v));
        CHECK(v.width == 64 && v.height == 64 && v.arraySize == 2 && v.dxgiFormat == 10);
        CHECK(v.bytes == 64u * 64u * 8u * 2u);
        std::vector<unsigned char> bad = bytes;
        bad[0] = 'X';
        CHECK(!ParseLtcDds(bad, v));
        bad = bytes; bad.resize(200);
        CHECK(!ParseLtcDds(bad, v));
    }

    std::printf("AreaLightTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
