#pragma once
// ===========================================================================
// AreaLightPacking（W3-C4 / LS-06）: AreaLight を ClusterLight（LightGPU 96B）へ詰める唯一の口と、その純関数。
//   ヘッダオンリー（Application に依存しない。tests/area_light_test.cpp が検証する）。
//   shaders/forward/Ltc.hlsli・Lighting.hlsli が同じ欄の意味で読む（読み替えの表は docs/W3_AREA_LIGHTS.md）。
//
//   type 2 = rect / 3 = disk / 4 = tube。LightGPU の欄の読み替え:
//     position / range         中心 / 影響半径（PackRange。sqrt(L·A/E_min)）
//     color                    放射輝度 = color * intensity（面積は形状係数が持つので掛けない）
//     direction                面の法線（放射の向き）。cosOuter = 0（半角 90° のスポットとしてカリング）
//     cosInner                 半幅（rect）/ 半径（disk）/ 半長（tube）。sinOuter = 1（カリング用）
//     sourceRadius(_pad)       tube の半径（他は 0）
//     shadowIndex              スポットの影スロット（W3: castShadows の灯だけ。無ければ -1）
//     cookieStrength           バーンドアの長さ [m]
//     iesIndex                 バーンドアの角度 [rad]（type 2 だけ。他は -1）
//     axisRight                面の X 軸
//     cookieTanOuter           rect の半高。twoSided は符号が負（W3 は保存だけ）
//     cookieIndex / contactChannel  -1
//   up 軸は cross(direction, axisRight)。
// ===========================================================================
#include <algorithm>
#include <cmath>
#include <cstdint>

#include <DirectXMath.h>

#include "ecs/components/AreaLight.h"
#include "renderer/ClusteredLightCulling.h"

