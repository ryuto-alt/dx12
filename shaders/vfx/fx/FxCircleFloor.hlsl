// FxCircleFloor.hlsl - 床に描かれる魔法陣。光の筆先が 1 本ずつ線を書き、書いた線は白から色へ冷める。発動で床のひびから光が漏れる。終わりは線が縁から灰になって食われる。
//   床の位置を深度から戻して塗るので段差にも沿う。混ぜは alpha。自作。格子 1 x 1。softDistance 0。p0, p1 は FxCircle.hlsli
//   p2 = ひびの届く長さ（半径に対する割合）, ひびの光の強さ, 線に沿った焦げの濃さ 0..1, 中心の柱の照り返しの強さ
//   colorA = 主な線, colorB = 差し色の線, colorC = 筆先と芯
#include "FxCircle.hlsli"
FxV2P VSMain(FxVIn i) { const float R = gP[0].x * max(1.12f, gP[2].x * 1.50f); return MgDecalVS(i, float3(-R, -0.15f, -R), float3(R, 0.3f, R)); }

static float gPx, gWm, gNear;     // gNear = 描けた線の近さ 0..1（床を照らす・焦がす範囲）
// 1 画: d = 線までの距離, s = 画に沿った位置 0..1, L = 画の長さ（半径 = 1。負なら筆先の点を出さない）, a..b = 書く時間（描き終わる秒に対する割合）。x = 線, y = 筆先と熱
//   筆先は細くとがり、その少し後ろが一番太くて白い。先端に光の点が乗る
float2 Stroke(float d, float w, float s, float len, float a, float b)
{
    const float L = abs(len);
    const float x = (gTime.x / max(gP[0].y, 1e-3f) - a) / max(b - a, 1e-3f); if (x <= 0.0f) return 0.0f;
    const float h = 1.0f - pow(1.0f - saturate(x), 1.7f), back = (h - s) * L, done = max(x - 1.0f, 0.0f) * (b - a), nib = exp(-done * 45.0f);
    // 手で引いた線: 場所で太さが 3 倍ほど変わり、かすれ、わずかに揺れる
    const float key = floor(w * 9e4f + len * 31.0f) * 0.37f, var = MgFbm(float2(s * L * 3.1f + key, key), 3, 2.6f), dry = FxNoise2(float2(s * L * 7.0f + key, key + 7.0f));
    d += (FxNoise2(float2(s * L * 4.3f - key, key + 3.0f)) - 0.5f) * 0.0065f; w *= (0.35f + 1.45f * var * var + 0.25f * var) * smoothstep(0.10f, 0.26f, dry + 0.35f * var);
    const float wet = len < 0.0f ? 0.0f : 1.0f - smoothstep(0.0f, 0.10f, done);      // 書いている間 1
    const bool open_ = abs(L - 1.47f) < 0.01f; const float on = len < 0.0f ? smoothstep(0.0f, 0.05f, back) : saturate(back / max(gPx, 1e-5f) + 0.5f), lead = lerp(1.0f, smoothstep(0.0f, 0.10f, back), nib), ww = w * gWm * (0.25f + 0.75f * lead) * lerp(1.0f, 0.26f * smoothstep(0.0f, 0.10f, s * L), wet);      // 書いている間は細く、書き終えてから本来の太さへ育つ（初めから太いと、白い帯に見える）
    if (len > 0.0f) gNear = max(gNear, exp(-max(abs(d) - w, 0.0f) / lerp(0.018f, 0.008f, wet)) * lerp(1.0f, smoothstep(0.0f, 0.12f, back) * smoothstep(0.0f, 0.12f, s * L), nib) * saturate(0.35f + w * 90.0f));
    const float ln = saturate((ww - abs(d)) / gPx + 0.5f) * min(1.0f, ww / gPx * 1.6f) * on, heat = exp(-max(back, 0.0f) * lerp(2.6f, 7.0f, wet) - done * 9.0f) * (open_ || len < 0.0f ? 1.0f : lerp(smoothstep(0.0f, 0.18f, (1.0f - s) * L), 1.0f, nib));
    const float glow = lerp(1.0f, max(smoothstep(0.0f, 0.07f, s * L), smoothstep(0.12f, 0.0f, (1.0f - h) * L)), nib) * exp(-abs(d) / lerp(0.0085f, 0.0032f, wet)) * (0.16f + 0.16f * heat) * smoothstep(0.0f, 0.06f, back + 0.06f * (1.0f - nib));
    const float bk = open_ ? back : back - L * round(back / L), q = sqrt(d * d + bk * bk),   // 閉じた輪は、書き始めの向こう側からも筆先までの距離を測る（切れ目で光が切れない）
         tip = len < 0.0f ? 0.0f : (exp(-q / 0.0035f) * 1.3f + exp(-q / 0.008f) * 0.14f) * nib;
    return float2(ln + glow, (ln * 1.1f + glow * 0.6f) * heat + tip);
}
float Ang(float2 p, float off) { return frac(atan2(p.y, p.x + 1e-7f) / FX_TAU + off); }
float2 Sector(float2 p, float n, float r0) { const float a = atan2(p.y, p.x + 1e-7f), w = FX_TAU / n, s = a - w * floor(a / w + 0.5f), r = length(p); return float2(sin(s) * r, cos(s) * r - r0); }
float2 RuneBand(float2 p, float n, float r0, float size, uint salt, float a, float b, bool ccw)
{
    const float an = atan2(p.y, p.x + 1e-7f), w = FX_TAU / n, id = floor(an / w + 0.5f); const float2 g = Sector(p, n, r0) / size;
    if (max(abs(g.x), abs(g.y)) > 0.7f) return 0.0f;
    const uint k = uint(int(id + n * 2.0f)) % uint(n); const float s = float(k) / n;
    const float rd_ = CcRune(g, k + salt); return smoothstep(0.17f, 0.05f, rd_) * Stroke(rd_ * size, 0.0026f, ccw ? 1.0f - s : s, -1.4f, a, b) * float2(1.0f, 0.55f) * smoothstep(0.7f, 0.46f, max(abs(g.x), abs(g.y)));
}
float4 PSMain(FxV2P i) : SV_Target
{
    bool hit; const float3 wp = MgDecalPos(i, hit), lp = FxToLocal(wp); if (!hit) discard;
    // 台座の側面や人の足に線が縦に伸びないよう、上を向いた面にだけ描く（床そのものは高さで分かる）
    const float3 fn = cross(ddx(wp), ddy(wp)); const float up_ = smoothstep(0.70f, 0.92f, abs(fn.y) * rsqrt(max(dot(fn, fn), 1e-20f)));
    const float R = gP[0].x, flat01 = (1.0f - smoothstep(0.02f, 0.07f, abs(lp.y))) * max(up_, 1.0f - smoothstep(0.003f, 0.008f, abs(lp.y))), t = gTime.x; const float2 p = lp.xz / R; const float r = length(p);
    const float rim_ = max(1.12f, gP[2].x * 1.45f); if (flat01 <= 0.0f || r > rim_) discard;
    gPx = max(FxFloorPx(lp.xz, wp) / R * 0.5f, 1e-5f); gWm = gP[1].y;
    const float spin = radians(gP[1].z) * max(t - gP[0].y, 0.0f) * (1.0f + 0.8f * step(0.0f, CcAge())), age = CcAge(), hitk = CcHit(), e = CcEnd();
    const float2 q = FxRot(p, spin), q2 = FxRot(p, -spin * 0.7f); float2 m = 0.0f, c2 = 0.0f; float nearB = 0.0f; gNear = 0.0f;
    const float rest = 1.0f - 0.55f * smoothstep(0.03f, 0.35f, age);                           // 発動したら文字と星は控えめに（柱を一番に）
    if (r < 1.08f)
    {
        // 主な線: 二重の外輪（途切れと太さの変化がある）・文字の帯・内の輪
        const float th = 0.0095f;
        m += Stroke(r - 0.985f, th, Ang(q, 0.02f), 6.19f, 0.00f, 0.42f) + Stroke(r - 0.940f, 0.0026f, 1.0f - Ang(q, 0.52f), 5.91f, 0.10f, 0.50f);
        m += Stroke(r - 0.770f, 0.0032f, Ang(q2, 0.30f), 4.84f, 0.18f, 0.55f);
        m *= lerp(1.0f, rest, 0.45f);
        m += rest * RuneBand(q2, 36.0f, 0.855f, 0.094f, 3u, 0.28f, 0.82f, false) * 1.1f;
        float2 star = 0.0f;
        // 七芒星: 1 本ずつ引く（差し色）
        const float Rs = 0.755f;
        const float nearA = gNear; gNear = 0.0f;
        [loop] for (int k = 0; k < 7; ++k)
        {
            const float a0 = float(k * 3 % 7) * FX_TAU / 7.0f, a1 = float((k + 1) * 3 % 7) * FX_TAU / 7.0f; const float2 A = float2(cos(a0), sin(a0)) * Rs, B = float2(cos(a1), sin(a1)) * Rs;
            const float2 ba = B - A; const float s = dot(q - A, ba) / dot(ba, ba), T0 = 0.32f + 0.075f * float(k);
            star += Stroke(CcSeg(q, A, B), 0.0036f, saturate(s), 1.47f, T0, T0 + 0.13f);
        }
        c2 += star * rest; nearB = gNear; gNear = nearA;
        const float2 nd = Sector(q, 7.0f, 0.770f); const float ds = length(nd), sk = Ang(q, 0.0f);
        m += rest * float2(1.0f, 0.45f) * (Stroke(ds - 0.050f, 0.0032f, sk, 0.31f, 0.55f, 0.95f) + Stroke(ds - 0.030f, 0.0050f, sk, 0.19f, 0.62f, 1.0f) * 0.8f);
        // 内の輪と、中心の目
        m += Stroke(r - 0.335f, 0.0040f, 1.0f - Ang(q2, 0.10f), 2.10f, 0.45f, 0.85f) + Stroke(r - 0.300f, 0.0022f, Ang(q2, 0.60f), 1.88f, 0.50f, 0.90f);
        m += rest * RuneBand(q, 14.0f, 0.250f, 0.070f, 71u, 0.60f, 0.98f, true);
        c2 += Stroke(r - 0.175f, 0.0036f, Ang(q, 0.4f), 1.10f, 0.70f, 1.0f);
        // 外輪から内へはらう短い線。間隔も長さもそろえない
        const float ta = Ang(q2, 0.0f) * 53.0f, ti = floor(ta), h0 = FxHash2(int2(int(ti), 61)), h1 = FxHash2(int2(int(ti), 62)); const float tx = (frac(ta) - 0.28f - 0.44f * h0) * FX_TAU / 53.0f * r, tl = 0.012f + 0.034f * h1 * h1, ty = 0.978f - r;
        if (h1 > 0.30f && ty > 0.0f && ty < tl) m += Stroke(tx + ty * 0.25f * (h0 - 0.5f), 0.0042f * (1.0f - ty / tl), Ang(q2, 0.0f), -6.0f, 0.45f, 0.95f) * smoothstep(0.0040f, 0.0018f, gPx);
    }
    // 灰になる: 外から順に、ノイズのしきい値で食われる。食われる際だけが赤く燃える
    const float nz = MgFbm(p * 9.0f, 4, 2.4f), eat = e * 1.45f - (1.0f - r) * 0.35f - nz * 0.75f, keep = 1.0f - smoothstep(-0.04f, 0.04f, eat), burn = FxBell((eat + 0.02f) / 0.07f) * step(1e-4f, e);
    const float idle = 0.80f + 0.45f * pow(0.5f + 0.5f * cos((r - t * 0.5f) * 8.0f), 6.0f), power = (idle * lerp(1.0f, 1.25f, smoothstep(0.0f, 0.02f, age) * (1.0f - e)) + 2.2f * hitk + 0.55f * CcPulse()) * (1.0f - 0.82f * smoothstep(-0.26f, -0.10f, age) * step(age, 0.0f));   // 立つ直前に、一度暗く沈む
    float3 c = (gColA.rgb * m.x + gColB.rgb * c2.x) * power * keep + gColC.rgb * (m.y + c2.y) * 1.8f * keep;
    // 線は床に彫った溝: 溝の中だけが光り、縁の手前側は影、向こう側は光を受ける。漏れた光は、ざらついた床をなめて広がる
    const float cutm = saturate(m.x + c2.x), wide = smoothstep(0.05f, 0.35f, cutm); const float2 sl = float2(ddx(wide), ddy(wide)) / max(gPx * 260.0f, 1.0f);
    // 線の近くだけ: 床のざらつきが照らされ、線に沿って焦げ、細いひびが枝分かれして残る。円の全面には何も敷かない
    const float edge_ = (1.0f - e) * (1.0f - smoothstep(rim_ * 0.92f, rim_, r)), nearL = max(gNear, nearB), rough = 0.55f + 0.9f * FxNoise2(lp.xz * 90.0f) * FxNoise2(lp.xz * 37.0f + 5.0f);
    const float3 lit_ = (gColA.rgb * gNear * gNear * 0.16f + gColB.rgb * nearB * nearB * 0.10f) * rough * edge_;
    const float hv = FxFbm2(lp.xz * 6.5f + 11.0f, 3) - 0.44f, hw = max(length(float2(ddx(hv), ddy(hv))), 1e-5f), hair = saturate(1.3f - abs(hv) / hw) * min(1.0f, 0.0045f / hw) * smoothstep(0.22f, 0.65f, nearL) * smoothstep(0.42f, 0.60f, FxNoise2(lp.xz * 3.3f + 2.0f));
    const float scorch = nearL * sqrt(nearL) * (0.45f + 0.55f * FxNoise2(lp.xz * 26.0f)) * (1.0f - smoothstep(0.2f, 1.0f, t - gP[1].x));
    c += lit_ * power * (1.0f - 0.8f * hair) + (gColA.rgb * 0.5f + 0.10f) * saturate(-sl.y * 1.6f) * (1.0f - cutm) * power * keep * 0.6f;
    // 締め: 柱が落ち切った勢いで、残り火が焦げた線を外へ一度だけ走る
    const float drop = t - (gP[0].w + 0.545f * (gP[1].x - gP[0].w)), run = drop > 0.0f ? 1.10f * (1.0f - exp(-drop * 6.5f)) : 0.0f, rb = r + 0.16f * (nz - 0.5f);
    const float ember = drop > 0.0f ? exp(-max(run - rb, 0.0f) / 0.16f) * smoothstep(run + 0.025f, run, rb) * exp(-drop * 3.4f) : 0.0f;
    c += (gColA.rgb * float3(1.0f, 0.55f, 0.35f) * saturate(m.x + c2.x) * 1.5f) * ember;
    c += gColA.rgb * float3(1.0f, 0.45f, 0.3f) * burn * saturate(m.x + c2.x) * 2.2f;
    float ink = max(saturate((m.x + c2.x) * 0.9f), 0.9f * wide) * keep + saturate(m.x + c2.x) * (1.0f - keep) * (1.0f - smoothstep(0.1f, 0.9f, t - gP[1].x));   // 食われたあとは、焦げ跡が初めから全体に残り、最後にゆっくり薄れる
    // 床のひび: 中心から外へ走り、発動の直前から光が漏れる
    const float crackT = t - (gP[0].z - 0.30f);
    if (crackT > 0.0f)
    {
        const float a = atan2(p.y, p.x + 1e-7f); float cr = 9.0f, gl = 0.0f;
        const float2 w = p + (float2(FxFbm2(p * 5.0f + 3.0f, 3), FxFbm2(p * 5.0f + 19.0f, 3)) - 0.44f) * 0.17f; const float wa = atan2(w.y, w.x + 1e-7f) / FX_TAU, wr = length(w);
        [unroll] for (int j = 0; j < 2; ++j)
        {
            const float n = j == 0 ? 9.0f : 17.0f, u = wa * n + (j == 0 ? 0.0f : 0.5f), id = floor(u), cid = id - n * floor(id / n), h = FxHash2(int2(int(cid), 40 + j)), len_ = 1.0f - 0.94f * smoothstep(0.0f, 0.85f, e + 0.25f * e * (h - 0.5f)), off = (frac(u) - 0.5f - 0.55f * (h - 0.5f)) * FX_TAU / n * wr;
            const float r0 = j == 0 ? 0.05f : 0.30f + 0.25f * h, L = gP[2].x * (j == 0 ? 0.62f + 0.36f * h : 0.50f + 0.45f * h) * len_, taper = saturate(1.0f - wr / L) * smoothstep(r0 - 0.02f, r0 + 0.04f, wr), cell = 1.0f - smoothstep(0.30f, 0.49f, abs(frac(u) - 0.5f));   // にじみはマスの境で 0（となりのマスとの継ぎ目を出さない）
            const float dd = abs(off) - 0.013f * taper * (0.4f + 1.2f * FxNoise2(float2(wr * 14.0f, h * 31.0f)));
            if (taper > 0.0f) { cr = min(cr, dd); gl = max(gl, exp(-max(dd, 0.0f) / 0.045f) * taper * cell); }
        }
        const float front = crackT / 0.30f, on = smoothstep(0.0f, 0.12f, front * front * 1.05f - r), heat = (age < 0.0f ? 0.35f : 0.24f + 2.9f * exp(-max(age - 0.02f, 0.0f) * 11.0f)) * (1.0f - 0.88f * smoothstep(0.0f, 0.7f, e)) * step(e, 0.999f) + 0.30f * CcPulse(), cw = saturate(-cr / gPx + 0.5f) * on;
        c = c * (1.0f - 0.7f * cw) + (lerp(gColA.rgb * float3(0.9f, 0.45f, 0.4f), gColC.rgb, smoothstep(0.25f, 1.1f, heat)) * cw * 1.6f + gColA.rgb * gl * on * 0.38f * (0.5f + nz)) * heat * gP[2].y;
        ink = max(ink, max(cw, gl * on * 0.55f) * (1.0f - smoothstep(0.75f, 1.0f, e)));
    }
    // 柱の根元の白い溜まりと照り返し。発動の輪は、荒れた前の縁だけが細く明るく、内側はすぐ消える
    const float mR = r * R, pin = pow(1.0f - saturate((t - gP[0].w) / max((gP[1].x - gP[0].w) * 0.62f, 1e-3f)), 1.6f);
    float glow = age > 0.0f ? exp(-r * 5.0f) * (1.0f - e) * (1.0f + 0.9f * CcPulse()) : 0.0f; float3 hotc = 0.0f;
    if (age > 0.0f) hotc += gColC.rgb * exp(-pow(mR * (1.0f + 0.35f * (nz - 0.5f)) / (0.12f + 0.30f * pin), 2.0f)) * 1.7f * smoothstep(0.0f, 0.15f, pin);
    if (drop > 0.0f) hotc += gColC.rgb * exp(-pow(mR / (0.16f + 1.6f * drop), 2.0f)) * 3.2f * exp(-drop * 34.0f);   // 落ちた柱が床で弾ける 2〜3 コマ
    if (age > 0.0f && age < 0.6f)
    {
        const float2 sk = MgShockRing(p, 0.12f + 1.75f * (1.0f - exp(-age * 5.6f)), 0.016f, gPx * 1.4f, 0.7f);
        hotc += (gColC.rgb * sk.x * 0.75f + gColA.rgb * (sk.x * 0.5f + 0.85f * sk.y)) * exp(-age * 8.5f) * (1.0f - smoothstep(rim_ * 0.72f, rim_ * 0.98f, r));
    }
    c += gColA.rgb * glow * gP[2].w * (1.0f - smoothstep(0.8f, 1.3f, r)) + hotc;
    const float base = saturate(gP[2].z * 2.6f * scorch + 0.75f * hair * (1.0f - smoothstep(0.2f, 1.0f, t - gP[1].x)));      // 焦げとひび
    return FxMix(c * flat01, float3(0.004f, 0.003f, 0.004f), saturate(max(ink * 0.85f, base)) * flat01);
}
