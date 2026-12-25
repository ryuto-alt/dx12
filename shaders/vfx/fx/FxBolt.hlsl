// FxBolt.hlsl - 2 点の間を走る稲妻。0 = 幹, 1 = 幹に沿う淡い光, 2.. = 枝（後ろの半分は枝の枝）。混ぜは add。
//   参考: GLSL Studies (c) Gokay Aydogan, MIT  https://github.com/gokayfem/glsl-studies  vfx_palette/lib/09（channel と strand の考え方。光線との距離の計算はやめ、帯の頂点で折れ線を作る）
//   格子: 96 x 2 x (2 + 枝の本数)。
//   p0 = 始点 xyz（ローカル m）, 芯の半径 m   p1 = 終点 xyz, 折れの大きさ m
//   p2 = 先端が届くまでの秒, 形が変わる間隔 秒, 残り火の秒, 弓なりの高さ m   p3 = 枝の長さ（幹に対する割合）, 光の幅 m, 0, 0
//   colorA = 外側の色, colorB = 広い光, colorC = 芯
#include "FxCommon.hlsli"

float3 Kink(float x, uint seed)   // 折れ線のノイズ（-0.5..0.5）
{
    const float i = floor(x), f = x - i; const uint a = uint(int(i) + 64), s = seed * 31u;
    return lerp(float3(FxRand(a, s + 1u), FxRand(a, s + 2u), FxRand(a, s + 3u)), float3(FxRand(a + 1u, s + 1u), FxRand(a + 1u, s + 2u), FxRand(a + 1u, s + 3u)), f) - 0.5f;
}
uint Tick() { return uint(gTime.x / max(gP[2].y, 0.01f)); }

float3 Trunk(float s)
{
    const uint k = Tick();
    const float3 A = gP[0].xyz, B = gP[1].xyz;
    const float env = pow(saturate(4.0f * s * (1.0f - s)), 0.45f), amp = gP[1].w;
    float3 p = lerp(A, B, s); p.y += gP[2].w * 4.0f * s * (1.0f - s);
    p += Kink(s * 5.0f, 7u + k / 3u) * 2.2f * amp * env;                                     // 大きな曲がりは 3 回に 1 回だけ変わる
    p += (Kink(s * 14.0f, 101u + k) * 1.05f + Kink(s * 37.0f, 211u + k) * 0.42f) * amp * env;
    return p;
}
float BranchS0(uint id, uint firstSub) { return 0.08f + 0.78f * (float(id - 2u) + 0.15f + 0.7f * FxRand(id, 20u + Tick())) / float(max(firstSub - 2u, 1u)); }   // 出る所を幹に沿って散らす
float3 BranchDir(uint id, float s0)
{
    const float3 A = gP[0].xyz, B = gP[1].xyz; const uint k = Tick();
    const float L = length(B - A);
    const float3 d = (B - A) / max(L, 1e-4f);
    const float3 r = float3(FxRand(id, 21u + k), FxRand(id, 22u + k), FxRand(id, 23u + k)) * 2.0f - 1.0f;
    float3 side = r - d * dot(r, d); side = side * rsqrt(max(dot(side, side), 1e-5f));
    return (d * 1.55f + side * 0.80f) * L * gP[3].x * (0.35f + 0.9f * FxRand(id, 24u + k)) * (1.0f - 0.5f * s0);
}
float3 Branch1(uint id, float s, uint firstSub)
{
    const float s0 = BranchS0(id, firstSub);
    const float3 D = BranchDir(id, s0);
    return Trunk(s0) + D * s + (Kink(s * 6.0f, 301u + id) * 0.9f + Kink(s * 17.0f, 401u + id) * 0.4f) * length(D) * 0.17f * saturate(s * 6.0f);
}
float3 Path(uint id, float s, uint firstSub)
{
    if (id == 0u) return Trunk(s);
    if (id == 1u)   // 広い光: 幹の大きな曲がりだけを丸めて追う（折れたまま太くすると、重なって角が見える）
    {
        float3 g = lerp(gP[0].xyz, gP[1].xyz, s); g.y += gP[2].w * 4.0f * s * (1.0f - s);
        const float env = pow(saturate(4.0f * s * (1.0f - s)), 0.45f); float3 k = 0.0f;
        [unroll] for (int j = -2; j <= 2; ++j) k += Kink(max(s * 5.0f + float(j) * 0.4f, 0.0f), 7u + Tick() / 3u) * (j == 0 ? 0.3f : (abs(j) == 1 ? 0.22f : 0.13f));
        return g + k * 2.2f * gP[1].w * env;
    }
    if (id < firstSub) return Branch1(id, s, firstSub);
    const uint par = 2u + (id - firstSub) % max(firstSub - 2u, 1u);
    const float s0 = 0.25f + 0.5f * FxRand(id, 27u + Tick());
    const float3 D = BranchDir(id, 0.5f) * 0.45f;
    return Branch1(par, s0, firstSub) + D * s + Kink(s * 7.0f, 501u + id) * length(D) * 0.24f * saturate(s * 7.0f);
}

