// FxRainFall.hlsl - 雨の筋。細く長い水の線で、まわりの景色を逆さに映す。灯りの近くだけ光り、風のむらで濃い所と薄い所が流れる。
//   自作。格子 [粒/個数, 1] x instances（1 マス = 1 粒）, blend distort。原点は箱の上の方、床は原点より下
//   p0 = 箱の半分 x m, 箱の上の端 y m, 箱の半分 z m, 床の高さ y m（面が深度で見つからないときに消える所）
//   p1 = 落ちる速さ 最小 m/秒, 最大, 傾き x（1 m 落ちる間に流れる m）, 傾き z
//   p2 = 筋の長さ 秒, 太さの半分 m, 濃さ 0..1, 風のむらの強さ 0..1
#include "FxWeather.hlsli"
FxV2P VSMain(FxVIn i)
{
    const uint cell = i.vid / 6u, slot = i.iid * gGrid.x + cell, k = i.vid % 6u;
    const float2 c = float2((k == 1u || k == 2u || k == 4u) ? 1.0f : 0.0f, (k == 2u || k == 4u || k == 5u) ? 1.0f : 0.0f);
    const float H = gP[0].y - gP[0].w, v = lerp(gP[1].x, gP[1].y, FxRand(slot, 1u)), s = gTime.w * v / H + FxRand(slot, 2u), cyc = floor(s); const uint id = slot + 1048583u * uint(cyc);
    const float2 lean = gP[1].zw * lerp(0.85f, 1.15f, FxRand(id, 3u));
    float3 a = float3((FxRand(id, 4u) * 2.0f - 1.0f) * gP[0].x, gP[0].y, (FxRand(id, 5u) * 2.0f - 1.0f) * gP[0].z);
    const float y = (s - cyc) * H, L = v * gP[2].x;
    a.xz -= lean * H * 0.5f;                                                   // 傾いた分は、箱の真ん中で釣り合わせる
    const float3 head = a + float3(lean.x * y, -y, lean.y * y), tail = head - float3(lean.x, -1.0f, lean.y) * min(L, y);
    const float gust = lerp(1.0f, 1.45f * WxGust(head.xz, gP[1].zw * 22.0f, 3.2f, gTime.w), gP[2].w), e = WxEdge(head.xz, gP[0].xz) * gust;
    if (e * (0.4f + 0.6f * FxRand(id, 6u)) < 0.10f) return FxCull();
    const float3 w0 = FxToWorld(head), w1 = FxToWorld(tail), mid = lerp(w0, w1, c.x), d = normalize(w0 - w1);
    float3 hit; if (WxHit(FxToWorld(a), FxToWorld(a + float3(lean.x, -1.0f, lean.y) * H), 10u, hit) && dot(w1 - hit, float3(0, 1, 0)) < 0.0f) return FxCull();   // 面より下へは落ちない（屋根の下に降らない）
    const float z = dot(mid - gCamPos.xyz, gCamFwd.xyz); if (z < 0.12f) return FxCull();
    const float2 th = FxThin(gP[2].y * gLook.w * lerp(0.6f, 1.4f, FxRand(id, 7u)), z);
    FxV2P o; o.wpos = mid + FxRibbonSide(mid, d) * ((c.y * 2.0f - 1.0f) * th.x * 2.5f);
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj); o.nrm = 0.0f; o.uv = c; o.viewZ = z; o.iid = id;
    o.a = float4(e * lerp(0.45f, 1.0f, FxRand(id, 8u)) * pow(max(th.y, 0.02f), 0.75f) * smoothstep(0.12f, 0.7f, z), 0, 0, 0); o.b = 0.0f;   // 遠い細い筋は、数で薄い幕に見えるように、少しだけ残す
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float v = (i.uv.y * 2.0f - 1.0f) * 2.5f, a = saturate(exp(-v * v) * smoothstep(0.0f, 0.25f, i.uv.x) * smoothstep(1.0f, 0.75f, i.uv.x) * i.a.x * gP[2].z * FxSoft(i));
    if (a < 0.003f) discard;
    return float4(WxLens(i) * a * gLook.x, a);
}
