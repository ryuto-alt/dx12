// FxRealVolume.hlsli - 写実寄りの立体レイヤー（炎・煙・土煙）の共通部。箱の中だけを進むレイマーチ。
//   使う側（FxFireball / FxDirtBurst / FxMuzzleFire など）は、下の 3 つの関数を書いて RvBoxVS / RvMarch を呼ぶ。
//     RvBounds: その時刻の箱（ローカル m）。小さいほど軽く、細かく刻める。lo.x >= hi.x なら描かない
//     RvSkip:   その点から安全に飛ばせる距離（ローカル m。0 以下 = 中身がある）。空の所に歩数を使わないため
//     RvField:  その点の濃さと光
//   箱の 6 面は描かず、箱を画面に投影した四角を 1 枚だけ描く（6 面だと表と裏で 2 回進む。床に埋まった裏面だけだと欠ける。カメラが箱の中でも出る）。
//   格子は [1, 1] でよい。blend は "alpha"、resolution は "half"。
#ifndef UNO_FX_REAL_VOLUME_HLSLI
#define UNO_FX_REAL_VOLUME_HLSLI
#include "FxCommon.hlsli"

struct RvSample
{
    float  sigma;   // 遮る濃さ（1/m、ローカル）
    float3 emit;    // 濃さの中で光る色（黒体。intensity が掛かる）
    float3 scat;    // 照らされて見える色（太陽・環境光。intensity は掛からない）
    float3 glow;    // 遮らずに足す光（1 m あたり。intensity が掛かる）
};

void     RvBounds(out float3 lo, out float3 hi);
float    RvSkip(float3 p);
RvSample RvField(float3 p, float3 rayDir);

static float gRvPix = 0.0f;   // 1 画素の大きさ（ローカル m）。ノイズの細かさを合わせる
static float gRvStepBlur = 0.0f;   // 1 歩の長さの何倍までノイズをならすか。歩幅より細かい模様はずらしと干渉して網目の点々になる（炎の薄い縁）。RvBounds の中で決める

// ---- 箱を覆う四角 ----
FxV2P RvBoxVS(FxVIn i)
{
    float3 lo, hi;
    RvBounds(lo, hi);
    if (lo.x >= hi.x || lo.y >= hi.y || lo.z >= hi.z) return FxCull();
    const bool  ortho = gCamPos.w > 0.5f;
    const float zn = 0.05f;
    float2 mn = 1e9f, mx = -1e9f;
    float  zMin = 1e9f, zMax = -1e9f;
    for (uint k = 0u; k < 8u; ++k)
    {
        const float3 c = float3((k & 1u) ? hi.x : lo.x, (k & 2u) ? hi.y : lo.y, (k & 4u) ? hi.z : lo.z);
        const float3 d = FxToWorld(c) - gCamPos.xyz;
        const float  z = dot(d, gCamFwd.xyz);
        const float2 s = float2(dot(d, gCamRight.xyz), dot(d, gCamUp.xyz)) / (ortho ? 1.0f : max(z, zn));
        mn = min(mn, s); mx = max(mx, s);
        zMin = min(zMin, z); zMax = max(zMax, z);
    }
    if (zMax <= zn) return FxCull();
    if (zMin <= zn) { zMin = zn; if (!ortho) { mn = -4.0f; mx = 4.0f; } }   // 箱の中か、角がカメラの後ろ。画面全体
    const float2 uv = FxGridUv(i.vid);
    const float2 s = lerp(mn, mx, uv) * (ortho ? 1.0f : zMin);
    FxV2P o = (FxV2P)0;
    o.wpos  = gCamPos.xyz + gCamFwd.xyz * zMin + gCamRight.xyz * s.x + gCamUp.xyz * s.y;
    o.pos   = mul(float4(o.wpos, 1.0f), gViewProj);
    o.pos.z = max(o.pos.z, 1e-6f * o.pos.w);                                // 手前の面より近くても切らない
    o.uv    = uv;
    o.viewZ = zMin;
    o.iid   = i.iid;
    return o;
}

