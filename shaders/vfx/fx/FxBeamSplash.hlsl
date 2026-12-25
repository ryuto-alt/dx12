// FxBeamSplash.hlsl - 光線が壁に当たって外へ広がる光。壁に沿うにじみ・当たった所のまぶしい芯・外へめくれて先でちぎれる光の膜。混ぜは alpha
//   自作。格子 [128,20] x 4（0 = 壁に沿うにじみ, 1 = 芯, 2 番から = 膜）。+Z へ進む光線の、当たった点に置く
//   p0 = 膜の広がりの最大 m, 光線の半径 m, 先が手前へめくれる高さ m, にじみの半径 m
//   p1 = 開き切る秒, 終わり始める秒, 消える秒, 当たった瞬間の強さ（倍 - 1）
//   p2 = 外へ流れる速さ, 膜の明るさ, 芯の明るさ, 芯の半径 m   p3 = 太い脈が届く時刻 秒 x 3（0 = なし）, 床の高さ m（ローカル）
//   colorA = 主な色, colorB = 濃い色（遮る色）, colorC = 芯の色
#include "FxMagic.hlsli"
float Kick() { float s = gP[1].w * exp(-max(gTime.x - 0.03f, 0.0f) * 9.0f); [unroll] for (int k = 0; k < 3; ++k) if (gP[3][k] > 0.0f && gTime.x >= gP[3][k]) s += 0.8f * exp(-(gTime.x - gP[3][k]) * 8.0f); return s; }
float Live() { return smoothstep(0.0f, max(gP[1].x, 1e-3f), gTime.x + 0.012f) * (1.0f - smoothstep(gP[1].y, gP[1].z, gTime.x)); }
float4 Lobe(float2 d, float z, float sd) { return FxNoise3(float3(d * 0.62f, z) + sd, 0.0f); }
float3 Film(float a, float s, uint id, float kick)
{
    const float2 d = float2(cos(a), sin(a)); const float sd = float(id) * 0.37f; const float4 n = Lobe(d, gTime.x * 0.55f, sd);
    const float R = gP[0].x * (id == 2u ? 1.0f : 0.68f) * (0.62f + 0.62f * n.r) * (0.45f + 0.55f * Live()) * (1.0f + 0.30f * kick);
    const float r = lerp(gP[0].y, max(R, gP[0].y * 1.2f), pow(s, 0.85f)), wave = (FxNoise3(float3(d * 1.7f, s * 0.8f - gTime.x * gP[2].x * 0.35f) + sd, 0.0f).g - 0.5f) * 0.22f * s;
    const float z = -(0.50f * exp(-s * 7.0f) + gP[0].z * (id == 2u ? 1.0f : 1.7f) * pow(s, 2.3f) * (0.35f + 1.2f * n.b) + 0.035f + abs(wave) * 0.6f);
    float3 p = float3(d * r, z); p.xy += d.yx * float2(-1, 1) * wave * r * 0.4f; p.y = max(p.y, gP[3].w + 0.03f); return p;
}
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint id = i.iid; const float lv = Live(), kick = Kick(); if (lv <= 0.0f) return FxCull();
    if (id < 2u)
    {
        const float2 q = uv * 2.0f - 1.0f; const float3 c = FxToWorld(float3(0, 0, -0.10f)); const float h = gP[2].w * 5.0f * gLook.w;
        const float3 w = id == 0u ? FxToWorld(float3(q * gP[0].w * 1.6f, -0.025f)) : c + (gCamRight.xyz * q.x + gCamUp.xyz * q.y) * h + MgToCam(c) * 0.12f;
        FxV2P o = MgEmit(w, uv, id); o.a = float4(q, lv, kick); return o;
    }
    const float a = uv.x * FX_TAU, s = uv.y; const float3 p = Film(a, s, id, kick), pa = Film(a + 0.03f, s, id, kick), ps = Film(a, s + 0.02f, id, kick);
    FxV2P o = MgEmit(FxToWorld(p), uv, id); o.nrm = normalize(FxDirToWorld(cross(pa - p, ps - p)) + 1e-9f); o.a = float4(a, s, lv, kick); o.b = float4(length(p.xy), 0, 0, 0); return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float t = gTime.x, lv = i.a.z, kick = i.a.w;
    if (i.iid == 0u)                                                                      // 壁に沿って広がるにじみ。流れるむらで、平らな円に見せない
    {
        const float2 p = i.a.xy * gP[0].w * 1.6f; const float r = length(p), R = gP[0].w; const float2 d = p / max(r, 1e-3f);
        const float n = FxNoise3(float3(d * 0.9f, r * 0.7f - t * gP[2].x * 0.30f), 0.0f).g, m = FxNoise3(float3(d * 2.6f, r * 1.1f - t * gP[2].x * 0.45f) + 0.3f, 0.0f).r;
        const float f = exp(-r / (R * (0.20f + 0.22f * n))) * smoothstep(1.55f, 0.6f, r / R) * lerp(0.18f, 1.0f, smoothstep(0.45f, 0.80f, r)) * (0.55f + 0.9f * m), win = smoothstep(gP[3].w - 0.02f, gP[3].w + 0.12f, p.y);
        return FxMix((gColA.rgb * 0.75f + gColC.rgb * 0.35f * f) * f * (1.0f + 0.8f * kick) * lv * win, 0.0f, 0.0f);
    }
    if (i.iid == 1u)                                                                      // まぶしい芯。円盤の縁を作らず、ゆらいでにじむ
    {
        const float2 q = i.a.xy * 5.0f; const float r0 = length(q); const float2 d = q / max(r0, 1e-3f); const float n = FxNoise3(float3(d * 0.75f, t * 1.7f), 0.0f).g, r = r0 * (1.25f - 0.55f * n);
        const float g = exp(-r * r * 0.9f) * 1.5f + exp(-r * 1.05f) * 0.80f, w = saturate(1.0f - r0 / 5.0f);
        return FxMix(lerp(gColA.rgb * 1.6f, gColC.rgb * 2.0f, saturate(g * 1.3f)) * g * gP[2].z * (1.0f + kick) * w * lv, 0.0f, saturate(g * 0.5f) * w * lv);
    }
    const float a = i.a.x, s = i.a.y; const float2 d = float2(cos(a), sin(a)); const float sd = float(i.iid) * 0.41f, fl = t * gP[2].x;
    const float4 n0 = FxNoise3(float3(d * 1.15f, s * 0.55f - fl * 0.30f) + sd, 0.0f), n1 = FxNoise3(float3(d * 1.55f, s * 0.95f - fl * 0.42f) + sd * 2.0f, 0.0f);
    const float body = 0.55f * n0.g + 0.45f * n1.r, tear = smoothstep(0.0f, 0.42f, body + 0.16f - 0.70f * smoothstep(0.15f, 1.0f, s));   // 先は溶けるように消える（硬い縁を付けると、氷の花びらに見える）
    const float nv = abs(dot(normalize(i.nrm), MgToCam(i.wpos))), rim = pow(1.0f - nv, 2.5f), thr = pow(saturate(1.0f - abs(2.0f * n1.g - 1.0f) * 1.6f), 3.0f);   // 膜の中を走る明るい筋
    const float den = tear * smoothstep(0.02f, 0.30f, s) * smoothstep(1.0f, 0.55f, s) * lv * FxSoft(i);
    const float3 c = gColA.rgb * (0.10f + 0.75f * body * body + 0.9f * rim) + gColC.rgb * (0.42f * thr * (1.0f - 0.7f * s) + 0.25f * rim);
    return FxMix(c * den * gP[2].y * (1.0f + 0.6f * kick), gColB.rgb * 0.25f, saturate(0.05f + 0.22f * rim) * den);
}
