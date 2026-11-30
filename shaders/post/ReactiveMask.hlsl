// ReactiveMask.hlsl - 差分方式のリアクティブマスク（R8_UNORM。W2-BD-B2）。
//   d = max_rgb(|post - pre|) / max(max_rgb(post), denomMin)、r = saturate(d * scale)
//   r < threshold なら 0。最後に min(r, max)。歪みを描いた画素は max。
//   CPU 参照: src/renderer/TaauMath.h の ReactiveFromDiff。しきい値はすべて CB（TaaV2）から。
#include "FullscreenTri.hlsli"

cbuffer MaskCB : register(b0)
{
    float4 p0;   // x = reactiveScale, y = reactiveThreshold, z = reactiveMax, w = denomMin
    float4 p1;   // x = distortValid（1 で歪みの画素を max にする）
}
Texture2D<float4>   gPost    : register(t0);   // 粒子・UnoFX の後のシーン色
Texture2D<float3>   gPre     : register(t1);   // 粒子の前（R11G11B10）
Texture2D<float2>   gDistort : register(t2);   // 歪みバッファ（RG16F）。p1.x = 0 のときは読まない

float4 PSMain(FSQuadVSOut i) : SV_Target
{
    const int3 c = int3(int2(i.pos.xy), 0);
    const float3 post = max(gPost.Load(c).rgb, 0.0);
    const float3 pre  = gPre.Load(c);
    const float3 df = abs(post - pre);
    const float md = max(df.x, max(df.y, df.z));
    const float mp = max(post.x, max(post.y, post.z));
    float r = saturate(md / max(mp, p0.w) * p0.x);
    r = (r < p0.y) ? 0.0 : min(r, p0.z);
    if (p1.x > 0.5)
    {
        float2 dv = gDistort.Load(c);
        if (any(dv != 0.0)) r = p0.z;
    }
    return float4(r, 0, 0, 0);
}
