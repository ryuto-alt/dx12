// FxGroundMist.hlsl - 床の線から立つ、砂ぼこりと低い蒸気。線を走る力が通った所から順に湧き、床すれすれを外へ流れて薄れる。混ぜは alpha。
//   自作。格子 1 x 1 x 個数。softDistance 0.15..0.3 を付ける
//   p0 = 線の始まりの z m, 終わりの z m, 床の高さ m（ローカル）, 立つ高さ m
//   p1 = 走り切る秒, そのあと湧き続ける秒, 寿命 最小 秒, 最大 秒
//   p2 = 大きさ 生まれ m, 終わり m, 外へ流れる速さ m/秒, 縦のつぶれ（1 = 丸, 0.35 = 低い）
//   p3 = 濃さ 0..1, 自分の灯りの受け方, ノイズの細かさ, 根元の熱の光り
//   p4 = 0 でなければ、線ではなく点から輪に広がる: 湧く所の半径 m, 渦の速さ rad/秒, 世界の上へ昇る速さ m/秒（壁に貼って使うとき）, カメラの側へ寄せる量（大きさに対する倍率。壁に刺さって直線で切れるのを防ぐ）（p0.x・p0.y は使わない）
//   colorA = 熱の光り, colorB = ほこりの色（反射率）, colorC = 自分の灯りの色味
#include "FxMagic.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint id = i.iid;
    const float r0 = FxRand(id, 1u), r1 = FxRand(id, 2u), r2 = FxRand(id, 3u), late = FxRand(id, 4u);
    const float t0 = gP[1].x * r0 + gP[1].y * late * late, life = lerp(gP[1].z, gP[1].w, r2), age = gTime.x - t0, x = age / life;
    if (age < 0.0f || x >= 1.0f) return FxCull();
    const float sg = r1 > 0.5f ? 1.0f : -1.0f, ease = 1.0f - exp(-age * 2.6f), sz = lerp(gP[2].x, gP[2].y, ease) * (0.6f + 0.8f * FxRand(id, 5u)) * gLook.w;
    const float3 p = float3(sg * (0.04f + gP[2].z * (0.3f + FxRand(id, 6u)) * ease / 2.6f), gP[0].z + gP[0].w * FxRand(id, 7u) * ease + sz * gP[2].w * 0.55f, lerp(gP[0].x, gP[0].y, r0) + 0.25f * ease * (FxRand(id, 8u) - 0.3f));
    const float an = r0 * 97.0f * FX_TAU + gP[4].y * age, rr = gP[4].x * sqrt(FxRand(id, 12u)) + abs(p.x) * 1.6f;
    const float3 w = FxToWorld(gP[4].x > 0.0f ? float3(cos(an) * rr, p.y, sin(an) * rr) : p) + float3(0, gP[4].z * (0.6f + 0.8f * r2) * (1.0f - exp(-age * 1.1f)) / 1.1f, 0);
    FxV2P o = MgEmit(w + MgToCam(w) * (sz * gP[4].w) + FxBillboard(uv, sz, sz * gP[2].w), uv, id);
    o.a = float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, x, sz); o.b = float4(FxRand(id, 9u), age, r0, 0);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float2 p = i.a.xy; const float r2 = dot(p, p), x = i.a.z; if (r2 >= 1.0f) discard;
    const float3 q = float3(p * i.a.w * gP[3].z * float2(1.0f, gP[2].w), i.b.x * 3.0f + i.b.y * 0.10f) + i.b.x;
    const float4 n = FxNoise3(q, 0.0f), m = FxNoise3(q * 2.7f + 0.3f, 0.0f);
    const float d = saturate((1.0f - r2) * 1.25f + (n.r - 0.5f) * 1.5f + (m.g - 0.5f) * 0.7f - 0.42f - 0.55f * x), a = d * gP[3].x * smoothstep(0.0f, 0.10f, x) * (1.0f - x) * FxSoft(i) * smoothstep(0.3f, 1.0f, i.viewZ);
    if (a < 0.004f) discard;
    const float3 nrm = normalize(float3(0, 0.6f, 0) + gCamRight.xyz * p.x + gCamUp.xyz * p.y + MgToCam(i.wpos) * 0.6f);
    const float3 lit = gColB.rgb * (FxAmbient(nrm) + gSunCol.rgb * 0.12f * saturate(0.4f + dot(nrm, gSunDir.xyz)) + FxOwnLight(i.wpos) * gColC.rgb * gP[3].y);
    return FxMix(gColA.rgb * gP[3].w * a * exp(-i.b.y * 5.0f) * saturate(0.6f - p.y), lit, a);
}
