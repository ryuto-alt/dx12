// FxImpactBurst.hlsl - 当たりの形。先のとがった不揃いのとげが、力の向きへ長く伸び、中心から抜けて消える。明るいとげと墨のとげを重ねて、1〜2 コマの強い対比を作る。混ぜは alpha。
//   自作。カメラを向く四角 1 枚。格子 1 x 1
//   p0 = 半径 m, とげの数, 伸びる向き（度。画面で 0 = 右, 90 = 上）, 向きの片寄り 0..1
//   p1 = 伸び切る秒, 芯の大きさ（半径に対する割合）, 墨のとげの濃さ 0..1, 手前へ寄せる m
//   p2 = 両側へ伸びる 1 / 片側 0, とげの太さ 0..1, 芯の横長（1 = 丸, 3 = 刃の向きに 3 倍）, 0
//   colorA = 主な色, colorB = 墨, colorC = 芯
#include "FxMagic.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    float3 w = FxToWorld(0.0f); w += MgToCam(w) * gP[1].w;
    const float r = gP[0].x * gLook.w;
    FxV2P o = MgEmit(w + FxBillboard(uv, r, r), uv, i.iid);
    o.viewZ = dot(w - gCamPos.xyz, gCamFwd.xyz);
    o.a.xy = FxRot(float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f), -radians(gP[0].z));
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float2 p = i.a.xy; const float r = length(p), px = max(length(fwidth(p)) * 0.7f, 1e-5f);
    const float grow = FxEaseOut((gTime.x + 0.008f) / max(gP[1].x, 1e-3f)), y01 = gTime.y, hollow = smoothstep(0.10f, 1.0f, y01);
    const float turn = atan2(p.y, p.x + 1e-7f) / FX_TAU + 0.5f;
    const float fl01 = 1.0f - MgSoftFloor(i, 0.55f);                                      // 床の近くでは、とげを薄くせずに、細くとがらせて終える
    float3 add = 0.0f; float ink = 0.0f;
    [unroll] for (int k = 2; k >= 0; --k)                                                 // 2 = 墨, 1 = 赤, 0 = 芯の色
    {
        const float n = round(gP[0].y * (k == 0 ? 0.6f : (k == 1 ? 1.0f : 0.8f))), x = frac(turn + float(k) * 0.037f) * n, id = floor(x);
        const uint u = uint(id) + uint(k) * 71u;
        const float h = FxRand(u, 21u), h2 = FxRand(u, 22u), h3 = FxRand(u, 23u);
        const float ca = cos(((id + 0.5f) / n - float(k) * 0.037f - 0.5f) * FX_TAU);
        const float al = gP[2].x > 0.5f ? abs(ca) : saturate(0.5f + 0.5f * ca), bias = lerp(1.0f, 0.05f + 1.05f * pow(al, 6.0f), gP[0].w);
        const float len = saturate((0.30f + 0.70f * h2 * h2) * bias * (k == 0 ? 0.62f : (k == 1 ? 0.98f : 0.86f))) * grow, q = r / max(len, 1e-3f) + fl01;
        const float half_ = r * (FX_TAU / n) * lerp(0.06f, 0.24f, gP[2].y) * (0.45f + 0.55f * h3) * saturate(1.0f - q) * (1.0f - 0.7f * hollow);
        const float off = abs(frac(x) - 0.5f - (h - 0.5f) * 0.45f) * FX_TAU / n * r;
        const float c = saturate((half_ - off) / px + 0.5f) * saturate(half_ / px * 1.5f) * smoothstep(hollow * 0.95f - 0.03f, hollow * 0.95f + 0.08f, q) * step(q, 1.0f);
        if (k == 2) ink = c * gP[1].z;
        else { const float3 col = k == 0 ? gColC.rgb * 3.0f : lerp(gColC.rgb, gColA.rgb, saturate(q * 2.0f)) * 1.6f; add = lerp(add, col, c); ink = max(ink * (1.0f - c), c * 0.6f); }
    }
    const float2 e = p * float2(1.0f / max(gP[2].z, 1.0f), 1.0f); const float re = length(e) / max(gP[1].y * grow, 1e-3f), f = pow(1.0f - y01, 3.0f);
    add += gColC.rgb * exp(-re * re) * 3.0f * f + gColA.rgb * exp(-re * 0.9f) * saturate(1.0f - r) * 0.4f * f;
    const float k01 = FxSoft(i) * smoothstep(1.0f, 0.7f, fl01) * smoothstep(1.0f, 0.90f, r);
    return FxMix(add * k01, gColB.rgb, ink * k01);
}
