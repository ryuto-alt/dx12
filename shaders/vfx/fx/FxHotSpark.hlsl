// FxHotSpark.hlsl - 火花と溶けた玉。途中で枝分かれし、床で弾み、光の筋を残す。位置は時刻だけで決まる（粒子の collision を使わない）。
//   自作。格子 [8,1] x 個数（玉は [1,1]）。火花は blend add、玉は alpha
//   p0 = 速さ 最小 m/秒, 最大 m/秒, 太さ m（筋の半分, 玉の半径）, 生まれる所の散り m
//   p1 = 寿命 最小 秒, 最大 秒, 出終わるまでの秒（続くときは 1 本の周期。寿命の最大 + 0.9 以上）, 0 = 1 回 / 1 = FxMolten の拍で続く
//   p2 = 重力 m/秒^2, 空気の抵抗 1/秒, 尾の長さ 秒, 床の高さ m（レイヤーの原点から。-99 = なし）
//   p3 = 向き xyz, 開き（度）
//   p4 = 1 家族の本数（1 = 枝分かれなし。5 本目からは、枝がもう一度裂けた分）, 枝分かれする時（寿命の割合）, 枝の開き（速さの割合）, 跳ね返り 0..1
//   p5 = 形（0 = 筋, 1 = 玉）, 拍への集まり 0..1, 開きの内側を空ける割合 0..1（王冠の縁から飛ぶ玉）, 遅く出る粒の割合
//   colorA = 主な色, colorB = 冷えた色, colorC = 生まれたときの芯
#include "FxMolten.hlsli"

