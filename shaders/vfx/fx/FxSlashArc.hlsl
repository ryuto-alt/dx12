// FxSlashArc.hlsl - 三日月の斬撃の「面」。外の縁が鋭く明るく、内側へ流れの筋になってちぎれる。混ぜは alpha（premultiplied）。
//   参考（どちらも MIT。写しではなく、帯の形と時間の進め方を組み直した）:
//     Nightglass Afterstrike (c) Kevin Ngo  https://github.com/kevintngo/nightglass-afterstrike  source/fx/silk.mjs, glsl/brush.*.glsl
//     GLSL Studies (c) Gokay Aydogan        https://github.com/gokayfem/glsl-studies  vfx_palette/01, vfx_animated/05
//   格子: 120 x 10。弧はローカルの XZ 平面（+Z が前、+X が 0 度、+Z が 90 度）。FxSlashThread と p0・p1 を同じにすると重なる。
//   p0 = 半径 m, 一番太い所の幅 m, 始まりの角度（度）, 振る角度（度。符号 = 向き）
//   p1 = 振り切る秒, 余韻の秒, 前後のつぶれ（1 = 円）, 反り上がり m（弧の両端の高さの差）
//   p2 = 皿の反り（幅 1m あたり m）, 筋の細かさ（1 = 標準）, 広がり（余韻で半径が増える割合）, 遮る濃さ 0..1
//   colorA = 主な色, colorB = 奥の暗い色, colorC = 縁の芯
#include "FxCommon.hlsli"

float2 SlashSpan(float t)   // x = 尾, y = 頭（0..1）。頭は一瞬で走り、尾は遅れて追いつく
{
    const float x = saturate(t / max(gP[1].x, 1e-3f));
    const float head = 1.0f - pow(1.0f - x, 2.6f);
    const float k = saturate((t - gP[1].x * 0.55f) / max(gP[1].x * 0.45f + gP[1].y, 1e-3f));
    return float2(0.80f * k * k * (3.0f - 2.0f * k), max(head, 0.02f));
}
float3 SlashPoint(float s, float rad, float y)
{
    const float a = radians(gP[0].z + gP[0].w * s);
    return float3(cos(a) * rad, (s - 0.5f) * gP[1].w + y, sin(a) * rad * gP[1].z);
}

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    const float2 sp = SlashSpan(gTime.x);
    const float u = uv.x, s = lerp(sp.x, sp.y, u);
    const float late = saturate((gTime.x - gP[1].x) / max(gP[1].y, 1e-3f));
    const float grow = saturate((sp.y - sp.x) * 1.8f);                                    // 短い間は細い
    const float prof = pow(u, 0.72f) * pow(saturate(1.0f - u), 0.36f) * 1.66f * grow;
    const float in_  = (1.0f - uv.y) * gP[0].y * prof;                                    // 外の縁からの距離
    const float rad  = gP[0].x * (1.0f + gP[2].z * FxEaseOut(late)) - in_;
    FxV2P o = FxEmit(SlashPoint(s, rad, gP[2].x * in_), float3(0, 1, 0), uv, i.iid);
    o.a = float4(s * radians(abs(gP[0].w)) * gP[0].x, in_, prof, late);                   // x = 弧に沿った長さ m
    return o;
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
    const float u = i.uv.x, v = i.uv.y, l = i.a.x, prof = i.a.z, late = i.a.w, t = gTime.x;
    const float d = i.a.y;                                                               // 外の縁からの距離 m
    const float f = gP[2].y;
    // 筋は弧に沿って長い。置いた所に残りながら、少しだけ進む向きへ流れる
    const float warp = FxNoise2(float2(l * 1.7f - t * 1.3f, d * 5.0f)) - 0.5f;
    const float n  = FxFbm2Px(float2(l * 1.15f * f - t * 2.2f, d * 15.0f * f + warp * 1.7f), 4);
    const float n2 = FxFbm2Px(float2(l * 2.6f * f - t * 4.0f + 9.0f, d * 34.0f * f + warp * 3.4f), 3);
    const float age = saturate((1.0f - u) * 0.62f + late * 0.72f);                       // 古いほどちぎれる
    const float cut = lerp(0.02f, 0.72f, age) + (1.0f - v) * 0.20f;
    const float mass = smoothstep(cut, cut + 0.26f, n + 0.16f * v);
    const float strand = smoothstep(0.52f, 0.78f, n2) * mass;
    const float rim  = saturate(1.0f - smoothstep(0.0f, 0.055f, d));                      // 縁の幅の光
    const float px   = max(fwidth(d), 1e-5f);
    const float edge = FxBell((d - 0.012f) / max(0.012f, px)) * min(1.0f, 0.012f / px);
    const float head = smoothstep(0.55f, 0.97f, u);
    const float ends = smoothstep(0.0f, 0.24f, u) * (1.0f - smoothstep(lerp(0.985f, 0.45f, smoothstep(0.0f, 0.55f, late)) - 0.10f * late * n, 1.0f, u));
    const float inner = smoothstep(0.0f, 0.22f, v);                                       // 内側の端を溶かす
    const float fade = 1.0f - smoothstep(0.35f, 1.0f, late);
    const float heat = pow(v, 1.7f);

    float3 c = lerp(gColB.rgb, gColA.rgb, saturate(heat * 0.8f + n * 0.5f)) * mass * (0.22f + 0.70f * heat + 0.30f * head) * (0.55f + 0.9f * n);
    c += gColA.rgb * strand * (0.55f + 1.5f * heat);
    c += lerp(gColA.rgb, gColC.rgb, 0.18f + 0.6f * head) * rim * mass * (0.5f + 1.2f * head);
    c += gColC.rgb * edge * (0.45f + 2.4f * head) * smoothstep(0.0f, 0.35f, mass + 0.3f * head) * (1.0f - late * 0.8f);
    const float outer = smoothstep(0.0f, lerp(0.002f, 0.20f, smoothstep(0.05f, 0.7f, late)), d);   // 余韻では外の縁も溶かす
    const float k = ends * inner * outer * fade * FxSoft(i) * FxSoftFloor(i, 0.35f) * smoothstep(0.0f, 0.12f, prof);
    return FxMix(c * k, gColB.rgb * 0.10f, mass * k * gP[2].w * (0.35f + 0.65f * heat));
}
