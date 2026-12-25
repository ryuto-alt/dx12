// FxShieldPlates.hlsl - シールドの板と破片の見た目。面はほぼ透明、割れた縁が光り、向きが合ったときだけ面がきらりと返す。混ぜは alpha。
//   自作。格子 (3 x 枚数。厚みがあれば 12 x 枚数) x 1 x 個数（枚数 x 個数 >= 20 x (数+1)(数+2)/2。数 12 なら 6 x 1 x 910）。p0〜p5 は FxShield.hlsli。colorA = 縁, colorB = 暗い下地, colorC = 芯
#include "FxShieldPlates.hlsli"
float4 PSMain(FxV2P i) : SV_Target
{
    if (i.b.w > 2.5f)   // 断面: 厚みの両端の角が明るく、間は奥の光を通す。溶け始めに、ここから先に消える
    {
        const float d = min(i.a.y, 1.0f - i.a.y), pw = max(fwidth(i.a.y), 1e-4f), ln2 = saturate((0.16f - d) / pw + 0.5f), dim = (1.0f - smoothstep(0.34f, 0.62f, i.b.x)) * saturate(0.5f / pw) * smoothstep(0.3f, 1.0f, i.viewZ), g2 = 0.55f + 0.45f * i.b.z + 0.8f * i.b.y;
        return FxMix(((gColA.rgb * 0.9f + gColC.rgb * 0.45f) * ln2 + gColA.rgb * 0.38f + gColC.rgb * 0.05f) * (g2 * dim * i.a.w), gColB.rgb, 0.45f * dim * i.a.w);
    }
    if (i.b.w > 1.5f) { const float r2 = dot(i.a.xy, i.a.xy); return FxMix((gColA.rgb * 2.6f * exp(-r2 * 2.6f) + gColC.rgb * 3.0f * exp(-r2 * 9.0f)) * (i.a.w * saturate(1.0f - r2) * FxSoft(i)), 0.0f, 0.0f); }   // 光の粒
    const float e = min(i.a.x, min(i.a.y, i.a.z)), px = max(fwidth(e), 1e-4f), life = i.b.x;
    const float gone = ShGone(i, e), late = step(gP[0].w - 0.002f, gTime.x) * smoothstep(0.22f, 0.50f, life), day = ShDay();   // late: 溶け始める前に、面の映り込みと下地を消す（光を失った灰色の板を残さない）
    const float3 v = MgToCam(i.wpos), n = normalize(i.nrm) * (dot(i.nrm, v) < 0.0f ? -1.0f : 1.0f);
    const float ln = saturate((0.06f - e) / px + 0.5f) * min(1.0f, 0.05f / px), bev = exp(-e * 9.0f), fr = pow(1.0f - saturate(dot(n, v)), 2.5f);
    const float gl = pow(saturate(dot(n, normalize(v + float3(0.35f, 0.8f, -0.25f)))), 42.0f);
    float3 c = lerp(gColA.rgb, gColC.rgb, saturate(i.b.y - 0.5f)) * ln * (0.30f + 1.0f * i.b.y) * (0.65f + 0.7f * i.b.z) + gColA.rgb * bev * (0.10f + 0.3f * i.b.y) + gColA.rgb * (fr * 0.30f + 0.05f);
    // 砕けた後は 1 枚ずつ向きで明暗が分かれ、縁の内側の暗い線で厚みが見える
    const float out_ = step(gP[0].w - 0.002f, gTime.x), face = saturate(abs(dot(n, normalize(float3(-0.45f, 0.62f, -0.64f))))), tone = lerp(1.0f, 0.22f + 1.9f * face * face * face, out_), groove = 1.0f - 0.75f * out_ * smoothstep(0.05f, 0.09f, e) * (1.0f - smoothstep(0.12f, 0.20f, e));
    c = c * tone * groove + gColA.rgb * (out_ * 0.07f * face * face * smoothstep(0.10f, 0.45f, e));
    const float3 nr = normalize(n + 0.22f * (float3(FxNoise2(i.uv * 1.3f + i.b.z * 40.0f), FxNoise2(i.uv.yx * 1.5f + i.b.z * 70.0f), FxNoise2(i.uv * 1.1f + i.b.z * 20.0f)) - 0.5f)), rf = reflect(-v, nr);
    const float F = 0.08f + 0.85f * pow(1.0f - saturate(dot(nr, v)), 5.0f), band = smoothstep(0.62f, 0.90f, rf.y * 0.8f + rf.x * -0.35f + 0.15f);
    const float sheen = smoothstep(0.30f, 0.80f, FxNoise2(i.uv * 1.1f + rf.xy * 2.2f + i.b.z * 19.0f)); const float3 tint = gColA.rgb / max(max(gColA.r, max(gColA.g, gColA.b)), 1e-3f) * 0.75f + 0.12f;   // 映り込みは板の色に染める
    c += out_ * smoothstep(0.03f, 0.10f, e) * (((gColA.rgb * 0.45f + gColC.rgb * 0.16f) * band * sheen * (0.15f + 1.2f * F) + dot(FxAmbient(rf), 0.333f) * tint * (F * 1.2f)) * (1.0f - late));      // ガラスの面: 正面は透けて奥が曲がって見え、斜めで周りを返す
    const float cut = (1.0f - smoothstep(0.05f, 0.05f + px * 1.5f, e)) * out_; c += (gColA.rgb * 0.8f + gColC.rgb * 0.35f) * cut * (0.35f + 0.65f * face) * (1.0f - late * 0.75f);   // 割れた断面は、厚みの分だけ白く光る
    c = lerp(c, gColA.rgb * ln * (0.55f + 0.5f * i.b.z), late * 0.85f);
    c += (gColC.rgb * 0.5f + gColA.rgb * 0.7f) * (out_ * pow(saturate(dot(nr, normalize(v + float3(-0.55f, 0.75f, -0.10f)))), 160.0f) * (1.0f - late));   // 鋭い照り返し
    c += gColC.rgb * gl * (0.45f + 0.55f * bev + 0.35f * (i.b.z - 0.5f)) * (i.b.w > 0.5f ? 0.38f : 0.75f) * (1.0f - late) + FxOwnLight(i.wpos) * (0.02f * (1.0f - late));
    c += out_ * (gColA.rgb * 1.4f + gColC.rgb * 0.22f) * smoothstep(0.17f, 0.02f, ShLeft(i, e)) * smoothstep(0.36f, 0.46f, life);   // 溶ける縁: 削られる線だけが光る
    const float k = i.a.w * gone * saturate(e / px) * FxSoft(i) * smoothstep(0.3f, 1.0f, i.viewZ);
    return FxMix(c * k, lerp(gColB.rgb, float3(0.014f, 0.07f, 0.26f), day) + FxAmbient(n) * (0.05f * (1.0f - out_)), ((0.16f + 0.35f * bev + out_ * 0.10f * (1.0f - face)) * (1.0f - late) + day * (0.30f + 0.35f * ln)) * k);
}
