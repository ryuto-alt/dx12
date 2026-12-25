// FxRingDust.hlsl - 床の輪から湧くほこり。衝撃で外へ流れる輪にも、1 点へ吸い込まれて立ち昇る流れにも使う。混ぜは alpha。
//   自作。格子 1 x 1 x 個数。softDistance 0.15..0.3 を付ける
//   p0 = 湧く輪の半径 m, 輪の幅の割合 0..1（1 = 円盤）, 床の高さ m（ローカル）, 外へ流れる量 m（負 = 内へ）
//   p1 = 湧き続ける秒, 寿命 最小 秒, 最大 秒, 繰り返し 1 / 1 回 0（繰り返しは寿命の最大が周期）
//   p2 = 大きさ 生まれ m, 終わり m, 縦のつぶれ（1 = 丸, 0.35 = 低い）, 立つ高さ m
//   p3 = 濃さ 0..1, 自分の灯りの受け方, ノイズの細かさ, 根元の熱の光り
//   p4 = 吸い込む先 xyz（ローカル）, 吸い込む強さ 0..1   p5 = 軸のまわりを回る角度（度）, 前後のつぶれ（1 = 円）, 0, 0
//   colorA = 熱の光り, colorB = ほこりの色（反射率）, colorC = 自分の灯りの色味
#include "FxMagic.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint id0 = i.iid; const float loop_ = gP[1].w;
    float t0 = gP[1].x * FxRand(id0, 4u) * FxRand(id0, 14u), T = gTime.x; uint id = id0;
    if (loop_ > 0.5f) { const float P = max(gP[1].z, 1e-3f), s = T / P - FxRand(id0, 4u); if (s < 0.0f) return FxCull(); id = id0 + 1031u * uint(floor(s)); T = frac(s) * P; t0 = 0.0f; }
    const float r0 = FxRand(id, 1u), r1 = FxRand(id, 2u), life = lerp(gP[1].y, gP[1].z, FxRand(id, 3u)), age = T - t0, x = age / life;
    if (age < 0.0f || x >= 1.0f) return FxCull();
    const float pull = gP[4].w, ease = 1.0f - exp(-age * 3.2f), in_ = pull * x * x * (0.6f + 0.4f * x), a = r0 * FX_TAU + radians(gP[5].x) * lerp(ease, x * x, pull);
    const float rad = max(gP[0].x * lerp(1.0f, sqrt(r1), gP[0].y) + gP[0].w * (0.4f + 0.9f * FxRand(id, 6u)) * ease, 0.0f), sz = lerp(gP[2].x, gP[2].y, ease) * (0.6f + 0.8f * FxRand(id, 5u)) * (1.0f - 0.75f * in_) * gLook.w;
    float3 p = float3(cos(a) * rad, gP[0].z + gP[2].w * FxRand(id, 7u) * ease + sz * gP[2].z * 0.5f, sin(a) * rad * (gP[5].y > 0.0f ? gP[5].y : 1.0f));
    p = lerp(p, gP[4].xyz + float3(0, 0.7f * (FxRand(id, 8u) - 0.5f), 0), in_);
    const float3 w = FxToWorld(p);
    FxV2P o = MgEmit(w + FxBillboard(uv, sz, sz * lerp(gP[2].z, 1.0f, in_)), uv, id);
    o.a = float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, x, sz); o.b = float4(FxRand(id, 9u), age, in_, 0);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float2 p = i.a.xy; const float r2 = dot(p, p), x = i.a.z; if (r2 >= 1.0f) discard;
    const float3 q = float3(p * i.a.w * gP[3].z * float2(1.0f, gP[2].z), i.b.x * 3.0f + i.b.y * 0.12f) + i.b.x;
    const float4 n = FxNoise3(q, 0.0f), m = FxNoise3(q * 2.7f + 0.3f, 0.0f);
    const float d = saturate((1.0f - r2) * 1.25f + (n.r - 0.5f) * 1.5f + (m.g - 0.5f) * 0.7f - 0.42f - 0.95f * x), a = d * gP[3].x * smoothstep(0.0f, 0.12f, x) * (1.0f - x * x * x) * saturate(1.0f - i.b.z * 1.8f) * FxSoft(i) * smoothstep(0.3f, 1.0f, i.viewZ);
    const float3 nrm = normalize(float3(0, 0.6f, 0) + gCamRight.xyz * p.x + gCamUp.xyz * p.y + MgToCam(i.wpos) * 0.6f);
    float3 own = 0.0f;                                                                    // 自分の灯りは向きを見る（光の側が明るく、裏は暗い）
    [unroll] for (uint k = 0u; k < 2u; ++k) if (gOwnPos[k].w > 0.0f) { const float3 l = gOwnPos[k].xyz - i.wpos; const float dl = length(l), at = saturate(1.0f - dl / gOwnPos[k].w), f = saturate(0.42f + 0.58f * dot(nrm, l / max(dl, 1e-3f))); own += gOwnCol[k].rgb * (at * at * (0.18f + 1.75f * f * f)); }
    const float3 lit = gColB.rgb * (FxAmbient(nrm) + gSunCol.rgb * 0.30f * saturate(0.4f + dot(nrm, gSunDir.xyz)) + own * gColC.rgb * gP[3].y);
    return FxMix(gColA.rgb * gP[3].w * a * exp(-i.b.y * 5.0f) * saturate(0.6f - p.y), lit, a);
}
