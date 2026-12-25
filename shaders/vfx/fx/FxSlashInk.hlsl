// FxSlashInk.hlsl - 墨の斬撃。外の縁だけが白熱し、中は赤、内側は黒赤の筆の筋になってほどけ、尾からしきい値で食われて消える。混ぜは alpha（premultiplied）。
//   自作。帯の置き方（弧と角度の決め方）は FxSlashArc と同じ。
//   格子: 128 x 12 x 3（0 = 下に敷く墨の影, 1 = 本体, 2 = 外側を走る細い刃）。弧はローカルの XZ 平面（+Z が前、+X が 0 度、+Z が 90 度）
//   p0 = 半径 m, 一番太い所の幅 m, 始まりの角度（度）, 振る角度（度。符号 = 向き）
//   p1 = 振り切る秒, 食われ始める秒, 食われ終わるまでの秒, 前後のつぶれ（1 = 円）
//   p2 = 反り上がり m（弧の両端の高さの差）, 皿の反り（幅 1m あたり m）, 筋の細かさ（1 = 標準）, 墨の濃さ 0..1
//   p3 = 当たりの太り（0.4 = 1.4 倍から締まる）, 白熱する縁の厚み m, 外へもれる光の幅 m, 床となじむ高さ m
//   p4 = 食われる間に振った向きへ流れる角度（度）, 0, 0, 0
//   colorA = 主な赤, colorB = 墨（遮る色）, colorC = 縁の芯
#include "FxMagic.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    const uint k = i.iid;
    const float t = gTime.x - (k == 0u ? 0.012f : 0.0f), T = max(gP[1].x, 1e-3f);
    if (t < 0.0f) return FxCull();
    const float head = max(MgHead((t + 0.006f) / T), 0.02f), u = uv.x, s = u * head;
    const float late = saturate((t - gP[1].y) / max(gP[1].z, 1e-3f));
    const float prof = pow(max(sin(FX_PI * pow(u, 1.35f)), 0.0f), 0.75f) * pow(saturate(head * 1.12f), 1.6f) * (1.0f - pow(saturate(1.0f - (1.0f - u) / 0.72f), 1.25f));   // 先は細い一点に絞る
    const float3 kw = float3(1.22f, 1.0f, 0.16f), kr = float3(0.965f, 1.0f, 1.075f - 0.10f * u), ky = float3(-0.07f, 0.0f, 0.035f);
    const float punch = 1.0f + gP[3].x * exp(-max(t - T * 0.6f, 0.0f) * 20.0f);
    const float w = gP[0].y * kw[k] * prof * punch * lerp(1.0f, 0.80f, late);
    const float marg = gP[3].z * 3.0f * prof + 0.004f;
    const float d = lerp(-marg, w, uv.y);                                                 // 外の縁からの距離。負 = 外へもれる光
    const float rad = gP[0].x * kr[k] * (1.0f + 0.05f * late) - d;
    const float a = radians(gP[0].z + gP[0].w * s + sign(gP[0].w) * gP[4].x * late * late * (0.35f + 0.65f * s));
    FxV2P o = FxEmit(float3(cos(a) * rad, (s - 0.5f) * gP[2].x + gP[2].y * d + ky[k], sin(a) * rad * gP[1].w), float3(0, 1, 0), uv, k);
    o.a = float4(s * radians(abs(gP[0].w)) * gP[0].x, d, w, s);
    o.b = float4(u, t, t - MgPassed(s, T), prof);
    return o;
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float l = i.a.x, d = i.a.y, w = max(i.a.z, 1e-3f), s = i.a.w, u = i.b.x, t = i.b.y, age = max(i.b.z, 0.0f), prof = i.b.w;
    const float v = max(d, 0.0f) / w, F = gP[2].z, seed = float(i.iid) * 13.7f + gLook.z * 31.0f;
    const float pw = FxPxWorld(i.viewZ) / max(abs(dot(normalize(i.nrm), MgToCam(i.wpos))), 0.35f);   // 1 画素の実寸。fwidth は 2x2 画素ごとに変わり、細い筋が点線になる
    const float px = pw, inside = saturate(d / px + 0.5f);
    // 筆の筋: 太さの方向に細かく、弧に沿って長い。先と尾で束ねられ、途中で割れる
    const float bend = FxNoise2(float2(l * 1.2f + seed, v * 2.6f)) - 0.5f;
    const float vq = v + bend * 0.20f * min(1.0f, 0.55f / w) + 0.10f * (1.0f - u);
    const float n1 = MgFbmW(float2(l * 0.60f * F - t * 0.5f + seed, vq * 8.0f * F), 4, 2.4f, 8.0f * F * px / w);
    const float n2 = MgFbmW(float2(l * 1.40f * F - t * 0.9f + seed * 2.0f, vq * 27.0f * F), 3, 2.2f, 27.0f * F * px / w);
    const float n3 = MgFbmW(float2(l * 2.3f + seed, d * 4.2f - seed), 3, 2.2f, 4.2f * px);
    const float N = saturate((0.42f * n1 + 0.30f * n2 + 0.28f * n3 - 0.5f) * 1.45f + 0.5f);
    // しきい値: 内側ほど、尾ほど、古いほど高い。残るのは筋だけ
    const float lf = saturate((t - gP[1].y - s * 0.62f * gP[1].z) / max(gP[1].z * 0.38f, 1e-3f));
    const float th = 1.12f * pow(saturate(v), 1.35f) + 1.22f * lf * (0.55f + 0.45f * lf) + 0.38f * pow(1.0f - u, 3.0f) - 0.06f - 0.62f * smoothstep(0.38f, 0.66f, u) * (1.0f - lf) * saturate(1.15f - v);
    const float m = N - th, aa = 0.035f + 4.5f * px / w, cov = smoothstep(0.0f, aa * 1.4f, m) * inside;
    const float burn = cov * exp(-max(m, 0.0f) / 0.055f);                                 // 食われた縁が燃える
    const float young = exp(-age * 16.0f), cool = saturate(age * 2.2f);
    const float ew = gP[3].y * (0.25f + 0.95f * prof) * (0.55f + 0.9f * n1) * (1.0f + 1.4f * young) * lerp(1.0f, 0.4f, lf);
    const float dd = max(d, 0.0f), edge = exp(-pow(dd / max(ew, px), 1.6f)) * min(1.0f, ew / px * 1.2f), fringe = exp(-dd / (ew * 3.4f));
    const float outG = d < 0.0f ? exp(d / max(gP[3].z * prof, 1e-3f)) * smoothstep(0.0f, 0.25f, i.uv.y * (1.0f + gP[3].z)) : 1.0f;
    const float zone = 1.0f - smoothstep(0.06f, 0.62f, v + 0.34f * (n1 - 0.5f) + 0.30f * cool);   // 赤い所
    const float strand = smoothstep(0.55f, 0.85f, n2);
    const float3 hotRed = lerp(gColA.rgb, gColC.rgb * float3(1.0f, 0.45f, 0.25f), 0.45f);

    float3 add = gColA.rgb * zone * (0.10f + 0.62f * strand * n1 * 1.6f + 0.55f * young * (0.3f + n1));
    add += gColA.rgb * burn * (0.35f + 0.9f * (1.0f - v)) * (1.0f - 0.55f * lf);
    add += gColA.rgb * strand * (1.0f - zone) * 0.22f;                                    // 墨の中にも細い赤い筋
    add += hotRed * fringe * (0.40f + 0.7f * young);
    add += gColC.rgb * edge * (1.3f + 2.4f * young) * lerp(1.0f, 0.30f, cool) * (0.35f + 0.65f * smoothstep(0.15f, 0.75f, u));
    add *= cov;
    add += (hotRed * 0.8f + gColC.rgb * young) * (1.0f - inside) * outG * outG * (1.0f - lf) * smoothstep(0.0f, 0.3f, prof) * 0.55f;
    float ink = cov * gP[2].w;
    if (i.iid == 0u) { ink = saturate(cov * 2.2f) * gP[2].w; add *= 0.16f; ink *= 0.85f * smoothstep(0.97f, 0.80f, u); }
    if (i.iid == 2u) { add *= 0.8f * smoothstep(0.10f, 0.55f, u); ink *= 0.30f; }
    const float k = FxSoft(i) * MgSoftFloor(i, max(gP[3].w, 0.02f)) * smoothstep(0.0f, 0.10f, prof);
    return FxMix(add * k, gColB.rgb, ink * k);
}
