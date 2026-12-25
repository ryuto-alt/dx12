// FxWetFloor.hlsl - 水が散った床。濡れた所は色が沈み、灯りと空がはっきり映る。線のまわりは水たまり、外は大小のしずくの跡。混ぜは distort（床の絵を読んで暗くする）
//   自作。格子 1 x 1。深度から床へ貼る
//   p0 = 線の始まりの z m, 終わりの z m, 床の高さ m（ローカル）, 水たまりの幅の半分 m
//   p1 = 走り切る秒, しずくが広がる秒, 乾き始める秒, 乾き切る秒   p2 = しずくの跡が届く幅 m, 波の強さ, 濡れた暗さ 0..1, 0
#include "FxWater.hlsli"
FxV2P VSMain(FxVIn i) { const float w = gP[2].x; return MgDecalVS(i, float3(-w, gP[0].z - 0.12f, min(gP[0].x, gP[0].y) - w * 0.4f), float3(w, gP[0].z + 0.2f, max(gP[0].x, gP[0].y) + w * 0.4f)); }
float4 PSMain(FxV2P i) : SV_Target
{
    bool hit; const float3 wp = MgDecalPos(i, hit), p = FxToLocal(wp); if (!hit || abs(p.y - gP[0].z) > 0.2f) discard; const float face = MgFacing(i, float3(0, 1, 0)); if (face <= 0.0f) discard;
    const float len = gP[0].y - gP[0].x, u = saturate((p.z - gP[0].x) / len), age = gTime.x - u * gP[1].x; if (age < 0.0f) discard;
    const float over = max(max(min(gP[0].x, gP[0].y) - p.z, p.z - max(gP[0].x, gP[0].y)), 0.0f), x = length(float2(p.x, over)), px = FxFloorPx(p.xz, wp);
    const float n = MgFbmPx(p.xz * 2.3f + 5.0f, 4, 1.9f), dry = smoothstep(gP[1].z, gP[1].w, age), gr = 1.0f - exp(-age * 9.0f);
    float m = smoothstep(0.0f, 0.03f + px, gP[0].w * (0.25f + 1.5f * n) * gr * smoothstep(0.0f, 0.12f, u + 0.02f) - x);                               // 水たまり
    float dome = m; float2 tilt = 0.0f;
    [unroll] for (uint k = 0u; k < 3u; ++k)                                               // しずくの跡: 大中小の 3 段。外ほどまばら
    {
        const float cs = k == 0u ? 0.21f : k == 1u ? 0.095f : 0.043f; const float2 g = p.xz / cs + float(k) * 7.3f, c0 = floor(g); const int2 ic = int2(c0) + int(k) * 97; const float h = FxHash2(ic), h2 = FxHash2(ic + 311), h3 = FxHash2(ic + 733);
        const float2 e = g - c0 - 0.28f - 0.44f * float2(h2, h3); const float r = 0.05f + 0.20f * h * h, far01 = saturate(x / gP[2].x), on = step(h2, 0.85f - 0.95f * far01) * step(gP[1].y * (0.25f + 0.75f * h3) * (0.3f + far01), age) * smoothstep(1.0f, 0.8f, far01);
        const float d = r + 0.05f * (FxNoise2(p.xz * 60.0f) - 0.5f) - length(e), a = on * saturate(d * cs / max(px, 1e-4f) + 0.5f) * saturate(r * cs * 2.0f / px); m = max(m, a); dome = max(dome, a * 0.9f); tilt += a * e / r * 0.35f;
    }
    m *= saturate(1.15f - dry * (1.3f + 0.5f * n)) * face; if (m <= 0.003f) discard;
    // 波: 線から外へ走る輪と、細かい揺れ
    const float wv = exp(-age * 2.2f) * gP[2].y; const float2 dir = normalize(float2(p.x, 0.001f + over * sign(p.z - gP[0].x)) + 1e-4f), nn = float2(FxNoise2(p.xz * 13.0f + age * 2.0f), FxNoise2(p.xz * 13.0f + 31.0f - age * 1.7f)) - 0.5f;
    const float2 sl = tilt + dir * (sin(x * 38.0f - age * 21.0f) * wv * 0.20f * exp(-x * 1.4f)) + nn * (0.05f + 0.35f * wv); const float3 N = normalize(FxDirToWorld(float3(-sl.x, 1.0f, -sl.y))), v = MgToCam(wp);
    const float nv = saturate(dot(N, v)), F = 0.02f + 0.98f * pow(1.0f - nv, 5.0f); FxV2P j = i; j.wpos = wp; j.viewZ = FxSceneZ(i.pos.xy);
    const float2 off = MgToScreen(FxDirToWorld(float3(sl.x, 0, sl.y))) * 0.05f / FxPxWorld(j.viewZ);
    float3 c = MgBehind(j, clamp(off, -40.0f, 40.0f)) * lerp(1.0f, gP[2].z, saturate(m * 1.2f)) * (1.0f - F) + dot(FxAmbient(reflect(-v, N)), 0.3333f) * float3(0.6f, 0.95f, 1.3f) * F + WtGlint(wp, N, v, 90.0f) * dome * 0.55f;
    return float4(max(c, 0.0f) * m * gLook.x, m);
}
