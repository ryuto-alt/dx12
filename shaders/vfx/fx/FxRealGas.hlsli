// FxRealGas.hlsli - 焼いた立体（.uvol）を細かく描く進み方。表面を二分で探し、中身は区間の両端の平均で積む（粒や縞が出ない）。
//   使う側（FxGasFlame / FxGasDust）は GasRead と GasShade を書いて、PSMain から GasMarch を呼ぶ。VSMain は RvBoxVS。
//     GasRead:  その点の濃さ（0..1）と温度など。安いほど速い（空の所でも毎歩よぶ）
//     GasShade: 中身のある点の光。emit = 自分で光る色（intensity が掛かる）、scat = 照らされて見える色
#ifndef UNO_FX_REAL_GAS_HLSLI
#define UNO_FX_REAL_GAS_HLSLI
#include "FxRealVolume.hlsli"

struct Gas { float dens; float temp; float raw; float n; float sig; float3 at; };   // sig = 濃さの倍率（炎は薄く、煙は濃く、など）
Gas  GasRead(float3 p);
void GasShade(Gas g, float3 p, out float3 emit, out float3 scat);

static float3 gGasDir;    // 視線（ローカル、長さ 1）
static float3 gGasKey;    // 主な光の来る方（ローカル）。太陽が無ければカメラの左上の後ろ
static float3 gGasKeyCol;
static float  gGasExt;    // 箱の一番長い辺 m
static float3 gGasLo, gGasHi;
static float  gGasNear = 1.0f;   // 中身の薄い所の歩幅の倍率（1 = cell のまま）。間近で見せる物は小さくすると、等高線のような筋が消える

// GasRead が読む場所を曲げる量（m）を GAS_WARP に書いておくと、その分だけ箱を広げる（広げないと、縁が箱の面で真っすぐ切れる）
#ifndef GAS_WARP
#define GAS_WARP 0.0f
#endif
void     GasWiden(inout float3 lo, inout float3 hi) { const float m = 0.6f * (GAS_WARP); lo.xz -= m; hi += m; }
void     RvBounds(out float3 lo, out float3 hi) { FxVolumeBounds(lo, hi); if (lo.x < hi.x) GasWiden(lo, hi); }
float    RvSkip(float3 p) { return 0.0f; }
RvSample RvField(float3 p, float3 rd) { return (RvSample)0; }

// vel（m/s）で流れ続ける模様。繰り返しの継ぎ目で飛ばないよう、通しの時刻を使う
float4 GasFlow(float3 p, float3 freq, float3 vel, float3 ofs)
{
    return RvNoise(p * freq + ofs - frac(vel * freq * gTime.w), max(freq.x, max(freq.y, freq.z)));
}
// sigma0 = 濃さ 1 の遮り（1/m）, cell = 中身の中の 1 歩（m）
float4 GasMarch(FxV2P i, uint steps, float sigma0, float cell)
{
    steps = FxSteps(steps); cell = FxStride(cell);
    const bool   ortho = gCamPos.w > 0.5f;
    const float3 ro = ortho ? i.wpos : gCamPos.xyz, rd = ortho ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz);
    const float3 lro = FxToLocal(ro), lrd = FxDirToLocal(rd);
    const float  invScale = 1.0f / max(gLook.w, 1e-4f);
    float3 lo, hi;
    FxVolumeBounds(lo, hi);
    gGasExt = max(hi.x - lo.x, max(hi.y - lo.y, hi.z - lo.z));
    GasWiden(lo, hi);
    const float3 sgn = float3(lrd.x < 0.0f ? -1.0f : 1.0f, lrd.y < 0.0f ? -1.0f : 1.0f, lrd.z < 0.0f ? -1.0f : 1.0f);
    const float3 inv = sgn / max(abs(lrd), 1e-6f), a = (lo - lro) * inv, b = (hi - lro) * inv, tn = min(a, b), tf = max(a, b);
    float t = max(max(tn.x, max(tn.y, tn.z)), ortho ? 0.0f : 0.02f);
    const float zScene = FxSceneZ(i.pos.xy) - (ortho ? i.viewZ : 0.0f);
    const float t1 = min(min(tf.x, min(tf.y, tf.z)), zScene / max(dot(rd, gCamFwd.xyz), 1e-3f));
    if (t >= t1) return 0.0f;
    // 画素ごとのずらしは入れない（薄い縁で、行ごとにずれた櫛の縞になる。表面は二分で決めるので層の縞も出ない）
    const float fine = cell * gLook.w;
    gGasLo = lo; gGasHi = hi;
    gGasDir = normalize(lrd);
    gRvPix = FxPxWorld(t * dot(rd, gCamFwd.xyz)) * invScale;
    gRvSkyUp = FxAmbient(float3(0, 1, 0)); gRvSkyDn = FxAmbient(float3(0, -1, 0));
    const float3 sun = RvSunLocal();
    const bool   day = gSunDir.w > 0.5f && dot(gSunCol.rgb, 1.0f) > 1e-4f;
    gGasKey = day ? sun : normalize(FxDirToLocal(-gCamRight.xyz * 0.55f - gCamFwd.xyz * 0.62f) + float3(0.0f, 0.55f, 0.0f));
    gGasKeyCol = day ? gSunCol.rgb * (RvPhase(dot(gGasDir, sun)) / FX_PI) : FxAmbient(normalize(FxDirToWorld(gGasKey))) * 1.5f;

    const float sig0 = sigma0 * invScale;
    float  T = 1.0f, last = t, far = t, d0 = 0.0f;
    float3 emit = 0.0f, scat = 0.0f, e0 = 0.0f, s0 = 0.0f;
    uint   halve = 0u;
    bool   inside = false, first = false;
    t += fine * 0.85f;
    [loop] for (uint k = 0u; k < steps; ++k)
    {
        if (t >= t1 || T < 0.012f) break;
        const float rest = (t1 - t) / float(steps - k) * 0.5f;
        const float3 p = lro + lrd * t;
        const Gas g = GasRead(p);
        if (!inside)
        {
            const bool hit = g.dens > 0.02f;
            if (halve == 0u)
            {
                if (!hit) { last = t; t += max(fine * (g.raw < 0.004f ? 1.6f : 0.6f), rest); continue; }
                far = t; halve = 4u;
            }
            else if (hit) far = t; else last = t;
            if (--halve > 0u) { t = halve == 1u ? far : 0.5f * (last + far); continue; }
            inside = true; first = true;
        }
        float3 e1 = 0.0f, s1 = 0.0f;
        const float d1 = g.dens * g.sig;
        if (g.dens > 0.002f) GasShade(g, p, e1, s1);
        if (!first)
        {
            const float w = d1 / max(d1 + d0, 1e-5f), al = 1.0f - exp(-0.5f * (d1 + d0) * sig0 * (t - last));
            emit += (T * al) * lerp(e0, e1, w);
            scat += (T * al) * lerp(s0, s1, w);
            T *= 1.0f - al;
        }
        const bool leave = !first && d1 < 0.002f && d0 < 0.002f;
        const float lead = first ? FxFirstStep() : 1.0f;
        first = false; last = t; e0 = e1; s0 = s1; d0 = d1;
        if (leave) { inside = false; t += fine; continue; }
        t += max(clamp(FxStride(0.40f) / (max(d1, 0.02f) * sigma0) * gLook.w, fine * 0.35f * gGasNear, fine * gGasNear), rest) * lead;
    }
    const float A = saturate((1.0f - T) * (1.0f / 0.988f));
    return FxMix(emit, scat / max(A, 1e-3f), A);
}
#endif
