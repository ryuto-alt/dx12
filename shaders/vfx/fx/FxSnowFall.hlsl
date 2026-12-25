// FxSnowFall.hlsl - 吹雪の雪粒。小さな粒の群れが風のうねりに乗って流れ、カメラのすぐ前の粒は大きくぼける。結晶の形が見えるのは、ごく近くだけ。
//   自作。格子 [粒/個数, 1] x instances（1 マス = 1 粒）, blend distort
//   p0 = 箱の半分 x m, 箱の上の端 y m, 箱の半分 z m, 床の高さ y m
//   p1 = 風 x m/秒, 落ちる速さ m/秒, 風 z m/秒, うねりの幅 m   p2 = 粒の半径 最小 m, 最大 m, 筋の長さ 秒, 濃さ
//   p3 = x カメラの前の粒の割合 0..1, y その範囲の半分 m, z ぼけの強さ, w 風のむらの強さ 0..1
//   colA.rgb = 雪の色
#include "FxWeather.hlsli"
float3 Sway(float3 p, float t, float r)
{
    const float a = 0.55f * p.x - 2.2f * t, b = 0.8f * p.z + 1.7f * t, k = 0.7f + 0.6f * r;
    return gP[1].w * k * float3(sin(a + 0.6f * p.y) + 0.4f * sin(2.7f * a + p.z), 0.7f * sin(a * 1.3f + 1.0f + b * 0.5f) + 0.35f * sin(3.1f * b), cos(b + 0.7f * p.y) + 0.4f * sin(2.3f * b + p.x))
         + 0.03f * float3(sin(9.0f * t + r * 40.0f), 0.0f, cos(8.0f * t + r * 70.0f));
}
FxV2P VSMain(FxVIn i)
{
    const uint slot = i.iid * gGrid.x + i.vid / 6u, k = i.vid % 6u; const float2 c = float2((k == 1u || k == 2u || k == 4u) ? 1.0f : -1.0f, (k == 2u || k == 4u || k == 5u) ? 1.0f : -1.0f);
    const bool lens = FxRand(slot, 9u) < gP[3].x; const float r = FxRand(slot, 1u);
    float3 half3 = float3(gP[0].x, 0.5f * (gP[0].y - gP[0].w), gP[0].z), mid = float3(0, 0.5f * (gP[0].y + gP[0].w), 0); const float3 cam = FxToLocal(gCamPos.xyz);
    if (lens) { if (any(abs(cam - mid) > half3)) return FxCull(); mid = cam; half3 = gP[3].y; }
    const float3 W = float3(gP[1].x, -gP[1].y * lerp(0.7f, 1.3f, r), gP[1].z) * lerp(0.8f, 1.2f, FxRand(slot, 2u)), p0 = float3(FxRand(slot, 3u), FxRand(slot, 4u), FxRand(slot, 5u)) * 2.0f * half3;
    const float3 b = p0 + frac(W * gTime.w / (2.0f * half3) ) * 2.0f * half3 - (mid - half3), q = b - floor(b / (2.0f * half3)) * 2.0f * half3 + mid - half3;   // 箱の中で一周する（場所はワールドに止まったまま。カメラに付いて回らない）
    const float dt = gP[2].z; const float3 A = q + Sway(q, gTime.w, r), B = A - (W * dt + Sway(q, gTime.w, r) - Sway(q - W * dt, gTime.w - dt, r));
    const float3 m01 = abs(q - mid) / half3; float a = smoothstep(1.0f, 0.82f, max(m01.x, max(m01.y, m01.z)));
    if (!lens) a *= lerp(1.0f, 1.5f * WxGust(q.xz, gP[1].xz, 3.0f, gTime.w), gP[3].w); if (A.y < gP[0].w || a < 0.03f) return FxCull();
    const float3 w0 = FxToWorld(A), w1 = FxToWorld(B), d = w0 - w1; const float z = dot(w0 - gCamPos.xyz, gCamFwd.xyz); if (z < 0.10f) return FxCull();
    const float rad = lerp(gP[2].x, gP[2].y, FxRand(slot, 6u) * FxRand(slot, 7u)) * gLook.w, coc = gP[3].z * abs(1.0f - z / 3.0f) * smoothstep(1.3f, 0.5f, z);
    const float2 th = FxThin(rad, z); const float R = th.x + coc, blur = coc / R;
    float2 s = float2(dot(d, gCamRight.xyz), dot(d, gCamUp.xyz)); const float len = min(length(s) * 0.5f, lerp(1e3f, 0.35f * R, saturate(blur * 3.0f))); s = len > 1e-5f ? normalize(s) : float2(1, 0);
    const float3 X = gCamRight.xyz * s.x + gCamUp.xyz * s.y, Y = gCamRight.xyz * -s.y + gCamUp.xyz * s.x; const float hx = len + R * 1.9f, hy = R * 1.9f;
    FxV2P o; o.wpos = 0.5f * (w0 + w1) + X * (c.x * hx) + Y * (c.y * hy); o.pos = mul(float4(o.wpos, 1.0f), gViewProj); o.nrm = 0.0f; o.uv = c; o.viewZ = z; o.iid = slot;
    o.a = float4(c.x * hx / R, c.y * hy / R, len / R, a * (blur > 0.05f ? saturate(1.5f * rad / R) : pow(th.y, 0.8f)) * rcp(1.0f + 0.35f * len / R)); o.b = float4(blur, R / FxPxWorld(z), FxRand(slot, 8u), 0.0f);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float d = length(float2(max(abs(i.a.x) - i.a.z, 0.0f), i.a.y)); const float soft = FxSoft(i);
    float a = lerp(exp(-1.2f * d * d) * smoothstep(1.9f, 1.4f, d), smoothstep(1.35f, 0.55f, d), saturate(i.b.x * 1.6f - 0.2f));   // ぼけた粒は、縁がわずかに明るい円
    [branch] if (i.b.y > 7.0f && i.b.x < 0.45f)                                 // ごく近く: 六つの枝
    {
        float2 q = FxRot(i.a.xy, i.b.z * 6.0f); const float s6 = FX_PI / 3.0f, an = atan2(q.y, q.x); q = length(q) * float2(cos(abs(frac(an / s6 + 0.5f) - 0.5f) * s6), sin(abs(frac(an / s6 + 0.5f) - 0.5f) * s6));
        const float w = 0.10f, arm = smoothstep(w, w * 0.4f, q.y) * step(q.x, 1.15f), br = smoothstep(w, w * 0.4f, abs(frac((q.x - q.y * 0.6f) * 3.4f) - 0.5f) * 0.5f) * step(q.y, 0.42f * (1.2f - q.x)) * step(0.2f, q.x);
        a = lerp(a, max(max(arm, 0.8f * br), 0.75f * smoothstep(0.30f, 0.22f, length(q))), smoothstep(7.0f, 11.0f, i.b.y) * smoothstep(0.45f, 0.2f, i.b.x));
    }
    a = saturate(a * i.a.w * gP[2].w * soft); if (a < 0.003f) discard;
    // 奥の絵の明るさも少しもらう（街灯の近くの粒が、暗い影絵にならない）
    const float3 sky = 0.85f * FxAmbient(float3(0, 1, 0)) + 0.15f * FxAmbient(float3(0, -1, 0)); const float3 c = gColA.rgb * (lerp(sky, dot(sky, float3(0.25f, 0.55f, 0.20f)) * float3(0.92f, 0.98f, 1.10f), 0.7f) + 0.24f * gSunCol.rgb + 0.22f * FxOwnLight(i.wpos)) * (1.0f + 1.8f / (1.0f + 6.0f * dot(gSunCol.rgb, 0.333f)));   // 夜は少し持ち上げて、粒を読めるようにする
    return float4((c + 0.75f * WxLens(i) / (1.0f + 4.0f * dot(gSunCol.rgb, 0.333f))) * a * gLook.x, a);
}
