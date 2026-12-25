// FxShieldShell.hlsl - シールドの膜。ふだんはほぼ透明で、縁のむらのある光だけが見える。六角は、波が通った所と縁のきわにだけ浮かぶ。混ぜは alpha。
//   自作。格子 64 x 40。p0〜p5 は FxShield.hlsli。colorA = 主な色, colorB = 暗い下地, colorC = 芯
#include "FxShield.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float t = gTime.x;
    if (t > gP[0].w + 0.01f) return FxCull();
    const float2 uv = FxGridUv(i.vid); const float3 n = FxSphere(uv); const float4 h = ShHits(n);
    const float r = gP[0].x * (1.0f - 0.055f * h.y + 0.012f * h.x);                      // 当たった所がへこみ、波で膨らむ
    return FxEmit(n * r, n, uv, i.iid);
}
float2 Crack(float3 n, float px)   // x = ひびの線, y = そのまわりの光。塊の境目を、当たった所から順に見せる
{
    const float fr = ShCrackFront(); if (fr < 0.0f) return 0.0f;
    const float th = acos(clamp(dot(n, normalize(gP[6].xyz)), -1.0f, 1.0f)), held = saturate((gTime.x - gP[0].w + gP[3].y) / gP[3].y);
    const float4 nz = FxNoise3(n * 0.45f, 0.0f); const float e = ShChunkEdge(n), p = px * SH_CH * 0.8f;
    const float on = smoothstep(fr, fr - 0.35f, th + (nz.a - 0.5f) * 0.6f), w = (0.0015f + 0.010f * saturate(1.0f - th * 0.7f)) * (0.35f + 0.9f * nz.g) * (0.7f + 0.7f * held);
    float ln = saturate((w - e) / p + 0.5f) * min(1.0f, w / p * 1.5f);
    // 当たった所のまわりは細かい: 放射の割れと、それをつなぐ途切れ途切れの輪（本物の割れたガラスの形）
    const float3 hx = normalize(gP[6].xyz), ux = normalize(cross(hx, float3(0.13f, 0.97f, 0.21f))), uy = cross(hx, ux);
    if (th < 1.05f)
    {
        const float ph = atan2(dot(n, uy), dot(n, ux)) / FX_TAU, wob = (FxNoise3(n * 1.9f, 0.0f).r - 0.5f) * 0.050f + (nz.r - 0.5f) * 0.05f;
        const float a = (ph + wob) * 17.0f, id = floor(a), jr = 0.22f + 0.56f * FxHash2(int2(int(id) + 40, 3)), da = abs(a - id - jr) * FX_TAU / 17.0f * max(sin(th), 0.02f), reach = lerp(0.30f, 1.0f, FxHash2(int2(int(id) + 40, 9)));
        const float wr = 0.0030f * saturate(1.15f - th / reach), q = px * 0.9f; ln = max(ln, saturate((wr - da) / q + 0.5f) * min(1.0f, wr / q * 1.5f));
        const float b = pow(th, 0.75f) * 7.5f + (FxHash2(int2(int(floor(a - jr)) + 40, 21)) - 0.5f) * 0.55f + 2.0f * wob, ib = floor(b + 0.5f), dr = abs(b - ib) / 7.5f * 1.2f;
        const float keep = step(0.42f + 0.35f * th, FxHash2(int2(int(floor(a - jr)) + 40, int(ib) + 60))), wc = 0.0022f * saturate(1.05f - th); ln = max(ln, saturate((wc - dr) / q + 0.5f) * min(1.0f, wc / q * 1.5f) * keep * step(0.5f, ib));
    }
    return float2(ln, 0.55f * exp(-e * 26.0f) + 0.5f * exp(-th * th * 9.0f)) * on;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float t = gTime.x; const float3 n = normalize(FxToLocal(i.wpos)), v = MgToCam(i.wpos);
    const float mu = dot(normalize(i.nrm), v), s = 1.0f - abs(mu); const bool rear = mu < 0.0f;
    const ShHex h = ShCell(n, gP[0].y);
    const float px = ShPx(i, mu) * gP[0].y * 2.0f / SH_L;                       // 六角の座標での 1 画素
    // 組み上がり: 板がはまった六角から膜になる。はまった瞬間だけ光る
    const float land = ShLand(h.c, h.hash), born = t - land, on = smoothstep(-0.01f, 0.03f, born), pop = born > 0.0f ? exp(-born * 10.0f) : 0.0f;
    const float done = t - gP[0].z, sweep = done > 0.0f && done < 0.5f ? FxBell((n.y + 1.1f - done * 6.5f) / 0.18f) : 0.0f;   // できあがった合図の光が下から上へ抜ける
    const float4 hp = ShHits(n), hc = ShHits(h.c);
    const float flick = 0.55f + 0.9f * FxHash2(int2(int(h.hash * 4096.0f), int(floor(t * 14.0f)))) ;
    const float4 fl = FxNoise3(n * 0.55f + float3(0.02f, -0.11f, 0.03f) * t, 0.0f), fl2 = FxNoise3(n * 1.7f + float3(-0.05f, -0.23f, 0.02f) * t, 0.0f);
    const float silk = smoothstep(0.42f, 0.78f, fl.a * 0.6f + fl2.b * 0.55f);
    // 縁: 細い芯・流れるむら・内側へほどける帯。輪郭の階段は溶かす
    const float melt = smoothstep(0.0f, 0.10f, abs(mu)), r1 = pow(s, 13.0f) * melt, r2 = pow(s, 3.6f), rim = r1 * (0.22f + 1.5f * silk) + r2 * silk * 0.30f; const float pulse = ShPulse();
    // 六角の見える量
    const float see = saturate(hc.x * 1.25f + hc.z * flick * 0.9f + pop + sweep * 0.8f + 0.22f * pulse * silk * r2 * smoothstep(0.35f, 0.75f, h.hash) + 0.20f * r2 * silk + hc.y * 1.5f);
    // 線は隣の六角と半分ずつなので、マスごとに違う明るさにすると中心で段になる。線だけは場所でなめらかに決める
    const float seeL = saturate(hp.x * 1.25f + hp.z * 0.9f + pop + sweep * 0.8f + 0.16f * pulse * silk * r2 + 0.20f * r2 * silk + hp.y * 1.5f + 0.35f * smoothstep(0.0f, 0.03f, ShCrackFront()) * saturate(1.2f - hp.w));
    const float vw = FxNoise3(n * 0.42f + 0.37f, 0.0f).a, w = gP[3].z * (0.55f + 0.95f * smoothstep(0.22f, 0.78f, vw)), line_ = smoothstep(-0.8f, 0.8f, (w - h.d) / px) * min(1.0f, w / px * 1.3f), bevel = exp(-h.d * 5.0f), tilt = saturate(0.5f + 0.5f * dot(h.g, normalize(float2(h.hash - 0.5f, FxFbm2(h.hash * 90.0f, 1) - 0.5f) + 1e-3f)));
    const float3 hot = gP[4].rgb; const float heat = saturate(hc.y * 1.6f + hp.y * 0.6f);
    const float3 col = lerp(gColA.rgb, hot, saturate(heat * 1.4f + 0.35f * hc.x * hc.z));
    float3 c = lerp(gColA.rgb, hot, saturate(hp.y * 2.2f + 0.35f * hp.x * hp.z)) * line_ * seeL * 1.5f + gColC.rgb * line_ * (hp.x * hp.x * 0.9f + pop * pop * 0.9f);
    c += col * (bevel * 0.35f + 0.22f * tilt * tilt) * see + col * tilt * hc.x * hc.x * 0.55f;   // 板ごとに傾いて見える面
    c += gColA.rgb * rim * (0.90f + 0.85f * pulse) + gColC.rgb * r1 * silk * silk * 0.9f;
    c += hot * hp.y * 0.55f + gColC.rgb * (pow(hc.y, 6.0f) * 1.9f * (0.55f + 0.45f * bevel));     // 白くなるのは、当たりを囲む 3〜5 枚の板だけ（丸い玉にしない）
    // ガラス: 正面は 8% だけ返し、斜めほど周りを映す。表と裏の 2 枚ぶん、鋭い灯りがずれて 2 つ映る
    const float3 nw = normalize(i.nrm) * (rear ? -1.0f : 1.0f), rf = reflect(-v, nw); const float F = 0.08f + 0.80f * pow(s, 5.0f);
    c += (FxAmbient(rf) * 1.1f + gSunCol.rgb * (gSunDir.w * 0.8f * pow(saturate(dot(rf, gSunDir.xyz)), 500.0f))) * F;
    const float3 L0 = normalize(float3(-0.45f, 0.72f, -0.52f)); c += gColC.rgb * (0.9f * pow(saturate(dot(rf, L0)), 700.0f) + 0.35f * pow(saturate(dot(rf, normalize(L0 + float3(0.05f, -0.03f, 0.02f)))), 260.0f)) * (1.0f - 0.5f * rear);
    const float2 k = rear ? float2(0.0f, 0.0f) : Crack(n, ShPx(i, mu)); const float gl = 0.45f + 1.6f * pow(FxNoise3(n * 1.3f + v * 0.35f, 0.0f).b, 2.0f) * 2.0f;                // ひびの面は、向きの合った所だけ強く光る
    c += gColC.rgb * (k.x * 1.7f * gl) + gColA.rgb * k.y * 0.20f;
    // 床と物に触れている所: 荒れた光の線
    const float gap = FxSceneZ(i.pos.xy) - i.viewZ, touch = exp(-max(gap, 0.0f) * 26.0f) * smoothstep(0.30f, 0.62f, fl2.a + 0.15f * silk);
    c += (gColA.rgb * 0.9f + gColC.rgb * touch * 0.5f) * touch * on * (0.8f + 0.6f * pulse);
    float a = saturate(0.30f * r2 + 0.22f * see * (0.4f + bevel) + 0.5f * k.x + 0.25f * hp.y);
    const float day = ShDay(); float3 body = gColB.rgb;
    if (day > 0.0f && !rear) { body = lerp(body, float3(0.012f, 0.045f, 0.17f), day); a = saturate(a + day * (0.30f + 0.30f * r2 + 0.55f * line_ * saturate(seeL + 0.25f) + 0.25f * bevel * see)); }   // 昼: 背景を少し沈めて、青を濃く
    if (rear) { c *= 0.32f; a *= 0.25f; }
    const float k01 = on * smoothstep(0.0f, 0.12f, i.viewZ);
    return FxMix(c * k01, body, a * k01);
}
