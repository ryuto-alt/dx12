// FxSparks.hlsl - 時刻だけで位置が決まる火花・光の粒。粒子（emitters）では出せない「ずらした場所・刃先の通り道・輪の上」から出す。混ぜは add。
//   考え方: Nightglass Afterstrike (c) Kevin Ngo, MIT  https://github.com/kevintngo/nightglass-afterstrike  source/fx/silk.mjs（刃が通った時刻に、通った場所から散らす）
//   格子: 1 x 1 x 個数。p0 = 出方, 速さ 最小 m/秒, 最大 m/秒, 太さの半分 m
//     出方: 0 = 点から球状, 1 = 斬撃の弧の上, 2 = 点へ吸い込まれる, 3 = 立った楕円の輪（XY）, 4 = 地面の円から昇る, 5 = 点から上向きの円錐, 6 = +Z への線に沿う
//   p1 = 寿命 最小 秒, 最大 秒, 出終わるまでの秒, 重力 m/秒^2（下向きが正）   p2 = 空気の抵抗（1/秒）, 尾の長さ 秒, 向きの散り 0..1, 繰り返しの周期 秒（0 = 1 回）
//   p3 = 形: 1 = 半径 m, 幅 m, 始まりの角度, 振る角度 / 3 = 横, 縦の半径 m, 接線の割合, 0 / 0,2,4,5 = 半径 m, 0, 0, 0 / 6 = 長さ m, 半径 m, 0, 0
//   p4 = 1 のとき: 振り切る秒, 前後のつぶれ, 反り上がり m, 接線の割合。x の代わりにほかの出方では「渦の速さ 度/秒」を p4.w
//   p5 = 床の高さ m（ローカル）, 床で跳ねる 1 / しない 0, 0, 0
//   colorA = 主な色, colorB = 冷めた色, colorC = 生まれた瞬間の芯
#include "FxCommon.hlsli"

