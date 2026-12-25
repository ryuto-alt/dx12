// FxScar.hlsl - 空中に残る切り傷。カメラを向く四角 1 枚に、先のとがった裂け目を 3 本まで描く。3 本目が入ると全部が裂けて光り、縁から食われて閉じる。混ぜは alpha。
//   自作。格子 1 x 1
//   p0 = 傷の半分の長さ m, 一番太い所の半分 m（1・2 本目は細い線だけで、墨のふちは付けない。当たりの光は別に ImpactBurst を重ねる。0.07 秒から 0.15 秒で縁から閉じる）, 1 本目の角度（度。0 = 横）, 2 本目の角度
//   p1 = 1 本目の時刻（秒。レイヤーの start から）, 2 本目, 3 本目（裂ける時刻）, 閉じ終わる時刻
//   p2 = 3 本目の角度（度）, 手前へ寄せる m, 裂けたときの太り（倍）, 3 本目の長さと太さ（倍）
//   colorA = 主な色, colorB = 墨のふち（遮る色）, colorC = 芯
#include "FxMagic.hlsli"
static const float EXT = 2.4f;
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    float3 w = FxToWorld(0.0f); w += MgToCam(w) * gP[2].y;
    const float r = gP[0].x * gLook.w * EXT;
    FxV2P o = MgEmit(w + FxBillboard(uv, r, r), uv, i.iid);
    o.viewZ = dot(w - gCamPos.xyz, gCamFwd.xyz);
    o.a.xy = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f) * EXT;                        // 傷の半分の長さ = 1
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float t = gTime.x, px = max(length(fwidth(i.a.xy)) * 0.7f, 1e-5f), tr = gP[1].z;
    const float3 tk = gP[1].xyz, an = float3(gP[0].z, gP[0].w, gP[2].x), ln = float3(1.0f, 1.0f, max(gP[2].w, 1.0f));
    const float close3 = saturate((t - tr - 0.10f) / max(gP[1].w - tr - 0.10f, 1e-3f)), rip = t > tr ? gP[2].z * exp(-(t - tr) * 9.0f) + 0.45f : 0.0f;
    float3 add = 0.0f; float ink = 0.0f;
    [loop] for (int k = 0; k < 3; ++k)
    {
        const float a = t - tk[k]; if (a < 0.0f) continue;
        const float fl = k == 2 ? 0.0f : exp(-max(a - 0.030f, 0.0f) * 48.0f), close_ = k == 2 ? close3 : saturate((a - 0.07f) / 0.15f);   // fl = 入った 2 コマの閃き
        float2 q = FxRot(i.a.xy, -radians(an[k])) / (ln[k] * lerp(1.0f, 0.66f, fl));
        q.y += 0.10f * (q.x * q.x - 0.25f) * (k == 1 ? -1.0f : 1.0f);                     // わずかに反る
        const float open_ = max(FxEaseOut(a / 0.05f), fl), x = q.x / max(open_, 0.05f), sd = float(k) * 7.3f + gLook.z * 19.0f;
        const float tap = pow(saturate(1.0f - abs(x)), 1.25f) * (1.0f + 0.35f * x);
        const float jag = MgFbm(float2(q.x * 7.0f + sd, sd + sign(q.y) * 3.0f), 3, 2.6f);
        const float th = (gP[0].y / gP[0].x) * (0.30f + (k == 2 ? 1.0f * exp(-a * 15.0f) + rip : 1.5f * fl)) * tap * (k == 2 ? 1.5f : 1.0f) * (0.55f + 0.9f * jag) * (1.0f - 0.75f * close_);
        const float N = MgFbm(float2(q.x * 5.0f + sd, q.y * 26.0f - sd), 4, 2.4f);
        const float alive = (k < 2 && close_ >= 1.0f ? 0.0f : 1.0f) * smoothstep(0.0f, 0.10f, N + 0.10f - close_ * 1.25f + 0.25f * (1.0f - abs(x)) * (1.0f - close_));
        const float y = abs(q.y), c0 = saturate((th * 0.42f - y) / px + 0.5f) * min(1.0f, th * 0.42f / px), c1 = saturate((th - y) / px + 0.5f) * min(1.0f, th / px);
        const float inkW = th * 1.9f + 0.010f * tap, fr = saturate(1.0f - (y - th) / max(inkW - th, 1e-4f));
        const float fray = (k == 2 ? 1.0f : 0.0f) * smoothstep(0.0f, 0.18f, fr - MgFbm(float2(q.x * 16.0f + sd, y * 40.0f), 3, 2.4f) * 0.9f);
        const float heat = exp(-a * 5.0f) + (k == 2 ? 0.8f * rip * (1.0f - close_) : 1.4f * fl);
        add = add * (1.0f - fray * 0.6f * alive) + alive * (gColC.rgb * c0 * (0.4f + 1.8f * heat) + gColA.rgb * c1 * (0.12f + 1.1f * heat * pow(saturate(1.0f - y / max(th, 1e-4f)), 1.5f) + 0.35f * smoothstep(0.75f, 1.0f, y / max(th, 1e-4f))) + gColA.rgb * exp(-y / clamp(th * 1.6f, 0.012f, 0.055f)) * tap * (0.05f + 0.16f * heat));
        ink = 1.0f - (1.0f - ink) * (1.0f - fray * alive * 0.85f);
    }
    const float rr = saturate(1.0f - dot(i.a.xy, i.a.xy) / (EXT * EXT)), k01 = FxSoft(i) * MgSoftFloor(i, 0.45f) * smoothstep(0.0f, 0.35f, rr);   // 四角の端と床の際で切れない
    return FxMix(add * k01, gColB.rgb, ink * k01);
}
