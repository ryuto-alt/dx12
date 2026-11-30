// ReactiveCopy.hlsl - リアクティブ用の「粒子の前」のシーン色の写し（W2-BD-B2）。
//   RGBA16F（8B 読み）→ R11G11B10_FLOAT（4B 書き）。CopyResource（8B → 8B）より書きが半分。
cbuffer CopyCB : register(b0) { uint2 size; uint2 pad; }
Texture2D<float4> gScene : register(t0);
RWTexture2D<float3> gPre : register(u0);   // R11G11B10_FLOAT

[numthreads(8, 8, 1)]
void CSCopy(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= size)) return;
    gPre[id.xy] = max(gScene.Load(int3(id.xy, 0)).rgb, 0.0);
}
