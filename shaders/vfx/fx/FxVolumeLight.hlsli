// FxVolumeLight.hlsli - 立体（.uvol）の光。.uvfx のレイヤーに "light" を書くと、煙ごとの光の格子（VfxLightGrid.hlsl）が毎フレーム届く。
//   使う側は、その点の濃さ 0..1 を返す float VlDensity(float3 p) を書く（影の最初の 2 点に使う。細かい模様まで入れるほど、細かい影が出る。安く）。
//     VlLight L = VlLightAt(p);                                          // 1 点につき 1 回
//     色 = 地の色 × (VlSun(L, cos, albedo) × 主な光の色 + VlSky(L) + ...)     全部まとめて VlSmoke(L, cos, albedo)
//   格子が無い（light を書いていない、同時に出す数や GPU メモリの上限を超えた）ときは、2 点だけ読む近似になる。絵は粗くなるが、同じ関数のまま動く。
//   式の出どころと係数は docs/VFX_CINEMA.md の 2 章。
#ifndef UNO_FX_VOLUME_LIGHT_HLSLI
#define UNO_FX_VOLUME_LIGHT_HLSLI
#include "FxRealVolume.hlsli"

float VlDensity(float3 p);

// ---- 係数（調整はここだけ）----
static const float kVlA = 0.5f, kVlB = 0.5f, kVlC = 0.5f;      // 多重散乱の 1 段ごとの、厚み / 強さ / 位相の弱まり（B <= A を守る）
static const float kVlFwd = 0.8f, kVlBack = -0.2f, kVlMix = 0.5f;   // 位相の 2 山
static const float kVlGain = 2.2f;                              // N 段で打ち切った分の埋め合わせ（白い厚い煙が、白い壁の 7 割ほどの明るさになる）
static const float kVlInner = 0.12f;                            // 内側の明るさの k（0.05〜0.25）
uint VlOrders() { return gQual.y > 1.01f ? 8u : 3u; }           // 時間をかけて描く撮影は 8 段

struct VlLight { float tau; float tauSky; float fire; float profile; float3 at; };   // at = その点（ローカル）。まわりの灯りを読む所
// まわりの灯りは、どのシェーダーにも書き足さずに効くように VlSky に入れてある。VlSky に夜だけの倍率を掛けるシェーダーは、
// その倍率をここに書いて打ち消す（#include の前に #define）。書かなければ、爆発の煙と同じ「月夜で約 7 倍」とみなし、
// 黒い煤でも隣の炎の色が見えるように、灯りの色を濃くし（VlSoot）、明るさは 1.15 倍で受ける
#ifndef VL_SKY_GAIN
#define VL_SKY_GAIN (0.87f + 7.0f / (1.0f + 4.0f * gSunDir.w * dot(gSunCol.rgb, 0.333f)))
#define VL_SOOT_TINT 0.8f
#else
#define VL_SOOT_TINT 0.0f
#endif
// 煤の中で何度も散った光は、散るたびに弱い色から失われる。一番強い色はそのまま、ほかを減らす（炎は砂色でなく赤い橙に、白い灯りは白いまま）
float3 VlSoot(float3 c) { const float m = max(c.r, max(c.g, c.b)); return VL_SOOT_TINT > 0.0f && m > 1e-5f ? c * pow(max(c / m, 1e-3f), VL_SOOT_TINT) : c; }

