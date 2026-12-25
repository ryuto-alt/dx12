// FxFallCurtain.hlsl - 滝の水の幕と、ちぎれて落ちる玉、滝つぼのしぶき。上でまとまった水が、落ちて速くなるほど縦に裂け、白く泡立ち、玉になる。
//   自作。原点が滝つぼの真ん中。水は奥（-Z）の上の縁から、手前（+Z）へ弧を描いて落ちる。blend distort
//   幕: 格子 [64,80], instances = 重ねる枚数   玉・しぶき: 格子 [粒/個数,1] x instances
//   p0 = x 幕の半分の幅 m, y 落ちる高さ m, z 縁を出る速さ m/秒, w 0 = 幕 / 1 = 幕からちぎれた玉 / 2 = 滝つぼのしぶき
//   p1 = x 重ねる間隔 m（しぶき: 立つ範囲の奥行き m）, y 裂け始める割合 0..1, z 玉の太さの半分 m, w しぶきの上への速さ m/秒
//   colA.rgb = 泡の色, colB.rgb = 水の吸収（1/m）
#include "FxWater.hlsli"
static const float G = 9.8f;
float  FallT() { return sqrt(2.0f * gP[0].y / G); }
float3 Fall(float x, float tau, float v, uint k) { return float3(x, gP[0].y - 0.5f * G * tau * tau, v * tau - gP[0].z * FallT()); }
FxV2P VSMain(FxVIn i)
{
    const float Tf = FallT(); FxV2P o;
    if (gP[0].w < 0.5f)
    {
        const float2 uv = FxGridUv(i.vid); const float tau = Tf * (uv.y * 1.10f - 0.10f), u = uv.x * 2.0f - 1.0f, k = float(i.iid);
        float3 p; const float v = gP[0].z * (1.0f + 0.10f * k), a = gTime.w - max(tau, 0.0f);
        const float wob = FxNoise2(float2(u * 3.0f + k * 9.0f, a * 1.7f)) - 0.5f + 0.5f * (FxNoise2(float2(u * 11.0f, a * 5.0f + k)) - 0.5f), q = max(tau, 0.0f) / Tf;
        p = Fall(u * gP[0].x * (1.0f - 0.07f * q + 0.03f * k * q), max(tau, 0.0f), v, i.iid);
        if (tau < 0.0f) p.z += tau * gP[0].z;                                  // 縁の手前は、平らに流れて来る
        p.y += 0.05f * wob * (1.0f - q); p.z += gP[1].x * k + 0.28f * wob * q;
        o = FxEmit(p, float3(0, 0, 1), uv, i.iid); o.a = float4(u * gP[0].x, a, q, tau); o.b = float4(wob, 0, 0, 0); return o;
    }
    const uint slot = i.iid * gGrid.x + i.vid / 6u, m = i.vid % 6u; const float2 c = float2((m == 1u || m == 2u || m == 4u) ? 1.0f : -1.0f, (m == 2u || m == 4u || m == 5u) ? 1.0f : -1.0f);
    const bool sp = gP[0].w > 1.5f; const float up = gP[1].w * lerp(0.25f, 1.0f, FxRand(slot, 1u) * FxRand(slot, 2u)), life = sp ? 2.0f * up / G : Tf, s = gTime.w / life + FxRand(slot, 3u), cy = floor(s), age = (s - cy) * life; const uint id = slot + 524287u * uint(cy);
    float x = (FxRand(id, 4u) * 2.0f - 1.0f) * gP[0].x; const float r5 = FxRand(id, 5u), r6 = FxRand(id, 6u); float3 p, v;
    if (sp) { const float an = r5 * FX_TAU, h = up * lerp(0.10f, 0.45f, r6); v = float3(cos(an) * h, up - G * age, sin(an) * h + 0.25f * up); p = float3(x * 1.05f, 0.03f, (FxRand(id, 7u) - 0.5f) * gP[1].x) + float3(v.x * age, up * age - 0.5f * G * age * age, v.z * age); }
    else { const float vz = gP[0].z * (0.9f + 0.5f * r5); p = Fall(x + (r6 - 0.5f) * 0.35f * age, age, vz, 0u) + float3(0, 0.0f, 0.10f + 0.25f * r6 * age); v = float3((r6 - 0.5f) * 0.35f, -G * age, vz); if (age < life * gP[1].y * (0.5f + r5)) return FxCull(); }
    const float3 w = FxToWorld(p), d = FxDirToWorld(v) * min(0.014f, age); const float z = dot(w - gCamPos.xyz, gCamFwd.xyz); if (z < 0.1f) return FxCull();
    const float big = FxRand(id, 8u); const float2 th = FxThin(gP[1].z * gLook.w * (0.35f + 1.6f * big * big * big), z); const float len = 0.5f * length(d); const float3 tg = d * rsqrt(max(dot(d, d), 1e-10f)), side = FxRibbonSide(w, tg);
    const float hx = len + th.x * 1.7f, hy = th.x * 1.7f; o = (FxV2P)0; o.wpos = w - 0.5f * d + tg * (c.x * hx) + side * (c.y * hy); o.pos = mul(float4(o.wpos, 1.0f), gViewProj); o.viewZ = z; o.iid = id; o.uv = c;
    o.a = float4(c.x * hx / th.x, c.y * hy / th.x, len / th.x, pow(th.y, 0.8f) * smoothstep(0.0f, 0.1f, age / life) * smoothstep(1.0f, 0.9f, age / life)); o.b = float4(0, 1, big, 0); return o;
}
// 滝の水は泡が多く、色はほとんど白い（氷や水の斬撃の濃い青へ寄せる色づけを戻す）
float3 Pale(float3 c) { return lerp(dot(c, float3(0.30f, 0.50f, 0.20f)) * float3(0.90f, 1.00f, 1.08f), c, 0.16f); }
float4 PSMain(FxV2P i) : SV_Target
{
    const float3 v = MgToCam(i.wpos);
    if (i.b.y > 0.5f)
    {
        const float d = length(float2(max(abs(i.a.x) - i.a.z, 0.0f), i.a.y)), a = saturate(exp(-1.1f * d * d) * smoothstep(1.7f, 1.2f, d) * i.a.w * 0.85f * FxSoft(i)); if (a < 0.004f) discard;
        const float3 n = normalize(v + gCamUp.xyz * (0.8f * i.a.y));
        return float4(Pale(WtShade(i, n, 0.01f, 0.05f, 0.75f, gColB.rgb, gColA.rgb)) * a * gLook.x, a);
    }
    // a.y = この水が縁を出た時刻。落ちる間は変わらないので、模様は水と一緒に速くなり、自然に縦へ伸びる
    const float x = i.a.x, a = i.a.y, q = i.a.z, k = float(i.iid) * 7.3f;
    const float2 P = float2(x, a);
    const float strand = MgFbmPx(P * float2(9.0f, 2.2f) + k, 4, 1.7f), fine = MgFbmPx(P * float2(31.0f, 6.0f) + k * 1.7f, 3, 1.6f), lump = MgFbmPx(P * float2(2.1f, 2.6f) + k * 2.1f, 3, 1.8f);
    const float s = 0.50f * strand + 0.24f * fine + 0.36f * lump + 0.04f, tear = smoothstep(gP[1].y * 0.5f, 1.0f, q), edge = smoothstep(0.0f, 0.20f + 0.25f * q, 1.0f - abs(x) / gP[0].x + 0.35f * (strand - 0.6f));
    const float cut = lerp(0.10f + 0.12f * i.iid, 0.60f, tear), al = saturate(smoothstep(cut, cut + 0.16f, s) * edge * lerp(0.95f, 0.80f, q)) * FxSoft(i); if (al < 0.004f) discard;
    const float e = 0.012f; const float2 g = float2(MgFbmPx((P + float2(e, 0)) * float2(9.0f, 2.2f) + k, 4, 1.7f) - strand, MgFbmPx((P + float2(0, e)) * float2(9.0f, 2.2f) + k, 4, 1.7f) - strand) / e;
    float3 n = normalize(FxDirToWorld(normalize(float3(-0.10f * g.x + 0.25f * (fine - 0.5f), 0.45f * (1.0f - q) + 0.10f * g.y, 1.0f)))); if (dot(n, v) < 0.0f) n = reflect(n, v);
    const float foam = saturate(0.12f + 1.15f * smoothstep(0.02f, 0.75f, q + 0.30f * (lump - 0.5f)) * (0.35f + 0.9f * smoothstep(0.35f, 0.75f, 0.6f * fine + 0.4f * strand)));
    return float4(Pale(WtShade(i, n, 0.06f + 0.10f * lump, 0.10f, foam, gColB.rgb, gColA.rgb * (0.45f + 0.95f * smoothstep(0.3f, 0.8f, s) * (0.5f + fine)))) * al * gLook.x, al);
}
