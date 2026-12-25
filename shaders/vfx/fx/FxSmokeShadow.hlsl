// FxSmokeShadow.hlsl - 煙の影を、床や物の色に掛け算する（layers[].light.shadow）。立体を描く直前に、VfxLayers が 1 つの煙につき 1 回描く。blend は ZERO / SRC_COLOR。
//   画素の深度からワールドの位置を戻し、光へ向かう線が煙の箱を抜けるまでの厚みを、光の格子の「箱の入り口」の値で読む。環境光の分は暗くしない。
#include "FxCommon.hlsli"

static const float kReach = 4.0f;   // 影を落とす長さ（箱の一番長い辺の何倍まで）

FxV2P VSMain(FxVIn i)
{
    // 箱と、光の下流へずらした箱の 16 個の角を覆う四角
    const float3 lo = gVlLo.xyz, hi = gVlHi.xyz, e = hi - lo, away = -gVlKey.xyz * (kReach * max(e.x, max(e.y, e.z)));
    float2 mn = 1e9f, mx = -1e9f; float zMin = 1e9f, zMax = -1e9f;
    const bool ortho = gCamPos.w > 0.5f;
    for (uint k = 0u; k < 16u; ++k)
    {
        const float3 c = float3((k & 1u) ? hi.x : lo.x, (k & 2u) ? hi.y : lo.y, (k & 4u) ? hi.z : lo.z) + ((k & 8u) ? away : 0.0f);
        const float3 d = FxToWorld(c) - gCamPos.xyz;
        const float  z = dot(d, gCamFwd.xyz);
        const float2 s = float2(dot(d, gCamRight.xyz), dot(d, gCamUp.xyz)) / (ortho ? 1.0f : max(z, 0.05f));
        mn = min(mn, s); mx = max(mx, s); zMin = min(zMin, z); zMax = max(zMax, z);
    }
    if (zMax <= 0.05f) return FxCull();
    if (zMin <= 0.05f) { zMin = 0.05f; if (!ortho) { mn = -4.0f; mx = 4.0f; } }
    const float2 s = lerp(mn, mx, FxGridUv(i.vid)) * (ortho ? 1.0f : zMin);
    FxV2P o = (FxV2P)0;
    o.wpos = gCamPos.xyz + gCamFwd.xyz * zMin + gCamRight.xyz * s.x + gCamUp.xyz * s.y;
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj);
    o.pos.z = max(o.pos.z, 1e-6f * o.pos.w);
    return o;
}

float3 WorldAt(FxV2P i, float2 px, out bool ok)
{
    const float z = FxSceneZ(i.pos.xy + px);
    ok = z < 1e8f;
    // 画素の線: wpos は四角の面の上なので、同じ画素ではそのまま、隣の画素は 1 画素の大きさで足す
    const float3 w = i.wpos + ddx(i.wpos) * px.x + ddy(i.wpos) * px.y;
    if (gCamPos.w > 0.5f) return w + gCamFwd.xyz * (z - dot(w - gCamPos.xyz, gCamFwd.xyz));
    const float3 d = w - gCamPos.xyz;
    return gCamPos.xyz + d * (z / max(dot(d, gCamFwd.xyz), 1e-4f));
}

float4 PSMain(FxV2P i) : SV_Target
{
    bool ok, okx, oky;
    const float3 wp = WorldAt(i, 0.0f, ok);
    const float3 wx = WorldAt(i, float2(1.0f, 0.0f), okx), wy = WorldAt(i, float2(0.0f, 1.0f), oky);
    if (!ok || gVlSrv.x == 0xFFFFFFFFu) return 1.0f;
    const float3 lo = gVlLo.xyz, hi = gVlHi.xyz, p = FxToLocal(wp), dir = gVlKey.xyz;
    const float3 sgn = float3(dir.x < 0.0f ? -1.0f : 1.0f, dir.y < 0.0f ? -1.0f : 1.0f, dir.z < 0.0f ? -1.0f : 1.0f);
    const float3 inv = sgn / max(abs(dir), 1e-6f), a = (lo - p) * inv, b = (hi - p) * inv, tn = min(a, b), tf = max(a, b);
    const float  t0 = max(max(tn.x, max(tn.y, tn.z)), 0.0f), t1 = min(tf.x, min(tf.y, tf.z));
    const float3 e = hi - lo;
    const float  reach = kReach * max(e.x, max(e.y, e.z));
    if (t0 >= t1 || t0 > reach) return 1.0f;
    Texture3D<float4> g = ResourceDescriptorHeap[gVlSrv.x];
    const float T = exp(-g.SampleLevel(gFxClamp, (p + dir * (t0 + 0.004f * reach) - lo) / e, 0).x);
    // 面の向き（深度の差から）。光に背を向けた面は、もともと光が当たっていないので暗くしない
    const float3 nr = cross(wy - wp, wx - wp);
    const float3 n = nr * rsqrt(max(dot(nr, nr), 1e-20f)), toLight = normalize(FxDirToWorld(dir));
    const float  ndl = okx && oky ? saturate(abs(dot(n, toLight)) * (dot(n, gCamPos.w > 0.5f ? -gCamFwd.xyz : gCamPos.xyz - wp) * dot(n, toLight) >= 0.0f ? 1.0f : 0.0f)) : 0.5f;
    const float3 w3 = float3(0.30f, 0.59f, 0.11f);
    const float  sun = gSunDir.w * dot(gSunCol.rgb, w3) / FX_PI, own = dot(FxOwnLight(wp), w3) / FX_PI, amb = max(dot(FxAmbient(float3(0, 1, 0)), w3), 1e-3f);
    const float  key = (gVlKey.w < 1.5f ? sun : gVlKey.w < 2.5f ? own : 0.0f) * ndl, rest = amb + (gVlKey.w < 1.5f ? own : sun * 0.5f);
    const float  k = (rest + key * T) / (rest + key);
    return float4(lerp(1.0f, k, gVlHi.w * (1.0f - smoothstep(0.6f, 1.0f, t0 / reach))).xxx, 1.0f);
}