float3 Ball(uint id, uint salt)
{
    const float z = FxRand(id, salt) * 2.0f - 1.0f, a = FxRand(id, salt + 1u) * FX_TAU, r = sqrt(saturate(1.0f - z * z));
    return float3(r * cos(a), z, r * sin(a));
}
struct Fly { float3 p, v; float life; };
// 放物線。床に当たるたびに弱く跳ねる（3 回まで）。横は空気の抵抗で遅くなる
float3 Path(Fly f, float t, float fl)
{
    const float g = max(gP[2].x, 0.01f), k = max(gP[2].y, 0.01f); float3 p = f.p, v = f.v; float t0 = 0.0f;
    [loop] for (uint n = 0u; n < 4u; ++n)
    {
        const float hit = n < 3u ? (v.y + sqrt(max(v.y * v.y + 2.0f * g * max(p.y - fl, 0.0f), 0.0f))) / g : 1e6f, dt = min(t - t0, hit);
        const float e = (exp(-k * t0) - exp(-k * (t0 + dt))) / k;
        p.xz += v.xz * e;
        if (t - t0 <= hit) { p.y += v.y * dt - 0.5f * g * dt * dt; break; }
        p.y = fl; t0 += dt; v.y = (g * dt - v.y) * gP[4].w; v.xz *= 0.62f;
        if (v.y < 0.25f) { v.y = 0.0f; p.xz += v.xz * 0.4f * (exp(-k * t0) - exp(-k * t)) / k; break; }   // 弾み切って床を滑る
    }
    p.y = max(p.y, fl);
    return p;
}
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint F = max(uint(gP[4].x), 1u), slot = i.iid / F, m = i.iid % F;
    float T = gTime.x, born = gP[1].z * FxRand(slot, 1u) * FxRand(slot, 2u); uint fam = slot; float pw = 1.0f;
    if (gP[1].w > 0.5f)
    {
        const float P = max(gP[1].z, 0.1f), s = T / P - FxRand(slot, 1u), c = floor(s); if (s < 0.0f) return FxCull();
        fam = slot + 4099u * uint(c); born = T - (s - c) * P;
        if (FxRand(fam, 3u) < gP[5].y) { const int k = MoLast(born) + 1; const float e = FxRand(fam, 4u); born = MoHit(k) + 0.10f * e * e; pw = MoPow(k); }   // 次の塊が落ちたときに飛ぶ
    }
    float age = T - born; if (age < 0.0f) return FxCull();
    const float fl = gP[2].w < -90.0f ? -1e6f : FxToWorld(0.0f).y + gP[2].w * gLook.w;
    // 家族の親
    const float3 ax = normalize(gP[3].xyz + 1e-5f), up = abs(ax.y) > 0.9f ? float3(1, 0, 0) : float3(0, 1, 0), sx = normalize(cross(up, ax)), sy = cross(ax, sx);
    const float r = FxRand(fam, 6u), th = radians(gP[3].w) * lerp(sqrt(r), 1.0f, gP[5].z * (0.75f + 0.25f * r)), ph = FxRand(fam, 7u) * FX_TAU, q = FxRand(fam, 8u);
    const float3 dir = ax * cos(th) + (sx * cos(ph) + sy * sin(ph)) * sin(th);
    Fly f; f.p = FxToWorld((sx * cos(ph) + sy * sin(ph)) * (gP[0].w * (0.4f + 0.6f * FxRand(fam, 9u))));
    f.v = FxDirToWorld(dir) * (lerp(gP[0].x, gP[0].y, q * q) * pw);
    f.life = lerp(gP[1].x, gP[1].y, FxRand(fam, 10u));                         // 大きい粒ほど長く燃える（下の big も同じ乱数）
    const float split = f.life * gP[4].y * lerp(0.7f, 1.3f, FxRand(fam, 11u)); const bool forks = F > 1u && FxRand(fam, 12u) < 0.62f;
    uint id = fam * F + m; float hot = 0.0f;
    if (m > 0u)
    {
        if (!forks || age < split) return FxCull();
        Fly c; c.p = Path(f, split, fl);                                       // 親が裂けた所から、親の勢いの残りと散る勢いで飛ぶ
        const float3 v = (c.p - Path(f, max(split - 0.004f, 0.0f), fl)) / 0.004f;
        c.v = v * lerp(0.35f, 0.80f, FxRand(id, 21u)) + Ball(id, 22u) * (max(length(v), 1.2f) * gP[4].z * lerp(0.5f, 1.2f, FxRand(id, 24u)));
        c.life = (f.life - split) * lerp(0.35f, 1.0f, FxRand(id, 25u)); age -= split;
        if (m > 3u)                                                            // 二度目の破裂
        {
            const float s2 = c.life * 0.55f; if (FxRand(fam, 26u) < 0.45f || age < s2) return FxCull();
            Fly e; e.p = Path(c, s2, fl); e.v = (e.p - Path(c, max(s2 - 0.004f, 0.0f), fl)) / 0.004f; e.v += Ball(id, 27u) * (max(length(e.v), 1.0f) * gP[4].z * 1.2f); e.life = c.life * 0.45f * lerp(0.4f, 1.0f, FxRand(id, 28u)); age -= s2; c = e;
        }
        f = c; hot = 0.5f;
    }
    else if (forks) f.life = split;                                            // 裂けた親はそこで終わる
    const float x = age / f.life; if (x >= 1.0f) return FxCull();
    const float big = m == 0u && F > 1u ? FxRand(fam, 10u) : FxRand(id, 13u), w0 = gP[0].z * gLook.w * (0.45f + 1.5f * big * big * big) * (m > 0u ? 0.72f : 1.0f);
    const float tail = min(gP[2].z * (0.5f + FxRand(id, 14u)), age);
    FxV2P o = (FxV2P)0;
    if (gP[5].x > 0.5f)
    {
        const float3 A = Path(f, age, fl + w0 * 0.5f), B = Path(f, max(age - tail, 0.0f), fl + w0 * 0.5f), d = A - B; const float L = length(d);
        const float3 tg = L > 1e-4f ? d / L : gCamUp.xyz, side = FxRibbonSide(A, tg); const float w = w0 * (1.0f - 0.35f * smoothstep(0.5f, 1.0f, x)) * smoothstep(0.0f, 0.03f, age) * smoothstep(1.0f, 0.93f, x), h = 0.5f * L + w * 1.25f;
        o.wpos = (A + B) * 0.5f + tg * ((uv.x * 2.0f - 1.0f) * h) + side * ((uv.y * 2.0f - 1.0f) * w * 1.25f);
        o.a = float4((uv.x * 2.0f - 1.0f) * h / max(w, 1e-5f), (uv.y * 2.0f - 1.0f) * 1.25f, 0.5f * L / max(w, 1e-5f), 0.0f);
    }
    else
    {
        const float t1 = age - tail * (1.0f - uv.x), dt = max(tail * 0.02f, 5e-4f);
        const float3 A = Path(f, max(t1, 0.0f), fl), d = Path(f, max(t1, 0.0f) + dt, fl) - Path(f, max(t1 - dt, 0.0f), fl);
        const float3 side = FxRibbonSide(A, d * rsqrt(max(dot(d, d), 1e-12f)));
        const float taper = (0.20f + 0.80f * pow(uv.x, 1.5f)) * (1.0f - 0.55f * x);   // 頭が太く、尾は針のように細い
        const float len = length(Path(f, age, fl) - Path(f, max(age - tail, 0.0f), fl));      // 短い筋は細くする（太いままだと、床で止まりかけた火花が三角の紙吹雪に見える）
        const float2 thn = FxThin(min(w0, 0.09f * len) * taper, dot(A - gCamPos.xyz, gCamFwd.xyz));
        o.wpos = A + side * ((uv.y * 2.0f - 1.0f) * thn.x * 2.6f);
        o.a = float4(uv.x, (uv.y * 2.0f - 1.0f) * 2.6f, thn.y, 0.0f);
    }
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj); o.uv = uv; o.iid = id;
    o.viewZ = dot(o.wpos - gCamPos.xyz, gCamFwd.xyz);
    o.b = float4(x, hot, age, FxRand(id, 15u));
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float x = i.b.x, soft = FxSoft(i);
    if (gP[5].x > 0.5f)                                                        // 溶けた玉: 冷えると黒い膜が張り、割れ目だけが赤い
    {
        const float d = length(float2(max(abs(i.a.x) - i.a.z, 0.0f), i.a.y)), a = saturate((1.0f - d) / max(fwidth(d), 1e-4f) + 0.5f);
        if (a <= 0.0f) discard;
        const float nz = sqrt(saturate(1.0f - d * d)), n = FxFbm2Px(float2(i.a.x, i.a.y) * 1.3f + i.b.w * 40.0f, 3);
        const float heat = 1.12f - 1.15f * x * (0.7f + 0.6f * i.b.w) + 0.25f * (nz - 0.7f) - 1.3f * saturate(n - 0.42f) * smoothstep(0.1f, 0.6f, x);
        const float3 nw = normalize(gCamRight.xyz * (i.a.y * 0.6f) + gCamUp.xyz * 0.5f - gCamFwd.xyz * nz);
        return FxMix(MoGlow(heat, 0.42f) * a * soft, FxLit(0.05f, nw), a * soft);
    }
    const float c = FxBell(i.a.y), along = i.a.x, end = smoothstep(1.0f, 0.93f, along) + 0.0f;
    const float fade = smoothstep(1.0f, 0.70f, x), tw = 0.75f + 0.25f * sin(i.b.z * (60.0f + 50.0f * i.b.w) + i.b.w * 40.0f);
    const float3 col = lerp(gColA.rgb, gColB.rgb, smoothstep(0.25f, 0.95f, x + 0.45f * (1.0f - along))) + gColC.rgb * (exp(-x * 6.0f) * along * along);
    return FxAdd(col * (c * i.a.z * along * end * fade * tw * soft));
}