bool VlHasGrid() { return gVlSrv.x != 0xFFFFFFFFu; }
float VlSigma()  { return gVlLo.w; }                            // 濃さ 1 の遮り（1/m、ローカル。終わりの薄れを含む）。描く側の濃さもこれを使うと、影と形がそろう
// 主な光の来る方（ローカル、長さ 1）と色。太陽・自分の lights・（どちらも無ければ）空の明るい側
float3 VlKeyDir() { return gVlKey.xyz; }
float3 VlKeyColor(float3 p)
{
    if (gVlKey.w < 1.5f) return gSunCol.rgb;
    if (gVlKey.w < 2.5f) return FxOwnLight(FxToWorld(p));
    return FxAmbient(normalize(FxDirToWorld(gVlKey.xyz))) * 1.5f;
}
float4 VlRead(float3 p)
{
    Texture3D<float4> t = ResourceDescriptorHeap[gVlSrv.x];
    return t.SampleLevel(gFxClamp, (p - gVlLo.xyz) / max(gVlHi.xyz - gVlLo.xyz, 1e-4f), 0);
}
// まわりの灯り（ほかのエフェクトの lights と、場面の点光源・スポット）が煙の形に沿って当たる光。地の色を掛けて使う。無い場面では何も読まない
float3 VlAround(VlLight l)
{
    [branch] if (gArSrv.x != 0xFFFFFFFFu)
    {
        Texture3D<float4> t = ResourceDescriptorHeap[gArSrv.x];
        return t.SampleLevel(gFxClamp, (l.at - gVlLo.xyz) / max(gVlHi.xyz - gVlLo.xyz, 1e-4f), 0).rgb * (1.0f / FX_PI);
    }
    [branch] if (gArSrv.y != 0u)   // 光の格子を持てなかった煙
    {
        const float3 w = FxToWorld(l.at);
        return (FxAround(0u, w) + FxAround(1u, w) + 0.65f * gArRest.rgb) * (exp(-2.0f * l.profile) / FX_PI);
    }
    return 0.0f;
}
// まわり（箱の一番長い辺の約 5%）に煙が無い。表面を探す間、模様も読まずに大きく進んでよい所
bool VlEmpty(float3 p) { return VlHasGrid() && VlRead(p).w < 0.001f; }
// 光の来る方の最初の 2 点は濃さを直接読み（細かい影）、その先を格子で読む（深い影）
// cheap = 手前の煙に隠れた奥の点（目に届くのが 3 割以下）。細かい影は見えないので、格子だけを読む
VlLight VlLightAt(float3 p, bool cheap = false)
{
    VlLight l;
    l.at = p;
    [branch] if (cheap && VlHasGrid()) { const float4 c = VlRead(p); l.tau = c.x; l.tauSky = c.y; l.fire = c.z; l.profile = c.w; return l; }
    const float3 dir = VlKeyDir();
    const float  ext = max(gVlHi.x - gVlLo.x, max(gVlHi.y - gVlLo.y, gVlHi.z - gVlLo.z)), h = ext * (VlHasGrid() ? 0.012f : 0.035f);
    const float  d0 = VlDensity(p + dir * (0.5f * h)), d1 = VlDensity(p + dir * (2.0f * h));
    const float  near = (d0 + 2.0f * d1) * h * VlSigma();
    if (!VlHasGrid())
    {
        l.tau = near * 1.6f; l.tauSky = VlDensity(p + float3(0.0f, 3.0f * h, 0.0f)) * 3.0f * h * VlSigma();
        l.fire = gVolSrv.x != 0xFFFFFFFFu ? 0.4f * FxVolumeGlow(p, gTime.x) : 0.0f; l.profile = saturate(0.5f * (d0 + d1));
        return l;
    }
    const float4 g = VlRead(p);
    l.tau = near + VlRead(p + dir * (3.0f * h)).x;
    [branch] if (gQual.w > 0.5f)   // 映像用（accumulate の light: 0）: 主な光へは格子を使わず、箱を出るまで進む。手前ほど細かく刻む
    {
        const float3 inv = 1.0f / (abs(dir) + 1e-5f), far = select(dir > 0.0f, gVlHi.xyz - p, p - gVlLo.xyz) * inv;
        const float  len = max(min(far.x, min(far.y, far.z)), 0.0f), n = gQual.w;
        float s0 = 0.0f, tau = 0.0f;
        [loop] for (float k = 0.0f; k < n; k += 1.0f)
        {
            const float u = (k + 1.0f) / n, s1 = len * u * u;
            tau += VlDensity(p + dir * lerp(s0, s1, gQual.z > 0.0f ? gQual.z : 0.5f)) * (s1 - s0) * VlSigma();
            s0 = s1;
            if (tau > 40.0f) break;   // ここまで厚ければ、何段散っても届かない
        }
        l.tau = tau;
    }
    l.tauSky = g.y; l.fire = g.z; l.profile = g.w;
    return l;
}
float VlHG(float c, float g) { const float g2 = g * g; return (1.0f - g2) / pow(max(1.0f + g2 - 2.0f * g * c, 1e-3f), 1.5f); }   // 等方 = 1
// 主な光が、煙の中で何度も散って目に届く割合（色つき。奥へ行くほど地の色が濃く出る）。c = dot(視線の進む向き, 光の来る方)
float3 VlSun(VlLight l, float c, float3 albedo)
{
    float3 sum = 0.0f, al = 1.0f; float a = 1.0f, b = 1.0f, k = 1.0f;
    const uint n = VlOrders();
    [loop] for (uint i = 0u; i < n; ++i)
    {
        sum += al * (b * lerp(VlHG(c, kVlFwd * k), VlHG(c, kVlBack * k), kVlMix) * exp(-a * l.tau));
        a *= kVlA; b *= kVlB; k *= kVlC; al *= albedo;
    }
    return sum * (kVlGain / (4.0f * FX_PI));
}
// 空の光。縁は明るく、割れ目と奥は暗い。まわりの灯りもここで足す
float3 VlSky(VlLight l)
{
    const float v = 0.72f * exp(-0.5f * l.tauSky) + 0.28f * exp(-0.09f * l.tauSky);   // 後ろの項は、煙の中で散って奥まで届く分（奥を真っ黒にしない）
    const float3 sky = lerp(FxAmbient(float3(0, -1, 0)), FxAmbient(float3(0, 1, 0)), 0.35f + 0.65f * v);
    float3 sum = lerp(dot(sky, float3(0.25f, 0.55f, 0.20f)).xxx, sky, 0.6f) * (v * sqrt(saturate(1.0f - 0.75f * l.profile)));   // 色は少し抜く（夜の黒煙が青い布に見えないように）
    [branch] if (gArSrv.y != 0u) sum += VlSoot(VlAround(l)) / (VL_SKY_GAIN);
    return sum;
}
float  VlInner(VlLight l) { return 0.18f * l.profile * exp(-l.tau * kVlInner); }   // 濃い所に溜まった光（VlSun に足す）
float3 VlSmoke(VlLight l, float c, float3 albedo, float3 p) { return albedo * (VlKeyColor(p) * (VlSun(l, c, albedo) + VlInner(l) * albedo / FX_PI) + VlSky(l)); }

