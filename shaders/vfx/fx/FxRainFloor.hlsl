// FxRainFloor.hlsl - 雨に濡れた床。色が沈み、低い所に水がたまって空と灯りを映し、雨粒の波紋が広がる。滝つぼのまわりにも使う。
//   自作。格子 [1,1], blend distort。上を向いた面だけに貼る
//   p0 = 半分の幅 x m, 貼る高さの上の端 y m, 半分の幅 z m, 下の端 y m   p1 = 濡れた暗さ（掛け算）, 水たまりの量 0..1, 波紋の強さ, 波紋の間隔 m
//   p2 = x 形（0 = 四角い範囲, 1 = 円）, y うねりの強さ（滝つぼの波）
#include "FxWeather.hlsli"
FxV2P VSMain(FxVIn i) { return MgDecalVS(i, float3(-gP[0].x, gP[0].w, -gP[0].z), float3(gP[0].x, gP[0].y, gP[0].z)); }
// 波紋 1 段の傾き。マスごとに、時刻をずらした輪が 1 つ広がって消える
float2 Rings(float2 p, float cs, uint k, float t, float px)
{
    const float2 g = p / cs, c0 = floor(g); float2 sl = 0.0f;
    [loop] for (int y = -1; y <= 1; ++y) [loop] for (int x = -1; x <= 1; ++x)
    {
        const int2 ic = int2(c0) + int2(x, y); const float P = 0.75f, s = t / P + FxHash2(ic + int(k) * 131), cy = floor(s), a = s - cy; const int2 h = ic + int2(int(cy) * 37, int(k) * 71 + int(cy) * 13);
        const float2 e = g - float2(ic) - float2(FxHash2(h), FxHash2(h + 501)); const float d = length(e) * cs, r = 0.012f + a * P * 0.16f, w = 0.006f + 0.010f * a, q = (d - r) / w;
        sl += e * cs / max(d, 1e-4f) * (-q * exp(-0.5f * q * q)) * (1.0f - a) * (1.0f - a) * smoothstep(1.4f, 0.4f, px / w);
    }
    return sl;
}
float4 PSMain(FxV2P i) : SV_Target
{
    bool hit; const float3 wp = MgDecalPos(i, hit), p = FxToLocal(wp); if (!hit || p.y > gP[0].y || p.y < gP[0].w) discard;
    const float e = gP[2].x > 0.5f ? 1.0f - length(p.xz / gP[0].xz) + 0.35f * (FxNoise2(p.xz * 1.9f) - 0.5f) : WxEdge(p.xz, gP[0].xz) - 0.9f * FxFbm2(p.xz * 0.8f + 3.0f, 3) * (1.0f - WxEdge(p.xz, gP[0].xz * 0.85f)), edge = smoothstep(0.0f, gP[2].x > 0.5f ? 0.22f : 1.0f, e); if (edge <= 0.0f) discard;
    const float face = MgFacing(i, float3(0, 1, 0)); if (face <= 0.0f) discard;
    const float px = FxFloorPx(p.xz, wp), z = FxSceneZ(i.pos.xy), pud = smoothstep(0.62f - 0.6f * gP[1].y, 0.80f - 0.6f * gP[1].y, MgFbmPx(p.xz * 0.55f + 9.0f, 4, 1.8f)), m = edge * face;
    float2 sl = 0.0f; const float near = smoothstep(9.0f, 4.0f, z);
    [branch] if (near > 0.0f) sl = (Rings(p.xz, gP[1].w, 0u, gTime.w, px) + Rings(p.xz * float2(-1, 1) + 5.3f, gP[1].w * 0.7f, 1u, gTime.w, px) * float2(-1, 1)) * near * gP[1].z * (0.25f + 0.75f * pud);
    [branch] if (gP[2].y > 0.0f) { const float r = length(p.xz); const float2 d = p.xz / max(r, 0.05f); sl += d * sin(r * 17.0f - gTime.w * 9.0f + 3.0f * FxNoise2(p.xz * 2.0f)) * gP[2].y * exp(-r * 0.8f) + (float2(FxNoise2(p.xz * 9.0f + gTime.w * 2.1f), FxNoise2(p.xz * 9.0f + 31.0f - gTime.w * 1.9f)) - 0.5f) * gP[2].y; }
    const float2 micro = (float2(MgFbmPx(p.xz * 26.0f, 2, 1.5f), MgFbmPx(p.xz * 26.0f + 17.0f, 2, 1.5f)) - 0.5f) * 0.35f * (1.0f - pud);   // 水たまりの外は、濡れた地のざらつき
    const float3 N = normalize(FxDirToWorld(float3(-sl.x - micro.x, 1.0f, -sl.y - micro.y))), v = MgToCam(wp); const float nv = saturate(dot(N, v)), F = (0.02f + 0.98f * pow(1.0f - nv, 5.0f)) * lerp(0.45f, 1.0f, pud);
    FxV2P j = i; j.wpos = wp; j.viewZ = z;
    const float2 off = clamp(MgToScreen(FxDirToWorld(float3(sl.x, 0, sl.y))) * 0.03f / FxPxWorld(z), -30.0f, 30.0f);
    float3 c = MgBehind(j, off) * lerp(1.0f, gP[1].x, m * (0.75f + 0.25f * pud)) * (1.0f - F * m);
    c += m * (dot(FxAmbient(reflect(-v, N)), 0.3333f) * float3(0.75f, 0.95f, 1.2f) * F + (saturate(dot(sl, float2(0.5f, 0.6f))) * 0.5f) * dot(FxAmbient(float3(0, 1, 0)), 0.3333f));
    [unroll] for (uint k = 0u; k < 2u; ++k) if (gOwnPos[k].w > 0.0f) { const float3 l = gOwnPos[k].xyz - wp; const float r = length(l), a = saturate(1.0f - r / gOwnPos[k].w); c += m * gOwnCol[k].rgb * (a * a * pow(saturate(dot(N, normalize(l / r + v))), 90.0f) * 0.6f); }
    return float4(max(c, 0.0f) * gLook.x, 1.0f);
}
