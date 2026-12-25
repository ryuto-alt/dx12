// FxInkStrand.hlsl - 筆の線の束でできた斬撃。紅の線と黒い墨の線が、少しずつ違う半径・高さ・長さで重なって弧になる（近くで見ても、1 本ずつの線と奥行きが見える）。刃先の 1 本だけが白く、すぐ紅へ冷める。最後は線がほどけ、かすれて切れる。混ぜは alpha
//   自作。弧の置き方と時刻は FxSlashInk と同じ。格子 [72,2] x 本数（0 = 刃先）
//   p0 = 半径 m, 一番太い所の幅 m, 始まりの角度（度）, 振る角度（度。符号 = 向き）
//   p1 = 振り切る秒, ほどけ始める秒, 消えるまでの秒, 前後のつぶれ（1 = 円）
//   p2 = 反り上がり m, 皿の反り（幅 1m あたり m）, 束の厚み m, 線の太さの半分の最大 m
//   p3 = 墨の線の割合 0..1, 刃先の太さの半分 m, ほどけて流れる幅 m, 形の種
//   p4 = ちぎれながら、振りの向きへ流れる角度（度）, 0, 0, 0。線は後ろの端から順に消え、短い切れ端になって飛ぶ
//   colorA = 紅, colorB = 墨, colorC = 刃先の芯
#include "FxMagic.hlsli"
uint Sd(uint s) { return s + uint(gP[3].w) * 613u; }
float Prof(float u) { return pow(max(sin(FX_PI * pow(saturate(u), 1.30f)), 0.0f), 0.75f) * (1.0f - pow(saturate(1.0f - (1.0f - u) / 0.60f), 1.35f)); }
struct St { float q, lift, u0, u1, r; };
float3 At(St k, uint id, float u, float head, float late, float t)
{
    const float us = lerp(k.u0, k.u1, u), pf = Prof(us) * pow(saturate(head * 1.12f), 1.5f), s = us * head, l = s * radians(abs(gP[0].w)) * gP[0].x;
    const float n1 = FxNoise2(float2(l * 0.9f + float(id) * 3.1f, t * 0.7f)) - 0.5f, n2 = FxNoise2(float2(l * 3.3f + float(id) * 1.7f, 4.0f + t * 1.3f)) - 0.5f;
    const float d = gP[0].y * pf * k.q + n1 * 0.10f * gP[0].y * saturate(k.q * 3.0f) * pf - late * gP[3].z * (0.35f + 0.9f * k.r) * (0.4f + n1 * 1.6f + n2 * 0.7f);
    const float rad = gP[0].x * (1.0f + 0.05f * late) - d, a = radians(gP[0].z + gP[0].w * s + sign(gP[0].w) * gP[4].x * late * (0.55f + 0.9f * k.r));
    return FxToWorld(float3(cos(a) * rad, (s - 0.5f) * gP[2].x + gP[2].y * d + (k.lift * pf + n2 * 0.35f * k.q * pf) * gP[2].z + late * gP[3].z * 0.7f * n2, sin(a) * rad * gP[1].w));
}
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint id = i.iid; const float r1 = FxRand(id, Sd(1u)), r2 = FxRand(id, Sd(2u)), r3 = FxRand(id, Sd(3u)), r4 = FxRand(id, Sd(4u)), r5 = FxRand(id, Sd(5u));
    const bool edge = id == 0u, ink = !edge && r5 < gP[3].x; const float t = gTime.x - (edge ? 0.0f : 0.022f * r1 * r1), T = max(gP[1].x, 1e-3f); if (t < 0.0f) return FxCull();
    St k; k.r = r2; k.q = edge ? 0.0f : 0.11f + pow(r1, 1.35f) * (ink ? 1.10f : 0.86f); k.lift = edge ? 0.0f : (r3 - 0.5f) * 2.0f; k.u0 = edge ? 0.10f : 0.02f + 0.50f * r4 * (0.3f + 0.7f * r1); k.u1 = edge ? 1.0f : 1.0f - (0.02f + 0.30f * r2) * (0.35f + r1);
    const float head = max(MgHead((t + 0.006f) / T), 0.02f), late = saturate((t - gP[1].y - 0.35f * gP[1].z * (1.0f - r1) * r2) / max(gP[1].z * 0.65f, 1e-3f)), u = uv.x, x = uv.y * 2.0f - 1.0f; if (late >= 1.0f) return FxCull();
    if (!edge) { const float eat = late * (0.35f + 0.6f * r3); k.u0 = lerp(k.u0, k.u1, eat); }   // 後ろの端が、先を追いかけて縮む
    const float3 c = At(k, id, u, head, late, t), n = At(k, id, u + (u > 0.5f ? -0.01f : 0.01f), head, late, t), tg = normalize((n - c) * (u > 0.5f ? -1.0f : 1.0f) + 1e-7f);
    const float us = lerp(k.u0, k.u1, u), young = exp(-t * 15.0f), w = (edge ? gP[3].y * (0.45f + 1.3f * young) * lerp(1.0f, 0.4f, late) : gP[2].w * (0.10f + 0.90f * r3 * r3 * r3) * (ink ? 1.25f : 1.0f)) * pow(max(sin(FX_PI * pow(u, edge ? 1.6f : 1.0f)), 0.0f), 0.65f) * (0.35f + 0.65f * Prof(us)) * gLook.w;
    const float vz = dot(c - gCamPos.xyz, gCamFwd.xyz); if (vz < 0.05f) return FxCull(); const float2 th = FxThin(w, vz);
    FxV2P o = MgEmit(c + FxRibbonSide(c, tg) * (x * th.x * (edge ? 3.0f : 1.35f)), uv, id); o.nrm = normalize(cross(tg, FxRibbonSide(c, tg)));
    o.a = float4(us * head * radians(abs(gP[0].w)) * gP[0].x, x * (edge ? 3.0f : 1.35f), th.y, FxPxWorld(vz) / th.x); o.b = float4(edge ? 2.0f : ink ? 1.0f : 0.0f, t - MgPassed(us * head, T), late, th.x);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float l = i.a.x, x = i.a.y, kind = i.b.x, age = max(i.b.y, 0.0f), late = i.b.z, sd = float(i.iid) * 7.31f, px = i.a.w, soft = FxSoft(i) * MgSoftFloor(i, 0.05f), young = exp(-age * 30.0f);
    if (kind > 1.5f)                                                                      // 刃先: 白は 1〜2 コマだけ。芯の外は紅
    {
        const float core = exp(-pow(abs(x) / 0.62f, 3.0f)), halo = FxBell(x / 1.25f) - 0.05f; if (halo <= 0.0f) discard;
        const float cut = smoothstep(late * 1.25f - 0.15f, late * 1.25f + 0.05f, FxNoise2(float2(l * 7.0f, 3.0f)) * 0.7f + 0.3f * FxNoise2(float2(l * 23.0f, 9.0f)) + 0.02f);
        const float3 c = lerp(gColA.rgb * 2.6f, gColC.rgb * (1.8f + 4.5f * young + 1.6f * exp(-age * 12.0f)), core * (0.35f + 0.65f * exp(-age * 9.0f))) * (core + 0.35f * halo);
        return FxMix(c * i.a.z * cut * soft, gColA.rgb * 0.5f, core * 0.85f * cut * soft * i.a.z);
    }
    // 1 本の線: 筆の毛の筋。端へ行くほど、古いほど、かすれる
    const float ed = saturate((1.0f - abs(x)) / max(px, 1e-3f) + 0.5f), wpx = i.b.w, hair = FxNoise2(float2(l * 2.4f + sd, x * 3.1f + sd)) * 0.55f + lerp(0.5f, FxNoise2(float2(l * 5.5f, x * 8.0f + sd * 2.0f)), saturate(1.4f - px * 5.0f)) * 0.45f;
    const float along = i.uv.x, dry = 0.30f * abs(x) * abs(x) + 0.60f * pow(1.0f - along, 2.5f) + 0.35f * pow(along, 6.0f) + 0.95f * late * (0.6f + 0.4f * late) - 0.12f, chop = late > 0.0f ? smoothstep(0.02f, 0.45f, late) * 1.25f * FxNoise2(float2(l * (2.2f + 2.6f * frac(sd)) + sd * 3.0f, 13.0f)) : 0.0f, m = hair - dry * 0.80f - chop * 0.62f, cov = smoothstep(0.0f, 0.05f + 0.30f * px, m) * ed * i.a.z * soft; if (cov <= 0.004f) discard;
    const float3 N = normalize(i.nrm); const float round_ = sqrt(saturate(1.0f - 0.80f * x * x)), burn = exp(-max(m, 0.0f) / 0.045f) * (1.0f - late * 0.5f);
    if (kind > 0.5f)                                                                      // 墨: 遮って暗くする。濡れた照りと、かすれた縁の細い紅だけ
    {
        const float gl = pow(saturate(1.0f - abs(x + 0.35f)), 6.0f) * smoothstep(0.45f, 0.8f, hair); const float3 lit = gColB.rgb + (FxAmbient(float3(0, 1, 0)) * 0.05f + FxOwnLight(i.wpos) * 0.012f) * gl;
        return FxMix(gColA.rgb * burn * (0.16f + 0.9f * young) * cov, lit, cov * 0.97f);
    }
    const float3 body = gColA.rgb * (0.12f + 1.05f * hair * hair + 0.22f * young) * (0.35f + 0.65f * round_);                                                // 紅: 不透明。中は深く、毛の筋と縁が明るい
    return FxMix((body + gColA.rgb * burn * (0.8f + 0.7f * young) + float3(1.3f, 0.14f, 0.05f) * young * hair * 0.45f * round_) * cov, gColA.rgb * 0.10f, cov * 0.95f);
}
