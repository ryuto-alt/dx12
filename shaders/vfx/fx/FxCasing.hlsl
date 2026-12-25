// FxCasing.hlsl - 撃つたびに横へ飛び出す真鍮の空薬莢。回りながら放物線で落ち、床で跳ねて転がる。発射の光（同じ .uvfx の灯り）が片側に映る。
//   自作。格子 [12,8] x 個数, blend solid
//   p0 = 長さ m, 太さ（半径）m, 飛び出す速さ m/s, 床の高さ m（ローカルの原点から。-99 = 落ち続ける）
//   p1 = 飛び出す向き xyz（ローカル）, 向きのばらつき 0..1
//   colorA = 真鍮の色（正面の反射の色）, colorB = すすけた口の色
#include "FxCommon.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const float t = gTime.x, k = uv.y * 8.0f, R = gP[0].y;
    // 形: 底の縁 → 溝 → 胴 → 肩 → 細い口。x = 軸の位置 0..1, y = 半径
    const float2 pf[9] = { float2(0.0f, 0.0f), float2(0.0f, 1.0f), float2(0.03f, 1.0f), float2(0.05f, 0.84f), float2(0.09f, 0.98f), float2(0.72f, 0.92f), float2(0.82f, 0.62f), float2(1.0f, 0.60f), float2(0.96f, 0.0f) };
    const uint q = min(uint(k + 0.5f), 8u); const float a = uv.x * FX_TAU; const float2 pr = pf[q], d0 = pf[min(q + 1u, 8u)] - pf[max(q, 1u) - 1u];
    const float3 rad = float3(cos(a), 0.0f, sin(a)); float3 v = rad * (pr.y * R) + float3(0, (pr.x - 0.5f) * gP[0].x, 0), n = normalize(rad * max(d0.x * gP[0].x, 1e-5f) - float3(0, d0.y * R, 0) + rad * 1e-4f);
    // 動き
    const float3 rnd = float3(FxRand(i.iid, 1u), FxRand(i.iid, 2u), FxRand(i.iid, 3u)) - 0.5f; float3 p = FxToWorld(0.0f), w = FxDirToWorld(normalize(gP[1].xyz) + rnd * gP[1].w) * (gP[0].z * lerp(0.8f, 1.2f, FxRand(i.iid, 4u)));
    const float fl = gP[0].w < -90.0f ? -1e6f : p.y + (gP[0].w + R) * gLook.w; float t0 = 0.0f, spin = 0.0f, rate = lerp(22.0f, 46.0f, FxRand(i.iid, 5u)); bool rest = false;
    [loop] for (uint b = 0u; b < 5u; ++b)
    {
        const float hit = (w.y + sqrt(max(w.y * w.y + 19.6f * max(p.y - fl, 0.0f), 0.0f))) / 9.8f, dt = min(t - t0, hit);
        p += float3(w.x, 0, w.z) * dt; p.y += w.y * dt - 4.9f * dt * dt; spin += rate * dt; if (t - t0 <= hit) break;
        t0 += hit; p.y = fl; w.y = (9.8f * hit - w.y) * lerp(0.28f, 0.50f, FxRand(i.iid, 10u + b)); w.xz = w.xz * 0.6f + (float2(FxRand(i.iid, 20u + b), FxRand(i.iid, 30u + b)) - 0.5f) * 0.5f; rate *= 0.55f;
        if (w.y < 0.35f) { const float s = t - t0; p.xz += w.xz * (1.0f - exp(-s * 5.0f)) / 5.0f; spin += rate * (1.0f - exp(-s * 5.0f)) / 5.0f; rest = true; break; }
    }
    const float3 ax = normalize(float3(rnd.z, 0.35f, rnd.x) + 1e-3f); const float lay = rest ? smoothstep(0.0f, 0.10f, t - t0) : 0.0f, y0 = FxRand(i.iid, 6u) * FX_TAU;
    const float3 va = FxAround(v, ax, spin), na = FxAround(n, ax, spin), vb = FxAround(FxAround(v, float3(0, 0, 1), FX_PI * 0.5f), float3(0, 1, 0), y0), nb = FxAround(FxAround(n, float3(0, 0, 1), FX_PI * 0.5f), float3(0, 1, 0), y0);   // 止まると横になる
    FxV2P o = FxEmit(0.0f, float3(0, 1, 0), uv, i.iid);
    o.wpos = p + lerp(va, vb, lay) * gLook.w; o.nrm = normalize(lerp(na, nb, lay) + 1e-5f); o.pos = mul(float4(o.wpos, 1.0f), gViewProj); o.viewZ = dot(o.wpos - gCamPos.xyz, gCamFwd.xyz); o.a = float4(pr.x, q >= 8u ? 1.0f : 0.0f, 0, 0);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float3 v = gCamPos.w > 0.5f ? -gCamFwd.xyz : normalize(gCamPos.xyz - i.wpos), n = normalize(i.nrm), rf = reflect(-v, n);
    const float soot = smoothstep(0.80f, 1.0f, i.a.x) * 0.6f + i.a.y, mu = saturate(dot(n, v)); const float3 f0 = lerp(gColA.rgb, gColB.rgb, saturate(soot)), F = f0 * (1.0f + 0.9f * pow(1.0f - mu, 5.0f));      // 縁も真鍮の色のまま明るくする（白い縁取りにしない）
    float3 env = FxAmbient(rf) * (0.45f + 0.35f * smoothstep(-0.5f, 0.3f, rf.y)) + FxAmbient(n) * 0.45f + gSunCol.rgb * (gSunDir.w * 1.5f * pow(saturate(dot(rf, gSunDir.xyz)), 40.0f) + gSunDir.w * 0.22f * saturate(dot(n, gSunDir.xyz)));      // くすんだ真鍮は、面でも光を受ける
    [unroll] for (uint k = 0u; k < 2u; ++k)                                                              // 発射の光が、金属の曲面に細く映る
    {
        if (gOwnPos[k].w <= 0.0f) continue; const float3 d = gOwnPos[k].xyz - i.wpos; const float r = length(d), at = saturate(1.0f - r / gOwnPos[k].w); const float3 l = d / max(r, 1e-3f);
        env += gOwnCol[k].rgb * (at * at * (1.6f * pow(saturate(dot(rf, l)), 14.0f) + 0.45f * saturate(dot(n, l))));
    }
    return FxSolid(env * F);
}
