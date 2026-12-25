// FxCrawlArc.hlsl - 床や水面をはう小さな放電。短い折れ線が、中心から外へ場所を移しながら、ついては消える。混ぜは add。
//   自作。格子 28 x 2 x 本数
//   p0 = 届く半径 m, 床の高さ m（ローカル）, 太さの半分 m, 1 本の長さ m
//   p1 = 出続ける秒, 1 本の寿命 最小 秒, 最大 秒, 外へ広がり切る秒
//   colorA = 外側の色, colorB = 床への照り, colorC = 芯
#include "FxMagic.hlsli"
float2 Walk(uint id, float s, float a0, float L)
{
    float2 p = 0.0f; const float x = s * 9.0f; const uint n = uint(x);
    [loop] for (uint k = 0u; k <= n && k < 9u; ++k) { const float a = a0 + (FxRand(id * 16u + k, 61u) - 0.5f) * 2.3f; p += float2(cos(a), sin(a)) * L / 9.0f * (0.5f + FxRand(id * 16u + k, 62u)) * (k == n ? x - float(n) : 1.0f); }
    return p;
}
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint id = i.iid; const float r0 = FxRand(id, 1u), t0 = gP[1].x * r0 * r0, life = lerp(gP[1].y, gP[1].z, FxRand(id, 2u)), age = gTime.x - t0, x = age / life;
    if (age < 0.0f || x >= 1.0f) return FxCull();
    const float far_ = gP[0].x * FxEaseOut(gTime.x / max(gP[1].w, 1e-3f)), a = FxRand(id, 3u) * FX_TAU, rr = far_ * sqrt(FxRand(id, 4u)) * 0.85f, L = gP[0].w * (0.4f + 1.1f * FxRand(id, 5u) * FxRand(id, 5u)) * (1.0f - 0.45f * r0);
    const float2 o0 = float2(cos(a), sin(a)) * rr; const float a1 = a + (FxRand(id, 6u) - 0.5f) * 1.8f, s = uv.x, e = s > 0.5f ? -0.02f : 0.02f;
    const float2 p = o0 + Walk(id, s, a1, L), q = o0 + Walk(id, s + e, a1, L);
    const float3 c = FxToWorld(float3(p.x, gP[0].y + 0.012f + 0.05f * sin(s * FX_PI) * FxRand(id, 7u), p.y)), n = FxToWorld(float3(q.x, gP[0].y + 0.012f, q.y));
    const float px = FxPxWorld(dot(c - gCamPos.xyz, gCamFwd.xyz)), w = gP[0].z * gLook.w * (0.4f + 0.9f * FxRand(id, 8u)) * pow(saturate(1.0f - s), 0.6f) * smoothstep(0.0f, 0.16f, s) * smoothstep(x * 1.3f - 0.4f, x * 1.3f, s) * (1.0f - 0.5f * x), ww = max(w, px);
    FxV2P o = MgEmit(c + FxRibbonSide(c, (n - c) * sign(e)) * ((uv.y * 2.0f - 1.0f) * ww * 6.0f), float2(s, uv.y * 2.0f - 1.0f), id);
    o.a = float4(x, min(1.0f, w / ww), smoothstep(x * 1.3f - 0.4f, x * 1.3f, s) , 1.0f - 0.7f * r0);   // 根元から消える
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float y = abs(i.uv.y) * 6.0f, win = saturate(1.0f - i.uv.y * i.uv.y);
    const float3 c = gColC.rgb * exp(-pow(y, 3.0f)) * 3.0f + gColA.rgb * exp(-y * y / 5.0f) * 1.2f + gColB.rgb * exp(-y * 0.7f) * win * 0.6f;
    return FxAdd(c * i.a.y * i.a.z * i.a.w * (1.0f - i.a.x * i.a.x));
}
