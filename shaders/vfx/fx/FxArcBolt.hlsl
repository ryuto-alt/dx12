// FxArcBolt.hlsl - 本物の時間で光る稲妻。暗い先駆けが枝を伸ばす → 届いたコマだけ、枝まで全部が最大に光る → 枝は消えて主の 1 本だけが残る → 同じ道を打ち直す（太い枝だけが、弱く付いてくる）→ 細くなり、赤みを帯びて粒に切れる。混ぜは add
//   自作。芯は 1〜3 画素の細い線を、けた違いに明るくする。太さはにじみ（ブルーム）に任せる。格子 240 x 2 x (2 + 枝の本数)。0 = 主, 1 = 空気の光, 2.. = 枝
//   p0 = 始点 xyz（ローカル m）, 主の芯の半径 m   p1 = 終点 xyz, 折れの大きさ m
//   p2 = 先駆けが届く秒, 打ち直しの時刻 3 つ（秒。0 = なし）
//   p3 = 枝の長さ（始点から終点までに対する割合）, 空気の光の幅 m, 弓なりの高さ m, 枝が下へ引かれる割合 0..1
//   p4 = 太い枝の本数, 最後の打ち直しから消えるまでの秒, 打ち直しの明るさ 0..1, 形の種
//   colorA = 空気の光, colorB = 枝と先駆けの色, colorC = 主の芯
#include "FxMagic.hlsli"
uint  Sd(uint s) { return s + uint(gP[4].w) * 977u; }
float3 R3(uint a, uint s) { return float3(FxRand(a, Sd(s) + 1u), FxRand(a, Sd(s) + 2u), FxRand(a, Sd(s) + 3u)) - 0.5f; }
float3 Kk(float x, uint s)   // 長さのそろわない折れ線（-0.5..0.5）
{
    x += 0.40f * sin(x * 2.7f + float(s)); const float i = floor(x); const uint a = uint(int(i) + 64);
    return lerp(R3(a, s * 31u), R3(a + 1u, s * 31u), x - i);
}
// 折れは大小 5 段。細かい段ほど小さい（長さの 0.85 乗）。len = 線の長さ m, base = 一番大きい折れの波の数
float3 Zig(float s, uint sd, float amp, float n, uint oct)
{
    float3 z = 0.0f; float f = n, a = amp;
    [unroll] for (uint k = 0u; k < 5u; ++k) { if (k < oct) z += Kk(s * f + float(k) * 3.7f, sd + k * 13u) * a; f *= 2.35f; a *= 0.46f; }
    return z;
}
float LastRe(out float since)   // 最後に光った時刻からの秒と、その強さ
{
    const float t = gTime.x; since = t - gP[2].x; float p = 1.0f;
    [unroll] for (uint k = 0u; k < 3u; ++k) { const float r = k == 0u ? gP[2].y : k == 1u ? gP[2].z : gP[2].w; if (r > 0.0f && t >= r) { since = t - r; p = gP[4].z; } }
    return p;
}
float3 Trunk(float s)
{
    float3 p = lerp(gP[0].xyz, gP[1].xyz, s); p.y += gP[3].z * 4.0f * s * (1.0f - s);
    const float env = saturate(s * 11.0f) * saturate((1.0f - s) * 11.0f), m = max(gTime.x - gP[2].x, 0.0f);
    return p + Zig(s, 7u, gP[1].w, 4.0f, 5u) * env + float3(0.25f, 0.35f, 0.12f) * m * m * (FxNoise2(float2(s * 6.0f, 3.0f)) - 0.3f) * env;   // 熱い空気に流されて、少しだけゆらぐ
}
float Len0() { return max(length(gP[1].xyz - gP[0].xyz), 1e-3f); }
struct Bough { uint par; float s0; float3 d; float len; uint gen; };
Bough Get(uint id)   // 枝 id（2..）。前から太い枝 n1 本, 次が枝の枝, 残りが髪の毛
{
    Bough b; const uint n1 = uint(gP[4].x), k = id - 2u; b.gen = k < n1 ? 0u : (k < n1 * 3u ? 1u : 2u);
    b.par = b.gen == 0u ? 0u : b.gen == 1u ? 2u + (k - n1) / 2u : 2u + n1 + (k - n1 * 3u) % (n1 * 2u);
    const float r = FxRand(id, Sd(20u)), q = FxRand(id, Sd(24u));
    b.s0 = b.gen == 0u ? 0.05f + 0.88f * (float(k) + r) / float(n1) : 0.12f + 0.72f * r;
    const float3 D = normalize(gP[1].xyz - gP[0].xyz), rv = R3(id, 21u) * 2.0f; float3 sd = rv - D * dot(rv, D); sd *= rsqrt(max(dot(sd, sd), 1e-5f));
    b.d = normalize(D * (b.gen == 0u ? 0.85f : 0.55f) + sd * (b.gen == 2u ? 1.4f : 1.0f) - float3(0, gP[3].w * 1.2f, 0));
    b.len = Len0() * gP[3].x * (b.gen == 0u ? 0.22f + 0.95f * q * q : b.gen == 1u ? 0.10f + 0.38f * q * q : 0.04f + 0.12f * q);
    return b;
}
float3 On(Bough b, uint id, float s, float3 root) { return root + b.d * (b.len * s) + Zig(s, 301u + id * 5u, b.len * 0.17f, 3.0f, b.gen == 0u ? 4u : b.gen == 1u ? 3u : 2u) * saturate(s * 8.0f); }
float3 Path(uint id, float s)
{
    if (id == 0u) return Trunk(s);
    const Bough b = Get(id); if (b.gen == 0u) return On(b, id, s, Trunk(b.s0));
    const Bough c = Get(b.par); if (b.gen == 1u) return On(b, id, s, On(c, b.par, b.s0, Trunk(c.s0)));
    const Bough d = Get(c.par); return On(b, id, s, On(c, b.par, b.s0, On(d, c.par, c.s0, Trunk(d.s0))));
}
float Root(uint id)   // 枝の付け根が、主の道のどこにあるか（先駆けが届く順）
{
    if (id < 2u) return 0.0f;
    const Bough b = Get(id); if (b.gen == 0u) return b.s0; const Bough c = Get(b.par); if (b.gen == 1u) return c.s0 + 0.10f; return Get(c.par).s0 + 0.16f;
}
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint id = i.iid; float s = uv.x; const float x = uv.y * 2.0f - 1.0f, m = gTime.x - gP[2].x; float since; const float rp = LastRe(since);
    const bool lead = m < 0.0f, br = id >= 2u; const uint n1 = uint(gP[4].x), gen = br ? (id - 2u < n1 ? 0u : id - 2u < n1 * 3u ? 1u : 2u) : 0u;
    // 明るさ（主の本撃 = 1）。枝は本撃の 1 コマだけ
    float E;
    if (lead)
    {
        if (id == 1u) return FxCull();
        const float go = saturate((gTime.x + 0.006f) / max(gP[2].x, 1e-3f)), rt = br ? Root(id) : 0.0f, sp = br ? 0.20f : 1.0f, end = saturate((go - rt) / sp); if (end <= 0.0f) return FxCull();
        s *= end; const float at = rt + s * sp;                                             // まだ届いていない分は、先端までに縮めて描く（途中で頂点を消すと、三角形が画面の外へ伸びる）
        E = (br ? (gen == 0u ? 0.010f : 0.005f) : 0.014f) * (0.5f + 5.0f * exp(-(go - at) * 26.0f));                                                       // 先だけが明るい
    }
    else if (br) { E = (gen == 0u ? 0.42f : gen == 1u ? 0.20f : 0.09f) * (since < m && gen < 2u ? 0.45f * rp : 1.0f) * exp(-max((gen < 2u ? since : m) - 0.017f, 0.0f) * (since < m ? 70.0f : 130.0f)) * (1.0f - 0.65f * s); if (E < 0.0006f) return FxCull(); }
    else
    {
        const float cool = saturate((since - 0.02f) / max(gP[4].y, 1e-3f)); if (cool >= 1.0f) return FxCull();
        E = rp * (exp(-max(since - 0.017f, 0.0f) * 95.0f) + 0.10f * exp(-since * 9.0f) * (1.0f - cool) * (1.0f - cool));
    }
    if (id == 1u)                                                                         // 空気の光: 道に沿って並べた丸い光の和。帯で描くと、折れに合わせて縞になる
    {
        const float hg = gP[3].y * gLook.w * (0.45f + 0.55f * sqrt(saturate(E))), n = clamp(ceil(Len0() / max(hg * 0.07f, 1e-3f)), 48.0f, 240.0f), q = float(i.vid / 6u); if (q >= n || i.vid / 6u >= gGrid.x) return FxCull();
        const float2 lc = float2(uv.x * float(gGrid.x) - q, uv.y * float(gGrid.y)); const float sg = (q + 0.5f) / n; float3 g = FxToWorld(Trunk(sg)); if (dot(g - gCamPos.xyz, gCamFwd.xyz) < 0.05f) return FxCull();
        FxV2P o = MgEmit(g + FxBillboard(lc, hg, hg), float2(sg, 0), id); o.a = float4(E * Len0() / (n * 0.45f * hg), hg, since, 0); o.b = float4(0, lc * 2.0f - 1.0f, E * 2.0f); return o;
    }
    const float e = (br ? (gen == 0u ? 0.010f : 0.022f) : 0.0042f) * (s > 0.5f ? -1.0f : 1.0f);
    const float3 c = FxToWorld(Path(id, s)), n = FxToWorld(Path(id, s + e)), loc = normalize((n - c) * sign(e) + 1e-7f), vd = -MgToCam(c); const float vz = dot(c - gCamPos.xyz, gCamFwd.xyz);
    if (vz < 0.05f) return FxCull();
    float hw, k = 1.0f; float3 sdv;
    {
        const float r = gP[0].w * gLook.w * (br ? (gen == 0u ? 0.55f : 0.35f) * (1.0f - 0.7f * s) : (0.30f + 1.7f * pow(FxNoise2(float2(s * 7.0f, 4.0f)), 2.0f) + 0.45f * FxNoise2(float2(s * 31.0f, 9.0f))) * lerp(0.22f, 1.0f, saturate(E * 1.4f)));
        const float2 th = FxThin(r, vz); hw = th.x * 9.0f; k = max(th.y, 0.35f) * min(1.0f / max(length(cross(vd, loc)), 0.40f), 2.2f);                       // 視線に沿う所ほど、光る空気を長く見通すので明るい
        k *= smoothstep(0.0f, 0.012f, s + (br ? 0.012f : 0.0f)) * (br ? smoothstep(1.0f, 0.80f, s) : 1.0f); sdv = FxRibbonSide(c, loc);
    }
    FxV2P o = MgEmit(c + sdv * (x * hw), float2(s, x), id);
    o.a = float4(E * k, hw, since, saturate((since - 0.02f) / max(gP[4].y, 1e-3f))); o.b.x = lead ? 1.0f : 0.0f;
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float x = i.uv.y, s = i.uv.x;
    if (i.iid == 1u)                                                                      // 空気と、中を漂う塵が受けた光。逆 2 乗で薄れ、端は必ず 0
    {
        const float r = length(i.b.yz), win = saturate(1.0f - r), dust = 0.70f + 0.6f * FxNoise3(i.wpos * 0.55f, 0.0f).a; if (win <= 0.0f) discard;
        return FxAdd(gColA.rgb * (win * win * (dust / (1.0f + 49.0f * r * r) + 1.3f * exp(-r * 13.0f) * saturate(i.b.w)) * i.a.x * FxSoft(i)));
    }
    const float ax = abs(x) * 9.0f, g = FxBell(ax * 1.15f), sheath = exp(-ax * 0.62f) * saturate((1.0f - abs(x)) * 2.5f), cool = i.a.w; float3 c = i.iid >= 2u || i.b.x > 0.5f ? gColB.rgb : gColC.rgb; float k = 1.0f;
    if (i.iid == 0u && i.b.x < 0.5f)                                                      // 冷える: 白 → 桃 → 暗い赤。細かい粒に切れる
    {
        const float bead = smoothstep(0.25f, 0.75f, FxNoise2(float2(s * 130.0f, 7.0f)) * 0.6f + FxNoise2(float2(s * 41.0f, 2.0f)) * 0.4f);
        k = lerp(1.0f, 0.12f + 1.9f * bead * bead, smoothstep(0.10f, 0.55f, cool)); c *= lerp(1.0f, float3(1.15f, 0.42f, 0.30f), smoothstep(0.08f, 0.60f, cool));
    }
    const float3 blue = gColA.rgb * 3.2f * (1.0f - 0.8f * smoothstep(0.08f, 0.50f, i.iid == 0u ? cool : 0.0f));                                                 // 芯は白、縁は濃い青
    return FxAdd((c * g + blue * sheath) * (k * i.a.x * FxSoft(i)));
}
