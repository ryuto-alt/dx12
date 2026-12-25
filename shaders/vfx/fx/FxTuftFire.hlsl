// FxTuftFire.hlsl - 焚き火と松明の炎。流体計算の炎の壁（fire_wall.uvol、版 2）から一握りを切り出し、中心へ寄せて先細りの束にし、風でなびかせる。
//   自作。格子 [1,1], blend alpha, resolution half, duration 0。原点が炎の根元。煙は FxBillow に任せる
//   p0 = x 根元の半径 m, y 高さ m, z 先の太さ（根元に対する割合）, w 立体を縮める割合（大きいほど炎の舌が細かく、動きがゆっくり）
//   p1 = x いつも吹く風で先が +X へずれる量 m, y 風のむらで揺れる量 m, z むらの速さ（1/秒）, w 立体の中の切り出す場所 x（-1.2..1.2）
//   p2 = x 光り始める温度, y 白くなる温度, z 光の強さ, w 一番明るい所の明るさ
//   p3 = x 濃さ（1/m）, y 縁を裂く強さ, z 縁の締まり, w 根元の青さ
//   p4 = x 縦の縮め（p0.w に掛ける。1 より小さいと、舌が縦に伸びて速く昇る）, y 奥行きの縮め（p0.w に掛ける）, z 裂く模様の細かさ（1 m あたりの周回数）
//   colA.rgb = 炎の色の掛け算
#include "FxFireDetail.hlsli"

static float3 gOfs;
float VlDensity(float3 p) { return FxVolumeNear(p); }
// 風のむら。下から上へ伝わるので、先ほど遅れてしなる
float2 Bend(float h)
{
    const float t = gTime.w * gP[1].z - 1.5f * h + 40.0f * gLook.z, k = h * sqrt(h);
    const float g = sin(t) * 0.55f + sin(t * 1.73f + 1.1f) * 0.32f + sin(t * 3.91f + 0.6f) * 0.16f * h;
    const float s = sin(t * 0.83f + 2.0f) * 0.55f + sin(t * 2.17f) * 0.30f + sin(t * 4.3f + 0.9f) * 0.15f * h;
    return k * float2(gP[1].x * (1.0f + 0.35f * g) + gP[1].y * g, gP[1].y * s);
}
void RvBounds(out float3 lo, out float3 hi)
{
    const float R = gP[0].x * 1.35f, w = 1.05f * gP[1].y;
    lo = float3(-R - w + min(gP[1].x, 0.0f), 0.0f, -R - w); hi = float3(R + w + 1.4f * max(gP[1].x, 0.0f), gP[0].y * 1.22f, R + w);
}
float    RvSkip(float3 p) { return 0.0f; }
RvSample RvField(float3 p, float3 rd) { return (RvSample)0; }
FxV2P    VSMain(FxVIn i) { return RvBoxVS(i); }

