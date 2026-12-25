// FxGroundMark.hlsl - 床や壁に貼る跡。焦げ、散った土、根元の赤い残り火、煙の淡い影。深度から面の位置を戻して塗るので、段差や柱にも沿う。
//   自作（元の作品なし）。
//   格子 [1,1], blend alpha, resolution full, softDistance 0, order は炎と煙より小さく。bounds は影が届く所まで
//   p0 = x 焦げの半径 X m, y 焦げの半径 Z m, z 焦げの濃さ 0..1, w ふちの荒れ 0..1
//   p1 = x 広がり切るまでの秒, y 残り火の強さ, z 残り火が消える秒（0 = 燃え続ける）, w 散った土の濃さ 0..1
//   p2 = x 影の高さ（下）m, y 影の高さ（上）m, z 影の半径（下）m, w 影の半径（上）m
//   p3 = x 影の濃さ 0..1, y 影が育つ秒, z 上の端の +X へのずれ m, w 影が消え始める秒（0 = 消えない）
//   p4 = x 1 回きりのとき、焦げが消え始める秒（0 = 消えない）, y 影が消え終わる秒（0 = duration の終わり。煙が消える時刻に合わせる）, z くぼみと盛り土の強さ 0..1（0 = 平ら）
//   colA.rgb = 残り火の色, colB.rgb = 土の色（アルベド）, colC.rgb = 焦げの色（アルベド）
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    // 影の届く範囲まで含む箱を、画面の四角 1 枚で覆う
    const float R = max(max(gP[0].x, gP[0].y) * (gP[1].w > 0.0f ? 2.4f : 1.5f), gP[2].w);
    float3 lo = float3(-R, -0.3f, -R), hi = float3(R, 0.6f, R);
    if (gP[3].x > 0.0f && gSunDir.w > 0.5f)
    {
        const float3 l = FxDirToLocal(gSunDir.xyz);
        const float2 o = -l.xz / max(l.y, 0.2f) * gP[2].y;
        lo.xz = min(lo.xz, o - gP[2].w * 1.6f); hi.xz = max(hi.xz, o + gP[2].w * 1.6f + float2(max(gP[3].z, 0.0f), 0.0f));
        hi.y = max(hi.y, gP[2].y);
    }
    float2 mn = 1e9f, mx = -1e9f;
    float  zMin = 1e9f, zMax = -1e9f;
    for (uint k = 0u; k < 8u; ++k)
    {
        const float3 d = FxToWorld(float3((k & 1u) ? hi.x : lo.x, (k & 2u) ? hi.y : lo.y, (k & 4u) ? hi.z : lo.z)) - gCamPos.xyz;
        const float  z = dot(d, gCamFwd.xyz);
        const float2 s = float2(dot(d, gCamRight.xyz), dot(d, gCamUp.xyz)) / (gCamPos.w > 0.5f ? 1.0f : max(z, 0.05f));
        mn = min(mn, s); mx = max(mx, s); zMin = min(zMin, z); zMax = max(zMax, z);
    }
    if (zMax <= 0.05f || gDepthP.z < 0.5f) return FxCull();                    // 深度が無い所では貼れない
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
    const bool   ortho = gCamPos.w > 0.5f;
    const float3 rd = i.wpos - gCamPos.xyz;
    const float3 wp = ortho ? i.wpos + gCamFwd.xyz * (z - i.viewZ) : gCamPos.xyz + rd * (z / max(dot(rd, gCamFwd.xyz), 1e-4f));
    const float3 p = FxToLocal(wp);
    const float  t = gTime.x, grow = FxEaseOut(t / max(gP[1].x, 1e-3f));
    const float  end = gTime.z > 0.0f ? gTime.z : 1e9f;
    const float  keep = gP[4].x > 0.0f ? 1.0f - smoothstep(gP[4].x, end, t) : 1.0f;
    const float2 ofs = float2(FxRand(3u, 1u), FxRand(3u, 2u)) * 37.0f;

    // 焦げ。まわりへ放射状の筋を引き、ふちは荒れる
    const float2 e = p.xz / max(gP[0].xy, 1e-3f);
    const float  r = length(e) / max(0.35f + 0.65f * grow, 1e-3f);
    const float  scale = 1.0f / max(min(gP[0].x, gP[0].y), 0.05f);
    const float  n0 = FxFbm2(p.xz * (1.7f * scale) + ofs, 4) - 0.47f;
    const float2 dir = e / max(length(e), 1e-4f);
    const float  ray = FxFbm2(dir * 4.3f + ofs.yx, 3) - 0.45f;
    const float  flat01 = 1.0f - smoothstep(0.05f, 0.35f, abs(p.y));         // 床から離れた所（柱の上の方）には付けない
    const float  rr = r + gP[0].w * (1.5f * n0 + 0.7f * ray);
    const float  scorch = gP[0].z * (1.0f - smoothstep(0.30f, 1.05f, rr)) * flat01 * keep * smoothstep(0.0f, 0.25f, grow);

    // 散った土: 中心は地肌が埋まり、外は粒になって散る
    float dirt = 0.0f;
    if (gP[1].w > 0.0f)
    {
        const float g0 = FxNoise2(p.xz * (13.0f * scale) + ofs), g1 = FxNoise2(p.xz * (31.0f * scale) - ofs);
        const float reach = r + 0.55f * n0 - 0.75f * ray;
        dirt = gP[1].w * smoothstep(0.0f, 0.22f, 1.02f - 0.42f * reach - 0.72f * (0.6f * g0 + 0.4f * g1) - 0.20f) * (1.0f - smoothstep(1.5f, 2.3f, r)) * flat01 * keep * smoothstep(0.1f, 0.8f, grow);
    }

    // 煙の影: 面から太陽へ向かう線が、縦に並んだ 5 つの玉のどれだけ中を通るか
    float shadow = 0.0f;
    if (gP[3].x > 0.0f && gSunDir.w > 0.5f)
    {
        const float3 l = normalize(FxDirToLocal(gSunDir.xyz));
        const float  up = FxEaseOut(t / max(gP[3].y, 1e-3f));
        float tau = 0.0f;
        for (uint k = 0u; k < 5u; ++k)
        {
            const float  s = (float(k) + 0.5f) / 5.0f;
            const float3 c = float3(gP[3].z * s * s, lerp(gP[2].x, gP[2].y, s) * (0.06f + 0.94f * up), 0.0f) - p;
            const float  R = lerp(gP[2].z, gP[2].w, s) * (0.35f + 0.65f * up), a = dot(c, l);
            const float  q = dot(c, c) - a * a;
            tau += exp(-1.6f * q / (R * R)) * step(0.0f, a);
        }
        tau *= 0.8f + 0.9f * n0;
        const float lum = dot(gSunCol.rgb, 0.333f);
        shadow = gP[3].x * (1.0f - exp(-1.3f * tau)) * saturate(0.75f * lum) * smoothstep(0.0f, 0.25f, up);   // 月明かりでは薄い
        if (gP[3].w > 0.0f) shadow *= 1.0f - smoothstep(gP[3].w, gP[4].y > 0.0f ? gP[4].y : end, t);
    }

    // 残り火: 焦げの内側に散った燃え残り
    const float hot = gP[1].y * (gP[1].z > 0.0f ? exp(-3.0f * t / gP[1].z) : 0.75f + 0.5f * FxNoise2(float2(p.x * 3.0f, t * 1.3f)));
    const float grain = FxFbm2(p.xz * (6.5f * scale) - ofs.yx, 4);
    const float crack = pow(smoothstep(0.40f, 0.74f, grain + 0.35f * n0), 2.0f);
    const float3 ember = gColA.rgb * (hot * crack * (1.0f - smoothstep(0.25f, 0.95f, rr)) * flat01 * smoothstep(0.0f, 0.3f, grow));

    // 着弾の穴: 中心は暗くくぼみ、まわりに掘られた土が盛り上がって光の側が明るい。縁から細いひびが走る
    float3 n = float3(0.0f, 1.0f, 0.0f);
    float  relief = 1.0f;
    [branch] if (gP[4].z > 0.0f)
    {
        const float  k = gP[4].z * smoothstep(0.0f, 0.5f, grow) * flat01, rn = r * (1.0f + 0.9f * n0 + 0.35f * ray);
        const float  lump = FxFbm2(p.xz * (9.0f * scale) + ofs, 3) - 0.47f;
        const float  slope = (smoothstep(0.16f, 0.34f, rn) - smoothstep(0.40f, 0.72f, rn)) * 1.6f;     // 内側は中心へ下がり、外側は外へ下がる
        const float  inner = 1.0f - smoothstep(0.30f, 0.46f, rn);
        n = normalize(float3(dir.x, 0.0f, dir.y) * (k * slope * lerp(0.9f, -0.9f, inner)) + float3(k * 1.6f * lump, 1.0f, -k * 1.6f * lump));
        const float  ang = atan2(p.z, p.x) * (9.0f / FX_TAU), cid = floor(ang), cf = abs(frac(ang) - 0.5f - 0.32f * (FxNoise2(float2(r * 6.0f, cid * 7.3f)) - 0.5f)) * r * gP[0].x * (FX_TAU / 9.0f);
        const float  crk = (1.0f - smoothstep(0.004f, 0.010f + FxFloorPx(p.xz, wp), cf)) * smoothstep(0.35f, 0.5f, r) * (1.0f - smoothstep(0.8f, 0.9f + 0.9f * FxNoise2(float2(cid * 3.7f, 1.3f)), r));
        relief = lerp(1.0f, lerp(1.30f, 0.30f, 1.0f - smoothstep(0.10f, 0.40f, rn)) * (1.0f + 1.1f * lump), k);
        dirt = max(dirt, 0.85f * k * keep * crk); relief *= 1.0f - 0.75f * k * crk;
    }
    const float  aMark = 1.0f - (1.0f - scorch) * (1.0f - dirt);
    const float3 mark = lerp(FxLit(gColC.rgb, n), (FxLit(1.0f, n) + FxOwnLight(wp) * 0.16f) * gColB.rgb * (max(relief, 0.05f) * (0.85f + 0.6f * n0)), dirt / max(aMark, 1e-3f)) * (1.0f - 0.75f * shadow);
    const float  A = 1.0f - (1.0f - aMark) * (1.0f - shadow);
    return FxMix(ember, mark * (aMark / max(A, 1e-3f)), A);
}
