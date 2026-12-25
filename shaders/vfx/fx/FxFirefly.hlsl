// FxFirefly.hlsl - 蛍。ゆっくり曲がりながら飛び、呼吸するように光って、ゆっくり消える。近くでは腹の先の灯と、暗い体が見える。
//   自作。格子 [2,1]（0 = 光, 1 = 体）x instances = 匹数, blend alpha（光は遮らずに足す）
//   p0 = 飛ぶ範囲の半分 xyz m, 灯の半径 m   p1 = 飛ぶ速さの目安（1/秒）, 光る周期 秒, 光っている割合 0..1, 明るさ
//   p2 = にじみの半径（灯の何倍か）, 仲間とそろう割合 0..1, 光の尾の長さ 秒, 床の高さ y m（原点から。-99 = なし）
//   colA.rgb = 灯の色, colB.rgb = にじみの色
#include "FxMagic.hlsli"
float3 Path(uint id, float t)
{
    const float3 c = (float3(FxRand(id, 1u), FxRand(id, 2u), FxRand(id, 3u)) * 2.0f - 1.0f) * gP[0].xyz; const float w = gP[1].x * lerp(0.6f, 1.4f, FxRand(id, 4u)), a = FxRand(id, 5u) * FX_TAU, b = FxRand(id, 6u) * FX_TAU, R = lerp(0.35f, 1.1f, FxRand(id, 7u));
    float3 p = c + R * float3(sin(w * t + a) + 0.45f * sin(2.7f * w * t + b), 0.30f * sin(1.3f * w * t + b) + 0.12f * sin(4.1f * w * t + a), cos(0.8f * w * t + b) + 0.45f * cos(2.3f * w * t + a));
    if (gP[2].w > -90.0f) p.y = max(p.y, gP[2].w + 0.08f); return p;
}
// 立ち上がりは速め、消えるのはゆっくり。間はほぼ真っ暗
float Glow(uint id, float t) { const float P = gP[1].y * lerp(lerp(0.75f, 1.35f, FxRand(id, 8u)), 1.0f, gP[2].y), x = frac(t / P + FxRand(id, 9u) * (1.0f - 0.85f * gP[2].y)) / max(gP[1].z, 0.05f); return smoothstep(0.0f, 0.28f, x) * pow(smoothstep(1.0f, 0.30f, x), 1.6f); }
FxV2P VSMain(FxVIn i)
{
    const uint id = i.iid, cell = i.vid / 6u, k = i.vid % 6u; const float2 c = float2((k == 1u || k == 2u || k == 4u) ? 1.0f : -1.0f, (k == 2u || k == 4u || k == 5u) ? 1.0f : -1.0f);
    const float3 p = Path(id, gTime.w), q = Path(id, gTime.w - gP[2].z), w = FxToWorld(p); const float z = dot(w - gCamPos.xyz, gCamFwd.xyz), g = Glow(id, gTime.w), r = gP[0].w * gLook.w; if (z < 0.1f) return FxCull();
    FxV2P o = (FxV2P)0; o.viewZ = z; o.iid = id; const float3 d = w - FxToWorld(q); const float L = 0.5f * length(d); const float3 tg = d * rsqrt(max(dot(d, d), 1e-10f));
    if (cell == 0u)
    {
        if (g < 0.004f) return FxCull(); const float2 th = FxThin(r, z); const float R = max(r * gP[2].x, 3.0f * th.x), hx = L + R; const float2 s0 = float2(dot(tg, gCamRight.xyz), dot(tg, gCamUp.xyz)); const float sl = length(s0); const float2 s = sl > 0.05f ? s0 / sl : float2(1, 0); const float Lp = L * sl;
        const float3 X = gCamRight.xyz * s.x + gCamUp.xyz * s.y, Y = gCamUp.xyz * s.x - gCamRight.xyz * s.y;
        o.wpos = w - 0.5f * d + X * (c.x * (Lp + R)) + Y * (c.y * R); o.a = float4(c.x * (Lp + R), c.y * R, Lp, th.x); o.b = float4(g * th.y / (1.0f + 0.4f * Lp / th.x), R, 0, g);
    }
    else
    {
        if (r < FxPxWorld(z) * 1.6f) return FxCull(); const float3 f = normalize(float3(d.x, 0.35f * d.y, d.z) + 1e-5f), side = FxRibbonSide(w, f); const float h = r * 2.3f;   // 灯は体の後ろの端
        o.wpos = w + f * (h * 0.75f + c.x * h) + side * (c.y * r * 1.25f); o.a = float4(c.x, c.y, FxRand(id, 11u), 0); o.b = float4(0, 0, 1, g);
    }
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj); return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    if (i.b.z > 0.5f)
    {
        const float2 q = i.a.xy; const float body = smoothstep(1.0f, 0.85f, length(q * float2(1.0f, 1.9f))), beat = 0.5f + 0.5f * sin(gTime.w * 180.0f + i.a.z * 9.0f), wing = 0.22f * smoothstep(1.0f, 0.7f, length((float2(q.x + 0.05f, abs(q.y) - 0.45f)) * float2(1.5f, 1.8f))) * (0.6f + 0.4f * beat);
        const float a = max(body, wing) * FxSoft(i); if (a < 0.01f) discard; return FxMix(gColA.rgb * (i.b.w * 0.10f * smoothstep(0.1f, -1.0f, q.x) * body), FxLit(0.03f, gCamUp.xyz), a);
    }
    const float d = length(float2(max(abs(i.a.x) - i.a.z, 0.0f), i.a.y)), r = i.a.w, fall = smoothstep(i.b.y, 0.2f * i.b.y, d);
    return FxAdd((gColA.rgb * exp(-d * d / (r * r)) + gColB.rgb * fall * fall * (0.13f / (1.0f + d * d / (r * r * 7.0f)))) * (i.b.x * gP[1].w * FxSoft(i)));
}
