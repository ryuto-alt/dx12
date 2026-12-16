#pragma once
// ===== UI v2: SDF の距離関数と減衰（CPU の参照実装）=====
// shaders/editor/UiShapes.hlsl と式を 1 対 1 で合わせてある（片方だけ直すと見た目とテストがずれる。対応は HLSL の先頭の表）。
// 座標は ImGui の物理 px（y 下向き）。距離は px で、負 = 内側。
// 依存なし。UiV2Tests が値と性質（連続性・対称性・単調性）を検査する。

#include <algorithm>
#include <cmath>

namespace dx12e::ui::v2::sdf
{

inline constexpr float kPi = 3.14159265358979f;
inline constexpr float kTwoPi = 6.28318530717959f;

struct V2 { float x = 0, y = 0; };
inline V2 operator-(V2 a, V2 b) { return {a.x - b.x, a.y - b.y}; }
inline V2 operator+(V2 a, V2 b) { return {a.x + b.x, a.y + b.y}; }
inline float Length(V2 a) { return std::sqrt(a.x * a.x + a.y * a.y); }
inline float Dot(V2 a, V2 b) { return a.x * b.x + a.y * b.y; }
inline float Clamp01(float v) { return std::min(1.0f, std::max(0.0f, v)); }
inline float SmoothStep(float e0, float e1, float x)
{
    const float t = Clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}

// 角ごとの半径（左上 / 右上 / 右下 / 左下）。
struct Radii { float tl = 0, tr = 0, br = 0, bl = 0; };

// 角丸矩形の符号付き距離。c = 中心、half = 半幅・半高。半径は半幅・半高を超えないよう丸める。
inline float RoundRect(V2 p, V2 c, V2 half, Radii r)
{
    const float maxR = std::min(half.x, half.y);
    const float tl = std::min(r.tl, maxR), tr = std::min(r.tr, maxR), br = std::min(r.br, maxR), bl = std::min(r.bl, maxR);
    const V2 q0 = p - c;
    const float rr = (q0.x > 0.0f) ? ((q0.y > 0.0f) ? br : tr) : ((q0.y > 0.0f) ? bl : tl);
    const float qx = std::fabs(q0.x) - half.x + rr;
    const float qy = std::fabs(q0.y) - half.y + rr;
    const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
    return std::min(std::max(qx, qy), 0.0f) + std::sqrt(ox * ox + oy * oy) - rr;
}

// 1 画素の被覆率（画素の中心の距離 d から。1px の幅で滑らかに 1 → 0）。
inline float Coverage(float d) { return Clamp01(0.5f - d); }

// 縁取りの距離。thick = 太さ、align: 0 = 内側 / 1 = 中央 / 2 = 外側。d は元の図形の距離。
inline float StrokeDistance(float d, float thick, int align)
{
    const float center = (align == 0) ? -0.5f * thick : (align == 2 ? 0.5f * thick : 0.0f);
    return std::fabs(d - center) - 0.5f * thick;
}

// 影の減衰。d = 影の元の図形（オフセットと広がりを足した後）の距離、blur = ぼかし半径。
// 縁（d = 0）で 0.5、外側 blur で 0、内側 -blur で 1。ガウスぼかしは使わず smoothstep の S 字で近似する。
inline float ShadowFalloff(float d, float blur)
{
    if (blur <= 1e-4f) return d <= 0.0f ? 1.0f : 0.0f;
    return 1.0f - SmoothStep(-blur, blur, d);
}

// 内側の影（入力欄の凹み）。s = 「オフセットした元の図形」の距離。内側の深いところ 0、縁付近で立ち上がり、外側で 1。
inline float InnerShadowFalloff(float sShifted, float blur)
{
    if (blur <= 1e-4f) return sShifted >= 0.0f ? 1.0f : 0.0f;
    return SmoothStep(-blur, blur, sShifted);
}

// 上辺の 1px ハイライト: 図形の内側かつ「thick だけ下へずらした図形の外側」。
inline float TopHighlight(float d, float dShiftedDown) { return Clamp01(Coverage(d) - Coverage(dShiftedDown)); }

// 線分（カプセル）。halfW = 太さの半分。roundCap = false なら端は平ら（端点で垂直に切る）。
inline float Segment(V2 p, V2 a, V2 b, float halfW, bool roundCap)
{
    const V2 ba = b - a;
    const float len2 = Dot(ba, ba);
    if (len2 < 1e-12f) return Length(p - a) - halfW;   // 長さ 0 は円
    const V2 pa = p - a;
    if (roundCap)
    {
        const float h = Clamp01(Dot(pa, ba) / len2);
        return Length({pa.x - ba.x * h, pa.y - ba.y * h}) - halfW;
    }
    const float len = std::sqrt(len2);
    const V2 dir{ba.x / len, ba.y / len};
    const float along = Dot(pa, dir);
    const float perp = -pa.x * dir.y + pa.y * dir.x;
    const float dx = std::fabs(along - 0.5f * len) - 0.5f * len;
    const float dy = std::fabs(perp) - halfW;
    return std::min(std::max(dx, dy), 0.0f) + Length({std::max(dx, 0.0f), std::max(dy, 0.0f)});
}

// 円弧。中心 c、半径 r、a0 から a1 へ（角度が増える向き = 画面では時計回り。y 下向き）。halfW = 線の太さの半分。
inline float Arc(V2 p, V2 c, float r, float a0, float a1, float halfW, bool roundCap)
{
    const V2 q = p - c;
    const float len = Length(q);
    const float sweep = std::min(std::max(a1 - a0, 0.0f), kTwoPi);
    float dRing = std::fabs(len - r) - halfW;
    if (sweep >= kTwoPi - 1e-4f) return dRing;
    float th = std::atan2(q.y, q.x) - a0;
    th = th - kTwoPi * std::floor(th / kTwoPi);   // [0, 2π)
    if (th <= sweep) return dRing;
    // 弧の外: 近い方の端点（角度の差が小さい方）を選ぶ。
    const float toEnd = th - sweep;               // 終点から先へ進んだ角
    const float toStart = kTwoPi - th;            // 始点の手前へ戻る角
    const bool useEnd = toEnd < toStart;
    const float ae = useEnd ? a1 : a0;
    const V2 e{c.x + r * std::cos(ae), c.y + r * std::sin(ae)};
    if (roundCap) return Length(p - e) - halfW;
    // 平らな端: 端点で半径方向の線を引き、その向こう側（弧の外へ出る側）の距離を足す。
    const V2 tangent{-std::sin(ae), std::cos(ae)};            // 角度が増える向き
    const V2 outward = useEnd ? tangent : V2{-tangent.x, -tangent.y};
    return std::max(dRing, Dot(p - e, outward));
}

} // namespace dx12e::ui::v2::sdf
