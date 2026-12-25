// FxRiftGate.hlsl - 引き裂かれて開く門。中は奥行きのある別の空間: 奥 = 月と星雲の空と尖った峰、中 = 浮かぶ岩と光る割れ目の床、手前 = 流れる霧と岩のかけら。視点を動かすと 3 層がずれる。
//   縁は荒れたプラズマ。混ぜは alpha（中は背景を隠す）。自作。格子 1 x 1。p0, p1 は FxRift.hlsli
//   p2 = 中の床の高さ m（ローカル）, 月の大きさ（視線の傾き）, 月の位置 x, y（視線の傾き）   p3 = 中の明るさ, 板の余白 m, 0, 0
//   colorA = 中の世界の光, colorB = 中の世界の暗い色, colorC = 縁のプラズマ
#include "FxRift.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid), ax = RfAxes(), p = (uv * 2.0f - 1.0f) * (ax + float2(gP[3].y, gP[3].y * 0.7f));
    FxV2P o = FxEmit(float3(p, 0.0f), float3(0, 0, 1), uv, i.iid);
    o.a = float4(p, ax);
    return o;
}
float Spire(float x, float f, float sd) { const float n = FxNoise2(float2(x * f + sd, sd)), m = FxNoise2(float2(x * f * 3.3f + sd, sd + 5.0f)); return pow(n, 2.2f) * 1.5f + 0.22f * abs(m * 2.0f - 1.0f) + 0.05f * FxNoise2(float2(x * f * 11.0f, sd)); }
// 浮かぶ岩 1 つ: 欠けた多角形を面ごとに塗り分ける。l = 月の光が来る向き（画面の向き）。xyz = 色の割合（x = 月の側の面, y = 縁の光）, 戻り値 w = 覆い
float4 Rock(float2 q, float2 c, float s, uint id, float px, float2 l)
{
    float2 g = q - c - float2(0.10f, 0.14f) * s * sin(gTime.x * float2(0.23f, 0.31f) + float(id)); if (dot(g, g) > s * s * 1.7f) return 0.0f;
    const float turn = float(id) * 1.9f + gTime.x * 0.05f * (float(id % 3u) - 1.0f); g = FxRot(g, turn) / s; const float2 L = FxRot(l, turn); g.y *= 1.25f + 0.55f * FxHash2(int2(int(id), 5)); g.x += 0.35f * g.y * (FxHash2(int2(int(id), 6)) - 0.5f);
    float r = -9.0f, n1 = 0.0f; float2 fn = 0.0f; const int K = 7;
    [unroll] for (int k = 0; k < K; ++k)
    {
        const float h = FxHash2(int2(k, int(id) + 77)), a = (float(k) + 0.70f * h) * FX_TAU / float(K), w = 0.55f + 0.45f * FxHash2(int2(k, int(id) + 91)); const float2 d = float2(cos(a), sin(a)); const float e = dot(g, d) - w;
        if (e > r) { r = e; fn = d; n1 = h; }                                               // 一番近い辺の面
    }
    const float4 k0 = FxNoise3(float3(g * 0.33f + float(id) * 0.17f, 0.5f), 0.0f), k1 = FxNoise3(float3(g * 0.95f + float(id) * 0.31f, 0.2f), 0.0f); r += 0.30f * (k0.a - 0.5f) + 0.13f * (k1.a - 0.5f);   // 輪郭も欠けている
    const float cov = saturate(-r / (px / s) + 0.5f); if (cov <= 0.0f) return 0.0f;
    const float nz = 1.3f * (k0.a - 0.5f) + 0.9f * (k1.a - 0.5f), top = smoothstep(-0.42f - 0.30f * n1, -0.05f, r + 0.35f * nz);   // 1 = 横を向いた面, 0 = 正面の面
    const float side = saturate(dot(fn, L) * 0.75f + 0.25f), front = 0.24f + 0.35f * saturate(dot(g, L) + 0.4f);
    const float lit = lerp(front, side, top) * (0.65f + 0.35f * n1) * (0.80f + 0.9f * nz), rim = smoothstep(-0.10f, -0.01f, r) * smoothstep(0.15f, 0.75f, dot(fn, L));
    return float4(saturate(lit * (1.0f - 0.55f * smoothstep(0.60f, 0.72f, k1.b))), rim, 0.0f, cov);
}
// 空に浮かぶ岩を 1 つ重ねる。far01 = 遠さ（遠いほど空の色に寄る）
void AddRock(inout float3 c, float2 p, float2 s, float z, float2 at, float size, uint id, float pq, float far01, float3 sky)
{
    const float4 r = Rock(p + s * z, at, size, id, max(pq * z, 1e-3f), normalize(gP[2].zw * (z + 4.0f) - at + 1e-4f)); if (r.w <= 0.0f) return;
    const float3 col = gColB.rgb * 0.10f + (gColA.rgb * 0.30f + 0.10f) * r.x * r.x * 0.75f + (gColA.rgb * 0.5f + 0.75f) * r.y * 0.55f;
    c = lerp(c, lerp(col, sky, far01), r.w);
}
float3 World(float2 p, float3 rd, float pq, float edge)   // edge = 縁からの深さ m（0 = 縁）
{
    const float t = gTime.x; const float2 s = rd.xy / max(rd.z, 0.25f);                    // 視線の傾き。無限の奥はこれだけで決まる
    const float2 v = s + p * 0.05f;
    // ---- 奥: 星雲の空・月・峰 ----
    const float4 n0 = FxNoise3(float3(v * 0.30f + 0.2f, 0.10f + t * 0.006f), 0.0f), n1 = FxNoise3(float3(v * 0.85f - float2(t * 0.010f, 0), 0.45f), 0.0f);
    const float neb = smoothstep(0.35f, 0.85f, n0.a * 0.65f + n1.a * 0.45f + 0.10f * (n1.b - 0.5f)), hor = exp(-max(v.y, 0.0f) * 4.5f);
    float3 c = gColB.rgb * (0.35f + 1.3f * neb) + gColA.rgb * (0.16f * neb * neb + 0.26f * hor * (0.55f + 0.7f * n1.a));
    // 惑星: 横に流れる雲の縞と、しみのある地面。昼の側の縁だけに大気の光が回り込む
    const float2 m = v - gP[2].zw; const float mr = length(m) - gP[2].y, mp = max(pq, 1e-4f), disc = saturate(-mr / mp + 0.5f); const float3 sunL = normalize(float3(-0.72f, 0.52f, 0.34f));
    if (disc > 0.0f)
    {
        const float2 mq = m / gP[2].y; const float mz = sqrt(saturate(1.0f - dot(mq, mq))); const float3 N = float3(mq, mz); const float lat = dot(N, float3(0.30f, 0.92f, 0.25f)), lon = dot(N, float3(0.95f, -0.31f, 0.0f)) + t * 0.006f;
        const float4 a0 = FxNoise3(float3(lon * 0.55f, lat * 0.9f, 0.3f + mz * 0.3f), 0.0f), a1 = FxNoise3(float3(lon * 0.42f + a0.a * 0.20f, lat * 2.6f + a0.b * 0.34f, 0.7f), 0.0f), a2 = FxNoise3(float3(lon * 1.7f + a1.a * 0.4f, lat * 3.9f, 0.1f), 0.0f);
        const float band = smoothstep(0.36f, 0.66f, a1.a * 0.75f + a2.a * 0.30f), dl = dot(N, sunL), day_ = smoothstep(-0.10f, 0.85f, dl + 0.10f * (a2.a - 0.5f));
        const float3 alb = lerp(float3(0.13f, 0.24f, 0.34f), float3(0.98f, 0.80f, 0.60f), band) * (0.55f + 0.85f * a2.b) + float3(0.35f, 0.12f, 0.03f) * smoothstep(0.60f, 0.85f, a0.b) * band;
        c = lerp(c, gColB.rgb * 0.55f + alb * day_ * 1.25f + (gColA.rgb * 0.8f + 0.25f) * pow(1.0f - mz, 3.5f) * smoothstep(-0.25f, 0.6f, dl) * 1.5f, disc);
    }
    c += (gColA.rgb * 0.55f + 0.14f) * exp(-max(mr, 0.0f) * 16.0f) * (1.0f - disc) * smoothstep(-0.5f, 0.8f, dot(m / max(length(m), 1e-4f), sunL.xy)) * 0.75f;
    const float3 sky = gColB.rgb * 0.8f + gColA.rgb * (0.20f + 0.26f * hor);                 // 遠い物が寄っていく空の色
    [loop] for (uint f = 0u; f < 7u; ++f) { const float a = float(f) * 2.399f, r_ = 1.4f + 2.5f * frac(float(f) * 0.618f); AddRock(c, p, s, 15.0f, float2(gP[2].z * 15.0f + 1.6f + cos(a) * r_ * 1.25f, 2.9f + sin(a) * r_ * 0.62f), 0.10f + 0.26f * pow(frac(float(f) * 0.37f + 0.1f), 2.0f), 40u + f, pq, 0.62f, sky); }
    [unroll] for (int k = 0; k < 2; ++k)
    {
        // 山: 稜線の傾きと岩のひだで光と影が分かれ、谷と遠い山ほど霞む
        const float z = k == 0 ? 26.0f : 11.0f, sc = k == 0 ? 7.0f : 2.7f, fq = k == 0 ? 0.11f : 0.23f, sd = k == 0 ? 3.0f : 17.0f; const float2 q = p + s * z; const float jag = (FxNoise2(float2(q.x * (k == 0 ? 1.1f : 2.7f), sd)) - 0.5f) * (k == 0 ? 0.55f : 0.30f), h = gP[2].x + sc * Spire(q.x, fq, sd) + jag * smoothstep(0.0f, 1.0f, Spire(q.x, fq, sd) * 3.0f);
        const float e = saturate((h - q.y) / max(pq * z, 1e-3f) + 0.5f), low = exp(-max(q.y - gP[2].x, 0.0f) / (k == 0 ? 3.5f : 1.8f));
        if (e > 0.0f)
        {
            const float ex = k == 0 ? 0.5f : 0.22f, slope = sc * (Spire(q.x + ex, fq, sd) - Spire(q.x - ex, fq, sd)) / (2.0f * ex), dh = max(h - q.y, 0.0f) / sc;
            const float4 rk = FxNoise3(float3((q.x + dh * sc * slope * 0.35f) * (k == 0 ? 0.075f : 0.19f), q.y * (k == 0 ? 0.035f : 0.09f), 0.37f + 0.2f * float(k)), 0.0f), rf = FxNoise3(float3(q * (k == 0 ? 0.20f : 0.52f) + rk.a * 0.2f, 0.8f), 0.0f);
            const float lit = saturate(0.42f + slope * 0.42f + (rk.a - 0.5f) * 2.2f + (rf.a - 0.5f) * 1.1f), snow = smoothstep(0.22f, 0.05f, dh + 0.25f * (rf.b - 0.4f)) * lit;
            const float3 rock = gColB.rgb * 0.22f + (gColA.rgb * 0.16f + float3(0.10f, 0.095f, 0.09f)) * lit * lit * 1.5f + (gColA.rgb * 0.25f + 0.45f) * snow * 0.55f;
            c = lerp(c, lerp(rock, lerp(gColB.rgb * 0.6f, gColA.rgb * 0.42f, 0.35f + 0.65f * low), saturate((k == 0 ? 0.55f : 0.14f) + 0.62f * low * (0.55f + 0.6f * n1.a))), e);
        }
    }
    // ---- 中: 光る割れ目の走る床 ----
    if (s.y < -0.01f || p.y < gP[2].x)                                                     // 門の下の端（床より低い所）でも、床が水平に切れない
    {
        const float d = max((gP[2].x - p.y) / min(s.y, -0.01f), 0.02f);
        if (d < 60.0f)
        {
            // 水面: 手前へ寄せて来る波。峰だけが空を映し、惑星の下は細かくきらめく
            const float2 w = float2(p.x + s.x * d, d + t * 0.50f); const float fog = 1.0f - exp(-d * 0.10f), lod = clamp(log2(max(d * pq * 34.0f, 1.0f)), 0.0f, 5.0f), kp = exp(-lod * 0.45f);
            const float4 r = FxNoise3(float3(w * float2(0.10f, 0.30f) + 0.31f, 0.62f + t * 0.020f), lod), r2 = FxNoise3(float3(w * float2(0.27f, 0.86f) + float2(r.a * 0.25f, t * 0.05f), 0.17f + t * 0.045f), lod);
            const float sw = r.a * 0.62f + r2.a * 0.48f, crest = smoothstep(0.52f, 0.74f, sw), foam = smoothstep(0.70f, 0.82f, sw + 0.10f * (r2.b - 0.4f)) * kp, fres = saturate(d * 0.16f);
            const float gleam = exp(-pow((s.x - gP[2].z) * 4.5f / (1.0f + 0.12f * d), 2.0f)) * (0.12f + 1.5f * smoothstep(0.50f, 0.72f, r2.a) * crest);
            const float3 g = gColB.rgb * (0.12f + 0.30f * r2.a) + gColA.rgb * (0.05f + 0.30f * crest + 0.10f * fres) + (gColA.rgb * 0.35f + 0.40f) * (gleam * 0.60f + foam * 0.35f);
            c = lerp(g, gColB.rgb * 0.4f + gColA.rgb * 0.30f * (0.6f + 0.6f * n1.a), fog);
        }
    }
    // 中ほどの岩: 大きさは 1 : 3 : 8 に散らす
    AddRock(c, p, s, 7.0f, float2(1.30f, 1.55f), 0.17f, 3u, pq, 0.42f, sky); AddRock(c, p, s, 6.0f, float2(-1.55f, 0.95f), 0.50f, 5u, pq, 0.26f, sky); AddRock(c, p, s, 5.0f, float2(-0.62f, 0.10f), 0.14f, 8u, pq, 0.30f, sky);
    // ---- 手前: 渦を巻いて流れ込む霧と、暗いかけら ----
    const float2 n = p + s * 1.4f; const float2 f = FxRot(n, 0.35f * length(n) - t * 0.10f);
    const float4 f0 = FxNoise3(float3(f * 0.42f + float2(0, t * 0.05f), 0.8f + t * 0.03f), 0.0f), f1 = FxNoise3(float3(f * 1.15f + f0.a * 0.25f, 0.2f - t * 0.05f), 0.0f);
    const float nearEdge = 1.0f - smoothstep(0.05f, 0.42f, edge), mist = smoothstep(0.42f, 0.95f, f0.a * 0.7f + f1.a * 0.45f) * (0.35f + 0.65f * nearEdge), wisp = smoothstep(0.55f, 0.85f, f1.b) * mist * nearEdge;   // 流れ込む霧は縁の帯だけ
    c = c * (1.0f - 0.35f * mist) + gColA.rgb * (0.05f * mist + 0.16f * wisp);
    AddRock(c, p, s, 0.9f, float2(1.02f, -0.62f), 0.62f, 21u, pq, 0.0f, sky);                 // 手前の大きな岩は、門の枠で切れる
    return c;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float2 p = i.a.xy, ax = i.a.zw; const float t = gTime.x, T = gP[0].z, px = max(length(fwidth(p)) * 0.7f, 1e-5f), bw = gP[1].y;
    const float d = RfDist(p, ax), k = saturate(ax.x / max(gP[0].x, 1e-3f));
    const float3 vw = gCamPos.w > 0.5f ? gCamFwd.xyz : i.wpos - gCamPos.xyz; float3 rd = normalize(FxDirToLocal(vw)); rd.z = abs(rd.z);   // 裏から見ても同じ世界
    const float inside = saturate(-d / px + 0.5f), hit = exp(-max(t - T, 0.0f) * 7.0f) * step(T, t);
    float3 c = 0.0f; float a = inside * smoothstep(0.02f, 0.12f, k);
    if (a > 0.0f)
    {
        c = World(p, rd, max(length(fwidth(rd.xy / max(rd.z, 0.25f))) * 0.7f, 1e-4f), max(-d, 0.0f)) * gP[3].x * (1.0f + 0.35f * RfSurge()) * (1.0f - 0.55f * exp(d / 0.10f)) * a * lerp(0.05f, 1.0f, smoothstep(gP[0].w - 0.42f, gP[0].w + 0.12f, t));   // 縁が先に燃え、中は遅れて見えてくる
        c += lerp(gColA.rgb, gColC.rgb, 0.7f) * exp(d / 0.11f) * 0.22f * a;                 // 縁の光が中へ回り込む
    }
    // ---- 縁のプラズマ: 外へ噴き出すノイズを、縁からの距離のしきい値で食わせる。白い芯は細く途切れ、外は橙から暗い赤の舌、中へは短い放電 ----
    const float out_ = max(d, 0.0f), in_ = max(-d, 0.0f), tipd = 1.0f - abs(p.y) / max(ax.y, 1e-3f), end = smoothstep(0.0f, lerp(0.30f, 0.15f, k), tipd + 0.12f - (1.0f - smoothstep(0.0f, 0.5f, k)) * 1.5f * out_ / max(ax.y, 1e-3f)), tipw = lerp(smoothstep(-0.02f, 0.40f, tipd), 1.0f, k);   // 伸びている途中の先端は細くとがる
    float4 q0 = 0.5f, q1 = 0.5f;
    if (d > -0.55f)
    {
        // 外へ噴き出す流れ: 2 つの位相を入れ替えながら混ぜる（時刻を掛け続けると、模様が引き伸ばされていく）
        const float2 nd = normalize(p / max(ax * ax, 0.04f) + float2(0.0f, 1e-4f)); const float P = 0.9f; q0 = 0.0f; q1 = 0.0f;
        [unroll] for (int h = 0; h < 2; ++h)
        {
            const float ph = frac(t / P + 0.5f * float(h)), wt = 1.0f - abs(ph * 2.0f - 1.0f); const float2 adv = nd * (ph - 0.5f) * P + float2(3.7f * float(h), t * 0.45f);
            const float4 a0 = FxNoise3(float3((p - adv * 0.55f) * 0.62f, 0.3f + t * 0.11f), 0.0f); q0 += a0 * wt; q1 += FxNoise3(float3((p - adv * 0.95f) * 1.7f + a0.a * 0.30f, 0.7f - t * 0.19f), 0.0f) * wt;
        }
    }
    const float n01 = saturate((q0.a * 0.60f + q1.a * 0.55f - 0.42f) * 3.4f), reach = bw * (0.8f + 3.4f * n01 * n01 + 2.5f * hit) * (1.0f + 1.7f * RfSurgeAt(p)) * (0.10f + 0.90f * tipw), u = out_ / reach;
    const float body = (1.0f - smoothstep(0.35f, 1.0f, u + 0.75f * (1.0f - q1.a) * saturate(u * 2.0f))) * (1.0f - smoothstep(0.0f, 1.0f, in_ / (bw * (0.35f + 0.9f * q1.a))));
    const float grain = 0.35f + 1.2f * smoothstep(0.35f, 0.75f, q1.b) , cw = bw * (0.05f + 0.42f * n01 * n01) + 0.003f, core = FxBell((d - 0.02f * (q1.a - 0.5f)) / max(cw, px)) * min(1.0f, cw / px);
    const float arc = saturate(1.0f - abs(q0.b - 0.60f) * 34.0f) * smoothstep(0.62f, 0.80f, q1.a) * exp(-in_ / 0.045f) * step(d, 0.0f) * k;
    const float hot = body * body * saturate(1.2f - u);
    float3 rim = gColC.rgb * float3(0.55f, 0.13f, 0.12f) * body * grain * 0.9f + gColC.rgb * hot * grain * 0.85f + (gColC.rgb * 0.6f + 0.9f) * core * (0.4f + 1.7f * n01) + (gColC.rgb + 0.35f) * arc * 0.7f;
    // 溜めの間も、白い芯が上から下まで 1 本通る
    const float seam = 1.0f - smoothstep(0.02f, 0.20f, k), sw = 0.010f * (0.45f + 0.9f * q1.a) * smoothstep(0.0f, 0.30f, tipd);
    if (seam > 0.0f) rim += (gColC.rgb * 0.9f + 1.5f) * (FxBell(RfSeam(p, ax) / max(sw, px)) * min(1.0f, sw / px) * seam * 1.5f) + gColC.rgb * (exp(-RfSeam(p, ax) / 0.035f) * 0.45f * seam * smoothstep(0.0f, 0.25f, tipd));
    rim += gColC.rgb * exp(-abs(d) / 0.18f) * 0.08f * smoothstep(0.3f, 0.7f, q0.a) * tipw;
    // ---- 裂ける瞬間に張る繊維: 左右をつなぎ、1 本ずつ切れて縮む ----
    float th = 0.0f; const float age = t - T;
    if (age > 0.0f && age < 0.75f)
        [loop] for (int f = 0; f < 11; ++f)
        {
            const float r0 = FxHash2(int2(f, 3)), r1 = FxHash2(int2(f, 4)), y0 = ((float(f) + r0) / 11.0f * 2.0f - 1.0f) * gP[0].y * 0.85f, cut = 0.05f + 0.42f * r1, gone = saturate((age - cut) / 0.16f);
            const float u = p.x / max(ax.x, 0.02f), y = p.y - y0 - (r1 - 0.5f) * 0.5f * p.x - 0.16f * (1.0f - u * u) * (r0 - 0.7f) * k - 0.05f * gone * sin(p.x * 22.0f + t * 40.0f), w = 0.010f * (0.35f + 0.9f * u * u) * (1.0f - 0.6f * gone);
            th += FxBell(y / max(w, px)) * min(1.0f, w / px) * smoothstep(gone * 1.02f - 0.02f, gone * 1.02f + 0.06f, abs(u) + 0.02f) * smoothstep(0.03f, -0.02f, d) * (1.0f - gone * gone);
        }
    rim += (gColC.rgb * 1.2f + 0.8f) * th;
    const float win = smoothstep(0.0f, 0.25f, 1.0f - max(abs(i.uv.x * 2.0f - 1.0f), abs(i.uv.y * 2.0f - 1.0f)));
    const float dark = exp(-out_ / (bw * 2.2f)) * (1.0f - inside) * (0.35f + 0.4f * q0.a);       // 縁の外の暗いなじみ（明るい背景でも形が残る）
    const float kk = FxSoft(i) * smoothstep(0.0f, 0.06f, t);
    c = c * (1.0f - 0.5f * body) + rim * lerp(float3(1.0f, 0.42f, 0.16f), 1.0f, end) * (0.88f + 1.6f * hit + 1.10f * RfSurgeAt(p)) * win * end;
    return FxMix(c * kk, gColB.rgb * 0.25f, saturate(a + (dark * 0.75f + body * 0.3f) * win * end) * kk);
}