// ---- ノイズ（uvw は 1 で一周。freq = 1 m あたりの周回数）----
float4 RvNoise(float3 uvw, float freq)
{
    return FxNoise3(uvw, clamp(log2(max(gRvPix * freq * 64.0f, 1e-4f)), 0.0f, 4.0f));
}
// p が速さ vel（m/s）で流れる模様。freq は軸ごと。流れの分だけを先に 1 で割った余りにする（長く動かしても精度が落ちない）
float4 RvFlow(float3 p, float3 freq, float3 vel, float3 ofs)
{
    return RvNoise(p * freq + ofs - frac(vel * freq * gTime.x), max(freq.x, max(freq.y, freq.z)));
}
float3 RvSeedOfs() { return float3(FxRand(7u, 91u), FxRand(7u, 92u), FxRand(7u, 93u)); }   // 置くたびに違う形にする

float3 RvSunLocal() { const float3 d = FxDirToLocal(gSunDir.xyz); return d * rsqrt(max(dot(d, d), 1e-12f)); }
// 前へ強く散る煙の位相。1 が等方（太陽を背にした縁が明るくなる）
float  RvPhase(float c) { const float g = 0.5f, g2 = g * g; return 0.62f + 0.38f * (1.0f - g2) / pow(max(1.0f + g2 - 2.0f * g * c, 1e-3f), 1.5f); }
static float3 gRvSkyUp = 0.0f, gRvSkyDn = 0.0f;   // 空の拡散光（上と下）。RvMarch が 1 回だけ読む
// 煙と土の色。自分では光らない。p = ローカルの位置, tau = 太陽の通り道の濃さ, sky = 空の見え方 0..1, own = 自分の火の光の届き方 0..1（内側と下側で大きく）
float3 RvSmokeLit(float3 albedo, float tau, float sky, float cosSun, float3 p, float own)
{
    const float  sun = (exp(-tau) + 0.32f * exp(-0.28f * tau)) * (1.0f / 1.32f);   // 2 つ目 = 何度も散った光（陰が真っ黒にならない）
    // 太陽が弱い（夜の）場面では、煙の奥の空が縁から透けて回り込む分が目立つ。色の暗い煙と土ほど足す（黒い影絵にしない。白い煙はほとんど変えない）
    const float  night = 1.0f / (1.0f + 4.0f * gSunDir.w * dot(gSunCol.rgb, 0.333f)), dark = 1.0f - saturate(dot(albedo, 0.333f));
    const float3 amb = lerp(gRvSkyDn, gRvSkyUp, saturate(sky)) * (lerp(0.55f, 1.0f, saturate(sky)) * (1.0f + 4.0f * night * dark * saturate(sky)));
    return albedo * (amb + gSunCol.rgb * (gSunDir.w * sun * RvPhase(cosSun) / FX_PI) + FxOwnLight(FxToWorld(p)) * (own * 0.12f));
}
// 炎の色（見た目のリニア HDR）。t = 0 消えかけの深い赤, 0.35 橙, 0.7 黄, 1 白い芯。白は芯だけになるよう上の端だけで明るくする
float3 RvFire(float t)
{
    t = saturate(t);
    float3 c = lerp(float3(0.16f, 0.008f, 0.0005f), float3(1.05f, 0.105f, 0.006f), smoothstep(0.0f, 0.26f, t));
    c = lerp(c, float3(2.35f, 0.56f, 0.035f), smoothstep(0.20f, 0.52f, t));
    c = lerp(c, float3(3.60f, 1.55f, 0.20f), smoothstep(0.48f, 0.80f, t));
    return lerp(c, float3(6.80f, 4.90f, 2.30f), smoothstep(0.80f, 1.0f, t));
}

