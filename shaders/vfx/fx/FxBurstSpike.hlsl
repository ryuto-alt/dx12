// FxBurstSpike.hlsl - 爆発の当たりの 2〜4 コマに出る、星形の噴き出し。instance ごとに 1 本の針が中心から飛び出し、根元から切れて先だけが抜けていく。
//   自作。格子 [24, 2], instances = 針の本数（12〜22）, blend add
//   p0 = x 一番長い針の長さ m, y 根元の太さ m, z 伸び切るまでの割合 0..1（duration に対して）, w 上向きの寄り 0..1（1 = 地面より下へは出ない）
//   p1 = x 根元が離れ始める割合 0..1, y 揺らぎ（針の曲がり m）, z 中心から離して始める距離 m
//   colA.rgb = 芯の色, colB.rgb = 縁と先の色
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const uint  id = i.iid;
    const float2 uv = FxGridUv(i.vid);
    // 上半球に散らす（黄金角）。長さは不ぞろい: 長い針は少しだけ
    const float k = (float(id) + 0.5f) / max(float(gGrid.z), 1.0f);
    const float a = float(id) * 2.39996f + 1.3f * FxRand(id, 1u);
    const float y = lerp(1.0f - 2.0f * k, 1.0f - 1.02f * k, gP[0].w) + 0.10f * (FxRand(id, 2u) - 0.5f);
    const float s = sqrt(saturate(1.0f - y * y));
    const float3 d = normalize(float3(cos(a) * s, y, sin(a) * s));
    const float big = FxRand(id, 3u);
    const float len = gP[0].x * lerp(0.34f, 1.0f, big * big);
    const float t = gTime.y;
    const float head = len * FxEaseOut(t / max(gP[0].z, 1e-3f)) * (1.0f + 0.18f * t);
    const float tail = len * 0.95f * pow(saturate((t - gP[1].x) / max(1.0f - gP[1].x, 1e-3f)), 0.8f);
    const float r = lerp(min(tail, head), head, uv.x) + gP[1].z;

    const float3 up = abs(d.y) < 0.9f ? float3(0, 1, 0) : float3(1, 0, 0);
    const float3 sd = normalize(cross(d, up));
    const float  bend = gP[1].y * (FxRand(id, 4u) - 0.5f) * 2.0f * uv.x * uv.x;
    const float3 p = d * r + sd * bend;
    FxV2P o = FxEmit(p, d, uv, id);
    // 根元が太く、先は針のように細い
    const float w = gP[0].y * lerp(0.35f, 1.3f, FxRand(id, 5u)) * (smoothstep(0.0f, 0.22f, uv.x + 0.25f * (1.0f - smoothstep(0.0f, 0.25f, t))) * pow(saturate(1.0f - uv.x), 0.8f)) * (1.0f - 0.5f * t) * gLook.w;
    const float3 side = FxRibbonSide(o.wpos, FxDirToWorld(d));
    o.wpos += side * ((uv.y * 2.0f - 1.0f) * max(w, 1.5f * FxPxWorld(o.viewZ)));
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj);
    o.a = float4(uv.x, t, FxRand(id, 6u), w / max(1.5f * FxPxWorld(o.viewZ), 1e-5f));
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float v = i.uv.y * 2.0f - 1.0f, u = i.a.x;
    const float n = 0.6f * FxNoise2(float2(u * 6.0f + i.a.z * 31.0f, v * 1.4f + i.a.z * 17.0f)) + 0.4f * FxNoise2(float2(u * 17.0f - i.a.z * 13.0f, v * 2.6f + i.a.z * 7.0f));
    const float edge = saturate(1.0f - abs(v)) * smoothstep(1.02f, 0.62f, u + 0.5f * n);                 // 先は決まった長さで切れず、ちぎれる
    const float body = smoothstep(0.0f, 0.75f, edge - 0.75f * n * (0.25f + u));
    const float core = pow(saturate(edge - 0.4f * n * u), 2.6f) * (1.0f - 0.8f * u);
    const float fade = pow(saturate(1.0f - i.a.y), 1.3f) * smoothstep(0.0f, 0.12f, u + 0.05f) * (1.0f - smoothstep(0.86f, 1.0f, u));
    return FxAdd((gColB.rgb * body * lerp(float3(1.0f, 1.0f, 1.0f), float3(0.7f, 0.42f, 0.2f), u) + gColA.rgb * core) * fade * min(1.0f, i.a.w) * FxSoft(i));
}
