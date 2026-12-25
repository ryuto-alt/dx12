// FxGlassBreak.hlsl - 割れて落ちる板ガラスの見た目。面はほぼ透明で、斜めのときだけ周りを映す。割れ口と厚みが光を拾い、太陽に合った破片だけがきらりと返す。
//   自作。格子 [11,1] x 192, blend alpha。p0〜p2 と色は FxGlassBreak.hlsli
#include "FxGlassBreak.hlsli"
float4 PSMain(FxV2P i) : SV_Target
{
    const float sep = saturate(i.b.z * 40.0f), open_ = max(smoothstep(0.02f, 0.15f, i.b.z), i.b.y);      // 離れ始めたか, すき間が開いて割れ口が見えるか
    const float3 v = gCamPos.w > 0.5f ? -gCamFwd.xyz : normalize(gCamPos.xyz - i.wpos); float3 n = normalize(i.nrm); if (dot(n, v) < 0.0f) n = -n;
    n = normalize(n + 0.03f * (float3(FxNoise2(i.wpos.xy * 9.0f), FxNoise2(i.wpos.yz * 9.0f + 3.0f), FxNoise2(i.wpos.zx * 9.0f + 7.0f)) - 0.5f) * sep);
    const float3 rf = reflect(-v, n), env = FxAmbient(rf); const float mu = saturate(dot(n, v)), F = 0.04f + 0.96f * pow(1.0f - mu, 5.0f);
    const float3 sun = gSunCol.rgb * gSunDir.w; const float gl = pow(saturate(dot(rf, gSunDir.xyz)), 220.0f) * sep, thr = pow(saturate(dot(-v, gSunDir.xyz)), 3.0f);      // thr = 逆光が割れ口を抜けてくる分
    const float3 lit = env * 0.55f + FxAmbient(n) * 0.35f + sun * (0.06f + 0.30f * thr + 0.10f * saturate(dot(n, gSunDir.xyz))) + FxOwnLight(i.wpos) * 0.2f;
    if (i.b.x > 0.5f) 
    {
        // 割れ口の厚み: ふだんは暗い緑。光を通す筋だけが、ところどころ明るい
        const float s1 = FxNoise2(float2(i.b.w * 57.0f, dot(i.uv, 1.0f) * 9.0f + i.b.w * 13.0f)), s2 = saturate(dot(n, gSunDir.xyz)); const float br = 0.10f + 1.5f * pow(s1, 3.0f) + 0.9f * pow(s2, 4.0f);
        return FxMix(0.0f, gColC.rgb * float3(0.62f, 1.0f, 0.84f) * lit * br, (0.28f + 0.55f * s1) * open_ * i.a.w * FxSoft(i));
    }
    const float e = min(i.a.x, min(i.a.y, i.a.z)), px = max(fwidth(e), 1e-5f), m1 = FxNoise2(i.uv * 7.0f + 3.7f), m2 = FxNoise2(i.uv * 26.0f + 9.1f), w = lerp(0.00015f + 0.0011f * m1 * m1, 0.0007f, open_), ln = saturate((w - e) / px + 0.5f) * min(1.0f, w / px * 1.4f), bev = exp(-e / 0.006f);
    // 割れた縁は、光の来る向きに合う所だけが明るい。線の途中でも明るさが変わる
    const float gn = FxNoise2(i.uv * 11.0f + i.b.w * 31.0f), catch_ = 0.04f + 2.1f * gn * gn * gn * gn + 0.40f * i.b.w * i.b.w * i.b.w * open_;
    // 割れた直後は、まだ閉じたひび。場所で明るさが違い、所々で途切れる。緑は断面だけに残し、面の線は無彩色にする
    const float crack = lerp(0.5f * smoothstep(0.30f, 0.62f, 0.55f * m1 + 0.45f * m2) * (0.35f + 1.3f * m2), 1.0f, open_); const float3 edge = lerp(dot(gColC.rgb, 1.0f / 3.0f).xxx, gColC.rgb, 0.25f * open_);
    const float3 face = gColA.rgb * env * F + gColB.rgb * FxAmbient(n);
    const float3 c = lerp(face / max(0.03f + F, 0.05f), edge * lit * (0.12f + 1.25f * catch_) * lerp(0.6f, 1.0f, open_), saturate(ln * crack + 0.25f * bev * open_));
    const float al = saturate(0.012f + F * 0.55f + 0.06f * bev * open_ + 0.85f * ln * crack * saturate(0.18f + catch_) + 0.06f * i.b.y);
    return FxMix(gColC.rgb * sun * (gl * 2.5f), c, al * i.a.w * FxSoft(i));
}