// ---- 進む ----
float4 RvMarch(FxV2P i, uint steps)
{
    steps = FxSteps(steps / max(gQual.x, 0.01f));   // 歩数で刻むので、歩幅の倍率は歩数へ掛ける
    const bool   ortho = gCamPos.w > 0.5f;
    const float3 ro = ortho ? i.wpos : gCamPos.xyz;
    const float3 rd = ortho ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz);
    const float3 lro = FxToLocal(ro);
    const float3 lrd = FxDirToLocal(rd);           // 正規化しない。t はワールドの m のまま
    const float  invScale = 1.0f / max(gLook.w, 1e-4f);
    float3 lo, hi;
    RvBounds(lo, hi);
    const float3 sgn = float3(lrd.x < 0.0f ? -1.0f : 1.0f, lrd.y < 0.0f ? -1.0f : 1.0f, lrd.z < 0.0f ? -1.0f : 1.0f);
    const float3 inv = sgn / max(abs(lrd), 1e-6f);
    const float3 a = (lo - lro) * inv, b = (hi - lro) * inv;
    const float3 tn = min(a, b), tf = max(a, b);
    float t  = max(max(tn.x, max(tn.y, tn.z)), ortho ? 0.0f : 0.02f);
    const float zScene = FxSceneZ(i.pos.xy) - (ortho ? i.viewZ : 0.0f);
    const float t1 = min(min(tf.x, min(tf.y, tf.z)), zScene / max(dot(rd, gCamFwd.xyz), 1e-3f));

    // 層の縞を消すずらし。2x2 画素で 1 歩を 4 等分して受け持つ。半解像度の合成（VfxLowRes の SampleLowSmooth）が 4 つを必ず同じ重みで混ぜるので、
    // 1 枚の絵の中で打ち消し合い、網目が残らない（TAA / DLSS や前のコマに頼らない。4 倍の歩数で刻んだのと同じ細かさになる）
    const uint2 cell = uint2(i.pos.xy) & 1u;
    const float jit = frac((float(cell.x * 2u + cell.y * 3u - cell.x * cell.y * 4u) + 0.5f) * 0.25f + gQual.z);   // (0,0) 0, (1,0) 2, (0,1) 3, (1,1) 1
    const float3 ldir = normalize(lrd);
    const float3 dx = ddx(i.wpos), dy = ddy(i.wpos);
    gRvPix = sqrt(max(dot(dx, dx), dot(dy, dy))) * (ortho ? 1.0f : max(t, 0.05f) / max(i.viewZ, 1e-3f)) * invScale;

    gRvSkyUp = FxAmbient(float3(0.0f, 1.0f, 0.0f)); gRvSkyDn = FxAmbient(float3(0.0f, -1.0f, 0.0f));
    const float pix = gRvPix;
    float  T = 1.0f;
    float3 emit = 0.0f, scat = 0.0f;
    [loop] for (uint k = 0u; k < steps; ++k)
    {
        if (t >= t1 || T < 0.015f) break;
        // 残りを残りの歩数で割る = 必ず奥まで届く。手前ほど細かく刻む
        const float dt = (t1 - t) / float(steps - k) * lerp(0.36f, 1.0f, float(k) / float(steps));
        const float skip = RvSkip(lro + lrd * t) * gLook.w;
        if (skip > dt) { t += skip; continue; }
        gRvPix = max(pix, max(gRvStepBlur, 0.25f) * dt * invScale);   // 4 画素で受け持つ間隔（1/4 歩）より細かい模様は、刻みきれずに横筋になるのでならす
        const RvSample s = RvField(lro + lrd * (t + dt * jit), ldir);
        const float dl = dt * invScale;            // 拡大しても濃さの見た目を変えない
        const float al = 1.0f - exp(-s.sigma * dl);
        emit += T * (al * s.emit + dl * s.glow);
        scat += T * al * s.scat;
        T    *= 1.0f - al;
        t    += dt;
    }
    const float A = saturate((1.0f - T) * (1.0f / 0.985f));
    return FxMix(emit, scat / max(A, 1e-3f), A);
}
#endif
