// FxMoteShaft.hlsl - 埃が光って見える、かすかな光の筋。FxDustMote と同じ模様を読むので、埃はこの筋の中で光る。
//   自作。格子 [1,1], blend add, resolution half。原点が箱の真ん中
//   p0 = 箱の半分 xyz m, 明るさ（1 m あたり）   p2 = 光の来る向き xyz（FxDustMote と同じ値）   p3 = 筋の太さ m, 筋の割合 0..1, 夜の筋の明るさ
//   colA.rgb = 夜の筋の色
#include "FxRealVolume.hlsli"
#include "FxWeather.hlsli"
void     RvBounds(out float3 lo, out float3 hi) { hi = gP[0].xyz; lo = -hi; }
float    RvSkip(float3 p) { return 0.0f; }
RvSample RvField(float3 p, float3 rd) { return (RvSample)0; }
FxV2P    VSMain(FxVIn i) { return RvBoxVS(i); }
float4 PSMain(FxV2P i) : SV_Target
{
    const float3 ro = gCamPos.w > 0.5f ? i.wpos : gCamPos.xyz, rd = gCamPos.w > 0.5f ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz), lo = FxToLocal(ro), ld = FxDirToLocal(rd), h = gP[0].xyz;
    const float3 inv = 1.0f / select(abs(ld) < 1e-5f, 1e-5f.xxx, ld), a = (-h - lo) * inv, b = (h - lo) * inv, tn = min(a, b), tf = max(a, b);
    const float t0 = max(max(tn.x, max(tn.y, tn.z)), 0.02f), t1 = min(min(tf.x, min(tf.y, tf.z)), (FxSceneZ(i.pos.xy) - (gCamPos.w > 0.5f ? i.viewZ : 0.0f)) / max(dot(rd, gCamFwd.xyz), 1e-3f)); if (t1 <= t0) return 0.0f;
    const float3 L = gSunDir.w > 0.5f ? normalize(gSunDir.xyz) : normalize(FxDirToWorld(gP[2].xyz + 1e-4f)); float s = 0.0f; const uint N = 20u; const float dt = (t1 - t0) / N, j = FxHash2(int2(i.pos.xy));
    [loop] for (uint k = 0u; k < N; ++k) { const float t = t0 + (k + j) * dt; const float3 p = abs(lo + ld * t) / h; s += WxBeam(ro + rd * t, L, gP[3].x, gP[3].y) * smoothstep(1.0f, 0.45f, p.x) * smoothstep(1.0f, 0.45f, p.y) * smoothstep(1.0f, 0.45f, p.z) * dt; }
    const float fwd = 0.5f + 1.5f * pow(saturate(0.5f + 0.5f * dot(rd, L)), 4.0f); const bool day = gSunDir.w > 0.5f && dot(gSunCol.rgb, 0.333f) > 0.25f;
    return FxAdd((day ? 0.35f * gSunCol.rgb : gColA.rgb * gP[3].z) * (s * fwd * gP[0].w));
}
