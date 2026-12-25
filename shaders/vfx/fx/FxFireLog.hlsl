// FxFireLog.hlsl - 焚き火の薪と熾火。薪は先を寄せて組み、火に近い所ほど黒く炭になり、割れ目が息をするように赤く光る。
//   自作。格子 [22,14], blend solid, instances = 薪の本数 + 熾火の数。原点が床の真ん中
//   p0 = x 薪の本数, y 薪の長さ m, z 薪の太さ（半径）m, w 組んだ円の半径 m
//   p1 = x 熾火の散る半径 m, y 熾火の大きさ m, z 割れ目の温度（K。1100 前後）, w 息をする速さ（1/秒）
//   colA.rgb = 樹皮の色, colB.rgb = 炭の色, colC.rgb = 灰の色（どれもアルベド）
#include "FxMagic.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint n = uint(gP[0].x), id = i.iid;
    const uint2 ij = uint2(uv * float2(gGrid.xy) + 0.5f);
    const float a = float(ij.x % gGrid.x) / gGrid.x * FX_TAU;                  // 継ぎ目は同じ点
    float3 p, nr; float4 A;
    if (id < n)
    {
        const float L = gP[0].y * lerp(0.80f, 1.15f, FxRand(id, 1u)), R = gP[0].z * lerp(0.75f, 1.25f, FxRand(id, 2u));
        const float an = (float(id) + 0.35f * (FxRand(id, 3u) - 0.5f)) / n * FX_TAU, el = radians(lerp(14.0f, 40.0f, FxRand(id, 4u)));
        const float3 ax = normalize(float3(-cos(an + 0.35f) * cos(el), sin(el), -sin(an + 0.35f) * cos(el)));   // 外の端が床、内の端が上
        const float3 b0 = float3(cos(an) * gP[0].w, R * 0.75f, sin(an) * gP[0].w), sx = normalize(cross(ax, float3(0, 1, 0))), sy = cross(sx, ax);
        const float v = saturate((float(ij.y) - 1.0f) / float(gGrid.y - 2u)), cap = ij.y == 0u || ij.y == gGrid.y ? 0.0f : 1.0f;
        const float y = v * L, wob = FxNoise2(float2(a * 1.6f + id * 7.0f, y * 9.0f)) - 0.5f, ridge = FxNoise2(float2(cos(a) * 3.2f + id * 5.0f, sin(a) * 3.2f + y * 3.0f)) - 0.5f;
        const float r = R * cap * (1.0f + 0.30f * wob + 0.34f * ridge) * lerp(1.0f, 0.62f + 0.25f * FxRand(id, 6u), v * v);   // 燃えた先は細る
        const float2 crook = R * 0.9f * float2(sin(y * 7.0f + id), cos(y * 5.0f + id * 2.0f)) * v;
        nr = sx * cos(a) + sy * sin(a);
        p = b0 + ax * (y + (cap < 0.5f ? 0.0f : R * 0.22f * ridge)) + nr * r + sx * crook.x + sy * crook.y;
        A = float4(a / FX_TAU * 3.0f, y / max(R, 1e-3f) * 0.5f, v, 0.0f);
        if (cap < 0.5f) nr = ax * (v < 0.5f ? -1.0f : 1.0f);
    }
    else
    {
        const float an = FxRand(id, 1u) * FX_TAU, rr = gP[1].x * sqrt(FxRand(id, 2u)), s = gP[1].y * lerp(0.45f, 1.15f, FxRand(id, 3u) * FxRand(id, 8u) + 0.2f);
        float3 q = FxSphere(float2(float(ij.x % gGrid.x) / gGrid.x, uv.y));
        const uint key = (ij.y == 0u || ij.y == gGrid.y) ? ij.y * 97u : (ij.x % gGrid.x) + ij.y * 97u;
        q = sign(q) * pow(abs(q), 0.62f) * float3(1.0f, 0.62f, 0.75f) * (0.86f + 0.28f * FxNoise2(float2(q.x + q.z * 2.0f, q.y * 2.0f) * 2.3f + id * 9.0f) + 0.05f * FxRand(key, 5u + id));
        q = FxAround(q, normalize(float3(FxRand(id, 9u) - 0.5f, 0.6f, FxRand(id, 10u) - 0.5f)), FxRand(id, 11u) * FX_TAU);
        nr = q; p = float3(cos(an) * rr, s * 0.30f + 0.05f * saturate(1.0f - rr / gP[1].x) , sin(an) * rr) + q * s;
        A = float4(uv.x * 2.0f, uv.y * 1.4f, 0.75f + 0.25f * FxRand(id, 12u), 1.0f);
    }
    FxV2P o = FxEmit(p, nr, uv, id); o.a = A; o.b = float4(p, 0.0f);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float3 p = i.b.xyz; const float seed = FxRand(i.iid, 20u);
    float3 g = cross(ddx(i.wpos), ddy(i.wpos)); g *= rsqrt(max(dot(g, g), 1e-20f));
    const float3 toCam = MgToCam(i.wpos); if (dot(g, toCam) < 0.0f) g = -g;
    float3 n = normalize(normalize(i.nrm + 1e-5f) + 0.55f * g);
    if (dot(n, toCam) < 0.0f) n = g;
    // 炭の割れ目: 四角く割れた鱗。1 周で継ぎ目が合うように 3D の位置で読む
    const float px = FxPxWorld(i.viewZ), raw = log2(max(px * 5.0f * 64.0f, 1e-3f)), lod = clamp(raw, 0.0f, 5.0f);
    const float4 a = FxNoise3(p * 5.0f + seed, lod), b = FxNoise3(p * 14.0f + seed * 3.0f, clamp(raw + 1.5f, 0.0f, 5.0f)), c = FxNoise3(float3(p.x, p.y, p.z) * 34.0f + seed, clamp(raw + 2.8f, 0.0f, 5.0f));
    const float bark = FxNoise3(float3(p.x, p.y, p.z) * 7.0f + float3(0.0f, seed, 0.0f), lod).b;
    const float dist = length(float3(p.x, p.y - 0.10f, p.z));
    const float heat = i.a.w > 0.5f ? 0.80f + 0.35f * seed - 1.0f * length(p.xz) / max(gP[1].x, 0.01f) * 0.55f : 1.30f - dist / max(gP[0].w * 1.15f, 0.01f);   // 火の芯に近いほど 1
    const float charK = smoothstep(-0.25f, 0.22f, heat + 0.5f * (a.r - 0.5f)), ash = charK * smoothstep(0.42f, 0.85f, 0.55f * b.a + 0.45f * c.a + 0.18f * n.y) * smoothstep(0.1f, 0.6f, n.y + 0.4f);
    float3 alb = lerp(gColA.rgb * (0.45f + 1.1f * bark), gColB.rgb * (0.6f + 0.8f * a.g), charK);
    alb = lerp(alb, gColC.rgb * (0.5f + 0.9f * c.r), 0.55f * ash);
    // 熾: 割れ目の奥と、火に向いた下側が赤い。風で一斉でなく、場所ごとに息をする
    const float breathe = 0.5f + 0.5f * sin(gTime.w * gP[1].w * (0.7f + 0.6f * seed) + 9.0f * a.a + seed * 20.0f) * (0.6f + 0.4f * sin(gTime.w * gP[1].w * 0.37f + seed * 9.0f));
    const float line1 = smoothstep(0.15f, 0.02f, abs(b.r - 0.5f + 0.12f * (c.a - 0.5f))), line2 = smoothstep(0.09f, 0.01f, abs(c.r - 0.5f)), crack = saturate((0.95f * line1 + 0.55f * line2) * (0.25f + 1.3f * smoothstep(0.35f, 0.65f, a.a)) + (i.a.w > 0.5f ? 0.35f * c.a : 0.0f)), under = saturate(0.55f - 0.6f * n.y);
    const float glow = saturate(heat * 1.25f + 0.10f) * saturate(crack * (0.70f + 0.45f * under) + 0.10f * under * c.a + 0.22f * i.a.w - 0.45f * ash) ;
    const float K = gP[1].z * (0.74f + 0.28f * glow + 0.07f * breathe * glow);
    const float3 hot = glow > 0.02f ? MgHeat(K) * (520.0f * smoothstep(0.05f, 0.55f, glow) * (0.12f + 1.6f * crack * crack) * (0.45f + 1.1f * c.a)) : 0.0f;
    float3 own = 0.0f;
    for (uint k = 0u; k < 2u; ++k)
    {
        if (gOwnPos[k].w <= 0.0f) continue;
        const float3 d = gOwnPos[k].xyz - i.wpos; const float r = length(d), f = saturate(1.0f - r / gOwnPos[k].w);
        own += gOwnCol[k].rgb * (f * f * saturate(0.10f + 0.90f * dot(n, d) / max(r, 1e-3f)));
    }
    const float ao = saturate(0.35f + 5.0f * p.y) * (0.55f + 0.45f * smoothstep(0.2f, 0.6f, a.g));
    return FxSolid((alb * own * 0.32f + FxLit(alb, n)) * ao + hot * gLook.x);
}