namespace dx12e::arealight
{

inline constexpr f32 kLightTypeRect = 2.0f;
inline constexpr f32 kLightTypeDisk = 3.0f;
inline constexpr f32 kLightTypeTube = 4.0f;

// 打ち切りの照度 E_min（エンジンの輝度の単位。物理単位では約 0.01 lux 相当）、影の無い灯の上限、シーンの上限。
inline constexpr f32 kEMin              = 0.01f;
inline constexpr f32 kShadowlessRangeMax = 4.0f;
inline constexpr f32 kSceneRangeMax     = 100.0f;
inline constexpr f32 kShadowHalfAngleDeg = 60.0f;   // castShadows の灯が使うスポットの影の半角

constexpr f32 TypeOf(AreaLightShape s)
{
    return s == AreaLightShape::Disk ? kLightTypeDisk : (s == AreaLightShape::Tube ? kLightTypeTube : kLightTypeRect);
}
constexpr bool IsAreaType(f32 type) { return type > 1.5f; }

// 影響半径 = sqrt(L·A / E_min)。上限は min(式, scene, shadowless)（影の無い灯は短め）。
// 灯の大きさ（半対角の 2 倍）より小さくしない（大きな灯で足元が切れないように）。rangeOverride > 0 ならそれを使う。
inline f32 PackRange(f32 luminance, f32 area, f32 halfDiagonal, bool castShadows, f32 rangeOverride,
                     f32 eMin = kEMin, f32 sceneMax = kSceneRangeMax, f32 shadowlessMax = kShadowlessRangeMax)
{
    if (rangeOverride > 0.0f) return std::min(rangeOverride, sceneMax);
    f32 r = std::sqrt(std::max(luminance, 0.0f) * std::max(area, 0.0f) / std::max(eMin, 1.0e-6f));
    r = std::min(r, sceneMax);
    if (!castShadows) r = std::min(r, shadowlessMax);
    return std::max(r, std::min(2.0f * halfDiagonal, sceneMax));
}

inline f32 Luminance(const AreaLight& a)
{
    const f32 k = a.Intensity();
    return std::max({a.color.x, a.color.y, a.color.z, 0.0f}) * k;
}

// 半幅 / 半高 / 半径（GPU の欄の意味）。
struct Half { f32 x = 0.5f, y = 0.5f, radius = 0.0f; };
inline Half HalfExtents(const AreaLight& a)
{
    Half h;
    switch (a.shape)
    {
    case AreaLightShape::Disk: h.x = 0.5f * a.Width();  h.y = h.x;  h.radius = h.x; break;
    case AreaLightShape::Tube: h.x = 0.5f * a.Width();  h.radius = 0.5f * a.Height(); h.y = h.radius; break;
    default:                   h.x = 0.5f * a.Width();  h.y = 0.5f * a.Height(); break;
    }
    return h;
}

struct Basis { DirectX::XMFLOAT3 pos, right, up, forward; };   // 正規直交（ワールド）。forward = 放射の法線

inline DirectX::XMFLOAT3 Normalize3(DirectX::XMFLOAT3 v, DirectX::XMFLOAT3 fallback)
{
    const f32 l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (!(l > 1.0e-6f)) return fallback;
    return {v.x / l, v.y / l, v.z / l};
}

// ワールド行列の行（DirectXMath の行ベクトル規約）から正規直交基底を作る。縮退した軸は他の軸から補う。
inline Basis MakeBasis(DirectX::XMFLOAT3 pos, DirectX::XMFLOAT3 xAxis, DirectX::XMFLOAT3 yAxis, DirectX::XMFLOAT3 zAxis)
{
    Basis b{};
    b.pos = pos;
    b.forward = Normalize3(zAxis, {0.0f, 0.0f, 1.0f});
    // right = x から forward 成分を除く
    DirectX::XMFLOAT3 x = Normalize3(xAxis, {1.0f, 0.0f, 0.0f});
    const f32 d = x.x * b.forward.x + x.y * b.forward.y + x.z * b.forward.z;
    DirectX::XMFLOAT3 r{x.x - d * b.forward.x, x.y - d * b.forward.y, x.z - d * b.forward.z};
    if (std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z) < 1.0e-4f)
    {
        const DirectX::XMFLOAT3 h = (std::fabs(b.forward.y) < 0.99f) ? DirectX::XMFLOAT3{0, 1, 0} : DirectX::XMFLOAT3{1, 0, 0};
        r = {h.y * b.forward.z - h.z * b.forward.y, h.z * b.forward.x - h.x * b.forward.z, h.x * b.forward.y - h.y * b.forward.x};
    }
    b.right = Normalize3(r, {1.0f, 0.0f, 0.0f});
    b.up = {b.forward.y * b.right.z - b.forward.z * b.right.y,
            b.forward.z * b.right.x - b.forward.x * b.right.z,
            b.forward.x * b.right.y - b.forward.y * b.right.x};
    (void)yAxis;   // up は右手 / 左手に依らず cross(forward, right) で決める（シェーダと同じ）
    return b;
}

// V2 の面光源（type 2 / 3 / 4）。shadowIndex は呼び出し側が影スロットを割り当てたあとに入れる（ここでは -1）。
inline ClusteredLightCulling::LightGPU PackAreaLight(const AreaLight& a, const Basis& b)
{
    ClusteredLightCulling::LightGPU g{};
    const Half h = HalfExtents(a);
    const f32 halfDiag = std::sqrt(h.x * h.x + h.y * h.y);
    g.position = b.pos;
    g.range    = PackRange(Luminance(a), a.Area(), halfDiag, a.castShadows, a.rangeOverride);
    const f32 k = a.Intensity();
    g.color    = {a.color.x * k, a.color.y * k, a.color.z * k};
    g.type     = TypeOf(a.shape);
    g.direction = b.forward;
    g.cosOuter = 0.0f;
    g.cosInner = h.x;
    g.sinOuter = 1.0f;
    g.shadowIndex = -1.0f;
    g.sourceRadius = (a.shape == AreaLightShape::Tube) ? h.radius : 0.0f;
    g.cookieIndex = -1.0f;
    g.iesIndex = (a.shape == AreaLightShape::Rect) ? a.BarnAngleDeg() * 0.017453292519943295f : -1.0f;
    g.cookieStrength = (a.shape == AreaLightShape::Rect) ? a.BarnLength() : 0.0f;
    g.contactChannel = -1.0f;
    g.axisRight = b.right;
    g.cookieTanOuter = a.twoSided ? -h.y : h.y;
    return g;
}

