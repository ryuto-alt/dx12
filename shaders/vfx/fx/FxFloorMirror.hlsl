// FxFloorMirror.hlsl - 濡れた床への映り込みの合成（.uvfx の floorMirror。src/renderer/vfx/VfxLayers.cpp の DrawMirror が、鏡像を半解像度で描いた後に全画面で 1 回呼ぶ）。
//   床 = 高さ p0.x の水平面のすぐ近くで、上を向いた面。ちょうどその高さの面（水たまり）は鏡、少し上の面（濡れた床）は縦に伸びたにじみになる。
//   gWorld = NDC → ワールド, p0 = 面の高さ, 強さ, proj._11, proj._22, gSrv.x = 深度, gSrv.y = 3D ノイズ, gSrv.z = 鏡像（色 + 透過率）
#include "FxCommon.hlsli"

struct V2P { float4 pos : SV_POSITION; };

V2P VSMain(uint vid : SV_VertexID)
{
    V2P o;
    o.pos = float4(vid == 1u ? 3.0f : -1.0f, vid == 2u ? -3.0f : 1.0f, 0.0f, 1.0f);
    return o;
}

float3 WorldAt(int2 px)
{
    Texture2D<float> t = ResourceDescriptorHeap[gSrv.x];
    const float d = t.Load(int3(clamp(px, 0, int2(gScreen.xy) - 1), 0));
    const float2 ndc = float2((px.x + 0.5f) * gScreen.z * 2.0f - 1.0f, 1.0f - (px.y + 0.5f) * gScreen.w * 2.0f);
    const float4 w = mul(float4(ndc, d, 1.0f), gWorld);
    return d >= 1.0f ? 1e9f : w.xyz / w.w;
}

float4 PSMain(V2P i) : SV_Target
{
    const int2 px = int2(i.pos.xy);
    const float3 p = WorldAt(px);
    const float h = p.y - gP[0].x;
    if (abs(h) > 0.05f) discard;
    // 面の向き（近い側の隣の画素から。物の縁で狂わない）
    const float3 xa = WorldAt(px + int2(1, 0)) - p, xb = p - WorldAt(px - int2(1, 0));
    const float3 ya = WorldAt(px + int2(0, 1)) - p, yb = p - WorldAt(px - int2(0, 1));
    const float3 c = cross(dot(ya, ya) < dot(yb, yb) ? ya : yb, dot(xa, xa) < dot(xb, xb) ? xa : xb);
    const float ny = abs(c.y) * rsqrt(max(dot(c, c), 1e-20f));
    if (ny < 0.75f) discard;

    const float3 toCam = gCamPos.xyz - p;
    const float dist = length(toCam);
    const float viewZ = max(dot(-toCam, gCamFwd.xyz), 0.05f);
    const float puddle = 1.0f - smoothstep(0.0006f, 0.0022f + viewZ * viewZ * 6e-6f, abs(h));
    // 水面のさざ波と、床のざらつき
    const float3 q = float3(p.x, gTime.x * 0.05f, p.z);
    const float2 r0 = FxNoise3(q * float3(0.35f, 1.0f, 0.35f), 0.0f).ga - 0.5f;
    const float2 r1 = FxNoise3(p.xzx * float3(0.9f, 0.9f, 0.0f) + 0.37f, 0.0f).ga - 0.5f;
    const float2 slope = lerp(r1 * 0.10f, r0 * 0.022f, puddle);
    const float3 n = normalize(float3(slope.x, 1.0f, slope.y));
    const float nov = saturate(dot(n, toCam) / dist);
    const float fres = 0.02f + 0.98f * pow(1.0f - nov, 5.0f);

    // 鏡像は同じ画素の場所にある。面の傾きの分だけずらす（映る物までの距離は約 3 m とみなす）
    const float reach = 3.0f / (viewZ + 3.0f);
    const float2 right = normalize(gCamRight.xz), fwd = normalize(gCamFwd.xz + 1e-5f);
    const float2 uv = (px + 0.5f) * gScreen.zw
                    + float2(dot(slope, right) * gP[0].z, dot(slope, fwd) * gP[0].w) * reach * float2(0.5f, 0.9f);
    Texture2D<float4> mir = ResourceDescriptorHeap[gSrv.z];
    const float2 blur = lerp(float2(0.030f, 0.115f), float2(0.0012f, 0.0040f), puddle) * reach * gP[0].zw;
    const uint n0 = FxPcg(uint(px.x) + FxPcg(uint(px.y) + FxPcg(uint(gTime.y))));
    const float rot = float(n0 >> 8) * (FX_TAU / 16777216.0f);
    const uint taps = puddle > 0.98f ? 4u : 14u;
    float4 sum = 0.0f; float wsum = 0.0f;
    for (uint k = 0u; k < taps; ++k)
    {
        const float rr = sqrt((k + 0.5f) / taps), a = rot + k * 2.39996323f;
        const float wt = exp(-2.0f * rr * rr);
        const float4 s = mir.SampleLevel(gFxClamp, uv + float2(cos(a), sin(a)) * rr * blur, 0.0f);
        sum += float4(min(s.rgb, 24.0f), 1.0f - s.a) * wt; wsum += wt;   // 明るい点 1 つが、にじみ全体を白くしないように頭を抑える
    }
    sum /= wsum;
    // 濡れた床は水の膜がまだらで、水たまりより弱い
    const float film = lerp(saturate(0.30f + 1.3f * r1.x + 0.6f * r0.y), 1.0f, puddle);
    const float k0 = fres * film * gP[0].y;
    return float4(sum.rgb * k0, saturate(sum.a * k0));
}
