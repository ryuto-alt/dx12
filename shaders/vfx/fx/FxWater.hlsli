// FxWater.hlsli - 飛び散る水の動き（自作）。膜（FxWaterSheet）と玉（FxWaterDrop）が、同じ式から同じ場所を出す。
//   膜の 1 点は、刃（または床の線）が通った時刻に生まれ、先の縁ほど速く外へ飛ぶ。だから膜は伸びて薄くなり、穴があき、縁が指になり、玉にちぎれる
//   p0 = 弧: 半径 m, 膜の端が細る割合 0..1, 始まりの角度（度）, 振る角度（度） / 線: 始まりの z m, 終わりの z m, 横のずれ m, 外への倒れ
//   p1 = 走り切る秒, 先の縁の速さ m/秒, 刃の向きへ流れる速さ m/秒, 空気の抵抗 1/秒
//   冠（p2.x = 2。ローカルの +Y へ開く放射状の膜）: p0 = 根元の輪の半径 m, 0, 始まりの角度, 回る角度（360 より多めにして、端を重ねる）, p2.y = 開き（軸からの度）, p1.x は使わない
//   WT_CUP = 弧の膜の丸み m（内側ほど面の外へ反る。真横から見ても帯にならない）。使う側が #include の前に決める
//   p2 = 0 弧 / 1 床の線 / 2 冠, 前後のつぶれ, 反り上がり m（線では床の高さ m）, 膜の寿命 秒
//   p3 = 縁の太さの半分 m, 指の長さ m, 指の間隔 m, 穴の間隔 m
//   p4 = 生まれたときの膜の幅 m, 後ろの縁の遅れ 0..1（1 = 動かない）, 面のうねり m, 形の種
#ifndef UNO_FX_WATER_HLSLI
#define UNO_FX_WATER_HLSLI
#include "FxMagic.hlsli"
#ifndef WT_CUP
#define WT_CUP 0.0f
#endif
struct WtP { float3 p; float age; float stretch; float w; float env; float ss; };
float WtLen()  { return gP[2].x > 1.5f ? 0.45f * radians(abs(gP[0].w)) : gP[2].x > 0.5f ? abs(gP[0].y - gP[0].x) : gP[0].x * radians(abs(gP[0].w)); }
float WtPass(float s) { return gP[2].x > 1.5f ? 0.0f : gP[2].x > 0.5f ? s * gP[1].x : MgPassed(s, gP[1].x); }
float WtEnv(float s)
{
    const float e = pow(saturate(sin(FX_PI * saturate(s))), 0.55f), n = FxNoise2(float2(s * WtLen() * 1.3f, gP[4].w * 7.0f + 2.0f));
    if (gP[2].x > 1.5f) return smoothstep(0.0f, 0.10f, s) * smoothstep(1.0f, 0.90f, s) * (0.45f + 1.05f * smoothstep(0.25f, 0.75f, FxNoise2(float2(s * WtLen() * 0.85f + 5.0f, gP[4].w * 3.0f)))) * (0.40f + 0.62f * FxNoise2(float2(s * WtLen() * 2.1f, gP[4].w * 7.0f + 2.0f)) + 0.85f * pow(FxNoise2(float2(s * WtLen() * 5.3f, gP[4].w * 5.0f + 9.0f)), 2.0f));   // 冠: 長い舌と短い舌が混ざる
    if (gP[2].x > 0.5f) { const float c = FxNoise2(float2(s * WtLen() * 3.7f, gP[4].w * 5.0f + 9.0f)); return e * (0.12f + 1.9f * n * n + 0.9f * c * c * c); }   // 床の膜: 高い所と低い所の差を大きくする（そろうと丸太に見える）
    return e * (0.75f + 0.5f * n);
}
float WtLife(float s) { return gP[2].w * (0.75f + 0.5f * FxNoise2(float2(s * WtLen() * 1.9f, gP[4].w * 3.0f + 11.0f))); }
// s = 線に沿う位置 0..1, l = 先の縁から内側へ m（生まれたときの長さ。負 = 縁の外。こちらは実際の長さ）, t = レイヤーの時刻
WtP WtAt(float s, float l, float t)
{
    WtP o; o.age = max(t - WtPass(s), 0.0f); o.env = WtEnv(s); o.w = max(gP[4].x * (gP[2].x > 0.5f ? 0.15f + 0.85f * saturate(o.env) : o.env), 1e-3f);
    const float k = max(gP[1].w, 0.01f), e = (1.0f - exp(-k * o.age)) / k, V = gP[1].y * o.env, in01 = saturate(l / o.w), out_ = V * (1.0f - gP[4].y * in01) * e, sm = s * WtLen();
    o.stretch = 1.0f + V * gP[4].y * e / o.w; o.ss = 1.0f; float3 q;
    const float wob = (FxNoise2(float2(sm * 1.7f + 3.0f, l * o.stretch * 1.3f + gP[4].w)) - 0.5f + 0.4f * (FxNoise2(float2(sm * 5.1f, l * o.stretch * 3.7f + 9.0f)) - 0.5f)) * gP[4].z * saturate(o.age * 5.0f);
    if (gP[2].x > 1.5f)
    {
        const float a = radians(gP[0].z + gP[0].w * s), th = radians(gP[2].y), h = out_ + max(o.w - max(l, 0.0f), 0.0f) + max(-l, 0.0f), H = max(V * e + o.w, 0.05f), rr = gP[0].x + h * sin(th) * (0.60f + 0.55f * h / H);   // ラッパの形に開く
        q = float3(cos(a) * rr, h * cos(th) + wob * saturate(h * 4.0f), sin(a) * rr); o.ss = max(rr / 0.45f, 0.15f);
        q = FxToWorld(q); q.y -= 9.8f * (o.age - e) / k * (1.0f - in01);
    }
    else if (gP[2].x > 0.5f)
    {
        const float sg = gP[0].w < 0.0f ? -1.0f : 1.0f, h = out_ + max(o.w - max(l, 0.0f), 0.0f) + max(-l, 0.0f), H = max(V * e, 0.05f);
        q = float3(gP[0].z + gP[0].w * h * (0.5f + 0.7f * h / H) + wob * saturate(h * 4.0f), gP[2].z + h, lerp(gP[0].x, gP[0].y, s) + gP[1].z * e * (1.0f - in01));
        q = FxToWorld(q); q.y -= 9.8f * (o.age - e) / k * (1.0f - in01);
    }
    else
    {
        const float a = radians(gP[0].z + gP[0].w * s), R = gP[0].x; const float3 n = float3(cos(a), 0, sin(a) * gP[2].y), tg = float3(-sin(a), 0, cos(a) * gP[2].y) * sign(gP[0].w);
        q = n * (R - l + out_) + tg * (gP[1].z * e * (1.0f - 0.35f * in01)); q.y += (s - 0.5f) * gP[2].z + wob + WT_CUP * o.env * in01 * in01; o.ss = (R + out_) / R;
        q = FxToWorld(q); q.y -= 9.8f * (o.age - e) / k;
    }
    o.p = q; return o;
}
// 膜に開く穴の並び。升ごとに 1 つ。k = 升の番号, 戻り = 穴の中心（膜の上の m）
float2 WtHole(int2 k, float S, uint sd) { const uint h = FxPcg(asuint(k.x) * 73u ^ FxPcg(asuint(k.y) + sd * 131u)); return (float2(k) + 0.5f + 0.74f * (float2(FxRand(h, 1u), FxRand(h, 2u)) - 0.5f)) * S; }
float  WtHoleRand(int2 k, uint sd) { return FxRand(FxPcg(asuint(k.x) * 73u ^ FxPcg(asuint(k.y) + sd * 131u)), 3u); }
// 当たった点のまわりは、外へ押されて横に伸びる。伸びたあとで穴が丸く見えるように、先に広げた座標で穴を並べる。h = 当たった点からの位置 m
static const float WT_SPREAD = 0.45f;
float2 WtSpread(float2 h) { const float r = max(length(h), 1e-3f); return h * ((r + WT_SPREAD) / r); }
float2 WtUnspread(float2 n) { const float r = max(length(n), 1e-3f); return n * (max(r - WT_SPREAD, 0.02f) / r); }
// 糸は穴と穴の境に残る。境をゆがめて、糸を曲げる
float2 WtBend(float2 h, float S) { return (float2(FxNoise2(h * (1.35f / S) + 3.0f), FxNoise2(h * (1.35f / S) + 37.0f)) - 0.5f) * (S * 0.75f); }
// 自分の灯りの、水の面での照り（鋭い点）と、水を抜けて来る光。n = 面の向き, v = カメラへ
float3 WtGlint(float3 wp, float3 n, float3 v, float sharp)
{
    float3 c = 0.0f;
    [unroll] for (uint k = 0u; k < 2u; ++k)
    {
        if (gOwnPos[k].w <= 0.0f) continue;
        const float3 d = gOwnPos[k].xyz - wp; const float r = length(d), a = saturate(1.0f - r / gOwnPos[k].w); const float3 l = d / max(r, 1e-3f);
        const float s = pow(saturate(dot(n, normalize(l + v))), sharp), th = pow(saturate(dot(refract(-v, n, 0.752f), l)), sharp * 0.25f);
        c += gOwnCol[k].rgb * (a * a * (s * (sharp + 8.0f) * 0.010f + th * 0.45f));
    }
    if (gSunDir.w > 0.5f) c += dot(gSunCol.rgb, 0.3333f) * float3(0.05f, 0.34f, 1.05f) * (pow(saturate(dot(n, normalize(gSunDir.xyz + v))), sharp) * (sharp + 8.0f) * 0.010f);
    return c;
}
// 奥の絵を曲げて見る水の色。n = 面の向き, thick = 水の厚み m, 泡 = foam 0..1
float3 WtShade(FxV2P i, float3 n, float thick, float bend, float foam, float3 sigma, float3 foamCol)
{
    const float3 v = MgToCam(i.wpos); const float nv = saturate(dot(n, v)), F = 0.02f + 0.98f * pow(1.0f - nv, 5.0f), pw = FxPxWorld(i.viewZ);
    float2 off = MgToScreen(-(n - v * nv)) * (bend * gLook.w / pw); off *= min(1.0f, 160.0f / max(length(off), 1e-3f));
    // 奥の空の茶色を、水の色へ寄せる
    float3 bg = MgBehind(i, off); bg = lerp(bg, dot(bg, float3(0.30f, 0.50f, 0.20f)) * float3(0.30f, 0.80f, 1.40f), 0.85f);
    float3 c = bg * exp(-sigma * (thick / max(nv, 0.25f))) * (1.0f - F) + dot(FxAmbient(reflect(-v, n)), 0.3333f) * float3(0.55f, 0.95f, 1.35f) * F + WtGlint(i.wpos, n, v, 220.0f);
    const float3 lit = foamCol * (dot(FxAmbient(n), 0.3333f) * float3(0.75f, 1.0f, 1.22f) + dot(gSunCol.rgb, 0.3333f) * float3(0.85f, 1.0f, 1.1f) * (0.10f + 0.22f * saturate(dot(n, gSunDir.xyz))) + FxOwnLight(i.wpos) * 0.20f);
    return MgCool(lerp(c, lit, saturate(foam)), 0.80f);
}
#endif