float3 Ball(uint id, uint salt)
{
    const float z = FxRand(id, salt) * 2.0f - 1.0f, a = FxRand(id, salt + 1u) * FX_TAU, r = sqrt(saturate(1.0f - z * z));
    return float3(r * cos(a), z, r * sin(a));
}
void Spawn(uint id, out float3 p, out float3 v, out float t0)
{
    const float r0 = FxRand(id, 1u), r1 = FxRand(id, 2u), r2 = FxRand(id, 3u);
    const float sp = lerp(gP[0].y, gP[0].z, r2 * r2);
    const float3 b = Ball(id, 4u);
    const uint m = uint(gP[0].x + 0.5f);
    t0 = r0 * gP[1].z; p = 0.0f; v = b * sp;
    if (m == 1u)
    {
        const float s = r0, x = 1.0f - pow(1.0f - min(s, 0.985f), 1.0f / 2.6f);                // 刃の頭が s を通る時刻（FxSlashArc の逆）
        t0 = x * gP[4].x;
        const float a = radians(gP[3].z + gP[3].w * s), rad = gP[3].x - gP[3].y * 0.55f * r1;
        const float3 n = float3(cos(a), 0, sin(a)), tg = float3(-sin(a), 0, cos(a)) * sign(gP[3].w);
        p = float3(n.x * rad, (s - 0.5f) * gP[4].z + (FxRand(id, 7u) - 0.5f) * 0.08f, n.z * rad * gP[4].y);
        v = (tg * gP[4].w + n * (1.0f - gP[4].w) * 0.9f + b * gP[2].z) * sp;
    }
    else if (m == 3u)
    {
        const float a = r1 * FX_TAU; const float3 n = float3(cos(a), sin(a), 0), tg = float3(-sin(a), cos(a), 0);
        p = float3(n.x * gP[3].x, n.y * gP[3].y, 0); v = (n * (1.0f - gP[3].z) + tg * gP[3].z + b * gP[2].z) * sp;
    }
    else if (m == 4u)
    {
        const float a = r1 * FX_TAU, rr = gP[3].x * sqrt(FxRand(id, 7u));
        p = float3(cos(a) * rr, 0.02f, sin(a) * rr); v = (float3(0, 1, 0) + b * gP[2].z) * sp;
    }
    else if (m == 5u) { p = float3(b.x, 0, b.z) * gP[3].x * r1; v = normalize(float3(b.x * gP[2].z, 0.25f + abs(b.y), b.z * gP[2].z) + 1e-4f) * sp; }
    else if (m == 6u)
    {
        p = float3(b.x * gP[3].y, b.y * gP[3].y, r1 * gP[3].x); v = float3(b.x, b.y, b.z * gP[2].z + 0.6f) * sp;
    }
    else p = b * gP[3].x * r1;
}
float3 At(uint id, float3 p, float3 v, float t, float life)
{
    if (gP[0].x > 1.5f && gP[0].x < 2.5f)                                                    // 吸い込み: 渦を巻きながら中心へ加速
    {
        const float x = saturate(t / life), r = gP[3].x * (0.45f + 0.55f * FxRand(id, 8u)) * (1.0f - x * x);
        return FxAround(Ball(id, 4u), normalize(float3(0.2f, 0.3f, 1.0f)), radians(gP[4].w) * x * x) * r;
    }
    const float k = max(gP[2].x, 0.01f), e = (1.0f - exp(-k * t)) / k;
    float3 q = p + v * e; q.y -= gP[1].w * (t - e) / k;
    if (gP[4].w != 0.0f && gP[0].x > 3.5f && gP[0].x < 4.5f) q.xz = FxRot(q.xz, radians(gP[4].w) * t);
    if (gP[5].y > 0.5f && q.y < gP[5].x) q.y = gP[5].x + min((gP[5].x - q.y) * 0.30f, 0.12f) * exp(-t * 1.5f);
    return q;
}

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    float3 p, v; float t0;
    float t = gTime.x; uint id = i.iid;
    const float per = gP[2].w;
    if (per > 0.0f)                                                                          // 繰り返し: 周期ごとに乱数を変える
    {
        const float x = t / per - FxRand(id, 9u);
        if (x < 0.0f) return FxCull();
        id += uint(floor(x)) * 1009u; t = frac(x) * per;
    }
    Spawn(id, p, v, t0);
    const float life = lerp(gP[1].x, gP[1].y, FxRand(id, 10u)), age = per > 0.0f ? t : t - t0;
    if (age < 0.0f || age > life) return FxCull();
    const float x = age / life;
    const float3 a = FxToWorld(At(id, p, v, age, life)), b = FxToWorld(At(id, p, v, max(age - gP[2].y, 0.0f), life));
    const float3 d = a - b; const float L = length(d);
    const float3 tg = L > 1e-5f ? d / L : gCamUp.xyz;
    const float viewZ = dot(a - gCamPos.xyz, gCamFwd.xyz), px = FxPxWorld(viewZ);
    const float w = gP[0].w * gLook.w * (0.45f + 1.1f * FxRand(id, 11u)) * (1.0f - 0.65f * x), ww = FxThin(w, viewZ).x;
    const float3 side = FxRibbonSide(a, tg), axis = L > 1e-5f ? tg : cross(side, gCamFwd.xyz);
    const float g = ww * 3.0f;                                                               // 芯の 3 倍まで淡い光
    const float2 q = uv * 2.0f - 1.0f;
    FxV2P o = (FxV2P)0;
    o.wpos = (a + b) * 0.5f + axis * (q.x * (0.5f * L + g)) + side * (q.y * g);
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj);
    o.viewZ = viewZ; o.uv = uv; o.iid = i.iid;
    o.a = float4(q.x * (0.5f * L + g) / ww, q.y * 3.0f, 0.5f * L / ww, x);
    const float r8 = min(w / (0.8f * px), 1.0f), dim = min(1.0f, r8 * r8 + 0.15f) * min(max(w, 0.8f * px) / px, 1.0f);   // 1 画素より細い分は明るさで返す
    const float tw = 0.75f + 0.25f * sin(age * (18.0f + 20.0f * FxRand(id, 12u)) + FxRand(id, 13u) * FX_TAU);
    const float in_ = gP[0].x > 1.5f && gP[0].x < 2.5f ? smoothstep(0.0f, 0.4f, x) * smoothstep(1.0f, 0.92f, x) : smoothstep(0.0f, 0.04f, x) * pow(1.0f - x, 1.3f);
    o.b = float4(in_ * tw * dim, 0, 0, 0);
    return o;
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float d = length(float2(max(abs(i.a.x) - i.a.z, 0.0f), i.a.y)), along = saturate(0.5f + 0.5f * i.a.x / max(i.a.z + 3.0f, 1e-3f));   // 尾から頭へ明るく
    const float win = saturate(1.0f - d * d / 9.0f), x = i.a.w;
    const float3 c = lerp(gColA.rgb, gColB.rgb, smoothstep(0.2f, 0.95f, x)) * (FxBell(d) * 1.5f + 0.13f * win * win) + gColC.rgb * FxBell(d * 1.5f) * (1.0f - smoothstep(0.0f, 0.55f, x)) * 1.6f;
    return FxAdd(c * i.b.x * lerp(0.25f, 1.0f, along * along) * FxSoft(i));
}
