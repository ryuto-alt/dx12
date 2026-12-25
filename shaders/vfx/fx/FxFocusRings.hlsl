// FxFocusRings.hlsl - 狙いをつける輪。ばらばらに傾いて回っていた輪が、撃つ直前に +Z の軸へそろい、撃つと 0.1 秒で砕けて飛ぶ。混ぜは add。
//   自作。格子 128 x 2 x 輪の数
//   p0 = 一番大きい輪の半径 m, 奥へ並ぶ長さ m, 帯の太さの半分 m, 回る速さ（度/秒）
//   p1 = そろい終わる秒, 撃つ秒, 撃ったあと消えるまでの秒, ばらばらのときの傾き（度）
//   colorA = 帯, colorB = 差し色（奇数番の輪）, colorC = そろった瞬間の光
#include "FxMagic.hlsli"
float3 RingPoint(uint id, float a, float off)
{
    const float t = gTime.x, n = float(gGrid.z), f = (float(id) + 0.5f) / n, born = 0.30f * f * gP[1].x;
    const float al = FxEaseOut((t - born) / max(gP[1].x - born, 1e-3f)), k = max(t - gP[1].y, 0.0f), kick = 1.0f - exp(-k * 16.0f);
    const float snap = 1.0f + 0.10f * sin(al * FX_PI) , R = gP[0].x * (1.0f - 0.52f * f) * lerp(1.7f, 1.0f, al) * snap * (1.0f + (0.55f + 0.5f * f) * kick) + off;
    float3 p = float3(cos(a) * R, sin(a) * R, 0);
    const float3 ax = normalize(float3(FxRand(id, 3u) - 0.5f, FxRand(id, 4u) - 0.5f, 0.05f));
    p = FxAround(p, ax, radians(gP[1].w) * (0.6f + 0.8f * FxRand(id, 5u)) * (1.0f - al) + 0.10f * kick * (FxRand(id, 6u) - 0.5f));
    p.z += gP[0].y * (f - 0.12f) + kick * (0.35f - 0.75f * f);
    return p;
}
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint id = i.iid; const float t = gTime.x, f = (float(id) + 0.5f) / float(gGrid.z);
    if (t < 0.30f * f * gP[1].x || t > gP[1].y + gP[1].z) return FxCull();
    const float a = uv.x * FX_TAU, x = uv.y * 2.0f - 1.0f;
    const float3 c = FxToWorld(RingPoint(id, a, 0.0f)); const float px = FxPxWorld(dot(c - gCamPos.xyz, gCamFwd.xyz));
    const float w = gP[0].z * (0.6f + 0.8f * FxRand(id, 7u)), ww = max(w, px * 1.5f);
    // 半分は輪の面の中、半分はカメラを向く: 真横から見ても線が消えない
    const float3 flat_ = FxToWorld(RingPoint(id, a, x * ww)) - c, tg = FxToWorld(RingPoint(id, a + 0.02f, 0.0f)) - c, rb = FxRibbonSide(c, tg) * (x * max(ww * 0.45f, px * 1.6f));
    FxV2P o = MgEmit(c + flat_ + rb * (dot(flat_, rb) < 0.0f ? -1.0f : 1.0f), float2(uv.x, x), id);
    o.a = float4(x * ww / gLook.w, w, FxRand(id, 8u), f);
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    // 輪 1 本 = 頭が明るく尾が髪のように細る、払いの筆 1〜2 本。頭は回る向きの先。撃つと、両端のとがった細片に割れて飛ぶ
    const float t = gTime.x, dir = (i.iid & 1u) ? 1.0f : -1.0f, y = i.uv.y, k = max(t - gP[1].y, 0.0f) / max(gP[1].z, 1e-3f), charge = smoothstep(0.0f, gP[1].x, t);
    const float turn = t * gP[0].w / 360.0f * (0.6f + 0.8f * i.a.z) * (1.0f + 1.6f * charge), n = 1.0f + float(i.iid % 3u == 1u), q = frac((dir * i.uv.x - turn + i.a.z) * n);   // 0 = 尾, 1 = 頭
    const float grow = saturate((t / max(gP[1].x, 1e-3f) - 0.30f * i.a.w) * 1.8f), len = lerp(0.12f, 0.62f + 0.26f * FxRand(i.iid, 9u), grow), s = saturate((q - (0.97f - len)) / len);
    const float body = pow(s, 2.2f) * smoothstep(0.0f, 0.045f, 0.97f - q);                                 // 太さ: 尾から頭へ太り、先はすっととがる
    const float cx = i.uv.x * 8.0f + 0.55f * sin(i.uv.x * FX_TAU * 2.0f + i.a.z * 20.0f) + 0.30f * sin(i.uv.x * FX_TAU * 5.0f + i.a.z * 50.0f) + i.a.z * 7.0f, cell = frac(cx), cid = floor(cx),   // 大きさのそろわない細片
         shard = k > 0.0f ? sqrt(saturate(4.0f * cell * (1.0f - cell) - 0.9f * k)) * step(k, 0.35f + 0.65f * FxRand((uint)max(cid, 0.0f), 11u + i.iid)) : 1.0f;
    const float px = max(fwidth(y), 1e-4f), wv = 0.16f * sin(q * 9.0f + i.a.z * 20.0f);
    const float w0 = 0.36f * body * shard, d0 = abs(y - wv), core = saturate((w0 - d0) / px + 0.5f) * min(1.0f, w0 / px);
    const float w1 = 0.07f * smoothstep(0.0f, 0.5f, s) * smoothstep(1.0f, 0.75f, s) * shard, d1 = abs(y + 0.58f - 0.9f * s * s), hair = saturate((w1 - d1) / px + 0.5f) * min(1.0f, w1 / px);
    const float3 main_ = (i.iid & 1u) ? gColB.rgb : gColA.rgb;
    float3 c = main_ * core * (0.10f + 1.1f * s * s) + gColC.rgb * core * smoothstep(0.80f, 1.0f, s) * smoothstep(w0, 0.0f, d0) * 0.8f + main_ * hair * 0.45f;
    c += main_ * core * exp(-abs(t - gP[1].x) * 18.0f) * 0.6f;                                              // そろった瞬間に一度だけ光る
    return FxAdd(c * (0.25f + 0.75f * charge) * (1.0f + 1.2f * exp(-abs(t - gP[1].y) * 25.0f)) * smoothstep(1.0f, 0.7f, k) * FxSoft(i));
}
