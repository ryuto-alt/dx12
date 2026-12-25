// FxWeather.hlsli - 雨・雪・滝のレイヤーが共に使う部品（自作）。粒は時刻と番号だけで決まり、当たる面は深度から探す。
#ifndef UNO_FX_WEATHER_HLSLI
#define UNO_FX_WEATHER_HLSLI
#include "FxMagic.hlsli"

float3 WxPix(float3 w)   // xy = 画素, z = ビュー深度。画面の外は z < 0
{
    const float z = dot(w - gCamPos.xyz, gCamFwd.xyz); const float4 c = mul(float4(w, 1.0f), gViewProj);
    if (c.w <= 0.02f) return float3(0, 0, -1);
    const float2 n = c.xy / c.w; if (max(abs(n.x), abs(n.y)) > 0.995f) return float3(0, 0, -1);
    return float3(float2(0.5f + 0.5f * n.x, 0.5f - 0.5f * n.y) * gScreen.xy, z);
}
// ワールドの点 a から b へ進み、最初に当たる見えている面。床・屋根・箱の上のどこでも、カメラが動いても同じ場所を返す。見えない所は false
bool WxHit(float3 a, float3 b, uint n, out float3 hit)
{
    hit = b; float last = -1.0f, k0 = 0.0f;
    [loop] for (uint k = 0u; k <= n; ++k)
    {
        const float u = float(k) / float(n); const float3 q = WxPix(lerp(a, b, u));
        if (q.z < 0.0f) { last = -1.0f; continue; }
        const float f = q.z - FxSceneZ(q.xy);
        if (f < 0.0f) { last = 1.0f; k0 = u; continue; }
        if (last < 0.0f) continue;                                             // 物の後ろから出て来た所は、面ではない
        float lo = k0, hi = u, e = f;
        [loop] for (uint j = 0u; j < 6u; ++j) { const float m = 0.5f * (lo + hi); const float3 r = WxPix(lerp(a, b, m)); const float g = r.z - FxSceneZ(r.xy); if (g < 0.0f) lo = m; else { hi = m; e = g; } }
        hit = lerp(a, b, hi);
        if (e < 0.03f + 0.01f * q.z) return true;
        last = -1.0f;
    }
    return false;
}
// 水の粒が集める光: 粒は景色を逆さに映すので、離れた所の絵を何点か読む。灯りの近くでは明るく光り、暗い所ではほとんど見えない（blend は distort）
float3 WxLens(FxV2P i)
{
    float3 s = 0.0f, m = 0.0f;
    static const float2 o[5] = { float2(0.05f, -0.10f), float2(-0.09f, -0.03f), float2(0.13f, 0.05f), float2(-0.04f, 0.13f), float2(0.02f, -0.27f) };
    [unroll] for (uint k = 0u; k < 5u; ++k) { const float3 c = min(MgBehind(i, FxRot(o[k], FxRand(i.iid, 90u) * FX_TAU) * (gScreen.y * lerp(0.5f, 1.3f, FxRand(i.iid, 91u + k)))), 3.0f); s += c; m = max(m, c); }
    return 0.55f * s / 5.0f + 0.30f * m + 0.30f * dot(FxAmbient(float3(0, 1, 0)), 0.3333f) * float3(0.75f, 0.95f, 1.2f) + 0.10f * FxOwnLight(i.wpos) + 0.05f * gSunCol.rgb;
}
// 光の筋の模様 0..1: 光の向きに垂直な面へ落とした、葉や窓の隙間
float WxBeam(float3 w, float3 L, float size, float part)
{
    const float3 sx = normalize(cross(L, abs(L.y) > 0.9f ? float3(1, 0, 0) : float3(0, 1, 0))), sy = cross(sx, L); const float2 q = float2(dot(w, sx), dot(w, sy)) / size;
    return smoothstep(0.62f - 0.4f * part, 0.74f - 0.4f * part, 0.65f * FxNoise2(q + 11.3f) + 0.35f * FxNoise2(q * 2.6f + 4.1f));
}
float WxEdge(float2 p, float2 h) { const float2 d = abs(p) / h; return smoothstep(1.0f, 0.80f, max(d.x, d.y)); }   // 箱の横の端で薄くする
// 風のむら 0..1。流れて行く大きな幕
float WxGust(float2 p, float2 w, float size, float t) { return smoothstep(0.30f, 0.70f, FxNoise2((p - w * t) / size + 3.7f) * 0.65f + 0.35f * FxNoise2((p - w * (1.3f * t)) / (size * 0.4f))); }
#endif
