// FrameAccum.hlsl - 時間をかけて描く撮影（screenshot_final の accumulate）。トーンマップ前の線形の色を、k 枚目として平均へ混ぜる。
cbuffer C : register(b0) { uint gSrc, gDst, gW, gH, gK; };

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gW || id.y >= gH) return;
    Texture2D<float4> src = ResourceDescriptorHeap[gSrc];
    RWTexture2D<float4> dst = ResourceDescriptorHeap[gDst];
    float4 c = src.Load(int3(id.xy, 0));
    if (any(isnan(c)) || any(isinf(c))) c = 0.0f;   // 1 画素の壊れた値が、全部の枚数へ残らないように
    dst[id.xy] = gK == 0u ? c : lerp(dst[id.xy], c, 1.0f / float(gK + 1u));
}
