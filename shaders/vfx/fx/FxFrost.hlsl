// FxFrost.hlsl - 地面に広がる霜とひび。中心から凍り、最後に縁から薄れる。混ぜは alpha（premultiplied）。
//   参考: GLSL Studies (c) Gokay Aydogan, MIT  https://github.com/gokayfem/glsl-studies  vfx_stylized/lib/05（割れた氷の床と放射のひび）
//   格子: 1 x 1。p0 = 半径 m, 凍る秒, 薄れ始める秒, 薄れる秒   p1 = ひびの細かさ（1m あたり）, ひびの光, 霜の濃さ, 放射の筋の数
//   colorA = 光る色, colorB = 霜の色, colorC = 波の先頭
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid), p = (uv * 2.0f - 1.0f) * gP[0].x * 1.2f;
    FxV2P o = FxEmit(float3(p.x, 0.0f, p.y), float3(0, 1, 0), uv, i.iid);
    o.a = float4(p, 0, 0);
    return o;
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float2 p = i.a.xy; const float r = length(p) / gP[0].x, t = gTime.x, px = max(length(fwidth(p)), 1e-5f);
    const float fog = FxFbm2(p * 1.7f + 3.0f, 4), dust = FxFbm2(p * 11.0f, 3);
    // 割れた氷: 近い 2 つの中心から辺までの距離
    const float2 cell = p * gP[1].x + (fog - 0.5f) * 0.6f, ci = floor(cell);
    float d1 = 9.0f, d2 = 9.0f, tone = 0.0f; float2 c1 = 0.0f, c2 = 0.0f;
    [unroll] for (int y = -1; y <= 1; ++y) [unroll] for (int x = -1; x <= 1; ++x)
    {
        const int2 k = int2(ci) + int2(x, y);
        const float2 q = float2(k) + 0.15f + 0.7f * float2(FxHash2(k), FxHash2(k + int2(37, 11))) - cell; const float d = dot(q, q);
        if (d < d1) { d2 = d1; c2 = c1; d1 = d; c1 = q; tone = FxHash2(k + int2(81, 5)); } else if (d < d2) { d2 = d; c2 = q; }
    }
    const float ed = (d2 - d1) / max(2.0f * length(c2 - c1), 1e-3f) / gP[1].x;                 // 辺までの距離 m
    const float x = saturate(t / max(gP[0].y, 1e-3f)), front = (1.0f - pow(1.0f - x, 2.4f)) * 1.15f;
    const float rr = r + 0.42f * (fog - 0.47f) + 0.16f * (tone - 0.5f), dr = front - rr;
    const float o = saturate((t - gP[0].z) / max(gP[0].w, 1e-3f));
    const float ice = smoothstep(0.0f, 0.10f, dr) * (1.0f - smoothstep(0.62f, 1.0f, rr)) * (1.0f - smoothstep(0.0f, 0.35f, o * 1.35f - (1.0f - rr) * 0.8f));
    const float wave = FxBell(dr / 0.09f) * (1.0f - smoothstep(0.7f, 1.0f, x));
    const float lw = 0.010f, crack = FxBell(ed / max(lw, px)) * min(1.0f, lw / px), glow = exp(-ed * 26.0f);
    // 放射に走る長いひび
    const float a = atan2(p.y, p.x + 1e-7f) / FX_TAU * gP[1].w + 1.3f * (FxFbm2(p * 1.3f + 8.0f, 3) - 0.47f);
    const float sd = abs(frac(a) - 0.5f) * FX_TAU / max(gP[1].w, 1.0f) * r * gP[0].x, len = 0.62f + 0.38f * FxHash2(int2(int(floor(a)), 3));
    const float vein = FxBell(sd / max(0.012f, px)) * min(1.0f, 0.012f / px) * smoothstep(0.12f, 0.3f, r) * (1.0f - smoothstep(len * 0.6f, len, r)) * smoothstep(0.0f, 0.08f, front * 1.3f - r) * (1.0f - o);
    const float pop = exp(-t * 2.2f);
    float3 add = gColA.rgb * ice * (crack * 0.9f + glow * 0.22f) * gP[1].y * (0.35f + 2.2f * pop);
    add += gColA.rgb * (vein * 1.6f + exp(-sd * 18.0f) * vein * 0.4f) * gP[1].y * (0.30f + 1.8f * pop);
    add += lerp(gColA.rgb, gColC.rgb, 0.5f) * wave * (0.25f + 0.7f * dust + crack) * (1.0f - smoothstep(0.8f, 1.15f, r));
    const float cover = ice * gP[1].z * (0.35f + 0.65f * smoothstep(0.30f, 0.62f, dust + 0.25f * tone)) * (1.0f - 0.55f * crack);
    const float3 lit = gColB.rgb * (0.55f + 0.7f * tone) * (FxAmbient(float3(0, 1, 0)) + gSunCol.rgb * (saturate(gSunDir.y) / FX_PI) + 0.05f);
    const float edge = 1.0f - smoothstep(1.05f, 1.18f, r);
    return FxMix(add * edge, lit, cover * edge);
}
