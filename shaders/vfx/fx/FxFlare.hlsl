// FxFlare.hlsl - 光の芯と放射の筋（当たり・溜め・斬撃の先端・稲妻の節）。カメラを向く四角 1 枚。混ぜは add。
//   考え方: Nightglass Afterstrike (c) Kevin Ngo, MIT  https://github.com/kevintngo/nightglass-afterstrike  source/fx/emitter.mjs の flash
//   格子: 1 x 1。p0 = 半径 m, 筋の数（0 = なし）, 筋の強さ, 横長の光条の強さ
//   p1 = 芯の大きさ（半径に対する割合）, 筋が回る速さ（度/秒）, 手前へ寄せる m, 大きさの伸び（終わりの倍率 - 1）
//   p2 = 動かす道 1: 円弧の半径 m, 始まりの角度, 振る角度, 振り切る秒（FxSlashArc の先端に付ける。0 = 動かない）
//   p3 = 前後のつぶれ, 反り上がり m, 筋の形（0 = 不揃いで間に短い筋, 1 = 等間隔で長短が交互）, 筋の太さの倍率（0 = 1）
//   colorA = まわりの光, colorB = 筋, colorC = 芯
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    float3 c = 0.0f;
    if (gP[2].x > 0.0f)
    {
        const float s = 1.0f - pow(1.0f - saturate(gTime.x / max(gP[2].w, 1e-3f)), 2.6f), a = radians(gP[2].y + gP[2].z * s);
        c = float3(cos(a) * gP[2].x, (s - 0.5f) * gP[3].y, sin(a) * gP[2].x * gP[3].x);
    }
    float3 w = FxToWorld(c);
    const float3 toCam = gCamPos.w > 0.5f ? -gCamFwd.xyz : normalize(gCamPos.xyz - w);
    w += toCam * gP[1].z;
    const float r = gP[0].x * gLook.w * (1.0f + gP[1].w * FxEaseOut(gTime.y));
    FxV2P o = (FxV2P)0;
    o.viewZ = dot(w - gCamPos.xyz, gCamFwd.xyz);
    o.wpos  = w + FxBillboard(uv, r, r);
    o.pos   = mul(float4(o.wpos, 1.0f), gViewProj);
    o.uv    = uv * 2.0f - 1.0f;
    o.iid   = i.iid;
    return o;
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float2 p = i.uv;
    const float r = length(p), win = saturate(1.0f - r * r), w2 = win * win;
    const float core = FxBell(r / max(gP[1].x, 1e-3f));
    float3 c = gColA.rgb * (exp(-r * 7.0f) * 0.9f + exp(-r * 2.8f) * 0.10f) * w2 + gColC.rgb * (core * 3.0f + exp(-r * 22.0f)) * w2;
    if (gP[0].y > 0.5f)
    {
        const float a = atan2(p.y, p.x + 1e-7f) / FX_TAU + gTime.x * gP[1].y / 360.0f, n = round(gP[0].y);
        float3 s = 0.0f;
        const bool even = gP[3].z > 0.5f; const float wide = gP[3].w > 0.0f ? gP[3].w : 1.0f;
        [unroll] for (int k = 0; k < 2; ++k)      // 長い筋と、間を埋める短い筋
        {
            const float m = k == 0 ? n : n * 2.0f + 1.0f, x = frac(a * 1.0f) * m, id = floor(x);
            const float h = FxRand(uint(id) + uint(k) * 97u, 11u), h2 = FxRand(uint(id) + uint(k) * 97u, 12u);
            const float off = (frac(x) - 0.5f - (even ? 0.0f : h - 0.5f) * 0.5f) * FX_TAU / m * r;          // 筋の中心からの距離（四角の半分 = 1）
            const float len = k == 0 ? (even ? (frac(id * 0.5f) < 0.25f ? 1.0f : 0.52f) : 0.55f + 0.45f * h2) : 0.25f + 0.35f * h2;
            const float px = length(fwidth(p)), ww = 0.010f * wide * saturate(1.0f - r / len) + 0.001f;
            s += FxBell(off / max(ww, px * 0.7f)) * min(1.0f, ww / (px * 0.7f)) * pow(saturate(1.0f - r / len), 1.5f) * (k == 0 ? 1.0f : (even ? 0.0f : 0.45f));
        }
        c += (gColB.rgb * s + gColC.rgb * s * s * 0.5f) * gP[0].z * smoothstep(0.0f, 0.08f, r);
    }
    c += lerp(gColA.rgb, gColC.rgb, 0.4f) * gP[0].w * FxBell(p.y / 0.016f) * pow(saturate(1.0f - abs(p.x)), 2.5f);
    return FxAdd(c * FxSoft(i));
}
