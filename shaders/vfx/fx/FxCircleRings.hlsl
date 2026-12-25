// FxCircleRings.hlsl - 床の陣から浮き上がる、高さの違う輪。1 つずつ別の向きと速さで回り、少し傾いて揺れる。発動で弾んで広がり、終わりは 1 点へ縮む。混ぜは alpha。
//   自作。格子 128 x 1 x 輪の数。p0, p1 は FxCircle.hlsli
//   p2 = 一番高い輪の高さ m, 帯の幅 m, 傾き（度）, 回る速さ（度/秒）
//   colorA = 主な線, colorB = 差し色（奇数番）, colorC = 芯
#include "FxCircle.hlsli"
float Radius(uint id) { static const float k[5] = { 0.80f, 0.56f, 0.92f, 0.40f, 0.66f }; return gP[0].x * k[id % 5u]; }
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint id = i.iid; const float t = gTime.x, n = float(max(gGrid.z, 1u)), f = (float(id) + 1.0f) / n;
    const float born = gP[0].y * (0.55f + 0.32f * f), rise = saturate((t - born) / 0.42f), age = CcAge(), e = saturate((t - gP[0].w) / max((gP[1].x - gP[0].w) * 0.62f, 1e-3f));
    if (t < born || e >= 1.0f) return FxCull();
    const float up = 1.0f - pow(1.0f - rise, 3.0f) * cos(rise * 5.0f), kick = age > 0.0f ? (1.0f - exp(-age * 14.0f)) * exp(-age * 2.2f) : 0.0f, dip = FxBell((age + 0.07f) / 0.06f);   // 発動の直前に沈み、弾む
    const float in_ = e * e * (3.0f - 2.0f * e), R = Radius(id) * (0.86f + 0.14f * up) * (1.0f + 0.30f * kick - 0.10f * dip) * (1.0f - in_), a = uv.x * FX_TAU, w = gP[2].y * (0.7f + 0.6f * FxRand(id, 3u)) * (1.0f - 0.6f * in_);
    float3 p = float3(cos(a), 0, sin(a)) * (R + (uv.y - 0.5f) * w); const float sw = radians(gP[2].z) * up * (1.0f + 0.8f * kick) * (0.5f + FxRand(id, 4u)), ph = FxRand(id, 5u) * FX_TAU + t * 0.7f;
    p = FxAround(p, float3(cos(ph), 0, sin(ph)), sw);
    p.y += lerp(0.03f + gP[2].x * f * up * (1.0f + 0.35f * kick - 0.35f * dip) + 0.03f * sin(t * 1.9f + float(id) * 2.0f), gP[1].w, in_);
    FxV2P o = FxEmit(p, float3(0, 1, 0), uv, id);
    o.a = float4(R, w, rise, in_);
    // 真横から見た帯は 1 画素より薄くなって点線に見えるので、画面での幅を 3 画素より細くしない（太らせた分は暗くする）
    const float3 v = MgToCam(o.wpos), rd = FxDirToWorld(FxAround(float3(cos(a), 0, sin(a)), float3(cos(ph), 0, sin(ph)), sw)), tg = FxDirToWorld(FxAround(float3(-sin(a), 0, cos(a)), float3(cos(ph), 0, sin(ph)), sw)), sd = normalize(cross(tg, v) + 1e-6f);
    const float ap = dot(rd, sd) * w, need = 3.0f * FxPxWorld(o.viewZ), sg = ap < 0.0f ? -1.0f : 1.0f;
    o.wpos += sd * ((uv.y - 0.5f) * sg * max(need - abs(ap), 0.0f)); o.pos = mul(float4(o.wpos, 1.0f), gViewProj); o.b.x = clamp(abs(ap) / need, 0.45f, 1.0f); o.b.y = smoothstep(2.6f, 1.1f, abs(ap) / need);   // 1 = ほぼ真横（文字も線も分けて描けない細さ）
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float t = gTime.x, dir = (i.iid & 1u) ? 1.0f : -1.0f, n = float(max(gGrid.z, 1u)), R = max(i.a.x, 0.05f), w = i.a.y, age = CcAge(), hitk = CcHit();
    const float R0 = Radius(i.iid), N = floor(FX_TAU * R0 / (w * 0.78f) + 0.5f), rot = t * dir * gP[2].w / 360.0f * (0.6f + 0.9f * FxRand(i.iid, 6u)) * (1.0f + 1.6f * smoothstep(0.0f, 0.2f, age)), u = i.uv.x + rot, x = i.uv.y - 0.5f;
    const float px = max(fwidth(i.uv.y), 1e-4f), pu = max(fwidth(i.uv.x), 1e-6f) * FX_TAU * R / w;                      // 帯の幅 = 1 の座標での 1 画素（幅と周の向き）
    const float draw = saturate(i.a.z * 1.25f), lag = 0.045f * pow(abs(x - 0.42f), 1.5f) * step(draw, 0.999f), sweep = smoothstep(draw + 0.001f, draw - 0.02f, frac(i.uv.x + FxRand(i.iid, 7u)) * 0.95f + lag), tip = FxBell((frac(i.uv.x + FxRand(i.iid, 7u)) * 0.95f - draw) / 0.02f) * step(draw, 0.999f);
    const float2 cu = float2(cos(u * FX_TAU), sin(u * FX_TAU)); const float va = MgFbm(cu * 2.3f + float(i.iid) * 7.0f, 3, 2.8f), vb = MgFbm(cu * 3.1f + float(i.iid) * 5.0f + 31.0f, 3, 2.8f);   // 手で引いたような強弱とかすれ
    const float th = 0.012f + 0.095f * va * va;
    float ln = saturate((th - abs(x - 0.40f + 0.05f * (vb - 0.5f))) / px + 0.5f) * min(1.0f, th / px * 1.5f) * smoothstep(0.16f, 0.26f, va) + saturate((0.045f * vb - abs(x + 0.41f + 0.04f * (va - 0.5f))) / px + 0.5f) * min(1.0f, 0.06f * vb / px) * smoothstep(0.34f, 0.46f, vb);
    const float c = frac(u) * N, id = floor(c); const float2 g = float2((frac(c) - 0.5f) * FX_TAU * R0 / (N * w), x) / 0.62f; const float pr = max(max(px, pu) / 0.62f, 1e-4f);
    const float d = CcRune(g, uint(id) + i.iid * 40u + 5u), keep = step(0.22f, FxHash2(int2(int(id), int(i.iid) + 90))), rune = keep * (max(abs(g.x), abs(g.y)) < 0.62f ? saturate((0.040f - d) / pr + 0.5f) * min(1.0f, 0.055f / pr) + 0.10f * exp(-d * 11.0f) : 0.0f);
    const float glow = exp(-abs(x - 0.42f) * 12.0f) * 0.20f, nz = FxNoise3(float3(cos(u * FX_TAU) * 0.6f, sin(u * FX_TAU) * 0.6f, x * 0.25f + float(i.iid) * 0.31f), 0.0f).a, rn = lerp(rune, 0.10f, smoothstep(0.12f, 0.30f, pr)), spent = i.iid >= 3u && age > 0.0f ? saturate(age / 0.22f) : 0.0f, dead = smoothstep(0.0f, 0.1f, nz + 0.25f - max(i.a.w * 0.9f, spent * 1.3f));   // 発動の衝撃で、4 枚目からの輪はちぎれて散る
    const float3 m = (i.iid & 1u) ? gColB.rgb : gColA.rgb; const float thin_ = i.b.y; ln = lerp(ln, 0.55f, thin_); const float rn2 = lerp(rn, 0.0f, thin_), s = saturate(ln + rn2);
    const float3 col = m * (ln * 1.15f + rn2 * 1.05f + glow) * (1.0f + 1.5f * hitk + 1.2f * i.a.w + 0.5f * CcPulse()) + gColC.rgb * (ln * ln * (0.18f + 1.3f * hitk + 1.4f * i.a.w) + tip * (0.04f + ln) * 1.8f);
    const float k = i.b.x * sweep * dead * lerp(1.0f, i.iid == 2u ? 1.0f : 0.55f, smoothstep(0.0f, 0.3f, age)) * smoothstep(0.2f, 0.8f, i.viewZ);
    return FxMix(col * k, 0.003f, (0.55f * s + 0.10f) * k * smoothstep(0.5f, 0.45f, abs(x)));
}
