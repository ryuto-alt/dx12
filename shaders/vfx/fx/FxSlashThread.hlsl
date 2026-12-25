// FxSlashThread.hlsl - 斬撃に絡む細い糸の束。カメラを向く帯なので、斬撃の面が真横になっても線が残る。混ぜは add。
//   参考: Nightglass Afterstrike (c) Kevin Ngo, MIT  https://github.com/kevintngo/nightglass-afterstrike  source/fx/glsl/brush.vert.glsl（layer 1）
//   格子: 96 x 2 x 糸の本数。p0・p1・p2.z は FxSlashArc と同じ。
//   p0 = 半径 m, 幅 m, 始まりの角度（度）, 振る角度（度）   p1 = 振り切る秒, 余韻の秒, 前後のつぶれ, 反り上がり m
//   p2 = 半径方向の散り m, 高さの散り m, 広がり, 波の大きさ m   p3 = 糸の太さ 最小 m, 最大 m, 内側への片寄り 0..1, 0
#include "FxCommon.hlsli"

FxV2P EmitWorld(float3 w, float2 uv, uint iid)
{
    FxV2P o = (FxV2P)0;
    o.wpos = w; o.pos = mul(float4(w, 1.0f), gViewProj); o.uv = uv;
    o.viewZ = dot(w - gCamPos.xyz, gCamFwd.xyz); o.iid = iid;
    return o;
}
float2 SlashSpan(float t)
{
    const float x = saturate(t / max(gP[1].x, 1e-3f));
    const float head = 1.0f - pow(1.0f - x, 2.6f);
    const float k = saturate((t - gP[1].x * 0.55f) / max(gP[1].x * 0.45f + gP[1].y, 1e-3f));
    return float2(0.80f * k * k * (3.0f - 2.0f * k), max(head, 0.02f));
}
float3 ThreadPoint(float u, float2 sp, uint id)
{
    const float r0 = FxRand(id, 1u), r1 = FxRand(id, 2u), r2 = FxRand(id, 3u);
    const float k = r2 * 40.0f, t = gTime.x;
    const float lag = 0.10f * r0 * (1.0f - u);
    const float s = lerp(sp.x + lag, sp.y - 0.015f * r1, u);
    const float late = saturate((t - gP[1].x) / max(gP[1].y, 1e-3f));
    const float open_ = lerp(pow(saturate(1.0f - u), 0.8f) * 0.85f + 0.15f, 1.0f, late * 0.7f);                    // 頭では束ね、尾で開く
    const float wave = sin(s * 9.0f + k + 4.0f * t) * 0.65f + sin(s * 17.0f + k * 1.7f + 3.0f * t) * 0.35f;
    const float dr = ((r0 - gP[3].z) * gP[2].x + wave * gP[2].w) * open_ * (0.6f + 0.9f * late);
    const float dy = ((r1 - 0.5f) * gP[2].y + 0.5f * gP[2].w * sin(s * 6.0f + k + 2.0f * t)) * open_ * (0.6f + 0.9f * late);
    const float rad = gP[0].x * (1.0f + gP[2].z * FxEaseOut(late)) + dr;
    const float a = radians(gP[0].z + gP[0].w * s);
    return float3(cos(a) * rad, (s - 0.5f) * gP[1].w + dy, sin(a) * rad * gP[1].z);
}

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    const float2 sp = SlashSpan(gTime.x);
    const float3 p0 = FxToWorld(ThreadPoint(uv.x, sp, i.iid));
    const float  e  = uv.x > 0.5f ? -0.01f : 0.01f;
    const float3 p1 = FxToWorld(ThreadPoint(uv.x + e, sp, i.iid));
    const float  r  = FxRand(i.iid, 4u);
    const float  taper = pow(saturate(uv.x), 0.6f) * pow(saturate(1.0f - uv.x), 0.25f) * 1.3f;
    const float  w  = lerp(gP[3].x, gP[3].y, r * r * r) * gLook.w * taper;
    const float  px = FxPxWorld(dot(p0 - gCamPos.xyz, gCamFwd.xyz));
    const float  ww = max(w, px);
    // 帯は芯の 3 倍の幅。芯は 1 画素より細くしない（足りないぶんは薄くする）
    FxV2P o = EmitWorld(p0 + FxRibbonSide(p0, (p1 - p0) * sign(e)) * ((uv.y * 2.0f - 1.0f) * ww * 3.0f), uv, i.iid);
    o.a = float4(w / max(ww, 1e-6f), FxRand(i.iid, 5u), r, saturate((gTime.x - gP[1].x) / max(gP[1].y, 1e-3f)));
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
    const float x = (i.uv.y * 2.0f - 1.0f) * 3.0f, u = i.uv.x, late = i.a.w;
    const float win = saturate(1.0f - x * x / 9.0f);
    const float core = FxBell(x), glow = win * win * 0.16f;
    const float broken = smoothstep(0.20f, 0.62f, FxNoise2(float2(u * 11.0f - gTime.x * 3.0f, i.a.y * 71.0f)) + 0.35f * u - 0.25f * late);
    const float fade = (1.0f - smoothstep(0.25f + 0.5f * i.a.y, 1.0f, late)) * smoothstep(0.0f, 0.12f, u) * (1.0f - smoothstep(lerp(0.97f, 0.35f + 0.45f * i.a.y, smoothstep(0.0f, 0.5f, late)), 1.0f, u));
    const float hot = smoothstep(0.6f, 1.0f, u);
    const float3 c = lerp(gColA.rgb, gColB.rgb, saturate((1.0f - u) * 1.1f * i.a.y)) * (core + glow) + gColC.rgb * core * core * hot * 0.9f;
    return FxAdd(c * broken * fade * i.a.x * (0.35f + 0.9f * i.a.z + 0.5f * hot) * FxSoft(i) * FxSoftFloor(i, 0.30f));
}
