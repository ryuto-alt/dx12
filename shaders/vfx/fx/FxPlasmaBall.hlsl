// FxPlasmaBall.hlsl - 溜めの玉と、撃っている間の筒先の光。玉の表面をうねる筋、暗い殻、白い芯。撃つ直前に一点へ縮む。混ぜは alpha。
//   自作。カメラを向く四角 1 枚。格子 1 x 1
//   p0 = 溜め切ったときの半径 m, 撃っている間の半径 m, 手前へ寄せる m, まわりの暗い輪の濃さ 0..1
//   p1 = 溜め切る秒, 撃つ秒, 終わり始める秒, 消える秒
//   colorA = 表面の筋, colorB = 暗い殻（遮る色と外の光）, colorC = 芯
#include "FxMagic.hlsli"
static const float EXT = 3.0f;
float Rad(float t)
{
    const float c = saturate(t / max(gP[1].x, 1e-3f)), sh = saturate((t - gP[1].x) / max(gP[1].y - gP[1].x, 1e-3f));
    const float r0 = gP[0].x * (0.12f + 0.88f * c * c) * lerp(1.0f, 0.16f, FxEaseIn(sh)) * (1.0f + 0.04f * sin(t * 41.0f) * c);
    const float a = max(t - gP[1].y, 0.0f), r1 = gP[0].y * (1.0f + 1.5f * exp(-a * 15.0f)) * (1.0f - smoothstep(gP[1].z, gP[1].w, t));
    return t < gP[1].y ? r0 : r1;
}
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const float r = Rad(gTime.x);
    if (r < 1e-3f) return FxCull();
    float3 w = FxToWorld(0.0f); w += MgToCam(w) * gP[0].z;
    const float h = r * EXT * gLook.w;
    FxV2P o = MgEmit(w + FxBillboard(uv, h, h), uv, i.iid);
    o.viewZ = dot(w - gCamPos.xyz, gCamFwd.xyz);
    o.a = float4(float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f) * EXT, 0, 0);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float2 p = i.a.xy; const float r = length(p), t = gTime.x, win = saturate(1.0f - r / EXT), fire = t >= gP[1].y ? 1.0f : 0.0f;
    const float sh = saturate((t - gP[1].x) / max(gP[1].y - gP[1].x, 1e-3f)) * (1.0f - fire);
    float3 add = 0.0f; float a = gP[0].w * (1.0f - fire) * FxBell((r - 1.15f) / 0.75f) * win;      // 光を吸う暗い輪
    if (r < 2.4f && fire < 0.5f)                                                          // 玉: ふちはにじんで揺れる。模様は表面の絵ではなく、芯から外へ跳ねる細い放電
    {
        const float ang = atan2(p.y, p.x + 1e-6f); const float2 dr = p / max(r, 1e-3f); const float wob = 1.0f + 0.34f * (FxNoise2(dr * 1.7f + t * 5.0f) - 0.5f) + 0.22f * (FxNoise2(dr * 4.6f - t * 8.0f) - 0.5f), q = r / wob, px = max(length(fwidth(p)) * 0.7f, 1e-4f);
        const float cloud = MgFbm(p * 1.8f + float2(t * 2.6f, -t * 1.9f), 3, 2.4f), haze = smoothstep(1.25f, 0.25f, q);
        add += gColA.rgb * haze * (0.10f + 0.50f * cloud * cloud) + gColA.rgb * FxBell((q - 0.95f) / 0.22f) * 0.22f * cloud;
        a = max(a, haze * 0.80f);
        [unroll] for (uint k = 0u; k < 9u; ++k)                                           // 放電: 0.05 秒ごとに向きと折れ方を替える
        {
            const float st = floor(t * 20.0f + float(k) * 0.37f), ph = frac(t * 20.0f + float(k) * 0.37f); const uint s = k * 97u + uint(st) * 31u;
            const float a0 = (float(k) + 0.9f * FxRand(s, 1u)) * FX_TAU / 9.0f, L = 0.75f + 1.45f * FxRand(s, 2u) * FxRand(s, 2u), u = r / L; if (u >= 1.0f) continue;
            const float bend = ((FxNoise2(float2(r * 3.4f, float(s % 977u))) - 0.5f) * 0.9f + (FxNoise2(float2(r * 9.0f, float(s % 877u))) - 0.5f) * 0.40f) * min(r, 1.0f), da = (frac((ang - a0) / FX_TAU + 0.5f) - 0.5f) * FX_TAU, y = abs(da * r - bend); if (abs(da) > 1.3f) continue;
            const float w = 0.022f * (1.0f - u) * (0.6f + 0.8f * FxRand(s, 3u)), ww = max(w, px), th = w / ww;
            add += (gColC.rgb * exp(-pow(y / ww, 2.0f)) * 2.2f + gColA.rgb * exp(-y / (ww * 3.5f)) * 0.7f) * th * (1.0f - 0.6f * ph) * smoothstep(0.15f, 0.35f, r) * saturate(t / max(gP[1].x * 0.4f, 1e-3f));
        }
    }
    if (r < 1.0f && fire > 0.5f)
    {
        const float nz = sqrt(1.0f - r * r); float3 n = float3(p, nz); n.xz = FxRot(n.xz, t * 5.0f); n.xy = FxRot(n.xy, t * 2.2f);
        const float3 q = n * 0.16f + float3(0, t * 0.10f, 0); const float4 n0 = FxNoise3(q, 0.0f), n1 = FxNoise3(q * 2.3f + n0.a * 0.08f + 0.3f, 0.0f);
        const float vein = saturate((n0.b * 0.4f + n1.b * 0.6f - 0.46f) * 4.0f), px = max(fwidth(r), 1e-4f), cov = saturate((1.0f - r) / px) * lerp(1.0f, smoothstep(0.0f, 0.7f, 1.0f - r) * 0.5f, fire);
        add += (gColA.rgb * (vein * 1.1f + 0.06f) + gColC.rgb * vein * vein * 0.5f + gColA.rgb * pow(1.0f - nz, 3.0f) * 0.7f) * cov;
        a = max(a, cov * 0.85f * (1.0f - fire * 0.6f));
    }
    const float cr = lerp(0.30f, 0.62f, sh) + 0.02f * fire;
    add += gColC.rgb * exp(-pow(r / cr, 2.2f)) * (1.5f + 1.6f * sh + 0.5f * fire);
    add += (gColA.rgb * 0.40f * exp(-r * 2.4f) + gColB.rgb * exp(-r * 1.1f) * 0.4f) * win * win * (0.6f + 0.35f * fire);
    return FxMix(add * FxSoft(i), gColB.rgb * 0.06f, a * FxSoft(i));
}
