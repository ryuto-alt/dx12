// FxGrit.hlsl - 着弾で飛び散る細かい砂粒。まわりの明るさで照らされる暗い土の粒で、自分では光らない（夜は暗く沈む）。床に着いたら消える。
//   時刻だけの式なので、いつ見ても同じ。床は原点の高さの平らな面とみなす。
//   自作。格子 [1,1], instances = 粒の数, blend alpha, resolution full
//   p0 = x 速さの最小 m/s, y 最大, z 空気の抵抗（1/秒）, w 重力 m/s2（正の数）
//   p1 = x 動きの尾（秒。この間に進んだ分だけ伸びる）, y 粒の半径の最小 m, z 最大 m, w 出る場所の半径 m
//   p2 = x 真上からの開き（度）
//   colB.rgb = 土の色（アルベド）
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const uint  id = i.iid;
    const float k = max(gP[0].z * lerp(0.7f, 1.5f, FxRand(id, 1u)), 0.05f), g = max(gP[0].w, 0.1f), t = gTime.x - 0.05f * FxRand(id, 8u) * FxRand(id, 9u);
    const float a = (float(id) + FxRand(id, 2u)) * 2.39996f, th = radians(gP[2].x) * sqrt(FxRand(id, 3u)), r = FxRand(id, 4u);
    const float3 dir = float3(cos(a) * sin(th), cos(th), sin(a) * sin(th)), v = dir * lerp(gP[0].x, gP[0].y, r * r);
    const float3 p0 = float3(cos(a), 0.0f, sin(a)) * (gP[1].w * FxRand(id, 5u));
    const float2 uv = FxGridUv(i.vid);
    const float  t0 = max(t - gP[1].x, 0.0f), e1 = (1.0f - exp(-k * t)) / k, e0 = (1.0f - exp(-k * t0)) / k;
    const float3 u = v + float3(0.0f, g / k, 0.0f), h = p0 + u * e1 - float3(0.0f, g * t / k, 0.0f), q = p0 + u * e0 - float3(0.0f, g * t0 / k, 0.0f);
    if (t <= 0.0f || h.y < 0.0f) return FxCull();
    // 粒 1 つ = 尾の後ろ端から先端までの真っすぐな帯 1 枚（継ぎ目が無い）。両端を太さの分だけ伸ばして丸める
    const float3 d = h - q + dir * 1e-4f;
    const float  len = length(d);
    const float3 ax = d / len;
    FxV2P o = FxEmit(0.5f * (h + q), ax, uv, id);
    const float  w = lerp(gP[1].y, gP[1].z, pow(FxRand(id, 6u), 2.5f)) * gLook.w;
    const float2 th2 = FxThin(w, o.viewZ);
    const float  L = 0.5f * len * gLook.w, ext = L + 2.0f * th2.x;
    o.wpos += o.nrm * ((uv.x * 2.0f - 1.0f) * ext) + FxRibbonSide(o.wpos, o.nrm) * ((uv.y * 2.0f - 1.0f) * 2.0f * th2.x);
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj);
    o.a = float4(ext / th2.x, L / th2.x, th2.y * (2.0f * w / (2.0f * w + 0.6f * L)) * 1.6f, 0.8f + 0.4f * FxRand(id, 7u));   // 尾が伸びた分は薄くする
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    // 先端が太く、後ろへ細る涙の形（同じ太さの棒に見せない）
    const float2 q = float2(max(abs(i.uv.x * 2.0f - 1.0f) * i.a.x - i.a.y, 0.0f), (i.uv.y * 2.0f - 1.0f) * 2.0f / lerp(1.0f, 0.25f + 0.75f * i.uv.x, saturate(0.5f * i.a.y)));
    const float  A = saturate(FxBell(length(q)) * 1.15f - 0.03f) * saturate(i.a.z) * smoothstep(0.7f, 1.8f, i.viewZ) * lerp(1.0f, saturate(0.25f + i.uv.x), saturate(0.5f * i.a.y));
    if (A < 0.003f) discard;
    return FxAlpha((FxLit(gColB.rgb, normalize(float3(0.0f, 0.7f, 0.0f) - gCamFwd.xyz * 0.5f)) + gColB.rgb * FxOwnLight(i.wpos) * 0.2f) * i.a.w, A * FxSoft(i));
}
