// FxArcScar.hlsl - 稲妻が床へ落ちた跡。放射状に枝分かれする放電の模様（リヒテンベルク図形）。落ちたコマは床の上を放電が走って光り、そのあと焦げの枝が残り、真ん中だけが溶けて赤く冷えていく。混ぜは alpha
//   自作。格子 1 x 1。床へ深度から貼る（MgDecalVS）。原点 = 落ちた所の床
//   p0 = 模様の半径 m, 主枝の本数（5〜7）, 根元の太さの半分 m, 走る光の明るさ
//   p1 = 溶ける半径 m, 溶けた所の始めの温度 K, 冷える秒（この秒で約 1/e）, 焦げの濃さ 0..1
//   p2 = 枝の焼け跡が赤熱する範囲 m（根元から約 1/e。0 = なし）, その始めの温度 K, 冷える秒, 0
//   colorA = 走る光の色, colorB = 焦げの色（反射率）
#include "FxMagic.hlsli"
FxV2P VSMain(FxVIn i) { const float R = gP[0].x * 1.08f; return MgDecalVS(i, float3(-R, -0.12f, -R), float3(R, 0.25f, R)); }
float K1(float x, uint s) { const float i = floor(x); const uint a = uint(int(i) + 32); return lerp(FxRand(a, s), FxRand(a + 1u, s), x - i) - 0.5f; }
// 折れ線の横ぶれ m。x = 根元からの距離 m
float Wd(float x, uint h) { return (K1(x * 4.3f, h) * 0.115f + K1(x * 13.0f, h + 1u) * 0.046f + K1(x * 37.0f, h + 2u) * 0.016f) * saturate(x * 7.0f); }
// 一番近い枝までの距離 m（x）, そこの太さの半分 m（y）, 世代（z）, にじみに使う距離 m（w。枝の先へ行くほど遠くなるので、にじみも先で細く消える）。主枝 p0.y 本 → 1 本に 5 本の枝 → 枝に 2 本ずつの小枝。枝は主枝から 30〜50 度で離れるので、平行にそろわない
float4 Tree(float2 p, out float tip)
{
    const float R = gP[0].x, N = clamp(gP[0].y, 3.0f, 9.0f), sec = atan2(p.y, p.x + 1e-7f) / FX_TAU * N + N; float3 best = float3(1.0f, 0.0f, 6.0f); float bk = 1.0f, hd = 1.0f; tip = 0.0f;
    #define TRY(dist, wid, g, rest) { const float ww_ = (wid), dd_ = (dist), tt_ = saturate((rest) * 2.8f); if (ww_ > 0.0f) { hd = min(hd, dd_ + 0.10f * (1.0f - tt_) * (1.0f - tt_)); if (dd_ - ww_ < bk) { bk = dd_ - ww_; best = float3(dd_, ww_, g); tip = tt_; } } }   // rest = 先までの残り 0..1
    [unroll] for (int j = -1; j <= 1; ++j)
    {
        const uint m = uint(floor(sec) + float(j) + N) % uint(N), h = m * 37u + 11u; const float an = (float(m) + 0.5f + 0.55f * (FxRand(h, 3u) - 0.5f)) * FX_TAU / N; const float2 d = float2(cos(an), sin(an));
        const float x = dot(p, d), y = dot(p, float2(-d.y, d.x)), len = R * (0.50f + 0.48f * FxRand(h, 4u)), w0 = gP[0].z * (0.75f + 0.7f * FxRand(h, 5u)); if (x < -0.02f || abs(y) > 0.62f * R) continue;
        if (x < len) TRY(abs(y - Wd(x, h)) * 0.90f, w0 * pow(saturate(1.0f - x / len), 0.6f), 0.0f, 1.0f - x / len)
        [unroll] for (uint b = 0u; b < 5u; ++b)
        {
            const uint hb = h + 101u * (b + 1u); const float xb = len * (0.10f + 0.155f * float(b) + 0.10f * FxRand(hb, 1u)), s = (b + m) % 2u == 0u ? 1.0f : -1.0f, tn = s * (0.60f + 0.65f * FxRand(hb, 2u)), lb = (len - xb) * (0.40f + 0.45f * FxRand(hb, 6u)), u = x - xb;
            const float yb = Wd(xb, h) + tn * u * (1.0f - 0.30f * u / lb) + Wd(u, hb) * 0.75f, cs = rsqrt(1.0f + tn * tn), wm = w0 * 0.52f * (1.0f - xb / len * 0.5f), al = (u + tn * (y - Wd(xb, h))) * cs * cs;   // al = 枝に沿った位置（u と同じ目盛り）。範囲を u で切ると、傾いた枝のにじみが斜めに切れる
            if (al > -0.10f && al < lb) TRY(length(float2((y - yb) * cs, min(al, 0.0f) / cs)), wm * pow(saturate(1.0f - al / lb), 0.6f), 1.0f, 1.0f - al / lb)
            [unroll] for (uint c = 0u; c < 2u; ++c)
            {
                const float uc = lb * (0.22f + 0.34f * float(c) + 0.14f * FxRand(hb, 11u + c)), lc = (lb - uc) * (0.50f + 0.4f * FxRand(hb, 21u + c)), v = u - uc;
                const float t2 = c == 0u ? -tn * (0.25f + 0.5f * FxRand(hb, 31u)) : tn * (1.9f + 0.6f * FxRand(hb, 32u)), yr = Wd(xb, h) + tn * uc * (1.0f - 0.30f * uc / lb) + Wd(uc, hb) * 0.75f, yc = yr + t2 * v + Wd(v, hb + 7u + c) * 0.55f, c2 = rsqrt(1.0f + t2 * t2), a2 = (v + t2 * (y - yr)) * c2 * c2;
                if (a2 > -0.10f && a2 < lc) TRY(length(float2((y - yc) * c2, min(a2, 0.0f) / c2)), wm * pow(1.0f - uc / lb, 0.6f) * 0.60f * saturate(1.0f - a2 / lc), 2.0f, 1.0f - a2 / lc)
            }
        }
    }
    return float4(best, hd);
}
float4 PSMain(FxV2P i) : SV_Target
{
    bool hit; const float3 wp = MgDecalPos(i, hit), lp = FxToLocal(wp); if (!hit || abs(lp.y) > 0.25f) discard;
    const float2 p0 = lp.xz; const float r = length(p0), R = gP[0].x; if (r > R) discard;
    const float px = FxFloorPx(p0, wp), face = MgFacing(i, float3(0, 1, 0)); if (face <= 0.0f) discard;
    const float2 wv = float2(FxNoise2(p0 * 3.1f / R + 4.0f), FxNoise2(p0 * 3.1f / R + 19.0f)) - 0.5f; const float2 p = p0 + wv * 0.22f * r;            // 枝をゆるく曲げる
    float tip; const float4 t = Tree(p, tip); const float w = max(t.y, px * 0.6f), thin = t.y > 0.0f ? min(1.0f, t.y / w + 0.15f) * tip : 0.0f, ln = smoothstep(w + px, max(w - px, 0.0f), t.x) * thin, age = gTime.x;
    const float n1 = FxFbm2Px(p0 * 17.0f + 3.0f, 4), n2 = FxFbm2Px(p0 * 5.0f + 8.0f, 3), out_ = smoothstep(1.0f, 0.55f, r / R);
    // 焦げ: 枝の線 + 枝に沿う薄いすす + 真ん中の焼け
    const float soot = exp(-t.w / (0.012f + 0.020f * n2)) * 0.45f * out_, mid = smoothstep(gP[1].x * (2.2f + 2.0f * n2), gP[1].x * 0.8f, r + (n1 - 0.45f) * gP[1].x * 1.2f);
    const float ch = saturate(max(ln * 0.95f, max(soot, mid * 0.92f)) * gP[1].w) * smoothstep(0.0f, 0.02f, age);
    // 溶けた真ん中: 温度は中心ほど高く、先に縁から冷える。割れた皮の間が最後まで残る
    const float rr = r / (gP[1].x * (0.75f + 0.6f * n2)), cr = abs(FxFbm2Px(p0 * 31.0f + 40.0f, 3) - 0.44f), crack = exp(-cr * 26.0f), fall = exp(-age / max(gP[1].z, 1e-2f));
    const float K = 300.0f + (gP[1].y - 300.0f) * (0.42f + 0.58f * fall) * (1.0f - 0.45f * saturate(rr * rr)) * (0.86f + 0.14f * crack) * lerp(1.0f, 0.80f + 0.20f * crack, saturate(age * 2.0f));
    const float hotLn = ln * exp(-r / (gP[1].x * 2.2f)); float3 add = MgHeat(K) * 0.55f * max(smoothstep(1.25f, 0.75f, rr), hotLn * 0.8f) * smoothstep(0.0f, 0.02f, age);
    if (gP[2].x > 0.0f) add += MgHeat(lerp(900.0f, gP[2].y, exp(-age / max(gP[2].z, 1e-2f)) * (0.72f + 0.28f * exp(-r / gP[2].x)))) * 3.2f * (ln + 0.25f * soot) * exp(-r / gP[2].x) * (0.10f + 3.4f * n1 * n1) * smoothstep(0.02f, 0.16f, age) * smoothstep(2.6f, 0.8f, age / max(gP[2].z, 1e-2f));   // 枝の焼け跡
    // 床の上を走る光: 落ちたコマに枝の先まで、次のコマからは根元だけ
    const float fl = exp(-max(age - 0.016f, 0.0f) * 75.0f), run = smoothstep(0.0f, 0.25f, saturate(age / 0.012f + 0.35f) * 1.25f - r / R);
    add += gColA.rgb * gP[0].w * fl * run * (ln * (1.05f - 0.85f * r / R) * (t.z > 1.5f ? 0.22f : t.z > 0.5f ? 0.45f : 1.0f) + 0.10f * exp(-t.w / 0.018f) * out_);
    const float3 nrm = normalize(float3((n1 - 0.45f) * 0.8f, 1.0f, (n2 - 0.45f) * 0.8f)), lit = gColB.rgb * (0.6f + 0.8f * n1) * (FxLit(1.0f, nrm) + FxOwnLight(wp) * 0.25f);
    return FxMix(add * face, lit, ch * face);
}
