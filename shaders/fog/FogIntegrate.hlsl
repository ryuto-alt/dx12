// FogIntegrate.hlsl - パス③: Z 方向へ前方から後方へ積分する（cs_6_0 / CSIntegrate）。
//
// 1 スレッド = 1 本の視線レイ（froxel の xy 列）。64 スライスを順に舐めて
//   .rgb = カメラからそのスライスまでの累積 in-scattering
//   .a   = 同区間の transmittance
// を書く。合成パスは深度から w を作ってこのボリュームをトライリニアサンプルするだけでよくなる。

#ifdef UNO_FOG_V2
// ===========================================================================
// W2-C7 LS-05a: V2。2 つのエントリ（同じファイルから 2 つの .cso）:
//   CSTemporal  … 時間フィルタ。X（現在の散乱）の 3x3x3 近傍の μ ± γσ へ履歴をクリップして混ぜ、履歴（次）へ書く。
//                 8x8 のタイルで z を進め、groupshared に 10x10 の暈を 3 枚（z-1 / z / z+1）だけ持つ。
//   CSIntegrate … 履歴（次）を読んで Z 方向へ解析積分し、X へ書く（X は散乱の出力と積分の出力で別名のまま使い回す）。
//   ★履歴は読む（前）と書く（次）を別のテクスチャにする。同じテクスチャを再投影で読みながら書くと、
//     隣のタイルの書き込みの有無で結果が変わる（非決定）。X の別名使い回しは、時間フィルタの後は X を読まないので安全。
// ===========================================================================
#include "FogCommon.hlsli"
#include "FogV2.hlsli"

groupshared float4 gsTile[3][100];   // 10x10 の暈 x 3 枚（z-1 / z / z+1 を回転して使う）

void FogV2LoadPlane(uint slot, int z, uint2 base, uint gi)
{
    Texture3D<float4> x = ResourceDescriptorHeap[gV2Vol.y];
    const int zc = clamp(z, 0, int(gV2Dims.x) - 1);
    for (uint i = gi; i < 100u; i += 64u)
    {
        int2 c = int2(base) + int2(int(i % 10u) - 1, int(i / 10u) - 1);
        c = clamp(c, int2(0, 0), int2(FROXEL_X - 1, FROXEL_Y - 1));
        gsTile[slot][i] = x.Load(int4(c, zc, 0));
    }
}

[numthreads(8, 8, 1)]
void CSTemporal(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint2 base = gid.xy * 8u;
    const uint  gi = gtid.y * 8u + gtid.x;
    const uint  Z = gV2Dims.x;
    const bool  inside = all(tid.xy < uint2(FROXEL_X, FROXEL_Y));
    Texture3D<float4>   hist = ResourceDescriptorHeap[gV2Vol.z];
    RWTexture3D<float4> outH = ResourceDescriptorHeap[gV2Vol.w];
    const float alphaBase = gV2Temporal.x;
    const float gamma = gV2Temporal.y;
    const bool  useHist = gV2Temporal.z < 0.5 && alphaBase < 0.999;
    const bool  clipOn = (gV2Dims.z & FOGV2_FLAG_VARCLIP) != 0u;

    FogV2LoadPlane(2, -1, base, gi);   // z-1（端は z=0 を複製）。枠は z=0 で sc=0 / sn=1 / sp=2
    FogV2LoadPlane(0, 0, base, gi);
    FogV2LoadPlane(1, 1, base, gi);
    GroupMemoryBarrierWithGroupSync();

    [loop]
    for (uint z = 0; z < Z; ++z)
    {
        const uint sp = (z + 2u) % 3u, sc = z % 3u, sn = (z + 1u) % 3u;
        if (inside)
        {
            const uint li = (gtid.y + 1u) * 10u + (gtid.x + 1u);
            float4 cur = gsTile[sc][li];
            if ((gV2Dims.z & FOGV2_FLAG_SPATIAL) != 0u)       // 1-2-1 の 3x3x3。画面の端は中心の値で埋める
            {
                float4 acc = 0.0;
                [unroll] for (uint p = 0; p < 3u; ++p)
                {
                    const uint s = (p == 0u) ? sp : ((p == 1u) ? sc : sn);
                    [unroll] for (int dy = -1; dy <= 1; ++dy)
                    [unroll] for (int dx = -1; dx <= 1; ++dx)
                        acc += gsTile[s][(int(gtid.y) + 1 + dy) * 10 + (int(gtid.x) + 1 + dx)] * float((p == 1u ? 2 : 1) * (dx == 0 ? 2 : 1) * (dy == 0 ? 2 : 1));
                }
                cur = acc * (1.0 / 64.0);
            }
            float4 res = cur;
            if (useHist)
            {
                const float3 wpC = FogViewToWorld(FogV2FroxelToViewPos(float3(tid.xy, z) + 0.5));
                const float4 pc  = mul(float4(wpC, 1.0), gPrevViewProj);
                if (pc.w > 1.0e-4)
                {
                    const float3 pndc = pc.xyz / pc.w;
                    const float2 puv  = float2(pndc.x * 0.5 + 0.5, 0.5 - pndc.y * 0.5);
                    const float  pw   = ViewZToFroxelW(pc.w);
                    if (all(puv > 0.0) && all(puv < 1.0) && pw > 0.0 && pw < 1.0)
                    {
                        float4 hv = hist.SampleLevel(g_linClamp, float3(puv, pw), 0);
                        hv = float4(FogSanitize(hv.rgb), max(hv.a, 0.0));
                        if (clipOn)
                        {
                            float4 m1 = 0.0, m2 = 0.0;
                            [unroll] for (uint p = 0; p < 3u; ++p)
                            {
                                const uint s = (p == 0u) ? sp : ((p == 1u) ? sc : sn);
                                [unroll] for (int dy = -1; dy <= 1; ++dy)
                                [unroll] for (int dx = -1; dx <= 1; ++dx)
                                {
                                    const float4 v = gsTile[s][(int(gtid.y) + 1 + dy) * 10 + (int(gtid.x) + 1 + dx)];
                                    m1 += v; m2 += v * v;
                                }
                            }
                            const float4 mean = m1 * (1.0 / 27.0);
                            const float4 sigma = sqrt(max(m2 * (1.0 / 27.0) - mean * mean, 0.0));
                            hv = clamp(hv, mean - gamma * sigma, mean + gamma * sigma);
                        }
                        res = lerp(hv, cur, alphaBase);
                    }
                }
            }
            outH[uint3(tid.xy, z)] = float4(FogSanitize(res.rgb), max(res.a, 0.0));
        }
        GroupMemoryBarrierWithGroupSync();
        FogV2LoadPlane(sp, int(z) + 2, base, gi);   // 次の z+2 を z-1 の枠へ
        GroupMemoryBarrierWithGroupSync();
    }
}

