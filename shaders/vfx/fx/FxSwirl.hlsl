// FxSwirl.hlsl - 軸に巻き付いて昇る 1 本の炎。尾は細い筋、先へ行くほど幅が出て、上の縁と先端が炎の舌になってほどける。混ぜは add。
//   参考（MIT）: GLSL Studies (c) Gokay Aydogan  https://github.com/gokayfem/glsl-studies  vfx_animated/lib/10（column の外側の帯）, vfx_palette/lib/03
//               Nightglass Afterstrike (c) Kevin Ngo  https://github.com/kevintngo/nightglass-afterstrike  source/fx/glsl/brush.vert.glsl
//   格子: 192 x 12 x 本数（1 本がいちばん読みやすい）。p0 = 根元の半径 m, 上の半径 m, 高さ m, 巻く回数
//   p1 = 一番太い所の幅 m, 昇りきる秒, 尾が追いつく秒, 回る速さ（度/秒）   p2 = 外への傾き（0 = 縦）, 炎の細かさ, 0, 0
//   colorA = 炎, colorB = 薄い所, colorC = 一番熱い所（下の縁）
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    const float t = gTime.x - 0.12f * float(i.iid);
    if (t <= 0.0f) return FxCull();
    const float head = FxEaseOut(t / max(gP[1].y, 1e-3f)), k = saturate((t - gP[1].y * 0.5f) / max(gP[1].z, 1e-3f)), tail = 0.94f * k * k * (3.0f - 2.0f * k);
    const float s = lerp(min(tail, head), head, uv.x);
    const float a = s * gP[0].w * FX_TAU + float(i.iid) * FX_TAU / float(max(gGrid.z, 1u)) + radians(gP[1].w) * t;
    const float grow = saturate((head - tail) * 2.2f);
    const float prof = pow(uv.x, 1.15f) * (1.0f - 0.55f * smoothstep(0.80f, 1.0f, uv.x)) * grow;   // 尾は点、先へ向かって太る
    const float w = gP[1].x * prof * uv.y;                                                          // 下の縁を道に置き、上へ広げる
    const float rad = lerp(gP[0].x, gP[0].y, pow(s, 0.8f)) * (1.0f + 0.07f * sin(s * 6.0f - t * 2.4f)) + w * gP[2].x;
    const float y = s * gP[0].z + w + 0.05f * gP[1].x * sin(s * 15.0f - t * 5.0f) * uv.x;
    FxV2P o = FxEmit(float3(cos(a) * rad, y, sin(a) * rad), float3(cos(a), 0, sin(a)), uv, i.iid);
    o.a = float4(s * gP[0].w * FX_TAU * 0.5f * (gP[0].x + gP[0].y), w, prof, k);
    return o;
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float u = i.uv.x, v = i.uv.y, l = i.a.x, w = i.a.y, t = gTime.x, f = max(gP[2].y, 0.1f), id = float(i.iid) * 13.7f;
    // 炎の舌: 進む向きへ寝かせた縦長のノイズ。上（v = 1）と先端（u = 1）ほど削れる
    const float2 q = float2(l * 1.7f - w * 1.5f - t * 1.9f, w * 1.3f - t * 1.5f) * f;
    const float warp = FxNoise2(q * 1.3f + id) - 0.5f;
    const float n = FxFbm2(q * float2(1.6f, 1.0f) + warp * 0.9f + id, 4), n2 = FxFbm2(q * float2(4.4f, 1.6f) + warp * 1.8f + 7.0f + id, 3);
    const float tip = smoothstep(0.58f, 1.0f, u);
    const float cut = lerp(-0.12f, 0.70f, pow(v, 1.4f)) + 0.34f * tip + 0.30f * smoothstep(0.45f, 1.0f, i.a.w);
    const float dens = saturate((n + 0.35f * (n2 - 0.5f) - cut) * 2.3f);                           // 0 = 無い, 1 = 濃い
    const float hot = saturate(dens * 1.25f - 0.25f) * (1.0f - 0.65f * v);
    const float low = smoothstep(0.0f, 0.10f, v);                                                  // 下の縁を画素の幅より柔らかく
    float3 c = lerp(gColB.rgb, gColA.rgb, smoothstep(0.05f, 0.55f, dens)) * dens * 1.15f;
    c += gColC.rgb * hot * hot * 0.8f + gColA.rgb * smoothstep(0.56f, 0.80f, n2) * dens * 0.55f;
    const float ends = smoothstep(0.0f, 0.22f, u) * (1.0f - smoothstep(0.90f, 1.0f, u + 0.10f * (n - 0.5f)));
    const float3 vd = gCamPos.w > 0.5f ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz);
    const float turn = lerp(0.60f * pow(saturate(1.0f - v), 3.0f), 1.0f, smoothstep(0.0f, 0.55f, abs(dot(normalize(i.nrm), vd))));  // 真横を向く所は板の端が見えるので、下の縁だけ残す
    return FxAdd(c * low * ends * turn * (1.0f - smoothstep(0.72f, 1.0f, i.a.w)) * FxSoft(i));
}
