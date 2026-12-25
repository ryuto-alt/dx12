// FxSmokeTrail.hlsl - 煙の尾を引いて弧を描く、燃える破片。instance ごとに 1 本。先端は白熱した塊、すぐ後ろは炎、その後ろは太っていく煙で、古い所からちぎれて消える。
//   自作。格子 [56, 6], instances = 本数（4〜5）, blend alpha, resolution full
//   p0 = x 横の速さの最大 m/s, y 上への速さの最小, z 最大, w 重力 m/s2（正の数）
//   p1 = x 空気の抵抗（1/秒）, y 煙が残る秒（1 本ごとに 0.55〜1 倍）, z 太さの始まり m, w 太さの伸び（1 秒後の半分の幅 m）
//   p2 = x 先端の塊の大きさ m, y 炎の長さ（秒。煙の若い所が光る）, z 濃さ 0..1, w 出る高さ m
//   p3 = x 最初の向き（度）, y 出始めの遅れの最大（秒）, z 火の玉の半径 m（中にも、カメラから見て重なる所にも描かない）, w 燃え尽きる秒（1 本ごとに 0.45〜1 倍）
//   colA.rgb = 炎の色, colB.rgb = 煙の地の色（アルベド）, colC.rgb = 先端の色
#include "FxCommon.hlsli"

