// FxCirclePillar.hlsl - 魔法陣から立つ光の柱。0 番 = 縦の軸のまわりだけカメラを向く板に描く芯と膜、1 番から = 巻いて昇る帯。帯はいつもカメラを向く幅を持つので、折り返しに板の端が出ない。両端は細くほどける。混ぜは alpha。
//   自作。格子 96 x 2 x (1 + 帯の本数)。p0, p1 は FxCircle.hlsli
//   p2 = 高さ m, 芯の半径 m, 膜の半径 m, 昇る速さ m/秒   p3 = 帯の巻く半径 m, 帯の太さの半分 m, 巻く回数, 膜の濃さ
//   colorA = 主な色, colorB = 外の深い色, colorC = 芯
#include "FxCircle.hlsli"
float Span(float y, float thin) { const float L = gP[2].x * smoothstep(0.0f, 0.22f, thin); return smoothstep(L + 0.04f, L * 0.45f, abs(y - gP[1].w)); }   // 終わりは上と下から 1 点へ縮む
float Thin() { const float e = saturate((gTime.x - gP[0].w) / max((gP[1].x - gP[0].w) * 0.62f, 1e-3f)); return pow(1.0f - e, 1.6f); }   // 終わりは細い 1 本へ
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const float age = CcAge(), H = gP[2].x, x = uv.y * 2.0f - 1.0f, thin = Thin(); const uint id = i.iid;
    if (age < 0.0f || thin <= 0.0f) return FxCull();
    const float grow = saturate((age + 0.012f) / 0.06f), punch = 1.0f + 0.9f * exp(-age * 9.0f) + 0.40f * CcPulse();
    if (id == 0u)
    {
        const float y = uv.x * H * (0.25f + 0.75f * grow), hw = gP[2].z * 1.9f * punch; const float3 c = FxToWorld(float3(0, y, 0)), up = FxDirToWorld(float3(0, 1, 0)), sd = FxRibbonSide(FxToWorld(float3(0, H * 0.35f, 0)), up);
        const float y2 = y - 0.62f * (1.0f - uv.x); const float3 w = FxToWorld(float3(0, y2, 0)) + sd * (x * hw * gLook.w), v = MgToCam(FxToWorld(0.0f));
        FxV2P o = MgEmit(w, float2(uv.x, x), 0u); o.a = float4(x * hw, y2, thin, punch);
        // 根元は床の楕円の手前側まで塗る。板の下の端が床に沈んで水平に切れないよう、奥行きだけ手前へ寄せる
        const float4 q = mul(float4(w + v * (0.75f * gLook.w), 1.0f), gViewProj); o.pos.z = q.z / q.w * o.pos.w; o.viewZ = dot(w + v * (0.75f * gLook.w) - gCamPos.xyz, gCamFwd.xyz);
        o.b.x = saturate(v.y) / max(sqrt(saturate(1.0f - v.y * v.y)), 0.2f); return o;
    }
    const float r0 = FxRand(id, 1u), r1 = FxRand(id, 2u), r2 = FxRand(id, 3u), L = lerp(0.7f, 1.35f, r0), T = age - 0.35f * r1 * r1, s = T / L, cyc = floor(s), f = s - cyc;
    if (T < 0.0f) return FxCull();
    // 1 本の帯: 尾が根元を離れ、頭が上へ抜ける
    const float h0 = FxEaseOut(f * 1.15f), t0 = saturate((f - 0.22f) / 0.78f), tl = t0 * t0 * (3.0f - 2.0f * t0), v = lerp(tl, max(h0, tl), uv.x), y = v * H * (0.45f + 0.5f * r2), hh = FxRand(id + 97u * uint(cyc), 4u);
    const float turn = gP[3].z * (0.6f + 0.8f * hh), rad = gP[3].x * (0.45f + 0.75f * r2) * (0.55f + 0.9f * exp(-y * 1.1f) + 0.25f * v) * lerp(0.15f, 1.0f, thin) * (0.7f + 0.3f * punch);
    #define COIL(yy) float3(cos(hh * FX_TAU + (yy) / H * turn * FX_TAU + age * 2.2f) * rad, (yy), sin(hh * FX_TAU + (yy) / H * turn * FX_TAU + age * 2.2f) * rad)
    const float3 c = FxToWorld(COIL(y)), tg = FxToWorld(COIL(y + 0.03f)) - c; const float vz = dot(c - gCamPos.xyz, gCamFwd.xyz);
    const float tap = pow(saturate(4.0f * uv.x * (1.0f - uv.x)), 1.3f) * (0.35f + 0.9f * uv.x), w = gP[3].y * (0.35f + 1.5f * r1 * r1) * tap * (0.5f + 0.5f * thin) * gLook.w, px = FxPxWorld(vz); const float2 th = FxThin(w, vz);
    FxV2P o = MgEmit(c + FxRibbonSide(c, tg) * (x * th.x * 2.5f), float2(uv.x, x), id);
    o.a = float4(x * 2.5f, y, thin, th.y); o.b = float4(f, r0, hh, th.x / px);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float age = CcAge(), thin = i.a.z, H = gP[2].x, y = i.a.y;
    if (i.iid > 0u)
    {
        const float q = i.a.x, body = FxBell(q * clamp(i.b.w, 1.0f, 1.5f)), core = FxBell(q * clamp(i.b.w * 1.2f, 1.2f, 4.5f)), n = FxNoise2(float2(i.uv.x * 9.0f - age * 5.0f, i.b.z * 50.0f)), fade = smoothstep(0.0f, 0.10f, i.b.x) * (1.0f - smoothstep(0.75f, 1.0f, i.b.x)) * (1.0f - smoothstep(0.70f, 1.0f, y / H)), kk = fade * i.a.w * (0.45f + 0.9f * n) * smoothstep(0.10f, 0.40f, thin) * FxSoft(i) * Span(y, thin);
        const float3 m = lerp(gColA.rgb, gColB.rgb, smoothstep(0.55f, 1.0f, i.b.y));
        return FxMix((m * body * 1.0f + gColC.rgb * core * (0.35f + 0.9f * i.uv.x * i.uv.x)) * kk, 0.0f, 0.35f * body * kk);
    }
    const float v = max(y, 0.0f) / H, up = y - age * gP[2].w, x = i.a.x + 0.34f * (FxNoise2(float2(up * 0.55f, 3.0f)) - 0.5f) * smoothstep(0.0f, 1.2f, y) * lerp(0.2f, 1.0f, thin), px = max(fwidth(x), 1e-5f), wob = MgFbm(float2(x * 1.5f, up * 0.45f), 3, 2.0f) - 0.5f;
    const float foot = exp(-max(y, 0.0f) * 2.4f), top = (1.0f - smoothstep(0.25f, 1.0f, v + 0.25f * wob)) * (1.0f - smoothstep(0.35f, 0.95f, i.uv.x + 0.4f * wob + 0.25f * abs(x) / gP[2].z));
    // 芯: 白 → 水色や金の中間 → 外の深い色。縁はちぎれる
    const float cw = gP[2].y * i.a.w * (1.0f - 0.45f * v) * lerp(0.32f, 1.0f, thin) * (0.30f + 1.25f * MgFbm(float2(up * 0.95f, 21.0f), 3, 2.6f)) + gP[2].y * (0.75f * foot + 1.5f * exp(-max(y, 0.0f) * 5.0f) * MgFbm(float2(x * 7.0f, up * 1.6f + 5.0f), 3, 2.6f)), cx = (x + wob * cw * 0.7f) / max(cw, px), rag = MgFbm(float2(x * 7.0f, up * 1.3f), 4, 2.4f), pul = CcPulse();
    const float core = smoothstep(1.10f, 0.35f, abs(cx) + 1.0f * (rag - 0.45f)) * min(1.0f, cw / px), mid = exp(-abs(cx) * 0.85f);
    // 膜: 円柱に巻いた縦の筋。端ほど詰まって見え、そこが一番濃い
    const float Rm = (gP[2].z * (0.75f + 0.55f * foot) * i.a.w) * lerp(0.12f, 1.0f, thin) * (0.62f + 0.75f * MgFbm(float2(up * 0.55f, x * 0.8f + 11.0f), 3, 2.2f)), q = (x + wob * 0.16f) / max(Rm, 1e-3f), as_ = asin(clamp(q, -0.995f, 0.995f)), in_ = smoothstep(1.0f, 0.62f, abs(q)), lim = 1.0f / max(sqrt(saturate(1.0f - q * q)), 0.5f);
    const float s0 = MgFbm(float2(as_ * 3.2f + wob, up * 0.50f), 4, 2.6f), s1 = MgFbm(float2(as_ * 8.0f + wob * 2.0f + 5.0f, up * 0.85f), 3, 2.6f), st = smoothstep(0.50f, 0.95f, s0) * 0.7f + smoothstep(0.62f, 0.98f, s1) * 0.8f;
    const float flow = MgFbm(float2(x * 3.2f + wob, up * 0.75f + 9.0f), 4, 2.8f), heat = saturate(1.25f * flow + 0.55f * foot + 0.35f * (1.0f - abs(cx)) - 0.48f);   // 駆け上がる濃淡: 濃い所は白、薄い所は金
    float3 c = lerp(gColA.rgb * 0.95f, gColC.rgb, heat) * core * (0.26f + 1.15f * heat * smoothstep(1.0f, 0.0f, abs(cx))) + gColA.rgb * mid * (0.7f + 0.6f * rag) + gColA.rgb * st * in_ * min(lim, 2.2f) * 0.42f * gP[3].w + gColB.rgb * exp(-abs(x) / (gP[2].z * 0.45f + 0.3f * foot)) * 0.22f;
    c += gColC.rgb * foot * foot * exp(-abs(x) / (gP[2].z * 0.55f)) * (0.35f + 1.6f * exp(-age * 9.0f));
    c *= 0.86f + 0.55f * pul + 0.35f * FxBell((frac(y / H * 0.9f - age * 1.8f) - 0.5f) / 0.16f);              // 明るい塊が下から上へ抜けていく
    const float win = smoothstep(1.0f, 0.72f, abs(i.uv.y)), Rf = (0.30f + 0.32f * gP[2].z * i.a.w) * smoothstep(0.0f, 0.4f, thin) + 0.02f, sole = -i.b.x * sqrt(max(Rf * Rf - x * x, 0.0f)), base = smoothstep(sole - 0.01f, sole + 0.10f + 0.16f * saturate(1.0f - abs(x) / Rf) + 0.06f * wob, y), k = base * win * top * FxSoft(i) * smoothstep(0.0f, 0.03f, thin) * Span(y, thin);
    return FxMix(c * k, gColB.rgb * 0.05f, saturate(core * 0.6f + 0.30f * mid + 0.22f * st * in_) * k);
}
