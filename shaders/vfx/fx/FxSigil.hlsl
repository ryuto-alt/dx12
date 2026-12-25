// FxSigil.hlsl - 魔法陣と、宙に浮く文字。混ぜは add。
//   参考: GLSL Studies (c) Gokay Aydogan, MIT  https://github.com/gokayfem/glsl-studies  vfx_animated/lib/10（陣の構成）, vfx_palette/lib/04・10（文字の形）
//   p0 = 種類（0 = 大きな陣, 1 = 文字の輪, 2 = 浮く文字の列）, 面（0 = 地面 XZ, 1 = 立てる XY）, 半径 m, 回る速さ（度/秒）
//   種類 0・1: 格子 1 x 1。p1 = 描き終わる秒, 消え始める秒（0 = 消えない）, 消える秒, 線の太さの倍率
//   種類 2: 格子 1 x 1 x 個数。p1 は同じ。p2 = 横の半径 m, 縦（奥）の半径 m, 文字の半分の大きさ m, 上がる高さ m   p3 = 半径のばらつき m, 0, 0, 0
//   colorA = 主な線, colorB = 差し色の線（星・節）, colorC = 描く波の先頭
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid), q = uv * 2.0f - 1.0f;
    if (gP[0].x < 1.5f)
    {
        const float2 p = q * gP[0].z * 1.08f;
        FxV2P o = FxEmit(gP[0].y < 0.5f ? float3(p.x, 0.0f, p.y) : float3(p, 0.0f), gP[0].y < 0.5f ? float3(0, 1, 0) : float3(0, 0, 1), uv, i.iid);
        o.a = float4(q * 1.08f, 0, 0);
        return o;
    }
    // 浮く文字: 輪の上を回りながら、ゆっくり上下する。カメラを向く
    const float n = float(gGrid.z), k = float(i.iid), r0 = FxRand(i.iid, 1u), r1 = FxRand(i.iid, 2u), t = gTime.x;
    const float a = (k + 0.25f * r0) / n * FX_TAU + radians(gP[0].w) * t;
    const float2 e = float2(cos(a), sin(a)) * (gP[2].xy + gP[3].x * (r1 - 0.5f));
    float3 c = gP[0].y < 0.5f ? float3(e.x, 0.0f, e.y) : float3(e, 0.0f);
    c.y += gP[2].w * saturate(t / max(gP[1].x, 1e-3f)) * (0.35f + 0.65f * r0) + 0.05f * sin(t * 1.7f + r1 * FX_TAU);
    const float on = smoothstep(0.0f, 0.25f, t - gP[1].x * r1 * 0.8f);
    const float off = gP[1].y > 0.0f ? 1.0f - smoothstep(0.0f, max(gP[1].z, 1e-3f), t - gP[1].y - 0.2f * r0) : 1.0f;
    const float s = gP[2].z * gLook.w * (0.75f + 0.5f * r1) * (0.6f + 0.4f * on);
    FxV2P o = (FxV2P)0;
    const float3 w = FxToWorld(c);
    o.wpos = w + FxBillboard(uv, s, s);
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj);
    o.viewZ = dot(w - gCamPos.xyz, gCamFwd.xyz);
    o.uv = uv; o.iid = i.iid;
    o.a = float4(q.x, -q.y, on * off * (0.75f + 0.25f * sin(t * 3.0f + r0 * FX_TAU)), 0);
    return o;
}

