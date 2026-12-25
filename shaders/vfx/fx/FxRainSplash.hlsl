// FxRainSplash.hlsl - 雨粒が面を叩いた王冠と、はねた小さな玉。床・屋根・箱の上のどこでも、見えている面を深度から探して立てる。
//   自作。格子 [14,3], instances = 同時に出る数, blend distort。原点と箱は FxRainFall とそろえる
//   p0 = FxRainFall の p0 と同じ   p1 = 王冠の半径 m, 高さ m, 寿命 秒, 濃さ 0..1
//   p2 = x 散らす形（0 = 箱いっぱい, 1 = 原点のまわりの円に集める）
#include "FxWeather.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float P = gP[1].z * (1.0f + 0.6f * FxRand(i.iid, 1u)), s = gTime.w / P + FxRand(i.iid, 2u), cy = floor(s), x = s - cy; const uint id = i.iid + 65537u * uint(cy);
    const float r0 = FxRand(id, 4u), an = FxRand(id, 5u) * FX_TAU; const float2 q = gP[2].x > 0.5f ? float2(cos(an), sin(an)) * pow(r0, 0.8f) * gP[0].xz : (float2(r0, FxRand(id, 5u)) * 2.0f - 1.0f) * gP[0].xz;
    float3 hit; if (!WxHit(FxToWorld(float3(q.x, gP[0].y, q.y)), FxToWorld(float3(q.x, gP[0].w - 0.15f, q.y)), 26u, hit)) return FxCull();
    const float z = dot(hit - gCamPos.xyz, gCamFwd.xyz), big = lerp(0.5f, 1.25f, FxRand(id, 6u) * FxRand(id, 7u) + 0.3f) * gLook.w, R = gP[1].x * big, H = gP[1].y * big; const float2 uv = FxGridUv(i.vid);
    if (R < FxPxWorld(z) * 0.7f) return FxCull();                              // 1 画素に満たない王冠は、ちらつくだけなので描かない
    FxV2P o; const uint cell = i.vid / 6u;
    if (cell >= gGrid.x * (gGrid.y - 1u))                                      // 最後の 1 段 = はねた玉
    {
        const uint k = cell % gGrid.x, m = i.vid % 6u; if (k > 5u) return FxCull();
        const float2 c = float2((m == 1u || m == 2u || m == 4u) ? 1.0f : -1.0f, (m == 2u || m == 4u || m == 5u) ? 1.0f : -1.0f);
        const float a = FxRand(id * 8u + k, 9u) * FX_TAU, t = x * P, up = sqrt(19.6f * H) * lerp(0.7f, 1.7f, FxRand(id * 8u + k, 10u)); const float3 p = hit + float3(cos(a), 0, sin(a)) * (R * 0.7f + t * 0.35f * big) + float3(0, up * t - 4.9f * t * t, 0);
        if (p.y < hit.y) return FxCull();
        const float2 th = FxThin(0.0011f * big, z); o.wpos = p + (gCamRight.xyz * c.x + gCamUp.xyz * c.y) * th.x * 2.2f; o.a = float4(c * 2.2f, th.y, 1.0f); o.uv = uv;
    }
    else
    {
        const float a = uv.x * FX_TAU, v = saturate(uv.y * float(gGrid.y) / float(gGrid.y - 1u)), h = H * 4.0f * x * (1.0f - x) * (0.55f + 0.9f * FxNoise2(float2(cos(a) * 1.7f + id % 97u, sin(a) * 1.7f)));
        const float r = R * (0.35f + 0.65f * sqrt(x)) * (1.0f + 0.45f * v); o.wpos = hit + float3(cos(a) * r, h * v + 0.001f, sin(a) * r); o.a = float4(0, 0, 0, 0); o.uv = float2(uv.x, v);
    }
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj); o.nrm = 0.0f; o.viewZ = dot(o.wpos - gCamPos.xyz, gCamFwd.xyz); o.iid = id; o.b = float4(x, FxRand(id, 11u), z, 0);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    float a;
    if (i.a.w > 0.5f) a = exp(-dot(i.a.xy, i.a.xy)) * i.a.z;
    else { const float f = FxNoise2(float2(i.uv.x * 14.0f, i.b.y * 50.0f)), top = 0.35f + 0.75f * f; a = smoothstep(top, top - 0.35f, i.uv.y) * (0.25f + 0.75f * i.uv.y) * (0.5f + 0.7f * f); }
    a = saturate(a * gP[1].w * smoothstep(1.0f, 0.55f, i.b.x)); if (a < 0.004f || FxSceneZ(i.pos.xy) < i.viewZ - 0.01f) discard;
    return float4((WxLens(i) * 1.25f) * a * gLook.x, a);
}
