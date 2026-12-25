// FxFloorCut.hlsl - 床に走る切り傷・溶けた溝。深度から床の位置を戻して塗るので、段差にも沿う。ローカルの +Z へ走る。混ぜは alpha。
//   自作。格子 1 x 1。softDistance 0
//   p0 = 始まりの z m, 終わりの z m, 溝の半分の太さ m, 床の高さ m（ローカル。原点が胸の高さなら -1.1）
//   p1 = 走り切る秒, 熱が残る秒, 消え始める秒, 消え終わる秒
//   p2 = ぎざぎざの幅 m, 枝の長さ m, 焦げの幅 m, 焦げの濃さ 0..1   p3 = 両わきの照り返しの幅 m, 照り返しの強さ, 傾き（z 1m あたりの x）, 0
//   p4 = 真上を走る光の映り込み: rgb, 半分の幅 m   p5 = 映り込みが消え始める秒, 消え終わる秒, 0, 0
//   colorA = 熱い色, colorB = 焦げ（遮る色）, colorC = 芯
#include "FxMagic.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float R = max(max(gP[2].z, gP[2].y), max(gP[3].x * 2.0f, gP[4].w * 2.2f)) + gP[2].x + 0.1f, sx = gP[3].z * gP[0].y, z0 = min(gP[0].x, gP[0].y) - 0.3f, z1 = max(gP[0].x, gP[0].y) + 0.3f;
    return MgDecalVS(i, float3(min(sx, 0.0f) - R, gP[0].w - 0.15f, z0), float3(max(sx, 0.0f) + R, gP[0].w + 0.25f, z1));
}
float Zig(float z, float f, float sd) { return (FxNoise2(float2(z * f + sd, sd)) - 0.5f) * 1.3f + (FxNoise2(float2(z * f * 3.1f + sd, sd + 9.0f)) - 0.5f) * 0.6f; }
float4 PSMain(FxV2P i) : SV_Target
{
    bool hit; const float3 wp = MgDecalPos(i, hit); if (!hit) discard;
    const float3 p = FxToLocal(wp);
    const float t = gTime.x, len = gP[0].y - gP[0].x, u = (p.z - gP[0].x) / len, sd = gLook.z * 23.0f + 1.0f;
    const float flat01 = 1.0f - smoothstep(0.06f, 0.22f, abs(p.y - gP[0].w));
    const float front = FxEaseOut(t / max(gP[1].x, 1e-3f)) * 1.02f, on = smoothstep(front + 0.01f, front - 0.03f, u) * smoothstep(-0.01f, 0.05f, u) * flat01;
    if (on <= 0.0f) discard;
    const float face = MgFacing(i, float3(0, 1, 0)); if (face <= 0.0f) discard;
    const float px = max(FxFloorPx(p.xz, wp) * 0.7f, 1e-4f), age = max(t - gP[1].x * u, 0.0f);
    const float tap = pow(saturate(1.0f - u), 0.55f) * smoothstep(0.0f, 0.15f, u);
    const float x = p.x - gP[3].z * p.z - Zig(p.z, 2.6f, sd) * gP[2].x, w = gP[0].z * tap * (0.15f + 1.7f * pow(FxNoise2(float2(p.z * 2.3f, sd)), 1.6f) + 0.35f * FxNoise2(float2(p.z * 11.0f, sd)));
    float dist = abs(x) - w;
    if (gP[2].y > 0.0f)                                                                   // 枝: 決まった間隔の区画ごとに、前へ流れる短いひび
    {
        [unroll] for (int k = -1; k <= 1; ++k)
        {
            const float c = 0.34f, id = floor(p.z / c) + float(k), h = FxHash2(int2(int(id), 5)), h2 = FxHash2(int2(int(id), 6)), sg = h2 > 0.5f ? 1.0f : -1.0f, zb = (id + h) * c;
            const float L = gP[2].y * (0.25f + 0.75f * h2 * h) * tap, xx = x * sg, zc = zb + xx * (0.7f + h) + 0.06f * Zig(xx, 9.0f, id);
            const float q = xx / max(L, 1e-3f); if (q < 0.0f || q > 1.0f) continue;
            dist = min(dist, abs(p.z - zc) * 0.75f - gP[0].z * 0.45f * (1.0f - q));
        }
    }
    const float die = smoothstep(gP[1].z, gP[1].w, t), n = MgFbm(p.xz * 9.0f + sd, 4, 2.2f), alive = smoothstep(0.0f, 0.15f, n + 0.15f - die * 1.2f);
    const float crack = saturate(-dist / px + 0.5f), heat = exp(-age * 3.0f / max(gP[1].y, 1e-3f)) * (0.75f + 0.5f * n);
    const float core = saturate((-dist - gP[0].z * 0.25f * tap) / px + 0.5f);
    float3 add = lerp(gColA.rgb * heat, gColC.rgb, saturate(heat * 1.6f - 0.5f)) * core * heat * 3.0f + gColA.rgb * crack * heat * 1.2f * (0.35f + 1.3f * smoothstep(0.35f, 0.7f, n) * saturate(-dist / max(gP[0].z * 0.6f, 1e-3f) + 0.25f));   // 亀裂の中は、底が明るく壁が暗い
    add += gColA.rgb * exp(-max(dist, 0.0f) / max(gP[3].x * (0.4f + 0.6f * tap), 1e-3f)) * gP[3].y * heat * (0.45f + 0.9f * n) * tap;
    const float sc = (1.0f - smoothstep(0.0f, 1.0f, max(dist, 0.0f) / max(gP[2].z * (0.35f + 0.65f * tap) * (0.5f + n), 1e-3f))) * gP[2].w;
    float3 mir = 0.0f;
    if (gP[4].w > 0.0f)                                                                   // 濡れた床に伸びる光線の映り込み。さざ波で横に切れる
    {
        const float rip = FxNoise2(float2(p.x * 3.0f, p.z * 5.0f - t * 6.0f)), pul = 0.75f + 0.5f * FxNoise2(float2(p.z * 0.7f - t * 11.0f, 4.0f));
        mir = gP[4].rgb * (FxBell(p.x / gP[4].w) * 0.35f + FxBell((p.x + (rip - 0.5f) * 0.10f) / (gP[4].w * 0.28f)) * smoothstep(0.30f, 0.70f, rip)) * pul * smoothstep(gP[0].x, gP[0].x + 1.8f, p.z) * (1.0f - smoothstep(gP[5].x, gP[5].y, t));
    }
    return FxMix((add * alive + mir) * (on * face), gColB.rgb, max(crack * 0.95f, sc) * on * alive * face);
}
