// FxMeltSpot.hlsl - 光線が当たって溶けた所。近くの面へ深度から貼る。中心は白黄、外と垂れは赤い。縁は盛り上がり、奥はくぼみ、まわりにひびが走る。すすは縁を薄く、上へ流れる。混ぜは alpha。面が近くに無ければ何も出ない。
//   自作。格子 1 x 1。softDistance 0。色は温度で決まる
//   p0 = 溶ける半径 m, 焦げる半径 m, 届く奥行き m, 垂れる長さ m
//   p1 = 溶け切る秒, 冷え始める秒, 冷え切る秒, 床の高さ m（ローカル。ここから下は塗らない。0 = なし）   colorB = 焦げの色
#include "FxMagic.hlsli"
FxV2P VSMain(FxVIn i) { const float R = gP[0].y * 1.3f; return MgDecalVS(i, float3(-R * 1.25f, -R - gP[0].w, -gP[0].z), float3(R * 1.25f, R * 1.9f, gP[0].z)); }
float4 PSMain(FxV2P i) : SV_Target
{
    bool hit; const float3 wp = MgDecalPos(i, hit); if (!hit) discard;
    const float3 p = FxToLocal(wp); const float t = gTime.x, sd = gLook.z * 17.0f;
    const float keep = 1.0f - smoothstep(gP[0].z * 0.6f, gP[0].z, abs(p.z)); if (keep <= 0.0f || (gP[1].w < 0.0f && p.y < gP[1].w + 0.03f)) discard;
    const float n = saturate((FxNoise3(p * 0.42f + sd, 0.0f).a - 0.5f) * 3.0f + 0.5f), fn = MgFbm(float2(p.x + p.z, p.y) * 9.0f + sd, 3, 2.0f), run = smoothstep(0.05f, 1.0f, t / max(gP[1].z, 1e-3f));
    // 垂れ: 横の位置ごとに長さの違う筋。先は丸く太る
    const float dn = FxNoise2(float2(p.x * 8.0f + sd, 2.0f)), drip = gP[0].w * run * pow(dn, 1.4f) * 1.3f * smoothstep(0.80f, 0.35f, abs(p.x) / gP[0].x);
    const float2 e = float2(p.x, p.y < 0.0f ? min(p.y + drip, 0.0f) : p.y);
    const float grow = FxEaseOut(t / max(gP[1].x, 1e-3f)), g01 = 0.35f + 0.65f * grow, R0 = max(gP[0].x * g01, 1e-3f), wob = 0.93f + 0.08f * n + 0.14f * (FxNoise2(p.xy / max(length(p.xy), 1e-3f) * 1.6f + sd + 9.0f) - 0.5f) + 0.05f * (fn - 0.5f);
    const float r = length(float3(e, p.z * 0.6f)) * wob / R0, cool = saturate((t - gP[1].y) / max(gP[1].z - gP[1].y, 1e-3f)), body = 1.0f - smoothstep(0.93f, 1.0f, r);
    // 奥行き: 視線の傾きのぶんだけ、中の絵をずらす
    const float3 rl = FxDirToLocal(normalize(wp - gCamPos.xyz)); const float2 vt = rl.xy / max(abs(rl.z), 0.35f);
    const float2 e2 = e + vt * (0.30f * R0 * smoothstep(1.0f, 0.55f, r)); const float r2 = length(e2) * wob / R0, wall = smoothstep(0.62f, 0.86f, r2) * body, cr = MgFbm((p.xy + e2 - e) * 5.0f + sd, 3, 2.2f), vein = exp(-abs(cr - 0.5f) / 0.055f);
    const float k = 1.0f - 0.94f * pow(cool, 0.90f), T = saturate(1.10f - r2 * 0.80f) * k * body;
    // 中心から赤熱して橙に光る。冷えるにつれて縁から殻が閉じ、最後は割れ目だけが光る
    const float sh = smoothstep(0.02f, 0.75f, cool * 0.95f + 1.15f * (r2 - 0.72f) * smoothstep(0.0f, 0.25f, cool) + 0.10f * (n - 0.5f)), wv = lerp(0.60f, 0.012f, pow(sh, 0.35f)), plate = smoothstep(wv, wv + 0.06f + 0.05f * (1.0f - sh), abs(cr - 0.5f) + 0.05f * (fn - 0.5f)) * smoothstep(0.0f, 0.12f, cool);
    float3 hot = FxFire(850.0f + 3300.0f * T * T) * (T * T * 2.6f + 0.55f * T) * (0.65f + 0.7f * fn) * (1.0f - 0.72f * wall) * (0.55f + 0.45f * smoothstep(0.96f, 0.80f, r)) * (1.0f - 0.55f * smoothstep(0.35f, 0.9f, r) * saturate(e.y / R0));   // 上の縁の厚みは、穴の中へ影を落とす
    hot *= lerp(1.8f, 1.0f, smoothstep(0.0f, 0.18f, cool));                                // 撃たれている間は、青い光に負けない明るさ
    hot *= 1.0f - plate * lerp(0.55f, 0.95f, cool);
    hot += float3(1.7f, 0.24f, 0.03f) * vein * body * (1.0f - wall) * smoothstep(0.1f, 0.5f, cool) * (1.0f - cool) * 1.5f;                // 殻の割れ目
    // 縁の盛り上がり: 内側は穴の光を受け、外側は影
    const float rim = FxBell((r - 1.05f - 0.05f * (fn - 0.5f)) / 0.055f), up = 0.5f + 0.5f * e.y / max(length(e), 1e-3f);
    hot += float3(1.6f, 0.30f, 0.05f) * FxBell((r - 0.985f) / 0.030f) * k * 1.3f * smoothstep(0.46f, 0.78f, 0.65f * FxNoise2(e / max(length(e), 1e-3f) * 1.7f + sd + 20.0f) + 0.35f * fn);
    float3 rock = gColB.rgb * (0.7f + 0.9f * fn); rock = lerp(rock, (float3(0.16f, 0.15f, 0.15f) * (FxAmbient(float3(0, 0.6f, -0.8f)) * 1.5f + FxOwnLight(wp) * 0.10f) + float3(0.5f, 0.10f, 0.02f) * k * 0.35f) * (0.45f + 0.8f * up) * (0.6f + 0.8f * fn), rim);
    // ひび
    float crk = 0.0f, crh = 0.0f; const float pw = max(length(fwidth(p.xy)) * 0.7f, 1e-4f);
    [loop] for (uint q = 0u; q < 9u; ++q)
    {
        const float a = (float(q) + 0.8f * FxRand(q, 71u)) * FX_TAU / 9.0f; const float2 d = float2(cos(a), sin(a)); const float al = dot(p.xy, d), ln = gP[0].x * (1.25f + 0.85f * FxRand(q, 72u)) * grow; if (al < R0 * 0.75f || al > ln) continue;
        const float zg = (FxNoise2(float2(al * 5.0f, float(q) * 3.1f)) - 0.5f) * 0.22f + (FxNoise2(float2(al * 17.0f, float(q) * 5.3f)) - 0.5f) * 0.07f, w = 0.015f * (1.0f - al / ln) * (0.5f + FxNoise2(float2(al * 9.0f, float(q)))) + 0.002f, c = saturate((w - abs(p.x * -d.y + p.y * d.x - zg)) / pw + 0.5f) * min(1.0f, w / pw);
        crk = max(crk, c); crh = max(crh, c * saturate(1.0f - (al - R0) / (0.35f * gP[0].x)));
    }
    hot += float3(1.6f, 0.25f, 0.03f) * crh * (1.0f - body) * k;
    // すす: 縁を薄く、上へ流す
    const float2 sv = float2(e.x * (e.y > 0.0f ? 1.22f / (1.0f + 0.35f * e.y) : 1.10f), e.y > 0.0f ? e.y * 0.70f : e.y * 1.08f); const float s = length(sv) / max(gP[0].y * g01, 1e-3f) + (n - 0.5f) * 0.30f + (MgFbm(float2(p.x * 5.0f, p.y * 1.6f) + sd, 3, 2.2f) - 0.5f) * 0.24f, sc = pow(1.0f - smoothstep(0.30f, 1.18f, s), 1.4f) * 0.72f;
    const float fade = (1.0f - smoothstep(0.88f, 1.0f, gTime.y)) * MgFacing(i, float3(0, 0, 1)), Rb = gP[0].y * 1.3f, win = smoothstep(1.86f, 1.0f, p.y / Rb) * smoothstep(1.22f, 0.75f, abs(p.x) / Rb);   // win: すすは、塗る箱の端より先に薄れ切る
    return FxMix(hot * keep * fade, rock, max(max(sc * win, crk * 0.9f), max(body * 0.97f, rim * 0.92f)) * keep * fade);
}
