// FxGroundShock.hlsl - 爆風が床を走る、速くて薄い輪。床の埃が一瞬だけ持ち上がり、通り過ぎた所は放射状の筋になってすぐ消える。深度から床の位置を戻して貼る。
//   自作。格子 [1,1], blend alpha, resolution full, softDistance 0, order は炎と煙より小さく
//   p0 = x 届く半径 m, y 輪の幅 m, z 走る速さ（1/秒。大きいほど一瞬で届く）, w 濃さ 0..1
//   p1 = x 後ろに引く筋の長さ m, y 熱を帯びた明るさ（出だしだけ）
//   colA.rgb = 熱を帯びた色, colB.rgb = 埃の色（アルベド）
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float R = gP[0].x * 1.15f;
    float2 mn = 1e9f, mx = -1e9f; float zMin = 1e9f, zMax = -1e9f;
    for (uint k = 0u; k < 8u; ++k)
    {
        const float3 d = FxToWorld(float3((k & 1u) ? R : -R, (k & 2u) ? 0.35f : -0.25f, (k & 4u) ? R : -R)) - gCamPos.xyz;
        const float  z = dot(d, gCamFwd.xyz);
        const float2 s = float2(dot(d, gCamRight.xyz), dot(d, gCamUp.xyz)) / (gCamPos.w > 0.5f ? 1.0f : max(z, 0.05f));
        mn = min(mn, s); mx = max(mx, s); zMin = min(zMin, z); zMax = max(zMax, z);
    }
    if (zMax <= 0.05f || gDepthP.z < 0.5f) return FxCull();
    if (zMin <= 0.05f) { zMin = 0.05f; mn = -4.0f; mx = 4.0f; }
    const float2 uv = FxGridUv(i.vid), s = lerp(mn, mx, uv) * (gCamPos.w > 0.5f ? 1.0f : zMin);
    FxV2P o = (FxV2P)0;
    o.wpos = gCamPos.xyz + gCamFwd.xyz * zMin + gCamRight.xyz * s.x + gCamUp.xyz * s.y;
    o.pos  = mul(float4(o.wpos, 1.0f), gViewProj);
    o.pos.z = max(o.pos.z, 1e-6f * o.pos.w);
    o.uv = uv; o.viewZ = zMin; o.iid = i.iid;
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float z = FxSceneZ(i.pos.xy);
    if (z > 1e8f) discard;
    const float3 rd = i.wpos - gCamPos.xyz;
    const float3 wp = gCamPos.w > 0.5f ? i.wpos + gCamFwd.xyz * (z - i.viewZ) : gCamPos.xyz + rd * (z / max(dot(rd, gCamFwd.xyz), 1e-4f));
    const float3 p = FxToLocal(wp);
    const float  r = length(p.xz), flat01 = 1.0f - smoothstep(0.03f, 0.18f, abs(p.y));
    if (flat01 <= 0.0f) discard;
    const float2 d = p.xz / max(r, 1e-3f), o = float2(FxRand(3u, 1u), FxRand(3u, 2u)) * 37.0f;
    const float  R = gP[0].x * (1.0f - exp(-gP[0].z * gTime.x));
    // 向きごとに少し先と後ろがあり、濃さも違う
    const float  lob = FxNoise2(d * 2.3f + o) - 0.5f, fin = FxNoise2(d * 11.0f + o.yx) - 0.5f;
    const float  px = FxFloorPx(p.xz, wp), x = r - R * (1.0f + 0.16f * lob + 0.05f * fin);
    const float  w = max(gP[0].y * (0.6f + 1.4f * FxNoise2(d * 5.0f - o)), 1.5f * px);
    const float  front = x > 0.0f ? FxBell(x / (0.95f * w)) : FxBell(x / w);
    const float  ray = FxFbm2(d * 23.0f + o, 3), puff = FxFbm2(p.xz * 2.1f + o, 3);
    const float  wake = x < 0.0f ? exp(x / max(gP[1].x, 0.05f)) * smoothstep(0.38f, 0.70f, 0.6f * ray + 0.4f * puff) : 0.0f;
    const float  life = 1.0f - gTime.y, thin = saturate(gP[0].y / max(w, 1e-3f) + 0.3f);
    const float  A = saturate(gP[0].w * (front * (0.45f + 1.1f * puff) * thin + 0.55f * wake) * (0.55f + 0.9f * saturate(lob + 0.5f))) * flat01 * life * smoothstep(0.0f, 0.02f, gTime.x);
    if (A < 0.002f) discard;
    const float3 lit = FxLit(gColB.rgb, float3(0.0f, 1.0f, 0.0f)) + gColB.rgb * FxOwnLight(wp) * 0.24f;
    return FxMix(gColA.rgb * (gP[1].y * A * life * life * life), lit, A);
}