float Seg(float2 p, float2 a, float2 b) { const float2 pa = p - a, ba = b - a; return length(pa - ba * saturate(dot(pa, ba) / max(dot(ba, ba), 1e-6f))); }
float Box(float2 p, float b) { const float2 q = abs(p) - b; return length(max(q, 0.0f)) + min(max(q.x, q.y), 0.0f); }
float Tri(float2 p, float r)
{
    const float k = 1.7320508f;
    p.x = abs(p.x) - r; p.y += r / k;
    if (p.x + k * p.y > 0.0f) p = float2(p.x - k * p.y, -k * p.x - p.y) * 0.5f;
    p.x -= clamp(p.x, -2.0f * r, 0.0f);
    return -length(p) * sign(p.y);
}
float Rune(float2 p, uint id)   // 文字の線までの距離（-0.5..0.5 に収まる）
{
    const float2 q = abs(p); const float2 h = float2(q.x, p.y);
    switch (id % 6u)
    {
    case 0u: return min(min(Seg(p, float2(-0.30f, 0.42f), float2(0.30f, 0.42f)), Seg(p, float2(-0.30f, -0.42f), float2(0.30f, -0.42f))),
                        min(abs(q.x - 0.24f + 0.12f * cos(clamp(p.y * 3.4f, -FX_PI, FX_PI))) + max(q.y - 0.44f, 0.0f), Seg(p, float2(-0.13f, 0), float2(0.13f, 0))));
    case 1u: return min(Seg(q, float2(0, 0.46f), float2(0.14f, 0.14f)), min(Seg(q, float2(0.14f, 0.14f), float2(0.46f, 0)), max(length(p) - 0.04f, 0.0f)));
    case 2u: return min(abs(length(p) - 0.29f), min(Seg(p, float2(-0.25f, -0.38f), float2(0.25f, 0.38f)), abs(length(p) - 0.10f)));
    case 3u: return min(min(Seg(h, float2(0.26f, 0.42f), float2(0.07f, 0)), Seg(h, float2(0.07f, 0), float2(0.26f, -0.42f))), Seg(p, float2(-0.26f, 0.42f), float2(0.26f, 0.42f)));
    case 4u: return min(Seg(q, float2(0, 0.45f), float2(0.30f, 0)), Seg(p, float2(0, -0.20f), float2(0, 0.20f)));
    default: return min(min(Seg(h, float2(0, 0.44f), float2(0.30f, -0.42f)), Seg(p, float2(-0.20f, -0.12f), float2(0.20f, -0.12f))), max(length(p - float2(0, 0.12f)) - 0.03f, 0.0f));
    }
}

static float gPx;    // 1 画素の大きさ（半径 1 の座標）
static float gWm;    // 線の太さの倍率
float Ln(float d, float w) { w *= gWm; const float b = max(w, gPx * 0.8f); return FxBell(d / b) * (w / b); }
float Gl(float d, float w, float halo) { return Ln(d, w) + 0.22f * exp(-abs(d) / halo); }
float2 Sector(float2 p, float n, float r0)   // n 個に並べた飾りのローカル座標（中心から外が +y）
{
    const float a = atan2(p.y, p.x + 1e-7f), w = FX_TAU / n, s = a - w * floor(a / w + 0.5f), r = length(p);
    return float2(sin(s) * r, cos(s) * r - r0);
}
float RuneBand(float2 p, float n, float r0, float size, uint salt)
{
    const float a = atan2(p.y, p.x + 1e-7f), w = FX_TAU / n, id = floor(a / w + 0.5f);
    const float2 g = Sector(p, n, r0) / size;
    if (max(abs(g.x), abs(g.y)) > 0.75f) return 0.0f;
    const uint k = uint(int(id + n * 2.0f)) % uint(n);
    const float d = Rune(g, k * 5u + salt) * size;
    return Ln(d, 0.0034f) * 1.15f + 0.22f * exp(-d * 90.0f) * smoothstep(0.75f, 0.5f, max(abs(g.x), abs(g.y)));
}