struct Tuft { float dens; float heat; float raw; float blue; float soot; };
Tuft Read(float3 p, float dist)
{
    Tuft g = (Tuft)0;
    const float h = p.y / gP[0].y;
    const float2 c = p.xz - Bend(saturate(h * 0.95f));
    const float R = gP[0].x * lerp(1.0f, gP[0].z, smoothstep(0.02f, 1.0f, h)), S = gP[0].w;
    const float2 q = c / R; const float rr = length(q);
    if (rr > 1.45f) return g;
    const float3 k = float3(S, S * gP[4].x, S * gP[4].y);
    const float2 v = FxVolume(float3(q.x * gP[0].x * k.x + gP[1].w, p.y * k.y, q.y * gP[0].x * k.z), gTime.x);
    g.raw = v.x;
    if (v.x < 0.004f) return g;
    // 縁を裂く模様。立体の流れを、縮めた分だけ直して乗せる
    const float3 sq = float3(1.0f, 0.36f, 1.0f), vel = FxVolumeVel() / k * sq;
    const float  cc = gTime.x / kFdPeriod, c2 = cc + 0.5f;
    const float2 ph = float2(frac(cc), frac(c2)), kk = float2(floor(cc), floor(c2)), w = 1.0f - abs(2.0f * ph - 1.0f);
    const float3 pn = float3(c.x, p.y, c.y) * sq;
    const float4 a = FdFlow(pn, gP[4].z, vel, ph, kk, w, gOfs);
    float4 b = 0.5f; const float near = 1.0f - smoothstep(2.0f, 3.6f, dist);
    [branch] if (near > 0.01f) b = lerp(0.5f, FdFlow(pn, gP[4].z * 2.7f, vel, ph, kk, w, gOfs.zxy), near);
    const float n = 1.15f * (a.g - 0.5f) + 0.75f * (a.a - 0.5f) + 0.65f * (b.a - 0.5f) + 0.35f * (b.g - 0.5f);
    float s = v.x + gP[3].y * n * smoothstep(0.0f, 0.18f, v.x);
    s -= 0.55f * smoothstep(0.50f, 1.08f, rr + 0.35f * n) + 0.75f * smoothstep(0.50f, 1.12f, h + 0.45f * n + 0.18f * rr);
    s -= 0.10f * (1.0f - smoothstep(0.0f, 0.06f, h));
    s -= 1.2f * smoothstep(0.78f, 1.02f, rr) * (1.0f - smoothstep(0.10f, 0.35f, h));   // 根元の外に、離れた火の切れ端を残さない
    g.dens = smoothstep(0.03f, 0.03f + gP[3].z, s);
    const float T = v.y * lerp(1.0f, 1.0f / max(smoothstep(0.0f, 0.30f, v.x), 0.6f), 0.6f);
    const float he = (T - gP[2].x) / max(gP[2].y - gP[2].x, 1e-3f) + 0.26f * smoothstep(0.05f, 0.30f, s) * (1.0f - 0.7f * h);
    g.heat = he + 0.42f * n - 0.20f * smoothstep(0.55f, 1.05f, h);
    g.soot = 0.55f * smoothstep(0.60f, 0.86f, 0.6f * a.b + 0.4f * b.b) * smoothstep(0.15f, 0.5f, h);
    g.blue = gP[3].w * (1.0f - smoothstep(0.02f, 0.16f + 0.12f * n, h)) * smoothstep(0.05f, 0.3f, v.x);
    return g;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const bool   ortho = gCamPos.w > 0.5f;
    const float3 ro = ortho ? i.wpos : gCamPos.xyz, rd = ortho ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz);
    const float3 lro = FxToLocal(ro), lrd = FxDirToLocal(rd);
    float3 lo, hi; RvBounds(lo, hi);
    const float3 sgn = float3(lrd.x < 0.0f ? -1.0f : 1.0f, lrd.y < 0.0f ? -1.0f : 1.0f, lrd.z < 0.0f ? -1.0f : 1.0f);
    const float3 inv = sgn / max(abs(lrd), 1e-6f), a = (lo - lro) * inv, b = (hi - lro) * inv, tn = min(a, b), tf = max(a, b);
    float t = max(max(tn.x, max(tn.y, tn.z)), ortho ? 0.0f : 0.02f);
    const float zScene = FxSceneZ(i.pos.xy) - (ortho ? i.viewZ : 0.0f);
    const float t1 = min(min(tf.x, min(tf.y, tf.z)), zScene / max(dot(rd, gCamFwd.xyz), 1e-3f));
    if (t >= t1) return 0.0f;
    gOfs = RvSeedOfs();
    const float scale = max(gLook.w, 1e-4f), invScale = 1.0f / scale;
    gRvPix = FxPxWorld(t * dot(rd, gCamFwd.xyz)) * invScale;
    const uint  kSteps = FxSteps(56u);
    const float fine = FxStride(gP[0].x * lerp(0.050f, 0.11f, smoothstep(1.5f, 6.0f, t))) * scale, sig = gP[3].x * invScale;
    float  T = 1.0f, last = t, d0 = 0.0f; float3 emit = 0.0f, e0 = 0.0f;
    t += 0.7f * fine;
    [loop] for (uint k = 0u; k < kSteps; ++k)
    {
        if (t >= t1 || T < 0.03f) break;
        const float rest = (t1 - t) / float(kSteps - k) * 0.6f;
        const Tuft g = Read(lro + lrd * t, t);
        float3 e1 = 0.0f; const float d1 = g.dens * (1.0f + g.soot);
        if (g.dens > 0.002f) e1 = gColA.rgb * gP[2].z * (FdColor(FdThin(g.heat, g.dens), gP[2].w) * ((1.0f - g.soot) * (1.0f - 0.85f * g.blue)) + float3(0.07f, 0.24f, 0.62f) * (0.40f * g.blue));
        const float al = 1.0f - exp(-0.5f * (d1 + d0) * sig * (t - last));
        emit += (T * al) * FdThrough(T) * lerp(e0, e1, d1 / max(d1 + d0, 1e-5f));
        T *= 1.0f - al;
        last = t; e0 = e1; d0 = d1;
        t += max(fine * (g.raw < 0.004f ? 1.8f : 1.0f), rest);
    }
    const float A = saturate(1.0f - T);
    return FxMix(emit, float3(0.020f, 0.017f, 0.015f), A * 0.75f);   // 炎はうすく後ろが透ける
}