// 近くの火の照り返し 0..。火に向いた面と縁だけに乗せ、濃い煙の芯は黒いまま残す（一様に足すと、裂け目まで橙一色になる）
float VlFire(VlLight l, float3 p)
{
    const float rim = 1.0f - 0.94f * smoothstep(0.10f, 0.55f, l.profile);
    if (l.fire * rim < 0.012f || !VlHasGrid()) return l.fire * rim;
    const float h = 0.022f * max(gVlHi.x - gVlLo.x, max(gVlHi.y - gVlLo.y, gVlHi.z - gVlLo.z));
    const float3 g = float3(VlRead(p + float3(h, 0, 0)).z, VlRead(p + float3(0, h, 0)).z, VlRead(p + float3(0, 0, h)).z) - l.fire;   // 火のある方
    const float3 d = g * rsqrt(max(dot(g, g), 1e-10f));
    return l.fire * rim * exp(-1.9f * h * VlSigma() * VlDensity(p + d * (1.1f * h)));
}

// 自分の lights（4 つまで）が、煙の形に沿って当たる光。灯りの側の面が明るく、反対側と奥は暗い。格子は増やさない: 厚みは、格子の縁→芯の傾きと、灯りの側の 1 点の濃さから見積もる。
// 色 = 地の色 × VlOwn(L, p) × 強さ。読み込みは格子 3 回 + 灯り 1 つにつき濃さ 1 回。向きの要らない所は FxOwnLight で足りる
float3 VlOwn(VlLight l, float3 p)
{
    if (gOwnPos[0].w <= 0.0f) return 0.0f;
    const float ext = max(gVlHi.x - gVlLo.x, max(gVlHi.y - gVlLo.y, gVlHi.z - gVlLo.z)), h = VlHasGrid() ? 0.02f * ext : 0.1f;
    float3 n = 0.0f;   // 煙の外へ向く向き
    [branch] if (VlHasGrid()) n = l.profile - float3(VlRead(p + float3(h, 0, 0)).w, VlRead(p + float3(0, h, 0)).w, VlRead(p + float3(0, 0, h)).w);
    n *= rsqrt(max(dot(n, n), 1e-6f));
    float3 sum = 0.0f;
    [loop] for (uint k = 0u; k < 4u; ++k)
    {
        const float4 q = k < 2u ? gOwnPos[k & 1u] : gOwnPos2[k & 1u];
        if (q.w <= 0.0f) break;
        const float3 d = FxToLocal(q.xyz) - p; const float len = length(d), a = saturate(1.0f - length(q.xyz - FxToWorld(p)) / q.w);
        if (a <= 0.0f) continue;
        const float3 dir = d / max(len, 1e-3f); const float s = min(h, 0.5f * len);
        const float tau = VlSigma() * (VlDensity(p + dir * s) * 2.0f * s) + 1.6f * l.profile * saturate(0.6f - dot(n, dir));   // すぐ手前の煙 + 体の厚み
        sum += (k < 2u ? gOwnCol[k & 1u] : gOwnCol2[k & 1u]).rgb * (a * a * (0.8f * exp(-tau) + 0.2f * exp(-0.25f * tau)) * (0.45f + 0.55f * saturate(0.5f + 0.5f * dot(n, dir)) * 2.0f));
    }
    return sum;
}

