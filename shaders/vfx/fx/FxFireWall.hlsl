// FxFireWall.hlsl - 燃え続ける炎の壁。根元は青白く、舌に裂けて橙から赤へ、先は黒煙になる。
//   自作。素材は tools/vfx_bake/volume/firewall.py（.uvol 版 2、頭に周期が入っていて、時刻は読む側が回す）。
//   格子 [1,1], blend alpha, resolution half, duration 0（ずっと描く）, "light" を書く
//   p0 = x 煙の濃さの倍率（炎 = 1）, y 縁を割る強さ 0..1, z 縁を割る模様の細かさ（1 m あたりの周回数）, w 縁の締まり
//   p1 = x 光り始める温度, y 白くなる温度, z 光の強さ, w 一番明るい所の明るさ
//   p2 = x 根元の青白さ, y 火に照らされる強さ, z 上で消え始める高さ m, w 消え終わる高さ m
//   p3 = x 燃え上がる速さ（秒。置いてからの 1 回だけ）, y 走る向きの長さ（1 / 全長 m）, z 熱さの筋の強さ, w 煤の筋の強さ
//   colA.rgb = 炎の色の掛け算, colB.rgb = 煙の地の色（アルベド）
#define VL_SKY_GAIN 1.0f   // VlSky に夜の倍率を掛けていない
#include "FxFireDetail.hlsli"
#include "FxSmokeDetail.hlsli"

static float3 gOfs;
void     RvBounds(out float3 lo, out float3 hi) { FxVolumeBounds(lo, hi); }
float    RvSkip(float3 p) { return 0.0f; }
RvSample RvField(float3 p, float3 rd) { return (RvSample)0; }
FxV2P    VSMain(FxVIn i) { return RvBoxVS(i); }

struct Gas { SdDetail d; float dens; float heat; float raw; float n; float soot; float root; };

// 置いてからの 1 回だけ、-X の端から +X へ火が走る。0 = まだ, 1 = 燃えている
float Lit(float3 p, out float grow)
{
    const float u = gTime.w / max(gP[3].x, 0.01f);
    grow = 1.0f;
    if (u > 5.0f) return 1.0f;
    const float lead = u - 1.6f * saturate(0.5f + p.x * gP[3].y);
    grow = 0.12f + 0.88f * smoothstep(0.0f, 1.6f, lead);
    return smoothstep(-0.25f, 0.10f, lead);
}
Gas Read(float3 p, float dist)
{
    Gas g = (Gas)0;
    float grow; const float lit = Lit(p, grow);
    const float2 v = FxVolume(float3(p.x, p.y / grow, p.z), gTime.x);
    g.raw = v.x;
    if (v.x < 0.004f || lit <= 0.0f) return g;
    // 流れに乗る模様。縦に長く引き伸ばして舌の向きにそろえ、縁を割るのと、熱さの筋の両方に使う（読み込み 2 回）。近くは、縦長の粒（FxSmokeDetail）で舌の縁を細く裂く
    const float3 sq = float3(1.0f, 0.40f, 1.0f), vel = FxVolumeVel() * sq;
    const float  c = gTime.x / kFdPeriod, c2 = c + 0.5f;
    const float2 ph = float2(frac(c), frac(c2)), k = float2(floor(c), floor(c2)), w = 1.0f - abs(2.0f * ph - 1.0f);
    const float4 a = FdFlow(p * sq, gP[0].z, vel, ph, k, w, gOfs);
    g.d = SdRead(p * float3(1.0f, 0.34f, 1.0f) + gOfs, FxVolumeFlow(p, gTime.x) * float3(1.0f, 0.34f, 1.0f), 0.8f, dist, 1.0f);
    const float tongue = g.d.h - 0.5f;
    g.n = 1.1f * (a.g - 0.5f) + 0.9f * (a.a - 0.5f) + 0.9f * tongue;
    const float top = smoothstep(gP[2].z, gP[2].w, p.y), foot = 1.0f - smoothstep(0.0f, 0.05f, p.y);
    float s = v.x + gP[0].y * g.n * smoothstep(0.0f, 0.20f, v.x) * (1.0f - 0.5f * smoothstep(0.5f, 1.0f, v.x)) - 0.8f * top - 0.15f * foot - 1.3f * (1.0f - lit);
    s = SdCarve(s - 0.03f, g.d, 0.34f, 0.0f) + 0.03f;
    g.dens = smoothstep(0.03f, 0.03f + gP[0].w, s);
    // 縁では、濃さと一緒に温度も薄まって焼いてある。少し割り戻す
    const float T = v.y * lerp(1.0f, 1.0f / max(smoothstep(0.0f, 0.30f, v.x), 0.6f), 0.6f);
    const float h = (T - gP[1].x) / max(gP[1].y - gP[1].x, 1e-3f) + 0.30f * smoothstep(0.06f, 0.35f, v.x) * (1.0f - smoothstep(0.05f, 0.9f, p.y)), mid = smoothstep(-0.30f, 0.10f, h) * (1.0f - 0.6f * smoothstep(0.6f, 1.1f, h));
    g.heat = h + gP[3].z * mid * g.n;
    const float ridge = 0.6f * a.b + 0.4f * lerp(0.5f, g.d.h, g.d.amt);                                // 煤の細い筋（縦）
    g.soot = gP[3].w * mid * smoothstep(0.58f, 0.86f, ridge);
    g.root = 1.0f - smoothstep(0.02f, 0.13f + 0.16f * saturate(0.5f + g.n), p.y);
    return g;
}