float3 Arc(float s) { float3 g = lerp(gP[0].xyz, gP[1].xyz, s); g.y += gP[2].w * 4.0f * s * (1.0f - s); return g; }

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    const uint firstSub = 2u + (gGrid.z > 2u ? (gGrid.z - 2u + 1u) / 2u : 0u);
    const float s = uv.x, e = uv.x > 0.5f ? -0.004f : 0.004f, x = uv.y * 2.0f - 1.0f;
    const float3 c = FxToWorld(Path(i.iid, s, firstSub)), n = FxToWorld(Path(i.iid, s + e, firstSub));
    const float t = gTime.x;
    float w = gP[0].w * gLook.w, ts = s, dim = 1.0f, spread = 4.0f;
    if (i.iid >= 2u)
    {
        const bool sub = i.iid >= firstSub;
        w *= (sub ? 0.28f : 0.46f) * (1.0f - 0.85f * s); spread = 11.0f;                    // 根元は太く、先は糸。周りの光のぶん帯を広く取る
        const float s0 = BranchS0(sub ? 2u + (i.iid - firstSub) % max(firstSub - 2u, 1u) : i.iid, firstSub);
        ts = s0 + s * 0.25f;
    }
    const float px = FxPxWorld(dot(c - gCamPos.xyz, gCamFwd.xyz));
    float half_;
    if (i.iid == 1u) half_ = gP[3].y * 0.75f * gLook.w;
    else { half_ = max(w, px) * spread; dim = min(1.0f, w / px); }
    FxV2P o = (FxV2P)0;
    // 広い光の横の向きは、折れを含まない弧から取る（折れごとに向きが変わると、帯が重なって角が見える）
    const float3 along = i.iid == 1u ? FxToWorld(Arc(s + e)) - FxToWorld(Arc(s)) : n - c;
    o.wpos = c + FxRibbonSide(c, along * sign(e)) * (x * half_);
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj);
    o.viewZ = dot(o.wpos - gCamPos.xyz, gCamFwd.xyz);
    o.uv = float2(s, x); o.iid = i.iid;
    // 明るさ: 届いた瞬間が山。形が変わるたびに小さく打ち直し、最後は残り火
    const float per = max(gP[2].y, 0.01f), ph = frac(t / per);
    const float strike = 0.55f + 0.45f * FxRand(Tick(), 41u) + 0.7f * exp(-ph * 4.0f);
    const float head = 1.0f - smoothstep(0.0f, 0.06f, ts - t / max(gP[2].x, 1e-3f));
    const float peak = 1.0f + 1.6f * exp(-pow((t - gP[2].x) / 0.05f, 2.0f));
    const float die = 1.0f - smoothstep(gTime.z - gP[2].z, gTime.z, t);
    o.a = float4(strike * head * peak * die, dim, i.iid >= firstSub ? 0.55f : (i.iid >= 2u ? 0.95f : 1.0f), spread);
    const float3 vd = gCamPos.w > 0.5f ? gCamFwd.xyz : normalize(c - gCamPos.xyz);          // 筒先を覗く向きでは広い光が重なるので弱める
    if (i.iid == 1u) o.a.x *= smoothstep(0.15f, 0.75f, length(cross(vd, normalize(along))));
    return o;
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float s = i.uv.x, x = i.uv.y, win = saturate(1.0f - x * x);
    float3 c;
    if (i.iid == 1u)
        c = (gColB.rgb * exp(-abs(x) * 5.0f) * 0.34f + gColA.rgb * exp(-abs(x) * 16.0f) * 0.30f) * win * win * smoothstep(0.0f, 0.12f, s) * (1.0f - smoothstep(0.88f, 1.0f, s));
    else
    {
        const bool br = i.iid >= 2u;
        const float y = x * i.a.w, taper = br ? pow(saturate(1.0f - s), 1.25f) : 1.0f;
        if (br) c = (lerp(gColC.rgb, gColA.rgb, saturate(0.35f + 0.6f * s)) * FxBell(y * 0.95f) * 2.6f + gColA.rgb * (FxBell(y * 0.45f) * 0.8f + 0.42f * exp(-abs(y) * 0.45f) * win)) * taper * i.a.z * lerp(i.a.y, 1.0f, 0.25f);
        else c = (gColC.rgb * FxBell(y * 0.95f) * 3.4f + gColA.rgb * (FxBell(y * 0.55f) * 0.9f + 0.16f * win * win)) * taper * i.a.z * i.a.y;
    }
    return FxAdd(c * i.a.x * FxSoft(i));
}
