// FxWaterSheet.hlsl - 宙に広がる透明な水の膜。伸びて薄くなり、丸い穴が開いて、曲がった糸の網になり、玉にちぎれる。奥を曲げて見せ、灯りと空を映す。中を魔力の光が走る。混ぜは distort
//   自作。動きと p0..p4 は FxWater.hlsli。格子 [160,36] x 個数（2 枚目からは種を変えて、少しずらす）
//   p5 = 奥を曲げる強さ m, 色の濃さ（1/m）, 泡の量 0..1, 中の光の強さ   p6 = 膜の丸み m（弧だけ）, 中の光が残る時間 秒, 裂け目の走る速さ m/秒（0 = 裂けない）, 当たる所の線の位置 0..1
//   壊れ方: 膜に丸い穴が開いて広がる → 縁に水が集まって丸く太る → 穴どうしがつながり、残った所が曲がった糸の網になる → 糸がくびれて、大小の粒に切れる（続きは FxWaterDrop の粒）
//     弧の膜は、当たった点から広がる輪が通った所から（p7.z = 始まる時刻 秒）。床の膜と冠は、寿命に合わせて。穴の間隔は p3.w
//   colorA = 水を通る光の色, colorB = 中を走る光の色, colorC = 泡の色
#define WT_CUP gP[6].x
#include "FxWater.hlsli"
static float sAge, sStr, sSs, sW, sL01, sRim; static float3 sFin[2]; static bool sEdge; static float2 sWarp0; static float2 sHit, sTu, sTl; static float sTear, sLig; static float2 sC[9], sNq; static float sR[9]; static float3 sBd[4];
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const float s = uv.x, t = gTime.x, age0 = t - WtPass(s), F = gP[3].y * 1.35f; if (t < 0.0f) return FxCull();
    const float w0 = max(gP[4].x * (gP[2].x > 0.5f ? 0.15f + 0.85f * saturate(WtEnv(s)) : WtEnv(s)), 1e-3f), l = uv.y < 0.25f ? -F * (1.0f - uv.y * 4.0f) : w0 * (uv.y - 0.25f) / 0.75f;
    const WtP c = WtAt(s, l, t), cs = WtAt(min(s + 0.004f, 1.0f), l, t), cs0 = WtAt(max(s - 0.004f, 0.0f), l, t), cl = WtAt(s, l + 0.02f, t), cl0 = WtAt(s, l - 0.02f, t);
    float3 P = c.p; float2 hv = 0.0f;
    if (gP[6].z > 0.0f)                                                                   // 当たった点から外へ押し飛ばす
    {
        const float th = max(WtPass(gP[6].w), gP[7].z); const float3 H = WtAt(gP[6].w, 0.15f, th).p, D = P - H, Dl = FxToLocal(P) - FxToLocal(H); const float r = length(D), tt = max(t - th - r / gP[6].z, 0.0f); hv = gP[2].x > 0.5f ? Dl.zy : Dl.xz;
        P += D / max(r, 0.05f) * ((0.80f + 0.4f * FxNoise2(float2(s * 9.0f, l * 1.5f))) * 7.5f * (1.0f - exp(-7.0f * tt)) / 7.0f);
    }
    FxV2P o = MgEmit(P, uv, i.iid); o.uv = hv; o.nrm = normalize(cross(cs.p - cs0.p, cl.p - cl0.p) + 1e-7f);
    o.a = float4(s * WtLen(), l > 0.0f ? l * c.stretch : l, age0, c.env); o.b = float4(s, c.stretch, c.ss, c.w);
    return o;
}
float Smax(float a, float b, float k) { const float h = saturate(0.5f + 0.5f * (a - b) / k); return lerp(b, a, h) + k * h * (1.0f - h); }
float Smin(float a, float b, float k) { return -Smax(-a, -b, k); }
// 穴の網: 一番近い穴を選び、穴の丸と、升の境から糸の太さだけ内側へ寄せた形の、内側の方を「抜けた所」にする。正 = 水の中
float Net(float2 n)
{
    uint b = 0u; float m = 1e9f, e = 1e9f; [unroll] for (uint k = 0u; k < 9u; ++k) { const float2 v = n - sC[k]; const float l = dot(v, v); if (l < m) { m = l; b = k; } }
    [unroll] for (uint j = 0u; j < 9u; ++j) if (j != b) { const float2 v = sC[j] - sC[b]; e = min(e, dot(0.5f * (sC[j] + sC[b]) - n, v) * rsqrt(dot(v, v))); }
    return Smax(sqrt(m) - sR[b], sLig - e, 0.16f * gP[3].w);
}
float Dist(float2 q)   // 水の縁までの距離 m（正 = 水の中）
{
    const float ew = (FxNoise2(float2(q.x * 3.1f, 5.0f)) - 0.5f) * 0.10f + (FxNoise2(float2(q.x * 11.0f, 8.0f)) - 0.5f) * 0.030f; const float2 dq = q - sWarp0;
    float d = q.y - ew * saturate(sAge * 8.0f);
    if (gP[2].x < 0.5f) { const float rag = (0.03f + 0.75f * sL01) * FxNoise2(float2(q.x * 1.9f + 7.0f, 3.0f)) + (0.015f + 0.22f * sL01) * FxNoise2(float2(q.x * 7.3f, 21.0f)); d = min(d, sW * sStr * (1.0f - rag) * smoothstep(0.0f, 0.024f, sAge) - q.y); }   // 走る先は、尖らせる
    [branch] if (sEdge) [unroll] for (uint j = 0u; j < 2u; ++j)                           // 指: 縁から外へ。途中がくびれ、先は玉
    {
        const float Lf = max(sFin[j].y, 1e-3f), x = -q.y / Lf, r0 = sRim * (0.28f + 1.25f * sFin[j].z * frac(sFin[j].z * 7.3f + 0.35f)), neck = saturate(sL01 * 1.7f - 0.35f);
        const float cx = sFin[j].x + (FxNoise2(float2(q.y * 5.0f, sFin[j].z * 40.0f)) - 0.5f) * 0.10f * saturate(x), r = r0 * (1.15f - 0.55f * saturate(x)) * (1.0f + neck * 1.35f * cos(q.y / r0 * 0.72f + sFin[j].z * 20.0f));
        float f = min(r - abs(q.x - cx) * sSs, (1.0f - x) * Lf); f = max(f, r0 * 1.25f - length(float2((q.x - cx) * sSs, q.y + Lf))); if (x < 0.0f) f = min(f, r - max(q.y, 0.0f));
        d = Smax(d, f, sRim * 0.9f);
    }
    [branch] if (sTear > 0.0f)
    {
        const float2 n = sNq + (gP[2].x > 0.5f ? float2(dq.x * sSs, dq.y) : sTu * dq.x + sTl * dq.y); float w = Net(n);
        [branch] if (sTear > 0.45f) { float b = -1.0f; [unroll] for (uint m = 0u; m < 4u; ++m) b = Smax(b, sBd[m].z - length(n - sBd[m].xy), gP[3].w * 0.05f); w = Smin(w, b + gP[3].w * 0.30f * (1.0f - smoothstep(0.45f, 0.72f, sTear)), sRim * 0.6f); }   // 糸は、等しくない間隔でくびれて、丸い玉になる
        if (gP[2].x > 0.5f) w += max(sRim * 3.0f - q.y, 0.0f) * saturate(1.4f - 2.0f * sTear);                                                   // 縁の指は、最後まで残す
        if (gP[2].x < 0.5f) { const float2 hh = sHit + sTu * dq.x + sTl * dq.y; const float r = max(length(hh), 0.02f); w = Smin(w, (r - 0.17f * smoothstep(0.0f, 0.30f, sTear) * (0.75f + 0.5f * FxNoise2(hh / r * 2.3f + 5.0f))) * (r + WT_SPREAD) / r * 0.6f, sRim * 1.5f); }   // 当たった所は、まず丸く抜ける（残すと、1 点へ集まる直線に見える）
        d = Smin(d, w, sRim * 0.9f);
        if (gP[2].x > 1.5f) d = Smin(d, (sW * sStr * (1.0f - 0.60f * smoothstep(0.03f, 0.35f, sTear) - 0.30f * sTear) - q.y), sRim * 2.0f);                                              // 冠は根元から離れる
    }
    return d - smoothstep(0.55f, 1.05f, sL01) * sRim * 4.6f * (0.25f + 1.2f * FxNoise2(q / (sRim * 7.0f)));                                               // 最後は細い所から切れる
}
float High(float d, float2 q)   // 水の厚みの半分 m。縁は丸く太く、中は薄い膜
{
    const float x = saturate(d / sRim), film = sRim * 0.22f, rim = sRim * sqrt(max(1.0f - (1.0f - x) * (1.0f - x), 0.0f)), in_ = smoothstep(1.0f, 3.2f, d / sRim);
    const float flow = (FxNoise2(float2(q.x * 21.0f, q.y * 2.6f)) - 0.5f) * 0.55f + (FxNoise2(float2(q.x * 7.0f + 4.0f, q.y * 5.0f)) - 0.5f) * 0.9f;
    return lerp(rim, film, in_) + flow * sRim * 0.85f * saturate(d / sRim);
}
float4 PSMain(FxV2P i) : SV_Target
{
    if (i.a.z < 0.0f) discard;
    sAge = i.a.z; sStr = max(i.b.y, 1.0f); sSs = i.b.z; sW = i.b.w; sL01 = sAge / max(WtLife(i.b.x), 1e-2f);
    if (sL01 > 1.25f) discard;
    sTear = 0.0f; sHit = i.uv; if (gP[6].z > 0.0f) { const float tt = gTime.x - max(WtPass(gP[6].w), gP[7].z) - length(i.uv) / gP[6].z; sTear = saturate(tt / 0.13f); if (tt > 0.13f) discard; } else if (gP[2].x > 0.5f) sTear = saturate(sL01 * 1.05f);
    if (gP[2].x > 0.5f) { sTu = float2(1, 0); sTl = float2(0, -1); } else { const float an = radians(gP[0].z + gP[0].w * i.b.x); sTu = float2(-sin(an), cos(an)) * sign(gP[0].w); sTl = -float2(cos(an), sin(an)); }
    sRim = gP[3].x * (0.30f + 0.80f * sqrt(saturate(sTear * 3.0f))) * (0.6f + 0.6f * saturate(i.a.w));
    const float2 q = i.a.xy; sWarp0 = q; const uint ns = i.iid * 7u + uint(gP[4].w);
    if (sTear > 0.0f)
    {
        // 冠は、半径に比例する長さで測ると、升が周りの向きへ斜めにつぶれる。一定の長さで測って、上へ行くほど扇に開かせる
        const float S = gP[3].w; const float2 h = gP[2].x > 1.5f ? float2(q.x * 0.7f, q.y) : gP[2].x > 0.5f ? q : WtSpread(sHit); sNq = h + WtBend(h, S); const int2 k0 = int2(floor(sNq / S));
        [unroll] for (uint c = 0u; c < 9u; ++c) { const int2 k = k0 + int2(int(c % 3u) - 1, int(c / 3u) - 1); sC[c] = WtHole(k, S, ns); const float x = saturate((sTear - 0.34f * WtHoleRand(k, ns)) / 0.42f); sR[c] = x > 0.0f ? S * 1.05f * sqrt(x) : -S; }
        // 糸の太さの半分: だんだん細り、細い所からくびれて切れる。太い所は玉になる
        sLig = gP[3].x * (1.15f - 0.95f * smoothstep(0.30f, 0.75f, sTear) + (FxNoise2(sNq * (5.2f / S)) - 0.5f) * (0.5f + 1.2f * sTear));
        [branch] if (sTear > 0.45f) { const float Sb = S * 0.27f; const int2 b0 = int2(floor(sNq / Sb - 0.5f)); [unroll] for (uint m = 0u; m < 4u; ++m) { const int2 k = b0 + int2(int(m & 1u), int(m >> 1u)); const float z = WtHoleRand(k, ns + 77u); sBd[m] = float3(WtHole(k, Sb, ns + 77u), Sb * (0.14f + 0.46f * z * z) * (1.0f - 1.15f * smoothstep(0.70f, 1.0f, sTear))); } }
    }
    const uint sd = i.iid * 131u + uint(gP[4].w) * 17u;
    sEdge = q.y < sRim * 4.0f && sTear < 0.85f;
    const float fs = gP[3].z, f0 = floor(q.x / fs - 0.5f), grow = 1.0f - exp(-sAge * 7.0f);
    [unroll] for (uint j = 0u; j < 2u; ++j)                                               // 3〜4 割の升には出さない。長さと太さは大きくばらつかせ、多い所と無い所を作る
    {
        const float cj = f0 + float(j); const uint h = FxPcg(asuint(int(cj)) + sd + 7919u); const float r = FxRand(h, 5u), z = FxRand(h, 6u), cl = FxRand(FxPcg(asuint(int(floor(cj * 0.23f))) + sd), 8u);
        const float has = FxRand(h, 7u) < 0.25f + 0.85f * cl ? 1.0f : 0.0f; sFin[j] = float3((cj + 0.06f + 0.88f * z) * fs, has * gP[3].y * (0.05f + 1.10f * r * r * r) * grow * saturate(i.a.w * 1.3f), r);
        if (has <= 0.0f) sFin[j].x += 1e3f;
    }
    // 画素の実寸で縁をなめらかにする
    float3 N = normalize(i.nrm); const float3 V = MgToCam(i.wpos); if (dot(N, V) < 0.0f) N = -N; const float nv0 = max(dot(N, V), 0.22f), px = FxPxWorld(i.viewZ) / nv0;
    const float d = Dist(q), cov = saturate(d / px + 0.5f) * FxSoft(i) * lerp(1.0f, smoothstep(0.12f, 0.45f, dot(N, V)), smoothstep(0.45f, 0.75f, sTear)) * (gP[2].x > 1.5f ? smoothstep(0.002f, 0.030f, sAge) : 1.0f); if (cov <= 0.003f) discard;
    const float ep = max(sRim * 0.18f, px * 0.75f), h0 = High(d, q); const float2 qx = q + float2(ep / sSs, 0), qy = q + float2(0, ep); const float2 dh = float2(High(Dist(qx), qx) - h0, High(Dist(qy), qy) - h0) / ep;
    // 膜の上の 2 つの向き（線に沿う・内側へ）を、画面の微分から戻す
    const float3 Px = ddx(i.wpos), Py = ddy(i.wpos); const float2 ux = ddx(i.a.xy), uy = ddy(i.a.xy); const float det = ux.x * uy.y - uy.x * ux.y; const float3 Ts = normalize((Px * uy.y - Py * ux.y) * sign(det) + 1e-9f), Tl = normalize((Py * ux.x - Px * uy.x) * sign(det) + 1e-9f);
    const float3 n = normalize(N - Ts * clamp(dh.x, -3.0f, 3.0f) - Tl * clamp(dh.y, -3.0f, 3.0f));
    const float thin = smoothstep(0.35f, 0.95f, sL01), fn = FxNoise2(q * 46.0f), streak = FxNoise2(float2(q.x * 15.0f, q.y * 1.8f));
    const float foam = gP[5].z * saturate(smoothstep(0.62f - 0.20f * thin, 0.86f, fn) * (0.25f + 0.75f * exp(-abs(d) / (sRim * 1.6f))) + 0.55f * smoothstep(0.60f, 0.90f, streak) * smoothstep(0.45f, 0.75f, fn));
    // 刃の厚み: 先の縁と後ろは薄く、真ん中が厚い。流れの筋で濃淡がつく
    const float hot = exp(-sAge * 20.0f) * (gP[2].x > 1.5f ? 0.35f : 1.0f), keep = exp(-sAge / max(gP[6].y, 0.05f)) * saturate(1.25f - sL01), in1 = saturate(q.y / (sW * sStr)), arc = gP[2].x < 0.5f ? 1.0f : 0.0f;
    const float flow = FxNoise2(float2(q.x * 0.8f - sAge * 4.0f, q.y * 9.0f + float(i.iid) * 7.0f)), flow2 = FxNoise2(float2(q.x * 2.1f - sAge * 6.0f, q.y * 27.0f));
    const float prof = lerp(0.10f + 0.40f * saturate(h0 / sRim), smoothstep(0.0f, 0.50f, in1) * smoothstep(1.0f, 0.45f, in1), arc), tk = saturate(prof * (0.55f + 0.9f * flow) + 0.35f * (flow2 - 0.5f)) * (1.0f - 0.55f * sTear);
    float3 c = WtShade(i, n, lerp(0.006f, 0.15f, tk), gP[5].x, foam * (1.0f - 0.8f * sTear), (1.0f - gColA.rgb) * gP[5].y, gColC.rgb);
    // 中を通る魔力の光: 薄い所は明るく透ける水色、厚い所は濃い青。縁に線は引かない
    const float nv1 = saturate(dot(n, V)), graz = 1.0f + 0.8f * pow(1.0f - nv1, 3.0f), en = gP[5].w * (0.55f * hot + 0.42f * keep) * graz; const float3 thinC = float3(0.16f, 0.72f, 1.25f), deepC = gColB.rgb * float3(0.6f, 0.50f, 0.42f);
    const float sheer = lerp(1.0f, lerp(1.0f, 0.18f, smoothstep(0.10f, 0.95f, in1)) * (0.35f + 1.1f * flow * flow2 * 2.0f), arc);   // 後ろへ行くほど透ける。流れの筋で、濃い所と抜けた所ができる
    c += lerp(thinC * (0.05f + 0.26f * flow2), deepC * (0.22f + 0.45f * flow), smoothstep(0.0f, 0.72f, tk + 0.30f * (flow - 0.35f))) * (en * sheer * 0.72f);
    // 太った縁と糸: 丸い断面の、上を向いた所だけに、細い映り込み。すぐ下に暗い帯が付いて、丸く見える
    const float rd_ = saturate(sTear * 5.0f) * smoothstep(sRim * 1.9f, sRim * 0.7f, d); const float3 hv = normalize(V + normalize(gCamUp.xyz * 0.95f - gCamRight.xyz * 0.35f + V * 0.25f));
    c = lerp(c, c * 0.60f, rd_ * smoothstep(0.35f, -0.35f, dot(n, gCamUp.xyz))); c += float3(0.62f, 0.88f, 1.10f) * (rd_ * pow(saturate(dot(n, hv)), 42.0f) * gP[5].w * 0.62f * (0.35f + 0.65f * keep));
    c += thinC * (0.32f * smoothstep(0.35f, 0.85f, sTear) * smoothstep(sRim * 1.4f, 0.0f, d));                                           // 切れた後は、玉と同じ明るさの縁
    return float4(max(c, 0.0f) * cov * gLook.x, cov);
}
