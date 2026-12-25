// FxDebrisPath.hlsli - 破片 1 つの大きさと道筋。FxDebris（塊）と FxDebrisShade（床に落ちる影）が同じ式を使う。
#ifndef UNO_FX_DEBRIS_PATH_HLSLI
#define UNO_FX_DEBRIS_PATH_HLSLI
#include "FxCommon.hlsli"

// p2.z > 0 のとき、レイヤーごとではなく「置いた場所 + p2.z」で決まる乱数を使う。同じ p2.z のレイヤーどうしで、破片と影がそろう
float DRand(uint id, uint salt)
{
    if (gP[2].z <= 0.0f) return FxRand(id, salt);
    const uint key = asuint(dot(gWorld[3].xyz, float3(1.37f, 2.11f, 3.73f)) + gP[2].z);
    return float(FxPcg(FxPcg(id + salt * 0x9E3779B9u) ^ key) >> 8) * (1.0f / 16777216.0f);
}
// 放物線 + 跳ね返り 2 回。v0y > 0、地面 y = 0。戻り値 = 高さ、slide = 横に進んだ時間（地面で遅くなる）、spin = 回る時間
float Bounce(float vy, float g, float t, out float slide)
{
    const float e = 0.34f, T0 = 2.0f * vy / g, T1 = T0 * e, T2 = T1 * e;
    if (t < T0) { slide = t; return vy * t - 0.5f * g * t * t; }
    slide = T0; t -= T0; vy *= e;
    if (t < T1) { slide += 0.55f * t; return vy * t - 0.5f * g * t * t; }
    slide += 0.55f * T1; t -= T1; vy *= e;
    if (t < T2) { slide += 0.30f * t; return vy * t - 0.5f * g * t * t; }
    slide += 0.30f * T2;
    return 0.0f;
}
struct Debris { float3 c; float size; float y; float slide; float shrink; };   // c = 中心, y = 床からの高さ
Debris DebrisAt(uint id)
{
    Debris d;
    const float a = (float(id) + DRand(id, 1u)) * 2.39996f;
    const float big = DRand(id, 2u);
    d.size = lerp(gP[1].x, gP[1].y, big * big * big);
    const float vh = gP[0].x * (0.25f + 0.75f * sqrt(DRand(id, 3u)));
    const float vy = lerp(gP[0].y, gP[0].z, DRand(id, 4u));
    d.y = Bounce(max(vy, 0.1f), max(gP[0].w, 0.1f), gTime.x, d.slide);
    const float2 dir = float2(cos(a), sin(a));
    d.c = float3(dir.x, 0.0f, dir.y) * (gP[1].z * DRand(id, 5u) + vh * d.slide) + float3(0.0f, d.y + 0.45f * d.size, 0.0f);
    d.shrink = 1.0f - smoothstep(gP[2].x, 1.0f, gTime.y + 0.12f * (DRand(id, 6u) - 0.5f));
    return d;
}
#endif
