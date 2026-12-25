// FxRiftMote.hlsl - 門へ吸い込まれる光の粒と、縁から舞う火の粉。両端が先細りの筋で、向きは必ず動く向き。位置は時刻だけで決まる。混ぜは add。
//   自作。格子 [8,1] x 個数
//   p0 = 出方（0 = 吸い込まれる, 1 = 縁から舞い上がる）, 太さの半分 m, 尾の長さ 秒, 始まる秒
//   p1 = 寿命 最小 秒, 最大 秒, 渦（度）, 前後の散り m   p2 = 門の横, 縦の半分 m, 遠さの割合（0 の外側へどこまで）, 上への速さ m/秒（出方 1）
//   colorA = 主な色, colorB = 終わりの色, colorC = 芯
#include "FxMagic.hlsli"
float3 Path(uint id, float x, float L)
{
    const float a = FxRand(id, 1u) * FX_TAU, r0 = FxRand(id, 2u), z0 = (FxRand(id, 3u) - 0.5f) * 2.0f * gP[1].w; float2 e = float2(cos(a), sin(a)) * gP[2].xy;
    if (gP[0].x < 0.5f)
    {
        const float k = pow(saturate(x), 2.4f); e *= 1.10f + gP[2].z * r0; e = FxRot(e, radians(gP[1].z) * k * (0.5f + r0));      // 初めはゆっくり、中心へ落ちるほど速い
        return float3(lerp(e, e * 0.06f, k), z0 * (1.0f - k));
    }
    const float t = x * L, o = (1.0f - exp(-2.2f * t)) / 2.2f; e *= 1.02f; const float2 n = normalize(e / (gP[2].xy * gP[2].xy));
    return float3(e + n * o * (0.4f + 1.5f * r0) + float2(0.10f * sin(t * 5.0f + r0 * 40.0f) * t, gP[2].w * t * (0.4f + 0.8f * FxRand(id, 4u)) - 0.25f * t * t), z0 * o);
}
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); uint id = i.iid; const float L = lerp(gP[1].x, gP[1].y, FxRand(id, 5u)), s = (gTime.x - gP[0].w) / L - FxRand(id, 6u); if (s < 0.0f) return FxCull();
    id += 1031u * uint(floor(s)); const float x = frac(s), dx = gP[0].z / L, u = max(x - dx * (1.0f - uv.x), 0.0f);
    const float3 c = FxToWorld(Path(id, u, L)), tg = FxToWorld(Path(id, u + 0.01f, L)) - c; const float vz = dot(c - gCamPos.xyz, gCamFwd.xyz), big = FxRand(id, 7u);
    const float tap = pow(uv.x, 1.3f) * pow(saturate(1.0f - uv.x), 0.45f) * 1.9f; const float2 th = FxThin(gP[0].y * gLook.w * (0.45f + 1.6f * big * big * big), vz);   // 尾は長く、頭は短くとがる
    FxV2P o = MgEmit(c + FxRibbonSide(c, tg) * ((uv.y * 2.0f - 1.0f) * th.x * tap * 2.0f), uv, id);
    o.a = float4((uv.y * 2.0f - 1.0f) * 2.0f, x, th.y * smoothstep(0.0f, 0.12f, x) * (1.0f - smoothstep(0.80f, 1.0f, x)), big); return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float b = FxBell(i.a.x * 1.2f) * i.a.z * FxSoft(i) * pow(i.uv.x, 0.8f) * smoothstep(1.0f, 0.86f, i.uv.x), core = FxBell(i.a.x * 2.4f);
    return FxAdd((lerp(gColA.rgb, gColB.rgb, i.a.y * i.a.y) + gColC.rgb * core * (1.0f - i.a.y) * 0.6f) * b);
}
