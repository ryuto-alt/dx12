// FxHitChip.hlsl - 弾が当たって飛ぶ硬い欠片。石の塊・木のささくれ・ガラスの薄片。速い間は露光の分だけ伸び、面が床なら跳ねて止まり、壁なら落ち続ける。
//   ローカルの +Y = 面の外向き。重力はワールドの下。自作。格子 [6,4] x 個数, blend solid（ガラスだけは alpha。面は透け、割れ口の縁だけが光を拾う）
//   p0 = 速さ 最小 m/秒, 最大 m/秒, 開き（度）, 空気の抵抗 1/秒   p1 = 大きさ 最小 m, 最大 m, 寿命 最小 秒, 最大 秒
//   p2 = 形（0 = 塊, 1 = 木片, 2 = ガラス）, 床までの下がり m（壁に当てたとき。0 = 床なし）, 跳ね返り, 露光 秒
//   colorA = 中の色（割れたての面）, colorB = 表の色, colorC = ガラスの光り
#include "FxCommon.hlsli"
FxV2P VSMain(FxVIn i)
{
    const uint id = i.iid; const float2 uv = FxGridUv(i.vid); const uint2 ij = uint2(uv * float2(gGrid.xy) + 0.5f); const uint vk = (ij.y == 0u || ij.y == gGrid.y) ? ij.y * 97u : (ij.x % gGrid.x) + ij.y * 97u;
    const float t = gTime.x, big = FxRand(id, 1u), life = lerp(gP[1].z, gP[1].w, FxRand(id, 2u)), x = t / life; if (x >= 1.0f) return FxCull();
    const float b3 = big * big * big, sz = lerp(gP[1].x, gP[1].y, b3) * gLook.w * (1.0f - smoothstep(0.85f, 1.0f, x)); const int kind = int(gP[2].x + 0.5f);
    const float th = radians(gP[0].z) * pow(FxRand(id, 3u), 0.6f), az = FxRand(id, 4u) * FX_TAU; const float3 up = FxDirToWorld(float3(0, 1, 0)); const bool ground = up.y > 0.7f * gLook.w;
    float3 v = FxDirToWorld(float3(sin(th) * cos(az), cos(th), sin(th) * sin(az))) * lerp(gP[0].x, gP[0].y, pow(FxRand(id, 5u), 1.6f)) * lerp(1.25f, 0.55f, b3), p = FxToWorld(0.0f) + up * (sz * 0.5f);
    const float k = max(gP[0].w, 0.01f), g = 9.8f, fl = ground ? p.y - sz * 0.25f : (gP[2].y > 0.0f ? p.y - gP[2].y * gLook.w : -1e6f); float t0 = 0.0f, roll = 0.0f; const float3 v0 = v;
    [loop] for (uint n = 0u; n < 4u; ++n)
    {
        const float hit = (v.y + sqrt(max(v.y * v.y + 2.0f * g * max(p.y - fl, 0.0f), 0.0f))) / g, dt = min(t - t0, hit), e = (exp(-k * t0) - exp(-k * (t0 + dt))) / k;
        p.xz += v.xz * e; roll += e * (n == 0u ? 1.0f : 0.6f); if (t - t0 <= hit) { p.y += v.y * dt - 0.5f * g * dt * dt; v.y -= g * dt; break; }
        t0 += dt; p.y = fl; v.y = n == 3u ? 0.0f : (g * dt - v.y) * gP[2].z * lerp(0.5f, 1.2f, FxRand(id, 20u + n)); v.xz = v.xz * 0.5f + (float2(FxRand(id, 30u + n), FxRand(id, 40u + n)) - 0.5f) * 0.5f; if (v.y < 0.25f) { v = 0.0f; break; }
    }
    float3 s = FxSphere(uv); const float rimv = length(s.xy); s = sign(s) * pow(abs(s), 0.70f); s *= 0.66f + 0.62f * FxRand(vk + id * 733u, 24u);
    s *= kind == 1 ? float3(0.10f + 0.10f * FxRand(id, 21u), 1.5f, 0.07f) : (kind == 2 ? float3(0.45f + 0.6f * FxRand(id, 21u), 0.8f, 0.045f) : float3(0.7f, 0.5f, 0.65f) + float3(0.5f, 0.45f, 0.5f) * float3(FxRand(id, 21u), FxRand(id, 22u), FxRand(id, 23u)));
    s = FxAround(s, normalize(float3(FxRand(id, 31u), FxRand(id, 32u), FxRand(id, 33u)) - 0.5f + 1e-3f), FxRand(id, 34u) * FX_TAU + roll * (8.0f + 26.0f * FxRand(id, 35u)));
    float3 w = p + s * (sz * 0.5f); const float3 vn = float3(v0.xz.x, 0, v0.xz.y) * exp(-k * t) + float3(0, v.y, 0); const float vl = length(vn), str = min(vl * gP[2].w, t * vl);   // 露光の間に動いた分
    if (vl > 0.5f) w -= vn / vl * (str * saturate(0.5f - dot(s, vn) / vl));
    FxV2P o = FxEmit(0.0f, float3(0, 1, 0), uv, id); o.wpos = w; o.pos = mul(float4(w, 1.0f), gViewProj); o.viewZ = dot(w - gCamPos.xyz, gCamFwd.xyz); o.a = float4(FxRand(id, 41u), FxRand(vk + id * 31u, 43u), str / max(sz, 1e-4f), rimv); return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    float3 n = cross(ddx(i.wpos), ddy(i.wpos)); n *= rsqrt(max(dot(n, n), 1e-20f)); const float3 v = gCamPos.w > 0.5f ? -gCamFwd.xyz : normalize(gCamPos.xyz - i.wpos); if (dot(n, v) < 0.0f) n = -n;
    const float3 alb = lerp(gColA.rgb, gColB.rgb, step(0.62f, i.a.y)) * (0.7f + 0.6f * i.a.x); float3 own = 0.0f;
    [unroll] for (uint k = 0u; k < 2u; ++k) { if (gOwnPos[k].w <= 0.0f) continue; const float3 d = gOwnPos[k].xyz - i.wpos; const float r = length(d), f = saturate(1.0f - r / gOwnPos[k].w); own += gOwnCol[k].rgb * (f * f * saturate(0.15f + 0.85f * dot(n, d) / max(r, 1e-3f))); }
    float3 c = FxLit(alb, n) + alb * own * 0.32f;
    if (gP[2].x > 1.5f)
    {
        const float3 rf = reflect(-v, n), env = FxAmbient(rf); const float F = 0.05f + 0.75f * pow(1.0f - saturate(dot(n, v)), 5.0f), rim = smoothstep(0.80f, 0.97f, i.a.w), glint = pow(saturate(dot(rf, normalize(gSunDir.xyz + 1e-3f))), 60.0f);
        const float3 edge = gColC.rgb * (env * 0.8f + FxAmbient(n) * 0.4f + own * 0.3f), face = gColA.rgb * env;
        return FxMix(gColC.rgb * (gSunCol.rgb * 1.2f + own * 0.4f) * glint, lerp(face, edge, rim), saturate(0.10f + F * 0.5f + 0.65f * rim));
    }
    return FxSolid(c);
}
