// FxWallRays.hlsl - 光線が壁に当たって散る光。鋭い筋が壁の面に沿って放射状に走り、一部は来た側へはね返る。当たっている間、撃ち直すように次々と出る。混ぜは add。
//   自作。格子 6 x 1 x 筋の数（0 番 = 中心の光）。+Z へ進む光線の、当たった点に置く
//   p0 = 届く半径 m, 壁から離す m, 筋の太さの半分 m, 上への片寄り 0..1
//   p1 = 開き切る秒, 終わり始める秒, 消える秒, 当たった瞬間の伸び（倍 - 1）
//   p2 = はね返る筋の割合 0..1, はね返る角度の上限（度）, 1 秒に出直す回数, 中心の光の半径 m
//   p3 = 太い脈が届く時刻 秒 x 3（0 = なし。届くたびに筋が伸びて明るくなる）, 床の高さ m（ローカル。0 = なし。筋は床の手前でとがって終わる）
//   colorA = 筋, colorB = 先の冷えた色, colorC = 芯
#include "FxMagic.hlsli"
float Kick(float t) { float s = 0.0f; [unroll] for (int k = 0; k < 3; ++k) if (gP[3][k] > 0.0f && t >= gP[3][k]) s += exp(-(t - gP[3][k]) * 11.0f); return s; }
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const float t = gTime.x, e = smoothstep(gP[1].y, gP[1].z, t); const uint id = i.iid;
    const float kick = Kick(t), punch = 1.0f + gP[1].w * exp(-t * 9.0f) + 0.55f * kick, grow = FxEaseOut((t + 0.012f) / max(gP[1].x, 1e-3f));
    if (e >= 1.0f) return FxCull();
    if (id == 0u)
    {
        const float3 c = FxToWorld(float3(0, 0, -0.10f)); const float r = gP[2].w * gLook.w * punch * (0.85f + 0.3f * FxNoise2(float2(t * 23.0f, 1.0f)));
        const float2 lp = uv * 2.0f - 1.0f; const bool flat_ = gP[2].w > 0.3f;   // 大きい光は壁と平行に置く（カメラを向けると、壁に刺さって直線で切れる）
        FxV2P o = MgEmit(flat_ ? FxToWorld(float3(lp * r / gLook.w, -0.14f)) : c + MgToCam(c) * 0.15f + FxBillboard(uv, r, r), uv, id); o.a = float4(uv * 2.0f - 1.0f, 1.0f, 0.0f); o.b = float4(0, 1.0f - e, 0, kick);
        return o;
    }
    const float q = t * gP[2].z * (0.7f + 0.6f * FxRand(id, 1u)) + FxRand(id, 2u) * step(gP[1].x, t), cyc = floor(q), f = frac(q);
    const uint s = id * 131u + uint(cyc) * 7919u;
    const float a = (float(id) * 0.61803f + 0.12f * FxRand(s, 3u)) * FX_TAU, up = 1.0f + gP[0].w * sin(a) * 0.7f, h = FxRand(s, 4u);
    const float tilt = FxRand(s, 5u) < gP[2].x ? radians(lerp(14.0f, gP[2].y, FxRand(s, 6u))) : radians(1.5f + 3.0f * FxRand(s, 6u));
    const float3 d = float3(cos(a) * cos(tilt), sin(a) * cos(tilt), -sin(tilt));
    float R = gP[0].x * grow * punch * up * (0.28f + 0.95f * h * h) * (1.0f - 0.55f * e); if (gP[3].w < 0.0f && d.y < -0.05f) R = min(R, (gP[3].w + 0.05f) / d.y * (0.70f + 0.25f * h));
    const float hd = R * (1.0f - exp(-f * 6.0f)) + 0.06f + gP[2].w * 0.42f, tl = R * 0.92f * smoothstep(0.10f, 1.0f, f) + 0.03f + gP[2].w * 0.42f * (0.6f + 0.4f * FxRand(s, 8u));   // 筋は中心の点からでなく、穴のふちから吹き出す
    const float3 lo = float3(0, 0, -gP[0].y), c = FxToWorld(lo + d * lerp(tl, hd, uv.x)), tg = FxDirToWorld(d);
    const float px = FxPxWorld(dot(c - gCamPos.xyz, gCamFwd.xyz)), w = gP[0].z * gLook.w * (0.35f + 1.3f * h * FxRand(s, 7u)) * (1.0f - 0.6f * f), ww = max(w, px);
    FxV2P o = MgEmit(c + FxRibbonSide(c, tg) * ((uv.y * 2.0f - 1.0f) * ww * 2.4f), uv, id);
    o.a = float4(uv.x, uv.y * 2.0f - 1.0f, min(1.0f, w / ww), f); o.b = float4(1, 1.0f - e, lerp(tl, hd, uv.x) / max(gP[0].x, 1e-3f), kick);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float soft = FxSoft(i);
    if (i.b.x < 0.5f)
    {
        const float r = length(i.a.xy), win = saturate(1.0f - r); const float k = i.b.y * exp(-gTime.x * 1.2f) + 0.35f * i.b.y + 1.1f * i.b.w * i.b.y;
        return FxAdd((gColC.rgb * FxBell(r / 0.16f) * 1.3f + gColA.rgb * exp(-r * 5.0f) * win * 1.0f) * k * soft);
    }
    const float u = i.a.x, tap = pow(saturate(1.0f - u), 0.55f) * smoothstep(0.0f, 0.10f, u), y = i.a.y * 2.4f / max(0.15f + 0.85f * tap, 0.05f), core = FxBell(y * 1.7f), body = FxBell(y);   // 中心の側が太く、先は針
    const float3 c = lerp(gColA.rgb, gColB.rgb, saturate(i.b.z * 1.1f)) * body * 1.5f + gColC.rgb * core * 1.9f * exp(-i.b.z * 2.2f);
    return FxAdd(c * tap * (1.0f - i.a.w * i.a.w) * i.a.z * i.b.y * (1.0f + 0.9f * i.b.w) * soft);
}
