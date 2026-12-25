// FxMoltenPuddle.hlsl - 床に溜まった溶けた金属。落ちる所は白く、外へ流れながら橙から赤へ下がり、表面に黒い酸化膜がいかだのように浮いて流れる。縁は表面張力で丸い。
//   自作。塊が落ちるたび（FxMolten.hlsli の拍）に輪の波が走って膜が割れ、まわりの床の照り返しも同じ時刻で強まる
//   格子 [96,24], blend alpha
//   p0 = x 溜まりの半径 m, y 照り返しの半径 m, z 照り返しの強さ, w 外へ流れる速さ m/s
//   p1 = x 盛り上がり m, y 熱い所の広さ 0..1, z 膜の模様の細かさ, w 0
//   colA.rgb = 熱い所, colB.rgb = 冷えかけの赤, colC.rgb = 芯の白
#include "FxMolten.hlsli"

float Shore(float2 p)   // 岸までの距離（半径 1 = 溜まり。負 = 金属の上）。指のように伸びた舌がある
{
    const float r = length(p); const float2 d = p / max(r, 1e-4f);
    const float t = gTime.x, grow = 0.80f + 0.26f * (1.0f - exp(-t / 5.0f)) + 0.05f * (FxNoise2(d * 2.1f + float2(t * 0.10f, 3.0f)) - 0.5f) + 0.018f * MoPulse(t - 0.22f);   // 少しずつ広がり、着地のたびに押し出される
    const float a = atan2(d.y, d.x + 1e-7f);
    return r / grow - (0.86f + 0.085f * sin(a * 2.0f + 0.7f) + 0.075f * sin(a * 3.0f + 2.4f) + 0.050f * sin(a * 5.0f + 4.1f + 0.10f * t) + 0.022f * sin(a * 9.0f + 1.3f - 0.13f * t) + 0.05f * (FxNoise2(d * 3.1f + 9.1f) - 0.5f));   // 重い液体なので、舌は丸い
}
float Bulk(float2 p) { return sqrt(saturate(-Shore(p) * 2.6f)); }                                          // 表面張力で縁が丸い
float Wave(float r)      // 落ちた所から走る輪。外へ行くほど粘って消える
{
    const int k = MoLast(gTime.x); float w = 0.0f;
    for (int j = 0; j < 2; ++j) { const float a = gTime.x - MoHit(k - j), x = (r - 0.10f - 0.95f * (1.0f - exp(-a * 2.4f))) / 0.085f; w += MoPow(k - j) * exp(-a * 2.6f) * (FxBell(x) - 0.6f * FxBell(x + 1.5f)); }
    return w;
}
// 酸化膜の模様。外へ流れ、流れに引かれて曲がる（x = 膜の濃さの元, 0..1）
float Film(float2 p, float2 dir, float ph)
{
    const float2 q = (p - dir * ph * 0.75f) * gP[1].z; const float2 w = float2(FxNoise2(q * 0.55f + 3.0f), FxNoise2(q * 0.55f + 19.0f)) - 0.5f;
    return FxFbm2Px(q + w * 2.6f, 5);
}
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    const float  R = gP[0].x, rr = uv.y < 0.7f ? uv.y / 0.7f * 1.45f * R : lerp(1.45f * R, max(gP[0].y, 1.5f * R), (uv.y - 0.7f) / 0.3f);
    const float  a = uv.x * FX_TAU; float3 p = float3(cos(a) * rr, 0.0f, sin(a) * rr);
    const float2 q = p.xz / R; const float b = Bulk(q);
    p.y = 0.010f + gP[1].x * b * (0.55f + 0.45f * exp(-dot(q, q) * 2.0f)) + 0.050f * b * Wave(length(q));
    return FxEmit(p, float3(0, 1, 0), uv, i.iid);
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float3 lp = FxToLocal(i.wpos); const float R = gP[0].x, r = length(lp.xz) / R, t = gTime.x, pulse = MoPulse(t);
    const float2 p = lp.xz / R, dir = p / max(r, 1e-4f);
    const float  soft = FxSoft(i), q = saturate(length(lp.xz) / gP[0].y), grain = FxFbm2Px(lp.xz * 9.0f, 3);
    const float3 halo = gColB.rgb * (gP[0].z * (0.70f + 0.75f * pulse) * pow(1.0f - q, 2.2f) / (0.25f + r * r)) * (0.70f + 0.6f * grain);
    const float  sh = Shore(p), e = max(fwidth(sh), 1e-4f), body = saturate(-sh / e + 0.5f);
    if (body <= 0.0f) return FxMix(halo * soft, 0.0f, 0.0f);

    // 膜は外へゆっくり流れる。2 枚の模様を入れ替えながら重ねる（引き伸ばしが続かない）
    const float rate = gP[0].w / R * 0.8f, p0 = frac(t * rate), p1 = frac(t * rate + 0.5f), k = smoothstep(0.30f, 0.70f, 1.0f - abs(2.0f * p0 - 1.0f));
    const float f0 = lerp(Film(p + 17.0f, dir, p1), Film(p, dir, p0), k), fine = FxFbm2Px(p * gP[1].z * 5.0f + 40.0f, 3);
    const float wv = Wave(r), lip = saturate(-sh / 0.11f), hr = r / max(gP[1].y * (1.0f + 0.22f * pulse), 0.05f);
    // 膜: 中心には無く、外ほど広く厚い。着地の波が通ると割れる。端はちぎれて細かい
    const float have = smoothstep(0.55f, 1.9f, hr), cut = lerp(0.80f, 0.33f, have) + 0.16f * max(wv, 0.0f), fv = f0 + 0.10f * (fine - 0.44f), fw = max(fwidth(fv), 0.012f);
    const float skin = smoothstep(cut - fw, cut + fw + 0.015f, fv), thick = smoothstep(cut, cut + 0.16f, fv), seam = FxBell((fv - cut) / 0.030f) * have;
    // 液面の熱さ: 落ちる所の白から、岸の赤まで。膜の下を流れる熱の濃淡
    float heat = 1.13f - 0.27f * hr + 0.30f * wv + 0.30f * (FxNoise2(p * 4.0f - dir * (t * 0.35f)) - 0.5f) * saturate(hr) - 0.10f * smoothstep(0.5f, 0.0f, lip);
    heat = max(heat, 0.42f);
    heat = lerp(heat, lerp(heat - 0.06f, 0.34f - 0.26f * thick, smoothstep(0.15f, 0.65f, have)), skin) + 0.10f * seam * (1.0f - skin);      // 薄い膜は下の赤が透ける
    // 面の向き: 盛り上がりと波、膜のしわと、膜の端の段
    const float h = 0.05f; const float2 g = float2(Bulk(p + float2(h, 0)) - Bulk(p - float2(h, 0)), Bulk(p + float2(0, h)) - Bulk(p - float2(0, h))) * (gP[1].x / R / (2.0f * h));
    const float2 e2 = max(fwidth(p), 0.003f); const float wr = Wave(r + 0.03f) - Wave(r - 0.03f);
    const float2 rip = float2(FxNoise2(p * 7.0f + t * 0.8f), FxNoise2(p * 7.0f + 50.0f - t * 0.7f)) - 0.5f;
    const float2 dv = float2(ddx(fv), ddy(fv)); const float3 jx = ddx(i.wpos), jy = ddy(i.wpos);                       // 画面の傾き → 床の上の傾き
    const float det = jx.x * jy.z - jx.z * jy.x; const float2 gv = abs(det) > 1e-12f ? float2(dv.x * jy.z - dv.y * jx.z, dv.y * jx.x - dv.x * jy.x) / det : 0.0f;
    float3 wn = normalize(FxDirToWorld(normalize(float3(-g.x * 2.4f - 1.3f * wr * dir.x + rip.x * 0.16f * (1.0f - skin), 1.0f, -g.y * 2.4f - 1.3f * wr * dir.y + rip.y * 0.16f * (1.0f - skin)))));
    wn = normalize(wn - float3(gv.x, 0.0f, gv.y) * (0.020f * skin * smoothstep(0.012f, 0.004f, length(jx))));
    const float3 vw = gCamPos.w > 0.5f ? -gCamFwd.xyz : normalize(gCamPos.xyz - i.wpos), rf = reflect(-vw, wn);
    const float fr = lerp(0.35f, 0.10f, skin) + 0.6f * pow(saturate(1.0f - dot(wn, vw)), 4.0f), sg = pow(saturate(dot(rf, gSunDir.xyz)), lerp(90.0f, 14.0f, skin)) * gSunDir.w;
    // 注ぐ筋の光: 真ん中に立つ明るい柱が、膜と液面に照り返す
    // 注ぐ筋が、液面に縦の柱として映る（反射の線が、中心の軸のどれだけ近くを通るか）
    const float3 lr = FxDirToLocal(rf); const float hh = max(dot(lr.xz, lr.xz), 1e-4f), ta = max(-dot(lp.xz, lr.xz) / hh, 0.0f), ax = length(lp.xz + lr.xz * ta), ay = lp.y + lr.y * ta;
    const float rough = lerp(0.030f, 0.16f, skin) + 0.10f * ta * lerp(0.35f, 1.6f, skin); const float3 post = MoGlow(0.92f, 0.5f) * (FxBell(ax / rough) * 0.030f / rough * smoothstep(0.0f, 0.08f, ay) * smoothstep(3.0f, 2.0f, ay));
    const float3 toC = normalize(FxDirToWorld(float3(-dir.x, 0.0f, -dir.y)) + float3(0, 0.55f, 0)); const float near_ = 1.0f / (0.25f + 2.2f * r);
    const float3 warm = gColA.rgb * ((0.045f * saturate(dot(wn, toC)) + 0.16f * pow(saturate(dot(rf, toC)), lerp(24.0f, 7.0f, skin)) * fr) * near_ * (0.7f + 0.8f * pulse));
    const float3 lit = FxLit(lerp(0.02f, float3(0.060f, 0.054f, 0.050f) * (0.55f + 0.9f * fine), skin), wn) + (FxAmbient(rf) + gSunCol.rgb * (0.35f * sg)) * lerp(0.70f, fr * 0.55f, skin) + post * lerp(0.70f, 0.10f, skin) + warm;
    return FxMix(lerp(halo, MoGlow(heat, lerp(MO_BARE, MO_SKIN, skin)), body) * soft, lit * (0.45f + 0.55f * smoothstep(0.0f, 0.30f, lip)), body * soft);
}