// 1 本ごとの、煙が残る秒と、燃え尽きる秒
void Fate(uint id, out float life, out float burn)
{
    life = gP[1].y * lerp(0.55f, 1.0f, FxRand(id, 15u));
    burn = max(gP[3].w * lerp(0.45f, 1.0f, FxRand(id, 16u)), 0.1f);
}
struct Shot { float3 v; float delay; float land; float size; };
float3 At(Shot s, float t)
{
    const float k = max(gP[1].x, 1e-3f), e = (1.0f - exp(-k * t)) / k, g = gP[0].w;
    return float3(s.v.x * e, gP[2].w + (s.v.y + g / k) * e - g * t / k, s.v.z * e);
}
Shot Make(uint id)
{
    Shot s;
    const float a = radians(gP[3].x) + (float(id) + 0.8f * (FxRand(id, 1u) - 0.5f)) * FX_TAU / max(float(gGrid.z), 1.0f) * 1.0f;
    const float r = FxRand(id, 2u);
    const float h = gP[0].x * lerp(0.55f, 1.0f, r);
    s.v = float3(cos(a) * h, lerp(gP[0].y, gP[0].z, FxRand(id, 3u)), sin(a) * h);
    s.delay = gP[3].y * FxRand(id, 4u);
    s.size = lerp(0.6f, 1.45f, FxRand(id, 5u));
    // 落ちる時刻（二分法。上がって下りるだけなので、頂上より後で高さが 0 になる所は 1 つ）
    const float k = max(gP[1].x, 1e-3f);
    float lo = log(1.0f + s.v.y * k / gP[0].w) / k, hi = lo + 6.0f;
    [unroll] for (int j = 0; j < 14; ++j) { const float m = 0.5f * (lo + hi); if (At(s, m).y > 0.03f) lo = m; else hi = m; }
    s.land = lo;
    return s;
}
FxV2P VSMain(FxVIn i)
{
    const uint id = i.iid;
    const float2 uv = FxGridUv(i.vid);
    const Shot s = Make(id);
    const float now = gTime.x - s.delay;
    if (now <= 0.0f) return FxCull();
    float life, burn;
    Fate(id, life, burn);
    const float head = min(min(now, s.land), burn), tail = max(now - life, 0.0f);
    if (tail >= head) return FxCull();
    // u = 0 が先端。先端の近くを細かく
    const float te = lerp(head, tail, pow(uv.x, 1.6f));
    const float age = now - te;
    const float3 p0 = At(s, te), p1 = At(s, te + 0.01f);
    float3 p = p0;
    // 煙は出た所で止まり、少し昇って、もまれる
    const float  drift = 1.0f - exp(-1.6f * age);
    const float3 q = p0 * 0.055f + float3(FxRand(id, 7u), FxRand(id, 8u), FxRand(id, 9u)) * 7.0f;
    p += (FxNoise3(q, 0.0f).agb - 0.5f) * float3(1.0f, 0.7f, 1.0f) * (1.5f * drift) + float3(0.12f, 0.28f, 0.0f) * age * drift;
    p.y = max(p.y, 0.04f);
    FxV2P o = FxEmit(p, normalize(p1 - p0 + 1e-5f), uv, id);
    const float w = s.size * (gP[1].z + gP[1].w * (0.45f * saturate(age / 0.25f) * 0.25f + 0.85f * age * age)) * (0.55f + 0.9f * FxNoise3(float3(te * 1.1f, FxRand(id, 14u) * 5.0f, 0.6f), 0.0f).g) * smoothstep(0.0f, 0.06f, age + 0.003f) * gLook.w;
    const float3 side = FxRibbonSide(o.wpos, o.nrm);
    const float  v = uv.y * 2.0f - 1.0f;
    o.nrm  = side;
    o.wpos += side * (v * max(w, FxPxWorld(o.viewZ)));
    o.pos  = mul(float4(o.wpos, 1.0f), gViewProj);
    o.a = float4(age, te, uv.x * (now - s.land > 0.0f ? 1.0f : 0.0f) + (now - s.land > 0.0f ? 0.0f : 1.0f), w);   // z = 着地して止まった端からの距離（切り口をぼかす）
    o.b = float4(p0 + float3(FxRand(id, 11u), FxRand(id, 12u), FxRand(id, 13u)) * 11.0f, FxRand(id, 14u));
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float v = i.uv.y * 2.0f - 1.0f, age = i.a.x;
    float life, burn;
    Fate(i.iid, life, burn);
    const float w = max(i.a.w / gLook.w, 1e-3f), k = saturate(age / life);
    // 模様は出た場所に貼り付く（進む破片に付いていかない）
    const float3 rnd = float3(FxRand(i.iid, 11u), FxRand(i.iid, 12u), FxRand(i.iid, 13u)) * 11.0f;
    //   空間の位置だけで読む（どの向きにも同じ大きさの塊になる。場所を曲げると大理石の筋に見える）
    const float3 q = FxToLocal(i.wpos) - float3(0.12f, 0.28f, 0.0f) * age + rnd;
    const float  n0 = FxNoise3(q * 0.42f, 0.0f).r, n1 = FxNoise3(q.yzx * 0.97f + 0.37f, 0.0f).g, n2 = FxNoise3(q.zxy * 2.3f + 0.71f, 0.0f).b;
    const float  n = 0.55f * n0 + 0.30f * n1 + 0.15f * n2;
    // 吐く煙はとぎれとぎれ。強い所だけが塊として残り、間は切れる
    const float  puff = smoothstep(0.40f, 0.62f, FxNoise3(float3(i.a.y * 1.35f, i.b.w * 7.0f, 0.3f), 0.0f).a);
    const float  vv = v + (0.9f * (n0 - 0.5f) + 0.5f * (n1 - 0.5f)) * smoothstep(0.0f, 0.25f, k);   // 輪郭も模様で崩す
    const float  prof = exp(-vv * vv * lerp(2.2f, 3.4f, k)) * smoothstep(1.0f, 0.62f, abs(v));       // 端で必ず 0。管の輪郭を作らない
    // 若い所は細く濃く、古い所ほどしきい値に食われて、薄い切れ切れになる
    const float  body = prof * (0.30f + 1.45f * n) * lerp(1.0f, 0.30f + 1.0f * puff, smoothstep(0.02f, 0.22f, age));
    const float  th = lerp(0.04f, 0.48f, k);
    float dens = smoothstep(th, th + lerp(0.35f, 0.60f, k), body) * lerp(1.0f, 0.62f, smoothstep(0.0f, 0.6f, k)) * (1.0f - smoothstep(0.55f, 1.0f, k));
    // 火の玉の中と、カメラから見て火の玉に重なる所には描かない。根元は離れた所で薄れて消える
    const float3 lp = FxToLocal(i.wpos);
    const float  R = gP[3].z, now = gTime.x;
    const float3 c = float3(0.0f, 0.9f + 1.5f * min(now, 1.2f), 0.0f);
    const float3 cw = FxToWorld(c), rd = gCamPos.w > 0.5f ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz), oc = cw - i.wpos;
    const float  ray = length(oc - rd * dot(oc, rd)) / gLook.w;                                // 視線と火の玉の中心の距離
    const float  clear = smoothstep(R + 0.1f, R + 0.9f, ray);
    const float  root = smoothstep(R + 0.5f, R + 1.3f + 0.5f * i.b.w, length(i.b.xyz - rnd - c));
    const float  out1 = 1.0f - smoothstep(0.65f, 1.0f, i.a.y / burn);                          // 燃え尽きるにつれて吐かなくなる
    dens *= clear * root * out1 * smoothstep(0.0f, 0.02f, age) * smoothstep(0.0f, 0.18f, i.a.z);
    // 炎: 若い所だけ。芯は白く、縁へ赤く落ちる
    const float hot = saturate(1.0f - age / max(gP[2].y * (0.5f + 1.0f * n0), 1e-3f));
    const float flame = hot * hot * smoothstep(0.05f, 0.80f, prof * (0.30f + 1.2f * n)) * clear * out1;
    const float3 fire = gColA.rgb * lerp(float3(1.0f, 0.16f, 0.02f), float3(1.6f, 1.0f, 0.42f), smoothstep(0.25f, 0.95f, flame)) * flame;
    // 光: 上から空と太陽、下から自分の火
    const float3 side = normalize(i.nrm), toCam = -rd;
    const float3 nw = normalize(side * (0.6f * v + 1.6f * (n0 - 0.5f)) + float3(0.0f, 1.4f * (n1 - 0.4f), 0.0f) + toCam * 0.7f + 1e-4f);
    const float3 amb = FxAmbient(nw);   // 薄い帯が空の青を強く受けると紫に見えるので、色を抜く
    const float3 lit = gColB.rgb * (lerp(amb, dot(amb, 0.333f), 0.75f) + gSunCol.rgb * (gSunDir.w * (0.30f + 0.70f * saturate(dot(nw, gSunDir.xyz) * 0.6f + 0.4f)) / FX_PI) + FxOwnLight(i.wpos) * (0.10f * (0.6f + 0.8f * n1))) * (0.35f + 0.75f * n) * lerp(1.0f, 0.6f, prof);
    // 先端の白熱した塊
    const float tip = exp(-age * age / 0.0009f) * exp(-v * v * 5.0f) * clear * out1;
    return FxMix((fire + gColC.rgb * tip) * FxSoft(i), lit, dens * gP[2].z * FxSoft(i));
}
