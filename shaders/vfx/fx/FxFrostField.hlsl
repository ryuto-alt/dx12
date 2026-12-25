// FxFrostField.hlsl - 床を走る霜。中心から外へ、羽のように枝分かれした白い結晶が伸び、先頭が一瞬光る。床へ深度から貼る。混ぜは alpha。
//   自作。格子 1 x 1。softDistance 0
//   p0 = 半径 m, 広がる秒, 消え始める秒, 消え終わる秒   p1 = 床の高さ m（ローカル）, 枝の細かさ（1 = 標準）, 白さ 0..1, 先頭の光
//   p2 = 焼け跡に使うとき: 赤く残る強さ, 残る半径 m, 冷える秒, 0（強さ 0 なら霜だけ）
//   colorA = 先頭の光, colorB = 霜の色（反射率）, colorC = きらめき
#include "FxMagic.hlsli"
FxV2P VSMain(FxVIn i) { const float R = gP[0].x * 1.25f; return MgDecalVS(i, float3(-R, gP[1].x - 0.12f, -R), float3(R, gP[1].x + 0.30f, R)); }
float4 PSMain(FxV2P i) : SV_Target
{
    bool hit; const float3 wp = MgDecalPos(i, hit); if (!hit) discard;
    const float3 p = FxToLocal(wp); const float flat01 = 1.0f - smoothstep(0.05f, 0.13f, abs(p.y - gP[1].x)); if (flat01 <= 0.0f) discard;
    const float r = length(p.xz), t = gTime.x, sd = gLook.z * 11.0f; const float2 dir = p.xz / max(r, 1e-3f), q = p.xz; if (r > gP[0].x * 1.25f) discard;
    const float face = MgFacing(i, float3(0, 1, 0)); if (face <= 0.0f) discard;
    const float f = gP[1].y, big = FxNoise2(dir * 2.1f + sd + 5.0f), mid = MgFbm(q * 1.6f + sd, 3, 2.2f);
    const float front = gP[0].x * (1.0f - pow(1.0f - saturate(t / max(gP[0].y, 1e-3f)), 2.2f)) * (0.62f + 0.55f * big);
    // 枝: 放射の筋を、外へ行くほど分かれさせる。太い枝の両脇に細い羽
    const float2 wq = q + (float2(FxNoise2(q * 2.3f + sd), FxNoise2(q * 2.3f + 40.0f + sd)) - 0.5f) * 0.28f; const float wr = length(wq); const float2 wd = wq / max(wr, 1e-3f);
    const float n0 = FxNoise3(float3(wd * 1.05f * f, wr * 0.10f) + sd, 0.0f).g, n1 = FxNoise3(float3(wd * 2.6f * f, wr * 0.55f) + sd * 1.3f, 0.0f).r, n2 = FxNoise3(float3(q * 1.9f * f, 0.3f), 0.0f).g;
    const float v0 = exp(-abs(n0 - 0.5f) / 0.020f), fp = FxFloorPx(q, wp), v1 = exp(-abs(n1 - 0.5f) / 0.028f) * saturate(1.3f - 28.0f * fp), v2 = exp(-abs(n2 - 0.5f) / 0.035f) * saturate(1.3f - 40.0f * fp), veins = saturate(v0 + v1 * 0.75f + v2 * 0.35f);
    const float reach = front - r + (veins - 0.35f) * 0.42f + (mid - 0.5f) * 0.30f;                    // 枝の先が先に伸びる
    const float on = smoothstep(0.0f, 0.06f, reach), deep = smoothstep(0.0f, gP[0].x * 0.75f, reach), die = smoothstep(gP[0].z, gP[0].w, t), k = on * (1.0f - smoothstep(0.0f, 0.25f, die * 1.25f - (1.0f - r / gP[0].x) * 0.75f - 0.25f * veins)) * flat01 * face;
    if (k <= 0.003f) discard;
    const float grain = MgFbmW(q * 26.0f, 3, 2.6f, 26.0f * FxFloorPx(q, wp)), cov = saturate(deep * (0.55f + 0.55f * mid) * (0.65f + 0.5f * grain) + veins * (0.40f + 0.35f * grain)) * gP[1].z;
    const float px = FxPxWorld(dot(wp - gCamPos.xyz, gCamFwd.xyz)); const int2 gc = int2(floor(q / 0.012f)); const float gh = FxHash2(gc), gl = step(0.988f, gh) * saturate(0.012f / px) * (0.5f + 0.5f * sin(gh * 900.0f + dot(gCamPos.xyz, float3(3, 5, 7))));
    const float3 own = FxOwnLight(wp), lit = gColB.rgb * (FxAmbient(float3(0, 1, 0)) + gSunCol.rgb * saturate(gSunDir.y) / FX_PI + own / FX_PI * 0.35f) * (0.75f + 0.5f * grain);
    const float lip = exp(-max(reach, 0.0f) / 0.05f) * exp(-t * (gP[2].x > 0.0f ? 11.0f : 3.0f)) * gP[1].w;
    float3 hot = 0.0f; if (gP[2].x > 0.0f) { const float tm = (1.0f - smoothstep(gP[2].y * 0.25f, gP[2].y, r + (mid - 0.5f) * 1.6f * gP[2].y - (veins - 0.4f) * 0.5f * gP[2].y)) * exp(-t / max(gP[2].z, 1e-3f)) * (0.12f + 0.75f * veins + 0.55f * smoothstep(0.45f, 0.75f, grain)); hot = float3(1.0f, 0.22f + 0.45f * tm, 0.04f + 0.35f * tm * tm) * tm * tm * gP[2].x; }
    return FxMix((hot + gColA.rgb * lip * (0.4f + veins) + gColA.rgb * veins * exp(-t * (gP[2].x > 0.0f ? 6.0f : 2.5f)) * 0.25f * gP[1].w + gColC.rgb * gl * cov * (own * 0.6f + FxAmbient(float3(0, 1, 0)) * 2.0f)) * k, gP[2].x > 0.0f ? lit : MgCool(lit, 0.95f), cov * k);
}
