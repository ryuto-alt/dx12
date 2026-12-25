// FxBlastScar.hlsl - 爆発の跡。煤の放射状の筋、熱で割れて光るひび、残り火の粒。深度から面の位置を戻して貼るので、段差や柱の根元にも沿う。
//   自作。格子 [1,1], blend alpha, resolution full, softDistance 0, order は炎と煙より小さく
//   p0 = x 煤の半径 m, y 煤の濃さ 0..1, z 放射状の筋の強さ 0..1, w 広がり切るまでの秒
//   p1 = x ひびの届く半径 m, y 使わない, z ひびの明るさ, w 冷える秒（残り火だけは 7 倍ほど長く残る）
//   p2 = x 消え始める秒（0 = 消えない）, y 上の煙が床に落とす暗がりの強さ 0..1（0 = 無し）, z 暗がりの半径 m
//   colA.rgb = 熱いひびの色, colB.rgb = 冷めたひびの色, colC.rgb = 煤の色（アルベド）
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float R = gP[0].x * 1.7f;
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
// 中心から走る割れ目 1 本。a = 向き, s0 = 始まり m, len = 長さ m, w = 根元の太さ m。戻りは x = 線の濃さ, y = 根元からの割合
float2 Split(float2 p, float2 o, float a, float len, float w, float seed, float px)
{
    const float2 d = float2(cos(a), sin(a)), q = p - o;
    const float  s = dot(q, d), u = s / len;
    if (u < 0.0f || u > 1.0f) return 0.0f;
    const float  bend = (FxNoise2(float2(s * 1.7f + seed, seed * 3.1f)) - 0.5f) * 0.55f * min(s, 1.0f) + (FxNoise2(float2(s * 7.3f + seed, seed)) - 0.5f) * 0.13f * min(4.0f * s, 1.0f);
    const float  wide = w * (1.0f - u) * (0.55f + 0.9f * FxNoise2(float2(s * 5.1f, seed * 7.0f)));
    const float  l = (1.0f - smoothstep(wide * 0.4f, wide + 1.1f * px, abs(dot(q, float2(-d.y, d.x)) - bend))) * saturate(wide / max(px * 0.7f, 1e-4f));
    return float2(l, u);
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float z = FxSceneZ(i.pos.xy);
    if (z > 1e8f) discard;
    const float3 rd = i.wpos - gCamPos.xyz;
    const float3 wp = gCamPos.w > 0.5f ? i.wpos + gCamFwd.xyz * (z - i.viewZ) : gCamPos.xyz + rd * (z / max(dot(rd, gCamFwd.xyz), 1e-4f));
    const float3 p = FxToLocal(wp);
    const float  R = gP[0].x, r = length(p.xz);
    const float  flat01 = 1.0f - smoothstep(0.05f, 0.32f, abs(p.y));
    if (r > 1.7f * R || flat01 <= 0.0f) discard;   // 暗がりの半径も、この中に収める
    const float  t = gTime.x, grow = FxEaseOut(t / max(gP[0].w, 1e-3f));
    const float  keep = gP[2].x > 0.0f ? 1.0f - smoothstep(gP[2].x, max(gTime.z, gP[2].x + 0.1f), t) : 1.0f;
    const float2 ofs = float2(FxRand(3u, 1u), FxRand(3u, 2u)) * 37.0f, dir = p.xz / max(r, 1e-3f);
    // 煤
    const float n0 = FxFbm2(p.xz * 1.9f + ofs, 4) - 0.47f;
    const float ray = 0.6f * FxFbm2(dir * 5.0f + ofs.yx, 3) + 0.4f * FxFbm2(dir * 17.0f + ofs, 2) - 0.42f;
    const float q = r / (R * (0.35f + 0.65f * grow)) + 0.55f * n0 - gP[0].z * 0.95f * ray;
    const float soot = gP[0].y * (1.0f - smoothstep(0.32f, 1.12f, q)) * flat01 * keep * smoothstep(0.0f, 0.2f, grow);
    // ひび: 太い割れ目が 6 本、不ぞろいな向きと長さで走り、1 本ごとに細い枝が 2 本
    const float px = min(FxFloorPx(p.xz, wp), 0.03f);
    float crack = 0.0f, tip = 0.0f;
    [loop] for (uint k = 0u; k < 6u; ++k)
    {
        const float a = (float(k) + 0.85f * (FxRand(k, 41u) - 0.5f)) * (FX_TAU / 6.0f), len = gP[1].x * lerp(0.42f, 1.0f, FxRand(k, 42u)), sd = 3.0f + 11.0f * FxRand(k, 43u);
        const float2 m = Split(p.xz, 0.0f, a, len, 0.060f * lerp(0.5f, 1.0f, FxRand(k, 44u)), sd, px);
        if (m.x > crack) { crack = m.x; tip = m.y; }
        [loop] for (uint j = 0u; j < 2u; ++j)
        {
            const float s0 = len * lerp(0.22f, 0.7f, FxRand(k * 2u + j, 45u)), sg = j == 0u ? 1.0f : -1.0f;
            const float bend = (FxNoise2(float2(s0 * 1.7f + sd, sd * 3.1f)) - 0.5f) * 0.55f * min(s0, 1.0f) + (FxNoise2(float2(s0 * 7.3f + sd, sd)) - 0.5f) * 0.13f * min(4.0f * s0, 1.0f);
            const float2 o = float2(cos(a), sin(a)) * s0 + float2(-sin(a), cos(a)) * bend;
            const float2 b = Split(p.xz, o, a + sg * lerp(0.45f, 1.0f, FxRand(k * 2u + j, 46u)), len * lerp(0.20f, 0.45f, FxRand(k * 2u + j, 47u)), 0.022f, sd + 5.0f + sg, px);
            if (0.8f * b.x > crack) { crack = 0.8f * b.x; tip = 0.5f + 0.5f * b.y; }
        }
    }
    crack *= flat01 * keep;
    // 熱: 先の方から冷え、0.5 秒ほどで大半が消える。根元の数か所だけが残り火になる
    const float coal = smoothstep(0.60f, 0.78f, FxNoise2(p.xz * 3.1f + ofs)) * (1.0f - smoothstep(0.25f, 0.7f, r / gP[1].x));
    const float cool = t / max(gP[1].w, 1e-3f) * (0.7f + 1.6f * tip) * lerp(1.0f, 0.13f, coal);
    const float heat = exp(-2.3f * cool) * smoothstep(0.04f, 0.16f, t);
    const float spots = pow(smoothstep(0.62f, 0.9f, FxFbm2(p.xz * 11.0f - ofs, 3)), 2.0f) * (1.0f - smoothstep(0.3f, 0.95f, q));
    const float3 glow = lerp(gColB.rgb, gColA.rgb, saturate(heat * 1.25f)) * (gP[1].z * heat * (crack + 0.35f * spots * exp(-1.1f * t) * flat01 * keep));
    const float A = 1.0f - (1.0f - soot) * (1.0f - 0.85f * crack);
    // 煙の影: 火が弱まるにつれて濃くなり、煙が薄れると消える
    const float shade = gP[2].y * smoothstep(0.18f, 0.6f, t) * (1.0f - smoothstep(1.6f, 3.4f, t)) * exp(-2.2f * r * r / max(gP[2].z * gP[2].z, 1e-3f)) * (1.0f - smoothstep(1.25f, 1.7f, r / R)) * flat01;
    const float B = 1.0f - (1.0f - A) * (1.0f - shade);
    return FxMix(glow, FxLit(gColC.rgb, float3(0.0f, 1.0f, 0.0f)) + FxOwnLight(wp) * gColC.rgb * 0.2f, B);
}