float2 GrandCircle(float2 p, float spin)   // x = 主な線, y = 差し色の線
{
    const float r = length(p);
    float g = 0.0f, c = 0.0f;
    // 中心の二重の輪と放射の目盛り
    g += Gl(r - 0.130f, 0.0032f, 0.010f) + Gl(r - 0.154f, 0.0040f, 0.012f) + Gl(r - 0.212f, 0.0036f, 0.011f);
    const float2 sp = Sector(FxRot(p, spin), 16.0f, 0.0f);
    g += Ln(sp.x, 0.0024f) * step(0.082f, r) * step(r, 0.130f) * 0.8f;
    // 八芒星（差し色）
    const float2 ps = FxRot(p, spin), pd = FxRot(ps, FX_PI * 0.25f);
    c += Gl(min(abs(Box(ps, 0.248f)), abs(Box(pd, 0.248f))), 0.0040f, 0.014f) * 1.25f + Ln(min(abs(Box(ps, 0.225f)), abs(Box(pd, 0.225f))), 0.0024f) * 0.6f;
    const float2 tip = Sector(ps, 8.0f, 0.351f);
    c += FxBell(length(tip) / 0.011f) * 1.2f;
    // 帯: 2 本の輪の間に大きな八角と、4 つの印
    g += Gl(r - 0.366f, 0.0040f, 0.012f) + Gl(r - 0.392f, 0.0026f, 0.008f) * 0.7f + Gl(r - 0.556f, 0.0040f, 0.012f) + Gl(r - 0.582f, 0.0048f, 0.017f) * 1.2f;
    const float2 pm = FxRot(p, -spin);
    const float2 md = Sector(pm, 4.0f, 0.474f); const float dm = length(md);
    const float out_ = smoothstep(0.074f, 0.082f, dm);
    g += Gl(min(abs(Box(pm, 0.408f)), abs(Box(FxRot(pm, FX_PI * 0.25f), 0.408f))), 0.0030f, 0.009f) * step(0.392f, r) * step(r, 0.556f) * out_ * 0.8f;
    c += (Gl(dm - 0.070f, 0.0036f, 0.012f) * 1.2f + Ln(dm - 0.047f, 0.0026f) * 0.8f + Ln(Box(FxRot(md, FX_PI * 0.25f), 0.034f), 0.0026f) * 0.9f + FxBell(dm / 0.010f)) * step(dm, 0.13f);
    const float2 dash = Sector(pm, 48.0f, 0.379f);
    g += FxBell(dash.x / 0.010f) * FxBell(dash.y / 0.0035f) * 0.8f * step(gPx, 0.02f);
    // 外へ向く 12 の三角と、文字の帯
    const float2 tr = Sector(FxRot(p, spin * 0.5f), 12.0f, 0.632f);
    g += Gl(abs(Tri(tr, 0.047f)), 0.0034f, 0.012f) * step(0.582f, r) * step(r, 0.70f);
    g += Gl(r - 0.712f, 0.0030f, 0.010f) * 0.8f + Gl(r - 0.842f, 0.0030f, 0.010f) * 0.8f;
    g += RuneBand(FxRot(p, -spin * 0.5f), 28.0f, 0.777f, 0.092f, 1u) * 1.1f;
    // 一番外の輪と、6 つの小さな円（六芒星入り）
    const float2 st = Sector(FxRot(p, spin * 0.33f), 6.0f, 0.905f); const float ds = length(st);
    const float free_ = smoothstep(0.076f, 0.084f, ds);
    g += Gl(r - 0.905f, 0.0042f, 0.013f) * free_ + Gl(r - 0.990f, 0.0030f, 0.010f) * 0.7f * free_;
    g += (Gl(ds - 0.074f, 0.0036f, 0.011f) + Ln(ds - 0.061f, 0.0024f) * 0.7f + Ln(min(abs(Tri(st, 0.042f)), abs(Tri(float2(st.x, -st.y), 0.042f))), 0.0026f) * 0.8f) * step(ds, 0.12f);
    return float2(g, c);
}
float2 RuneRing(float2 p, float spin)
{
    const float r = length(p);
    float g = Gl(r - 0.975f, 0.0060f, 0.020f) + Gl(r - 0.930f, 0.0034f, 0.012f) * 0.7f + Gl(r - 0.690f, 0.0046f, 0.016f) * 0.9f;
    g += RuneBand(FxRot(p, -spin), 16.0f, 0.810f, 0.185f, 3u) * 1.2f;
    const float2 tk = Sector(FxRot(p, spin), 48.0f, 0.952f);
    g += FxBell(tk.x / max(0.006f, gPx)) * FxBell(tk.y / 0.012f) * 0.6f;
    const float2 nd = Sector(FxRot(p, spin), 4.0f, 0.690f);
    const float c = Ln(abs(nd.x) + abs(nd.y) - 0.045f, 0.0060f) + FxBell(length(nd) / 0.016f);
    return float2(g, c);
}