[numthreads(8, 8, 1)]
void CSIntegrate(uint3 tid : SV_DispatchThreadID)
{
    if (any(tid.xy >= uint2(FROXEL_X, FROXEL_Y))) return;
    Texture3D<float4>   src = ResourceDescriptorHeap[gV2Vol2.x];   // 履歴（次）= 混ぜ終わった散乱
    RWTexture3D<float4> dst = ResourceDescriptorHeap[gV2Vol.x];

    const float2 uv  = (float2(tid.xy) + 0.5) / float2(FROXEL_X, FROXEL_Y);
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const float3 ray = float3(ndc.x * gProjParams.x, ndc.y * gProjParams.y, 1.0);
    const float  rayLen = length(ray);
    const uint   Z = gV2Dims.x;

    float3 accumScatter = 0.0;
    float  accumTrans   = 1.0;
    float  prevZ        = 0.0;
    [loop]
    for (uint z = 0; z < Z; ++z)
    {
        const float nextZ = FroxelWToViewZ(float(z + 1) / float(Z));
        const float dz    = max(nextZ - prevZ, 0.0) * rayLen;
        prevZ = nextZ;
        const float4 s      = src.Load(int4(tid.xy, z, 0));
        const float  sigmaT = max(s.a, 1.0e-6);
        const float  T      = exp(-sigmaT * dz);
        const float3 integ  = (s.rgb - s.rgb * T) / sigmaT;
        accumScatter += integ * accumTrans;
        accumTrans   *= T;
        dst[uint3(tid.xy, z)] = float4(FogSanitize(accumScatter), saturate(accumTrans));
    }
}

#else   // ---- V1（従来）----
#include "FogCommon.hlsli"

Texture3D<float4>   g_scatter    : register(t1);
RWTexture3D<float4> g_integrated : register(u0);

[numthreads(8, 8, 1)]
void CSIntegrate(uint3 tid : SV_DispatchThreadID)
{
    if (any(tid.xy >= uint2(FROXEL_X, FROXEL_Y))) return;

    // 視線レイの「view 空間 Z 1 単位あたりの実距離」。画面端ほど 1 より大きい。
    // これを掛けないと画面周辺のフォグが薄くなる。
    float2 uv  = (float2(tid.xy) + 0.5) / float2(FROXEL_X, FROXEL_Y);
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float3 ray = float3(ndc.x * gProjParams.x, ndc.y * gProjParams.y, 1.0);
    float  rayLen = length(ray);

    float3 accumScatter = 0.0;
    float  accumTrans   = 1.0;
    float  prevZ        = 0.0;

    [loop]
    for (uint z = 0; z < FROXEL_Z; ++z)
    {
        float nextZ = FroxelWToViewZ(float(z + 1) / float(FROXEL_Z));
        float dz    = max(nextZ - prevZ, 0.0) * rayLen;   // このスライスの実際の光路長
        prevZ = nextZ;

        float4 s      = g_scatter[uint3(tid.xy, z)];
        float  sigmaT = max(s.a, 1.0e-6);

        // ★Hillaire (Frostbite SIGGRAPH 2015 スライド 28) のエネルギー保存解析積分。
        //   scattering は froxel あたり 1 サンプルでよいが、transmittance はスライスの
        //   奥行き方向に積分しないとエネルギーが保存しない（スライスが厚いほど誤差が出る）。
        //     T       = exp(-σ_t d)
        //     ∫S·T dx = (S - S·T) / σ_t
        float  T     = exp(-sigmaT * dz);
        float3 integ = (s.rgb - s.rgb * T) / sigmaT;

        accumScatter += integ * accumTrans;
        accumTrans   *= T;

        g_integrated[uint3(tid.xy, z)] = float4(FogSanitize(accumScatter), saturate(accumTrans));
    }
}

#endif // UNO_FOG_V2
