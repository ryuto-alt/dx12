// FxRiftSpark.hlsl - 門の縁から、縁の接線の方へ噴き出す火花。回る噴き口から束になって出て、重力と空気の抵抗で曲がり、床で跳ねて転がりながら、白 → 橙 → 暗い赤へ冷える。
//   自作。格子 [6,1] x 個数, blend add。形と時刻（p0, p1）は FxRift.hlsli と同じ値。位置は時刻だけで決まる
//   p0, p1 = FxRift.hlsli   p2 = 速さ 最小 m/s, 最大 m/s, 太さの半分 m, 露光 秒（筋の長さ = 速さ x 露光）
//   p3 = 寿命 最小 秒, 最大 秒, 重力 m/s^2, 空気の抵抗 1/s   p4 = 床の高さ m（ローカル）, 束への集まり 0..1, 外向きの割合, 前後の速さ m/s
//   p5 = 始まる秒, 噴き口の回る速さ rad/s, 噴き口の数, 跳ね返り 0..1
//   colorA = 橙, colorB = 冷えた赤, colorC = 芯
#include "FxRift.hlsli"
struct Sp { float3 p, v; };
float3 At(Sp s, float t)
{
    const float g = gP[3].z, k = max(gP[3].w, 0.05f), fl = gP[4].x + 0.006f; float3 p = s.p, v = s.v; float t0 = 0.0f;
    [loop] for (uint n = 0u; n < 4u; ++n)
    {
        const float hit = (v.y + sqrt(max(v.y * v.y + 2.0f * g * max(p.y - fl, 0.0f), 0.0f))) / g, dt = min(t - t0, hit), e = (exp(-k * t0) - exp(-k * (t0 + dt))) / k;
        p.xz += v.xz * e; if (t - t0 <= hit || n == 3u) { p.y += v.y * dt - 0.5f * g * dt * dt; break; }
        p.y = fl; t0 += dt; v.y = (g * dt - v.y) * gP[5].w; v.xz *= 0.70f;
        if (v.y < 0.2f) { p.xz += v.xz * 0.5f * (exp(-k * t0) - exp(-k * t)) / k; break; }
    }
    p.y = max(p.y, fl); return p;
}
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); uint id = i.iid; const float big = FxRand(id, 7u), L = lerp(gP[3].x, gP[3].y, big * big), P = gP[3].y + 0.05f, s = (gTime.x - gP[5].x) / P - FxRand(id, 6u); if (s < 0.0f) return FxCull();
    id += 2053u * uint(floor(s)); const float age = frac(s) * P, born = gTime.x - age; if (age > L) return FxCull();
    // 噴き口: 縁を回る何か所かに集まる。残りは縁の全体から
    const float nj = max(gP[5].z, 1.0f), j = floor(FxRand(id, 1u) * nj), r1 = FxRand(id, 2u), sg0 = 1.0f; float a = r1 * FX_TAU, jet = 0.0f;
    if (FxRand(id, 3u) < gP[4].y) { a = (j + 0.6f * FxHash2(int2(int(j), 91))) * FX_TAU / nj + gP[5].y * born * (0.75f + 0.5f * FxHash2(int2(int(j), 92))) - 0.55f * r1 * r1; jet = 1.0f; }
    const float2 ax = RfAxes(); if (ax.x < 0.05f * gP[0].x) return FxCull();
    const float sa = sin(a), ca = cos(a), sg = ca < 0.0f ? -1.0f : 1.0f, y0 = ax.y * 0.985f * sa, h = 0.05f; const float2 e = float2(RfEdgeX(y0, ax, sg), y0);
    const float2 el = normalize(float2(-ax.x * sa, ax.y * ca)), nr = normalize(float2(ax.y * ca, ax.x * sa));                                     // 楕円の接線（回る向き）と外向き
    const float surge = 1.0f + 0.9f * RfSurgeAt(e), sp = lerp(gP[2].x, gP[2].y, pow(FxRand(id, 4u), 1.7f)) * (jet > 0.5f ? 1.0f : 0.62f) * surge;
    const float out_ = gP[4].z * lerp(-0.25f, 1.3f, FxRand(id, 5u)), wob = (FxRand(id, 8u) - 0.5f) * 0.5f;
    Sp q; q.p = float3(e + nr * 0.02f, (FxRand(id, 9u) - 0.5f) * 0.06f); q.v = float3(normalize(el + nr * (out_ + wob)) * sp, (FxRand(id, 10u) - 0.5f) * 2.0f * gP[4].w);
    const float x = age / L, tail = min(gP[2].w * lerp(0.7f, 1.8f, FxRand(id, 11u)), age), t1 = max(age - tail * (1.0f - uv.x), 0.0f);
    const float3 A = FxToWorld(At(q, t1)), B = FxToWorld(At(q, t1 + 0.004f)), H = FxToWorld(At(q, age)), T0 = FxToWorld(At(q, max(age - tail, 0.0f))); const float3 d = B - A; const float len = length(H - T0);
    const float vz = dot(A - gCamPos.xyz, gCamFwd.xyz), w0 = min(gP[2].z * gLook.w * (0.5f + 1.4f * big * big * big), 0.10f * len + 0.0008f); const float2 th = FxThin(w0 * (0.25f + 0.75f * uv.x), vz);
    FxV2P o = MgEmit(A + FxRibbonSide(A, d) * ((uv.y * 2.0f - 1.0f) * th.x * 2.6f), uv, id);
    // 露光のあいだに長く動いた粒ほど、筋は暗い（光の量は同じ）
    o.a = float4((uv.y * 2.0f - 1.0f) * 2.6f, x, th.y * lerp(1.0f, saturate(0.16f / max(len, 1e-3f)), 0.45f) * smoothstep(0.0f, 0.01f, age), FxRand(id, 12u)); return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float x = i.a.y, c = FxBell(i.a.x) * i.a.z * FxSoft(i) * (0.15f + 0.85f * i.uv.x) * smoothstep(1.0f, 0.94f, i.uv.x), tw = 0.70f + 0.30f * sin(gTime.x * (50.0f + 60.0f * i.a.w) + i.a.w * 50.0f);
    const float3 col = lerp(gColA.rgb, gColB.rgb, smoothstep(0.30f, 0.95f, x)) * (1.0f - 0.75f * x) + gColC.rgb * exp(-x * 5.0f);
    return FxAdd(col * (c * tw * smoothstep(1.0f, 0.85f, x)));
}