// すすと土の塗り分け。soil = 土の割合 0..1（.uvol 版 2 の土の割合。無い素材では 0）。境目を少し締めて、混ざった灰色ばかりにならないようにする
float3 VlAlbedo(float3 soot, float3 earth, float soil) { return lerp(soot, earth, smoothstep(0.12f, 0.88f, soil)); }

// ---- 細部 ----
float VlFold(float n) { return abs(abs(n * 2.0f - 1.0f) * 2.0f - 1.0f); }     // 読み込みを増やさずに、細かい模様を作る
// 縁を模様で侵食する。profile が 1 の芯は残る。amt 0..1
float VlErosion(float profile, float noise, float amt) { return amt * saturate((1.0f - profile) - noise); }   // 削る量
float VlErode(float dens, float profile, float noise, float amt) { return saturate(dens - amt * saturate((1.0f - profile) - noise)); }
// 近くで見える細部 0..1。波長 28cm・11cm・5cm（5cm は 3m 以内だけ。歩幅の 2 倍より細かい模様は砂粒になるので入れない）。薄い所は筋、濃い所はこぶ。q = 煙と一緒に動くローカルの位置 m。読み込みは 2 回
//   使い方: dens = VlErode(dens, VlRead(p).w, VlDetail(q, profile, カメラからの距離), 0.6);
float VlDetail(float3 q, float profile, float dist)
{
    const float a = RvNoise(q * 0.45f + 0.13f, 0.45f).g, b = RvNoise(q.yzx * 1.13f + 0.61f, 1.13f).g;   // 3D ノイズの G は 1 周に 8 粒ほど
    const float c = VlFold(b), fine = 0.22f * (1.0f - smoothstep(1.5f, 3.0f, dist));
    const float bump = (0.66f * a + 0.34f * b + fine * c) / (1.0f + fine);
    const float wisp = 0.55f * VlFold(a) + 0.45f * c;
    return lerp(wisp, bump, smoothstep(0.15f, 0.65f, profile));
}
// 流れに乗って動く模様: 速度で戻した 2 層を周期 period 秒で作り直して混ぜる（引き伸ばされず、切り替わりも見えない）。vel = その点の速さ m/s
float4 VlFlowNoise(float3 p, float3 vel, float freq, float period, float3 ofs)
{
    const float a = frac(gTime.x / period), b = frac(a + 0.5f), w = abs(2.0f * a - 1.0f);
    return lerp(RvNoise((p - vel * ((a - 0.5f) * period)) * freq + ofs, freq), RvNoise((p - vel * ((b - 0.5f) * period)) * freq + ofs.yzx + 0.37f, freq), w);
}
#endif