static float gHereN;
float VlDensity(float3 p)
{
    const float v = FxVolumeNear(p);
    return v > 0.004f ? smoothstep(0.03f, 0.03f + gP[0].w, v + 0.6f * gP[0].y * gHereN * smoothstep(0.0f, 0.2f, v)) : 0.0f;
}

float4 PSMain(FxV2P i) : SV_Target
{
    const bool   ortho = gCamPos.w > 0.5f;
    const float3 ro = ortho ? i.wpos : gCamPos.xyz, rd = ortho ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz);
    const float3 lro = FxToLocal(ro), lrd = FxDirToLocal(rd);
    const float  invScale = 1.0f / max(gLook.w, 1e-4f);
    float3 lo, hi;
    FxVolumeBounds(lo, hi);
    const float3 sgn = float3(lrd.x < 0.0f ? -1.0f : 1.0f, lrd.y < 0.0f ? -1.0f : 1.0f, lrd.z < 0.0f ? -1.0f : 1.0f);
    const float3 inv = sgn / max(abs(lrd), 1e-6f), a = (lo - lro) * inv, b = (hi - lro) * inv, tn = min(a, b), tf = max(a, b);
    float t = max(max(tn.x, max(tn.y, tn.z)), ortho ? 0.0f : 0.02f);
    const float zScene = FxSceneZ(i.pos.xy) - (ortho ? i.viewZ : 0.0f);
    const float t1 = min(min(tf.x, min(tf.y, tf.z)), zScene / max(dot(rd, gCamFwd.xyz), 1e-3f));
    if (t >= t1) return 0.0f;

    gOfs = RvSeedOfs();
    gRvPix = FxPxWorld(t * dot(rd, gCamFwd.xyz)) * invScale;
    const uint   kSteps = FxSteps(100u);
    const float  fine = gQual.x * gLook.w * lerp(0.0245f, 0.054f, smoothstep(1.2f, 8.0f, t));   // 中身の中の 1 歩
    const float3 ldir = normalize(lrd);
    const float  cosKey = dot(ldir, VlKeyDir()), sig0 = VlSigma() * invScale;
    float  T = 1.0f, last = t, d0 = 0.0f;
    float3 emit = 0.0f, scat = 0.0f, e0 = 0.0f, s0 = 0.0f;
    t += fine * 0.7f;
    [loop] for (uint k = 0u; k < kSteps; ++k)
    {
        if (t >= t1 || T < 0.03f) break;
        const float  rest = (t1 - t) / float(kSteps - k) * 0.5f;
        const float3 p = lro + lrd * t;
        [branch] if (d0 <= 0.0f && VlEmpty(p)) { last = t; t += max(3.0f * fine, rest); continue; }
        const Gas g = Read(p, t);
        float3 e1 = 0.0f, s1 = 0.0f; float d1 = 0.0f;
        [branch] if (g.dens > 0.002f)
        {
            const float  heat = FdThin(g.heat, g.dens), hot = smoothstep(-0.05f, 0.25f, g.heat);
            // 根元: 混ざったばかりの燃料は、煤が出る前に青白く燃える
            const float blue = saturate(gP[2].x * g.root * smoothstep(0.52f, 0.72f, RvNoise(float3(p.x, 0.35f * gTime.w, p.z) * 0.33f + gOfs, 0.33f).r) * smoothstep(0.05f, 0.35f, g.raw));
            d1 = g.dens * (1.0f + g.soot) * lerp(gP[0].x, 1.7f, hot) * (1.0f - 0.45f * blue);
            const float3 fire = FdColor(heat, gP[1].w) * (1.0f - g.soot);
            e1 = gColA.rgb * gP[1].z * (fire * (1.0f - 0.8f * blue) + float3(0.34f, 0.66f, 1.30f) * (blue * (0.45f + 0.35f * saturate(0.5f + g.n))));
            [branch] if (hot < 0.98f)
            {
                gHereN = g.n;
                const bool deep = T < 0.3f && gQual.y <= 1.01f;
                const VlLight L = VlLightAt(p, deep);
                const float relief = deep ? 1.0f : SdRelief(p * float3(1.0f, 0.34f, 1.0f), g.d, VlKeyDir(), 1.0f), crev = (0.55f + 0.9f * saturate(0.5f - g.n)) * SdCrevice(g.d), fl = deep ? 0.4f * L.fire * (1.0f - L.profile) : VlFire(L, p);
                s1 = gColB.rgb * (0.85f + 0.6f * g.n) * (VlSky(L) * SdCrevice(g.d) + VlKeyColor(p) * (VlSun(L, cosKey, gColB.rgb) * relief + VlInner(L) * gColB.rgb) + FdBounce(fl, gColB.rgb) * (20.0f * crev * gLook.x * gP[2].y));
                s1 *= 1.0f - hot;
            }
        }
        const float al = 1.0f - exp(-0.5f * (d1 + d0) * sig0 * (t - last)), w = d1 / max(d1 + d0, 1e-5f);
        emit += (T * al) * FdThrough(T) * lerp(e0, e1, w);
        scat += (T * al) * lerp(s0, s1, w);
        T *= 1.0f - al;
        last = t; e0 = e1; s0 = s1; d0 = d1;
        t += max(fine * (g.raw < 0.004f ? 1.6f : d1 > 0.002f ? 1.0f : 0.7f) * lerp(1.7f, 1.0f, smoothstep(0.12f, 0.45f, T)), rest);
    }
    const float A = saturate((1.0f - T) * (1.0f / 0.97f));
    return FxMix(emit, scat / max(A, 1e-3f), A);
}
