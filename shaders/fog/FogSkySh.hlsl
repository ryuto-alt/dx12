// FogSkySh.hlsl - W2-C7: 空（環境）キューブの SH L1 を GPU で射影する小さな CS（FogSkyShV2_CS。UNO_FOG_V2=1 のときだけ）。
//   1 グループ 256 スレッド。立方体の 6 面を 16x16 ずつ（1536 方向）。各方向の立体角で重み付けして
//   c00 / c1-1(y) / c10(z) / c11(x) の RGB を足し、RWByteAddressBuffer へ 48B で書く（等方成分 = c00 * 0.282095 が平均放射輝度）。
//   フォグの ambientMode=1 / 2 の縁が読む。毎フレーム 1 回（立方体の mip 2 以上を引くので負荷は無視できる）。

#ifdef UNO_FOG_V2
#include "FogCommon.hlsli"
#include "FogV2.hlsli"

groupshared float3 gsSh[4][256];

[numthreads(256, 1, 1)]
void CSSkySh(uint3 gtid : SV_GroupThreadID)
{
    TextureCube<float4> cube = ResourceDescriptorHeap[gV2Vol2.y];
    const uint N = 16u;
    float3 a0 = 0.0, a1 = 0.0, a2 = 0.0, a3 = 0.0;
    for (uint s = gtid.x; s < 6u * N * N; s += 256u)
    {
        const uint face = s / (N * N);
        const uint i = (s % (N * N)) % N, j = (s % (N * N)) / N;
        const float2 uv = (float2(i, j) + 0.5) / float(N) * 2.0 - 1.0;
        float3 d;
        switch (face)
        {
        case 0:  d = float3( 1.0, -uv.y, -uv.x); break;
        case 1:  d = float3(-1.0, -uv.y,  uv.x); break;
        case 2:  d = float3( uv.x,  1.0,  uv.y); break;
        case 3:  d = float3( uv.x, -1.0, -uv.y); break;
        case 4:  d = float3( uv.x, -uv.y,  1.0); break;
        default: d = float3(-uv.x, -uv.y, -1.0); break;
        }
        const float r2 = dot(d, d);
        const float dw = (4.0 / float(N * N)) / (r2 * sqrt(r2));   // 辺 2 の面の 1 テクセルの立体角
        const float3 n = d * rsqrt(r2);
        const float3 L = FogSanitize(cube.SampleLevel(g_linClamp, n, gV2Sh.x).rgb) * dw;
        a0 += L * 0.28209479;
        a1 += L * 0.48860251 * n.y;
        a2 += L * 0.48860251 * n.z;
        a3 += L * 0.48860251 * n.x;
    }
    gsSh[0][gtid.x] = a0; gsSh[1][gtid.x] = a1; gsSh[2][gtid.x] = a2; gsSh[3][gtid.x] = a3;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 128u; stride > 0u; stride >>= 1)
    {
        if (gtid.x < stride)
        {
            [unroll] for (uint k = 0; k < 4u; ++k) gsSh[k][gtid.x] += gsSh[k][gtid.x + stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (gtid.x == 0u)
    {
        RWByteAddressBuffer o = ResourceDescriptorHeap[gV2Vol2.z];
        o.Store3(0,  asuint(gsSh[0][0]));
        o.Store3(16, asuint(gsSh[1][0]));
        o.Store3(32, asuint(gsSh[2][0]));
        o.Store3(48, asuint(gsSh[3][0]));
    }
}
#endif
