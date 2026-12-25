// FxDebris.hlsl - 飛び散る破片（土くれ・石・焼けた鉄片）。instance ごとの角ばった塊が放物線で飛び、地面で 2 回跳ねて止まり、縮んで消える。
//   元の考え方: GLSL Studies（Gökay Aydoğan, MIT）vfx_realistic/07 の 48 個の土くれ https://github.com/gokayfem/glsl-studies（形と動きは頂点シェーダー用に作り直し）
//   格子 [7,5], instances = 個数, blend solid
//   p0 = x 横の速さ m/s, y 上への速さの最小, z 最大, w 重力 m/s2（正の数）
//   p1 = x 大きさの最小 m, y 最大 m, z 出る場所の半径 m, w 焼けた色の強さ（0 = 焼けていない）
//   p2 = x 縮み始め（0..1、duration に対して）, y 冷える速さ（1/秒）, z 影とそろえる番号（0 = 使わない。FxDebrisShade と同じ値にする）
//   colA.rgb = 地の色, colB.rgb = 焼けた色
#include "FxDebrisPath.hlsli"

FxV2P VSMain(FxVIn i)
{
    const uint id = i.iid;
    const float2 uv = FxGridUv(i.vid);
    const uint2 ij = uint2(uv * float2(gGrid.xy) + 0.5f);
    const uint  vkey = (ij.y == 0u || ij.y == gGrid.y) ? ij.y * 97u : (ij.x % gGrid.x) + ij.y * 97u;   // 継ぎ目と極は同じ点

    const Debris d = DebrisAt(id);
    const float  size = d.size, slide = d.slide, shrink = d.shrink;
    const float3 c = d.c;
    if (shrink <= 0.01f) return FxCull();

    float3 v = FxSphere(uv);
    v = sign(v) * pow(abs(v), 0.72f);                                          // 箱に寄せて角を出す
    v *= float3(0.7f, 0.5f, 0.65f) + float3(0.5f, 0.45f, 0.5f) * float3(DRand(id, 21u), DRand(id, 22u), DRand(id, 23u));
    v *= 0.72f + 0.56f * DRand(vkey + id * 733u, 24u);
    const float3 ax = normalize(float3(DRand(id, 31u), DRand(id, 32u), DRand(id, 33u)) - 0.5f + 1e-3f);
    v = FxAround(v, ax, DRand(id, 34u) * FX_TAU + slide * (4.0f + 14.0f * DRand(id, 35u)));

    FxV2P o = FxEmit(c + v * (size * 0.5f * shrink), v, uv, id);
    o.a = float4(DRand(id, 41u), exp(-gP[2].y * gTime.x * (0.6f + 0.8f * DRand(id, 42u))), DRand(vkey, 43u + id), 0.0f);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    float3 n = cross(ddx(i.wpos), ddy(i.wpos));                                // 面ごとの法線（角ばって見せる）
    n *= rsqrt(max(dot(n, n), 1e-20f));
    const float3 toCam = gCamPos.w > 0.5f ? -gCamFwd.xyz : gCamPos.xyz - i.wpos;
    if (dot(n, toCam) < 0.0f) n = -n;
    const float3 alb = gColA.rgb * (0.65f + 0.7f * i.a.x) * (0.75f + 0.5f * i.a.z);
    const float  hot = i.a.y * (0.35f + 0.65f * i.a.z);
    float3 own = 0.0f;                                                         // 近くの火・閃光の当たる側だけ明るくする（黒い影絵にしない）
    for (uint k = 0u; k < 2u; ++k)
    {
        if (gOwnPos[k].w <= 0.0f) continue;
        const float3 d = gOwnPos[k].xyz - i.wpos;
        const float  r = length(d), f = saturate(1.0f - r / gOwnPos[k].w);
        own += gOwnCol[k].rgb * (f * f * saturate(0.15f + 0.85f * dot(n, d) / max(r, 1e-3f)));
    }
    return FxSolid(alb * own * 0.32f + FxLit(alb, n) * lerp(0.75f, 1.0f, saturate(n.y)) + gColB.rgb * (gP[1].w * gLook.x * hot * hot));
}
