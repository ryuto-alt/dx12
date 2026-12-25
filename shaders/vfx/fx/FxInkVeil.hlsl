// FxInkVeil.hlsl - 斬撃から剥がれて流れる、半透明の紅い膜。穴があき、縁が濃く縮み、振りの向きへ長くちぎれた切れ端になって消える。混ぜは alpha
//   自作。格子 [112,16] x 枚数。弧の置き方と時刻は FxSlashInk と同じ（穴の考え方は FxWaterSheet と同じで、材料に貼り付いた模様のしきい値で開く）
//   p0 = 半径 m, 一番太い所の幅 m, 始まりの角度（度）, 振る角度（度。符号 = 向き）
//   p1 = 振り切る秒, 剥がれ始める秒, 消えるまでの秒, 前後のつぶれ（1 = 円）
//   p2 = 反り上がり m, 皿の反り（幅 1m あたり m）, 振りの向きへ流れる角度（度）, 外へ流れる幅 m
//   p3 = うねりの大きさ m, 濃さ 0..1, 光の強さ, 形の種
//   colorA = 透ける紅, colorB = 厚い所の色（遮る色）, colorC = 薄い縁の光
#include "FxMagic.hlsli"
float Prof(float u) { return pow(max(sin(FX_PI * pow(saturate(u), 1.30f)), 0.0f), 0.70f); }
float3 At(float s, float v, uint k, float head, float late, float t)
{
    const float fk = float(k), sd = gP[3].w * 5.1f + fk * 3.7f, l = s * head * radians(abs(gP[0].w)) * gP[0].x, pf = Prof(s) * pow(saturate(head * 1.12f), 1.5f), w = gP[0].y * (1.0f - 0.16f * fk);
    const float n0 = FxNoise2(float2(l * 0.9f + sd, v * 1.3f)), n1 = FxNoise2(float2(l * 1.7f + sd - late * 1.5f, v * 2.1f + late)) - 0.5f, n2 = FxNoise2(float2(l * 4.1f - late * 2.0f, v * 3.3f + sd)) - 0.5f;
    const float d = w * pf * (0.05f + 0.10f * fk + 0.90f * v) + late * gP[2].w * (0.2f + 1.3f * n0) * (0.3f + v), a = radians(gP[0].z + gP[0].w * s * head + sign(gP[0].w) * gP[2].z * pow(late, 1.15f) * (0.35f + 1.25f * n0) * (0.55f + 0.7f * v)), r = gP[0].x * (1.0f + 0.06f * late) - d;
    return float3(cos(a) * r, (s * head - 0.5f) * gP[2].x + gP[2].y * d + (fk - 0.8f) * 0.05f * pf + (n1 + 0.4f * n2) * gP[3].x * (0.15f + 1.2f * late) * pf - 0.35f * late * late, sin(a) * r * gP[1].w);
}
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint k = i.iid; const float t = gTime.x, T = max(gP[1].x, 1e-3f), late = saturate((t - gP[1].y - 0.02f * float(k)) / max(gP[1].z, 1e-3f)); if (t < 0.0f || late >= 1.0f) return FxCull();
    const float head = max(MgHead((t + 0.006f) / T), 0.02f), s = uv.x, v = uv.y, es = s > 0.5f ? -0.01f : 0.01f, ev = v > 0.5f ? -0.04f : 0.04f;
    const float3 p = At(s, v, k, head, late, t), ps = At(s + es, v, k, head, late, t), pv = At(s, v + ev, k, head, late, t);
    FxV2P o = MgEmit(FxToWorld(p), uv, k); o.nrm = normalize(FxDirToWorld(cross((ps - p) * sign(es), (pv - p) * sign(ev))) + 1e-9f);
    o.a = float4(s * head * radians(abs(gP[0].w)) * gP[0].x, v * gP[0].y, late, Prof(s)); o.b = float4(s, t, 0, 0); return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float l = i.a.x, d = i.a.y, late = i.a.z, s = i.b.x, v = i.uv.y, sd = float(i.iid) * 13.1f + gP[3].w * 7.3f, px = FxPxWorld(i.viewZ);
    // 材料に貼り付いた模様。流れの向きに長い。しきい値が上がると、穴 → 帯 → 切れ端になる
    const float wrp = FxNoise2(float2(l * 0.7f + sd, d * 2.3f)) - 0.5f, a1 = FxNoise2(float2(l * 0.50f + sd, d * 4.0f + wrp * 1.3f)), a2 = FxNoise2(float2(l * 1.25f + sd * 2.0f, d * 12.0f + wrp * 2.0f)), a3 = lerp(0.5f, FxNoise2(float2(l * 3.6f + sd, d * 33.0f + wrp * 3.0f)), saturate(1.4f - px * 60.0f));
    const float N = 0.52f * a1 + 0.31f * a2 + 0.17f * a3, th = 0.20f + 0.60f * pow(late, 0.8f) + 0.22f * v * v * v + 0.26f * pow(1.0f - s, 3.0f) + 0.10f * smoothstep(0.85f, 1.0f, s) + 0.25f * smoothstep(0.10f, 0.0f, v) * late, m = N - th;
    const float cov = smoothstep(0.0f, 0.012f + 2.5f * px, m) * FxSoft(i) * smoothstep(0.0f, 0.12f, i.a.w); if (cov <= 0.004f) discard;
    const float tk = saturate(m * 3.4f), hem = exp(-m / 0.018f), fold = a2 * 0.6f + a3 * 0.4f;                                          // 縁は縮んで厚くなり、すぐ内側は薄く透ける
    float3 n = normalize(i.nrm); const float3 V = MgToCam(i.wpos); if (dot(n, V) < 0.0f) n = -n; n = normalize(n + gCamRight.xyz * (a2 - 0.5f) * 0.9f + gCamUp.xyz * (a3 - 0.5f) * 0.6f);
    const float nv = saturate(dot(n, V)), rim = pow(1.0f - nv, 3.0f); float gl = 0.0f; [unroll] for (uint g = 0u; g < 2u; ++g) if (gOwnPos[g].w > 0.0f) gl += pow(saturate(dot(n, normalize(normalize(gOwnPos[g].xyz - i.wpos) + V))), 40.0f);
    const float dens = saturate(0.22f + 0.55f * tk + 0.45f * hem + 0.25f * rim), glow = gP[3].z * (0.30f + 0.70f * exp(-late * 2.2f));
    const float3 add = gColA.rgb * ((0.10f + 1.05f * fold * fold * fold) * (1.0f - 0.45f * tk) + 0.38f * hem + 0.4f * rim) * glow + gColC.rgb * (0.12f * hem * exp(-late * 3.0f) + min(gl, 1.0f) * 0.35f);
    const float a = cov * dens * gP[3].y; return FxMix(add * a, gColB.rgb, a);
}
