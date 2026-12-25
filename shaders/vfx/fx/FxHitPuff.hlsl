// FxHitPuff.hlsl - 弾が当たった所から噴き出す粉と土。数本の細い噴き出しと、面に沿って広がる分に分かれ、空気で急に止まって漂うか、重さで落ちる。小さな板だけで、立体は使わない。
//   ローカルの +Y = 面の外向き（壁なら回して置く）。重力はワールドの下。自作。格子 1 x 1 x 個数, blend alpha
//   p0 = 噴き出しの開き（度）, 速さ 最小 m/秒, 最大 m/秒, 空気の抵抗 1/秒
//   p1 = 大きさ 生まれ m, 終わり m, 寿命 最小 秒, 最大 秒
//   p2 = 濃さ 0..1, 噴き出しの本数, 落ちる強さ m/秒^2（負 = 昇る）, 面に沿う分の割合 0..1
//   p3 = 模様の細かさ, 生まれたときの引き伸ばし（1 = なし）, 粒立ち 0..1（粉 → 土くれ）, 風 m/秒
//   p4 = 赤熱の長さ 秒（0 = なし。手榴弾の火）, 0, 0, 0
//   colorA = 赤熱の色, colorB = 粉の色（反射率）, colorC = 自分の灯りの受け方
#include "FxCommon.hlsli"
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint id = i.iid, J = max(uint(gP[2].y), 1u), j = 500u + id % J; const float t = gTime.x, r0 = FxRand(id, 1u), life = lerp(gP[1].z, gP[1].w, r0 * r0) * (FxRand(id, 2u) < gP[2].w ? 1.0f : lerp(1.15f, lerp(0.26f, 0.55f, gP[3].z), (float(id / J) + 0.5f) / max(float((gGrid.z + J - 1u) / J), 1.0f))), x = t / life;
    if (x >= 1.0f) return FxCull();
    const bool flat_ = FxRand(id, 2u) < gP[2].w; const float s = (float(id / J) + FxRand(id, 3u)) / max(float((gGrid.z + J - 1u) / J), 1.0f);                       // 噴き出しの中の順番: 1 = 先頭
    const float az = flat_ ? FxRand(id, 4u) * FX_TAU : (float(id % J) + 0.8f * FxRand(j, 5u)) / float(J) * FX_TAU, th = flat_ ? radians(lerp(74.0f, 86.0f, FxRand(id, 6u))) : radians(gP[0].x) * sqrt(FxRand(j, 7u)) * (float(id % J) < 0.5f ? 0.3f : 1.0f);
    const float3 d = float3(sin(th) * cos(az), cos(th), sin(th) * sin(az)), jit = (float3(FxRand(id, 8u), FxRand(id, 9u), FxRand(id, 10u)) - 0.5f);
    const float sp = lerp(gP[0].y, gP[0].z, s * s) * (flat_ ? 0.55f : 0.55f + 0.65f * FxRand(j, 11u)), k = gP[0].w, e = (1.0f - exp(-k * t)) / k, size = lerp(gP[1].x, gP[1].y, 1.0f - exp(-t * 5.0f)) * lerp(0.30f, 1.75f, pow(FxRand(id, 12u), 2.2f)) * (flat_ ? 0.8f : lerp(1.35f, 0.20f, sqrt(s))) * gLook.w;
    const float3 dw = FxDirToWorld(d + jit * 0.22f); float3 p = FxToWorld(jit * 0.02f) + dw * (sp * e) + FxDirToWorld(float3(0, 1, 0)) * (size * 0.30f);
    const float fall = gP[2].z > 0.0f ? (t - e) / k : 0.5f * t * t / (1.0f + t); p.y -= gP[2].z * fall * lerp(0.75f, 1.25f, FxRand(id, 13u));
    p += float3(0.8f, 0.10f, 0.6f) * (gP[3].w * (t - e) * (0.6f + 0.8f * FxRand(id, 14u)));
    // 出たばかりは、飛ぶ向きへ伸びた筋
    const float3 v = dw * (sp * exp(-k * t)) - float3(0, gP[2].z * e, 0); float2 dir = float2(dot(v, gCamRight.xyz), dot(v, gCamUp.xyz)); const float vl = length(dir); dir = vl > 1e-3f ? dir / vl : float2(0, 1);
    const float st = 1.0f + (gP[3].y - 1.0f) * saturate(vl / max(gP[0].z, 0.1f) * 1.6f) + (flat_ ? 0.0f : 2.6f * s * (1.0f - gP[3].z) * saturate(vl / max(gP[0].z, 0.1f) * 5.0f)); const float2 q = uv * 2.0f - 1.0f, o2 = float2(dir.y, -dir.x) * (q.x * size / sqrt(st)) + dir * (q.y * size * st);
    FxV2P o = FxEmit(0.0f, float3(0, 1, 0), uv, id); o.wpos = p + gCamRight.xyz * o2.x + gCamUp.xyz * o2.y; o.pos = mul(float4(o.wpos, 1.0f), gViewProj); o.viewZ = dot(o.wpos - gCamPos.xyz, gCamFwd.xyz);
    o.nrm = float3(dir, flat_ ? 0.0f : s); o.a = float4(q, x, size); o.b = float4(FxRand(id, 15u), FxRand(id, 16u), st, flat_ ? 1.0f : 0.0f); return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float2 p = i.a.xy; const float r2 = dot(p, p), x = i.a.z; if (r2 >= 1.0f) discard;
    const float f = gP[3].x * i.a.w; const float2 w2 = float2(i.nrm.y, -i.nrm.x) * p.x + i.nrm.xy * p.y;                                       // 画面の向きでの位置
    const float3 q = float3(p.x * f / sqrt(i.b.z), p.y * f * sqrt(i.b.z) * 0.7f, i.b.x * 5.0f + 0.10f * gTime.x) + float3(i.b.xy * 7.0f, 0);
    const float4 n = FxNoise3(q, 0.0f), m = FxNoise3(q * 3.1f + 0.37f, 0.0f);
    const float gr = lerp(0.55f, 1.35f, gP[3].z), h = (n.r - 0.5f) * 1.7f + (m.g - 0.45f) * gr, d = saturate((1.0f - r2) * 1.35f + h - 0.30f - (1.05f + 0.9f * i.nrm.z * (1.0f - gP[3].z)) * x * x - 0.25f * gP[3].z - 0.42f * i.nrm.z * (1.0f - gP[3].z)) * smoothstep(1.0f, 0.55f, r2);
    if (d <= 0.0f) discard;
    // 床に置いたとき: 板が床と交わる所は一直線になる。床の近くだけ模様で食わせて、下の端をちぎれた形にする
    const float up = FxDirToWorld(float3(0, 1, 0)).y, low = up > 0.7f ? saturate((i.wpos.y - FxToWorld(0.0f).y) / max(i.a.w * (0.15f + 0.75f * saturate(n.g * 1.6f - 0.3f)), 1e-3f)) : 1.0f;
    const float a = saturate(d * lerp(0.95f, 3.2f, gP[3].z)) * gP[2].x * (1.0f - smoothstep(0.45f, 1.0f, x)) * smoothstep(0.0f, 0.004f, gTime.x) * low * FxSoft(i) * smoothstep(0.10f, 0.5f, i.viewZ);
    // ふくらみの向き: 丸みと模様の傾きから。光の側が明るく、反対と奥まった所が沈む
    const float3 v = gCamPos.w > 0.5f ? -gCamFwd.xyz : normalize(gCamPos.xyz - i.wpos), nr = normalize(gCamRight.xyz * (w2.x + (m.r - 0.5f) * 1.2f) + gCamUp.xyz * (w2.y + (n.g - 0.45f) * 1.2f) + v * 0.55f);
    const float soft = 1.0f - gP[3].z, ao = lerp(saturate(0.45f + 0.75f * n.r + 0.35f * nr.y), 0.92f, 0.55f * soft); float3 own = 0.0f;
    [unroll] for (uint k = 0u; k < 2u; ++k) { if (gOwnPos[k].w <= 0.0f) continue; const float3 l = gOwnPos[k].xyz - i.wpos; const float r = length(l), at = saturate(1.0f - r / gOwnPos[k].w); own += gOwnCol[k].rgb * (at * at * (0.35f + 0.65f * saturate(dot(nr, l) / max(r, 1e-3f)))); }
    const float3 lit = gColB.rgb * lerp(1.0f, 0.62f + 0.76f * i.b.y, 0.5f * gP[3].z) * (FxAmbient(nr) * ao + gSunCol.rgb * (saturate(lerp(0.25f, 0.50f, soft) + lerp(0.75f, 0.45f, soft) * dot(nr, gSunDir.xyz)) * ao * 0.42f) + own * gColC.rgb * 0.30f);
    const float heat = gP[4].x > 0.0f ? saturate(1.25f * exp(-gTime.x / gP[4].x) - 0.55f * (1.0f - d) - 0.55f * saturate(0.75f - n.r) + 0.10f * i.b.y) : 0.0f;       // 火は濃い所に残り、薄い裂け目から黒く冷える
    return FxMix(gColA.rgb * float3(1.0f, 0.35f + 0.65f * heat, 0.12f + 0.88f * heat * heat) * (heat * heat * 3.0f * a), lit * (1.0f - 0.75f * step(1e-4f, gP[4].x) * saturate(1.0f - gTime.x * 0.8f)), a);
}