// V1 のシーン用の縮退（裁定 3）: 中心のスポット（半角 89°、cosInner は既定の 18°）。V1 の .cso は type 2 以上を知らない。
// 明るさは放射輝度 × 面積（光度 cd 相当）。
inline ClusteredLightCulling::LightGPU PackAreaLightAsSpotV1(const AreaLight& a, const Basis& b)
{
    ClusteredLightCulling::LightGPU g = PackAreaLight(a, b);
    const f32 k = a.Intensity() * std::min(a.Area(), 4.0f);
    g.color = {a.color.x * k, a.color.y * k, a.color.z * k};
    g.type = 1.0f;
    constexpr f32 kDeg = 0.017453292519943295f;
    g.cosOuter = std::cos(89.0f * kDeg);
    g.sinOuter = std::sin(89.0f * kDeg);
    g.cosInner = std::cos(18.0f * kDeg);
    g.sourceRadius = 0.0f;
    g.iesIndex = -1.0f;
    g.cookieStrength = 0.0f;
    g.cookieTanOuter = std::tan(89.0f * kDeg);
    return g;
}

// 影を持つ灯が使うスポットの影のビュー射影用: 半角 60°（外側）、range。
inline f32 ShadowFovRad() { return kShadowHalfAngleDeg * 2.0f * 1.02f * 0.017453292519943295f; }

// テスト用: 詰めたものを読み戻す。
struct Unpacked
{
    AreaLightShape shape = AreaLightShape::Rect;
    f32 halfWidth = 0, halfHeight = 0, radius = 0, barnAngleRad = 0, barnLength = 0, range = 0;
    bool twoSided = false;
    DirectX::XMFLOAT3 radiance{}, normal{}, right{};
};
inline Unpacked UnpackForTest(const ClusteredLightCulling::LightGPU& g)
{
    Unpacked u;
    u.shape = g.type > 3.5f ? AreaLightShape::Tube : (g.type > 2.5f ? AreaLightShape::Disk : AreaLightShape::Rect);
    u.halfWidth  = g.cosInner;
    u.halfHeight = std::fabs(g.cookieTanOuter);
    u.twoSided   = g.cookieTanOuter < 0.0f;
    u.radius     = (u.shape == AreaLightShape::Tube) ? g.sourceRadius : (u.shape == AreaLightShape::Disk ? g.cosInner : 0.0f);
    u.barnAngleRad = std::max(g.iesIndex, 0.0f);
    u.barnLength = g.cookieStrength;
    u.range = g.range;
    u.radiance = g.color;
    u.normal = g.direction;
    u.right = g.axisRight;
    return u;
}

// ---- バーンドア（rect）: 着目点から見える矩形の範囲を詰める（Ltc.hlsli の UnoAreaBarn と同じ式）----
// 軸ごとの 2D: 面の局所座標で、点の横位置 p、面からの高さ pz（> 0）。h = 半幅、板の長さ len、開き角 angle（法線から外へ）。
// 戻り値の [lo, hi] が見える区間（lo >= hi なら見えない）。板の先端の高さ zc = min(len cos a, pz)。
inline void BarnClipAxis(f32 h, f32 p, f32 pz, f32 angleRad, f32 len, f32& lo, f32& hi)
{
    lo = -h; hi = h;
    if (len <= 0.0f || pz <= 1.0e-5f) return;
    const f32 s = std::sin(angleRad), c = std::cos(angleRad);
    const f32 tanA = s / std::max(c, 1.0e-4f);
    auto side = [&](f32 q) -> f32   // 正の側の上限（q = 側に合わせて符号を揃えた横位置）
    {
        const f32 zc = std::min(len * c, pz);
        const f32 xd = h + zc * tanA;
        if (zc >= pz * 0.999f) return (q <= xd) ? h : -h * 2.0f;   // 板の先端が点と同じ高さ以上
        const f32 t = zc / pz;
        return std::min(h, (xd - q * t) / (1.0f - t));
    };
    hi = side(p);
    lo = -side(-p);
}

} // namespace dx12e::arealight
