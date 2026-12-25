// FxEmber.hlsl - 熱い欠片。火から昇り、空気の渦に巻かれて揺らぎ、回りながら明るさが変わり、冷えて暗い赤になって消える。
//   自作。格子 [6,1], blend add, instances = 数。位置は時刻だけで決まる
//   p0 = 生まれる箱の半分 xyz m（y は 0 から上へ）, w 欠片の大きさ（半分）m
//   p1 = x 昇る速さ 最小 m/秒, y 最大, z 寿命 最小 秒, w 最大
//   p2 = x 渦に巻かれる幅 m, y 渦の速さ（1/秒）, z 風 +X m/秒, w 尾の長さ 秒（目の残像。0.02〜0.05）
//   p3 = x 生まれたての温度 K, y 消えるときの温度 K, z 明るさ, w 箱を円にする（1 = 円）
#include "FxMagic.hlsli"

float3 Path(uint id, float3 s, float up, float t)
{
    const float a = FxRand(id, 5u) * FX_TAU, b = FxRand(id, 6u) * FX_TAU, w = gP[2].y * lerp(0.7f, 1.4f, FxRand(id, 7u)), k = 1.0f - exp(-1.1f * t), y = up * (t + 0.55f * (1.0f - exp(-2.5f * t)));
    float2 c = float2(sin(w * t + a + 1.1f * y) + 0.45f * sin(2.3f * w * t + b), cos(0.83f * w * t + b + 0.9f * y) + 0.45f * cos(2.1f * w * t + a));
    c -= float2(sin(a) + 0.45f * sin(b), cos(b) + 0.45f * cos(a));
    return s + float3(gP[2].x * k * c.x + gP[2].z * t * (0.6f + 0.4f * k), y + 0.35f * gP[2].x * k * sin(1.7f * w * t + b), gP[2].x * k * c.y);
}
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    const float P = lerp(gP[1].z, gP[1].w, FxRand(i.iid, 1u)), s = gTime.w / P + FxRand(i.iid, 2u), c = floor(s), age = (s - c) * P;
    const uint  id = i.iid + 4099u * uint(c);
    if (gTime.w < age) return FxCull();                                        // 置いた瞬間に、途中の欠片を出さない
    float3 b = float3(FxRand(id, 8u), FxRand(id, 9u), FxRand(id, 10u));
    if (gP[3].w > 0.5f) { const float r = sqrt(b.x), a = b.z * FX_TAU; b.x = 0.5f + 0.5f * r * cos(a); b.z = 0.5f + 0.5f * r * sin(a); }
    const float3 st = float3((b.x * 2.0f - 1.0f) * gP[0].x, b.y * gP[0].y, (b.z * 2.0f - 1.0f) * gP[0].z);
    const float up = lerp(gP[1].x, gP[1].y, FxRand(id, 11u) * FxRand(id, 12u)), x = age / P, tail = min(gP[2].w, age);
    const float3 A = FxToWorld(Path(id, st, up, age - tail * (1.0f - uv.x))), D = FxToWorld(Path(id, st, up, age)) - FxToWorld(Path(id, st, up, max(age - 0.02f, 0.0f)));
    const float  z = dot(A - gCamPos.xyz, gCamFwd.xyz), big = FxRand(id, 13u), w = gP[0].w * gLook.w * (0.35f + 1.3f * big * big * big) * (1.0f - 0.5f * x);
    // 平たい欠片が回って、正面を向いたときだけ太く明るい
    const float spin = age * lerp(5.0f, 16.0f, FxRand(id, 14u)) + FxRand(id, 15u) * FX_TAU, face = 0.30f + 0.70f * abs(sin(spin));
    const float2 th = FxThin(w * lerp(0.55f, 1.0f, face), z);
    const float3 tg = D * rsqrt(max(dot(D, D), 1e-12f)), side = FxRibbonSide(A, tg);
    FxV2P o; o.wpos = A + side * ((uv.y * 2.0f - 1.0f) * th.x * 2.6f) + tg * ((uv.x * 2.0f - 1.0f) * th.x * 1.6f);
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj); o.nrm = 0.0f; o.uv = uv; o.viewZ = z; o.iid = id;
    const float cool = pow(saturate(x), 0.75f), flare = 1.0f + 0.25f * sin(age * 7.0f + big * 30.0f);
    o.a = float4(lerp(gP[3].x, gP[3].y, cool) * lerp(0.93f, 1.05f, FxRand(id, 16u)), th.y * face * flare * smoothstep(0.0f, 0.06f, x) * smoothstep(1.0f, 0.72f, x), length(D) / 0.02f * tail / max(th.x, 1e-5f) * 0.5f + 1.6f, 0.0f);
    o.b = 0.0f;
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float u = (i.uv.x * 2.0f - 1.0f) * i.a.z, end = max(abs(u) - (i.a.z - 1.6f), 0.0f), v = (i.uv.y * 2.0f - 1.0f) * 2.6f;
    const float  c = exp(-v * v - end * end * 1.6f) * lerp(0.25f, 1.0f, smoothstep(0.0f, 0.8f, i.uv.x));
    // 明るさは温度で大きく変わるが、目に見える幅に収める（冷えた欠片も、暗い赤で読める）
    const float3 h = MgHeat(i.a.x); const float m = max(h.r, 1e-6f);
    return FxAdd(h / m * (pow(m, 0.42f) * gP[3].z * c * i.a.y * FxSoft(i)));
}