// 床との境目: 視線に沿った深度の差では、低い角度のとき床の高さで切れて見える。奥の面が上を向いていれば、床からの高さで薄くする
float FxSoftFloor(FxV2P i, float dist)
{
    const float sz = FxSceneZ(i.pos.xy);
    const float3 P = gCamPos.xyz + (i.wpos - gCamPos.xyz) * (min(sz, 1e4f) / max(i.viewZ, 0.01f));
    const float3 N = cross(ddx(P), ddy(P));
    const float up = smoothstep(0.80f, 0.95f, abs(N.y) * rsqrt(max(dot(N, N), 1e-20f)));
    if (gCamPos.w > 0.5f || sz > 1e4f || P.y > gCamPos.y) return 1.0f;   // カメラより高い水平な面は、梁や手すりの下面。床ではない
    return lerp(1.0f, smoothstep(0.0f, dist, i.wpos.y - P.y), up);
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float2 p = i.a.xy;
    gPx = max(length(ddx(p)), length(ddy(p))); gWm = max(gP[1].w, 0.01f);
    const float t = gTime.x;
    if (gP[0].x > 1.5f)
    {
        const float2 g = p * 0.62f; const float d = Rune(g, i.iid * 5u + 1u), px = gPx * 0.62f;
        const float w = max(0.030f, px), win = saturate(1.0f - dot(p, p));
        return FxAdd((lerp(gColA.rgb, gColC.rgb, 0.35f) * FxBell(d / w) * (0.030f / w) * 1.7f + gColA.rgb * exp(-d * 9.0f) * win * 0.35f) * i.a.z * win * FxSoft(i) * FxSoftFloor(i, 0.28f));
    }
    const float r = length(p), spin = radians(gP[0].w) * t;
    const float2 s = gP[0].x < 0.5f ? GrandCircle(p, spin) : RuneRing(p, spin);
    // 描く: 中心から外へ波が走り、通った所に線が残る。波は少し乱れる
    const float x = saturate(t / max(gP[1].x, 1e-3f)), n = FxNoise2(p * 9.0f) - 0.5f;
    const float front = (1.0f - pow(1.0f - x, 1.7f)) * 1.22f, dr = front - r + n * 0.07f;
    float k = smoothstep(0.0f, 0.05f, dr);
    const float wave = FxBell(dr / 0.055f) * (1.0f - smoothstep(0.85f, 1.0f, x));
    // 定着したあとも、ゆっくり明るい波が外へ流れる
    const float idle = 0.80f + 0.55f * pow(0.5f + 0.5f * cos((r - t * 0.42f) * 9.0f), 8.0f);
    if (gP[1].y > 0.0f) { const float o = saturate((t - gP[1].y) / max(gP[1].z, 1e-3f)); k *= 1.0f - smoothstep(-0.12f, 0.12f, o * 1.3f - 0.12f - (1.0f - r) * 0.9f + n * 0.25f); }
    float3 c = (gColA.rgb * s.x + gColB.rgb * s.y) * k * idle;
    c += (gColC.rgb * (s.x + s.y) * 1.3f + gColA.rgb * 0.10f) * wave;
    c += gColA.rgb * exp(-r * r * 9.0f) * 0.10f * k * step(gP[0].x, 0.5f);
    return FxAdd(c * smoothstep(1.075f, 1.02f, r) * FxSoft(i));
}
