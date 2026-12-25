// FxWaterDrop.hlsl - 膜の縁と指の先からちぎれた水の玉と、細かい霧。透明な玉は奥が逆さに見え、縁が暗く、灯りが点で映る。速い玉は 1/48 秒ぶん伸びる。混ぜは玉が distort, 霧が alpha
//   自作。p0..p4 は、もとの膜（FxWaterSheet）と同じ値を入れる。格子 1 x 1 x 個数
//   p5 = 半径の最小 m, 最大 m, 寿命 最大 秒, 床の高さ m（レイヤーの原点から。-99 = なし）
//   p6 = 0 玉 / 1 霧, 霧の濃さ 0..1, 点から飛ばす: 速さ m/秒（0 = 膜の縁から）, 開き（度）   p7 = 点から飛ばす向き xyz, 出終わる秒
//   p6 = 0, 裂け目の走る速さ, 0, 当たる所の線の位置 を入れると、FxWaterSheet の糸の網が切れる場所と時刻から、外向き + 糸の向きの速さで飛び散る（p7.z = 裂け始める時刻 秒）
//   膜の縁から出すときは p7.x = もとの膜の丸み m（FxWaterSheet の p6.x）
//   colorA = 水を通る光の色, colorB = 玉の中に残る魔力の光, colorC = 霧と泡の色
#define WT_CUP (gP[6].z > 0.0f ? 0.0f : gP[7].x)
#include "FxWater.hlsli"
float3 Fly(float3 p, float3 v, float t, float k, float fl) { const float e = (1.0f - exp(-k * t)) / k; float3 q = p + v * e; q.y -= 9.8f * (t - e) / k; q.y = max(q.y, fl); return q; }
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid), c = uv * 2.0f - 1.0f; const uint id = i.iid + uint(gP[4].w) * 8191u; const bool mist = gP[6].x > 0.5f;
    const float r0 = FxRand(id, 1u), r1 = FxRand(id, 2u), r2 = FxRand(id, 3u), r3 = FxRand(id, 4u); float3 p, v; float t0;
    const float3 rv = float3(FxRand(id, 5u), FxRand(id, 6u), FxRand(id, 7u)) - 0.5f;
    if (gP[6].z > 0.0f)
    {
        const float3 ax = normalize(FxDirToWorld(gP[7].xyz)), up = abs(ax.y) > 0.9f ? float3(1, 0, 0) : float3(0, 1, 0), sx = normalize(cross(up, ax)), sy = cross(ax, sx); const float th = radians(gP[6].w) * sqrt(r1), ph = r2 * FX_TAU;
        v = (ax * cos(th) + (sx * cos(ph) + sy * sin(ph)) * sin(th)) * (gP[6].z * (0.15f + 0.85f * r3 * r3)); p = FxToWorld(rv * 0.10f); t0 = gP[7].w * r0 * r0;
    }
    else if (!mist && gP[6].y > 0.5f && gP[6].w > 0.0f)
    {
        // 糸が切れる場所と時刻から: 乱数の点を、穴と穴の境（= 糸）の上へ寄せる。速さは、外向き + 糸の向き
        const float s = 0.02f + 0.96f * r0, l = gP[4].x * WtEnv(s) * r1, th = max(WtPass(gP[6].w), gP[7].z), S = gP[3].w; const float3 H = WtAt(gP[6].w, 0.15f, th).p; const uint ns = uint(gP[4].w);
        float3 q0 = WtAt(s, l, th).p; const float3 lh = FxToLocal(q0) - FxToLocal(H); const float2 h = lh.xz, hs = WtSpread(h), n = hs + WtBend(hs, S); const int2 k0 = int2(floor(n / S)); float2 c1 = 0.0f, c2 = 0.0f; float m1 = 1e9f, m2 = 1e9f;
        [unroll] for (uint c_ = 0u; c_ < 9u; ++c_) { const float2 hc = WtHole(k0 + int2(int(c_ % 3u) - 1, int(c_ / 3u) - 1), S, ns); const float d2 = dot(hc - n, hc - n); if (d2 < m1) { m2 = m1; c2 = c1; m1 = d2; c1 = hc; } else if (d2 < m2) { m2 = d2; c2 = hc; } }
        const float2 ed = normalize(c2 - c1 + 1e-5f), mv = ed * dot(0.5f * (c1 + c2) - n, ed); const float2 mh = WtUnspread(hs + mv) - h; const float3 off = FxDirToWorld(float3(mh.x, 0.0f, mh.y)) * gLook.w, along = FxDirToWorld(float3(-ed.y, 0.0f, ed.x)) * (r3 > 0.5f ? 1.0f : -1.0f);
        const float3 Dv = q0 + off - H; const float r = length(Dv); const float3 dr = Dv / max(r, 0.05f); const float tb = 0.13f * (0.50f + 0.50f * FxRand(id, 10u)), t1 = th + r / gP[6].y + tb;
        t0 = max(t1, WtPass(s) + 0.01f); p = WtAt(s, l, t0).p + off + dr * (1.07f * (1.0f - exp(-7.0f * tb))); v = dr * (7.5f * exp(-7.0f * tb) * (0.7f + 0.9f * r2)) + along * (0.6f + 2.6f * r2 * r2) + rv * 1.0f;
    }
    else
    {
        const float s = 0.02f + 0.96f * r0, l = r1 < 0.72f ? -gP[3].y * 0.9f * r2 * r2 : gP[4].x * WtEnv(s) * r2 * (gP[2].x > 0.5f ? 0.5f : 1.0f);
        t0 = WtPass(s) + WtLife(s) * (mist ? 0.05f + 0.8f * r3 : 0.12f + 0.95f * r3 * (l < 0.0f ? 0.8f : 1.0f)); const WtP a = WtAt(s, l, t0), b = WtAt(s, l, max(t0 - 0.006f, WtPass(s)));
        p = a.p; v = (a.p - b.p) / max(min(0.006f, t0 - WtPass(s)), 1e-3f) + rv * 1.6f;
    }
    const float age = gTime.x - t0, life = gP[5].z * (0.35f + 0.65f * FxRand(id, 8u)), x = age / life; if (age < 0.0f || x >= 1.0f) return FxCull();
    const float fl = gP[5].w < -90.0f ? -1e6f : FxToWorld(0.0f).y + gP[5].w * gLook.w, k = mist ? 5.5f : 0.9f; const float3 A = Fly(p, v, age, k, fl), B = Fly(p, v, max(age - 0.004f, 0.0f), k, fl);
    const float q = FxRand(id, 9u); FxV2P o; if (!mist && A.y <= fl + 1e-4f) return FxCull();
    if (mist)
    {
        const float sz = lerp(gP[5].x, gP[5].y, 1.0f - exp(-age * 3.5f)) * (0.5f + q) * gLook.w; o = MgEmit(A + FxBillboard(uv, sz, sz), uv, i.iid); o.a = float4(c, x, sz); o.b = float4(q, age, 0, 0); return o;
    }
    const float R = lerp(gP[5].x, gP[5].y, q * q * q * (0.35f + 0.65f * q)) * gLook.w * smoothstep(1.0f, 0.75f, x), vz = dot(A - gCamPos.xyz, gCamFwd.xyz), px = FxPxWorld(vz); if (vz < 0.05f) return FxCull();
    const float3 d = A - B, vd = MgToCam(A); float3 dv = d - vd * dot(d, vd); const float sp = length(dv) / 0.004f, L = min(sp / 48.0f, 0.35f) * 0.5f * lerp(1.0f, 0.22f, saturate(R / 0.006f)), Rr = max(R, px * 0.7f); dv = sp > 1e-2f ? normalize(dv) : gCamUp.xyz;
    const float wob = 1.0f + 0.22f * sin(age * (18.0f + 30.0f * r1) + r2 * 6.0f) * exp(-age * 3.0f); const float3 side = normalize(cross(dv, vd));
    o = MgEmit(A + dv * (c.x * (L + Rr * 1.15f * wob)) + side * (c.y * Rr * 1.15f / wob), uv, i.iid); o.nrm = dv;
    o.a = float4(c.x * (L + Rr * 1.15f) / Rr, c.y * 1.15f, L / Rr, Rr); o.b = float4(min(1.0f, R / Rr) * (R / Rr) * Rr / (Rr + L * 0.8f), px / Rr, q, age);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    if (gP[6].x > 0.5f)                                                                   // 霧: 灯りを受けて白く見える細かい粒の集まり
    {
        const float2 p = i.a.xy; const float r2 = dot(p, p), x = i.a.z; if (r2 >= 1.0f) discard;
        const float4 n = FxNoise3(float3(p * i.a.w * 1.1f, i.b.x * 5.0f + i.b.y * 0.15f) + i.b.x * 3.0f, 0.0f), m = FxNoise3(float3(p * i.a.w * 4.3f, i.b.x * 9.0f + i.b.y * 0.3f), 0.0f), f = FxNoise3(float3(p * i.a.w * 13.0f + 0.4f, i.b.x * 5.0f + i.b.y * 0.5f), 0.0f);
        const float a = saturate((1.0f - r2) * (1.0f - r2) * (0.75f + (n.r - 0.5f) * 1.6f + (m.g - 0.5f) * 1.3f + (f.g - 0.5f) * 0.5f - 0.35f * x)) * gP[6].y * smoothstep(0.0f, 0.06f, x) * (1.0f - x) * FxSoft(i) * smoothstep(0.25f, 1.0f, i.viewZ); if (a < 0.003f) discard;
        const float3 nr = normalize(gCamRight.xyz * p.x + gCamUp.xyz * (0.5f - p.y) + MgToCam(i.wpos) * 0.7f); return FxAlpha(gColC.rgb * (dot(FxAmbient(nr), 0.3333f) * float3(0.68f, 0.95f, 1.25f) + dot(gSunCol.rgb, 0.3333f) * float3(0.17f, 0.20f, 0.22f) + FxOwnLight(i.wpos) * 0.16f), a);
    }
    // しずく形: 飛ぶ先が丸く、後ろが細い。大きい玉は、でこぼこに震える
    const float un = i.a.x / (i.a.z + 1.0f), tail = lerp(1.0f, 1.0f - 0.55f * saturate(0.5f - un), saturate(i.a.z)); const float2 q0 = float2(un, i.a.y / max(tail, 0.3f));
    const float lump = 1.0f + 0.42f * FxNoise2(q0 * 0.33f + i.b.z * 37.0f + gTime.x * 0.8f) * saturate(i.a.w / 0.004f); const float2 q = q0 * lump; const float r = length(q), a = saturate((1.0f - r) / max(i.b.y, 1e-3f) + 0.5f) * i.b.x * FxSoft(i) * smoothstep(0.30f, 0.65f, i.viewZ); if (a <= 0.002f) discard;
    const float3 v = MgToCam(i.wpos), sd = normalize(cross(i.nrm, v)); const float2 qc = q * min(1.0f, 0.985f / max(r, 1e-3f)); const float3 n = normalize(i.nrm * qc.x + sd * qc.y + v * sqrt(max(1.0f - dot(qc, qc), 0.02f)));
    const float3 c = WtShade(i, n, i.a.w * 1.6f, i.a.w * 6.0f, 0.0f, (1.0f - gColA.rgb) * 6.0f, gColC.rgb) * lerp(1.0f, 0.45f, smoothstep(0.72f, 1.0f, r)) + lerp(gColB.rgb, float3(0.30f, 0.95f, 1.45f), 0.55f) * (0.62f * exp(-i.b.w * 2.6f) * (0.35f + 0.65f * smoothstep(0.35f, 0.95f, r)));
    return float4(max(c, 0.0f) * a * gLook.x, a);
}
