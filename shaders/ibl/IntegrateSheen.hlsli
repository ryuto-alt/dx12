// IntegrateSheen.hlsli - シーン（Charlie）の方向アルベドの数値積分（IntegrateBRDF.hlsl の V1 の LUT と、IntegrateBRDFV2.hlsl の LUT v2 が共有。
//   W2-C9 で IntegrateBRDF.hlsl から移した。式は 1 文字も変えていない＝V1 の DXIL は不変）。
// 前提: IBLCommon.hlsli（Hammersley / PI_IBL）と forward/BrdfExt.hlsli（UnoBxD_Charlie / UnoBxV_Charlie）を先に include していること。
#ifndef IBL_INTEGRATE_SHEEN_HLSLI
#define IBL_INTEGRATE_SHEEN_HLSLI

// シーンの方向アルベド: ∫ D_charlie · V_charlie · (N·L) dω_L。L は一様半球サンプル（pdf = 1/2π）。
// Charlie は粗さが小さいほどグレージングの尖った葉になるので、サンプル数を多めに取る（LUT は起動時に 1 回だけ）。
float IntegrateSheenValue(float NdotV, float sheenRoughness)
{
    const float3 V = float3(sqrt(1.0 - NdotV * NdotV), 0.0, NdotV);
    const uint NUM = 4096u;
    float sum = 0.0;
    for (uint i = 0u; i < NUM; ++i)
    {
        const float2 xi = Hammersley(i, NUM);
        const float cosT = xi.x;                       // 一様半球: cosθ は [0,1) 一様
        const float sinT = sqrt(max(0.0, 1.0 - cosT * cosT));
        const float phi  = 2.0 * PI_IBL * xi.y;
        const float3 L = float3(sinT * cos(phi), sinT * sin(phi), cosT);
        const float NoL = L.z;
        if (NoL <= 0.0) continue;
        const float3 H = normalize(V + L);
        const float D  = UnoBxD_Charlie(sheenRoughness, saturate(H.z));
        const float Vs = UnoBxV_Charlie(NoL, NdotV, sheenRoughness);
        sum += D * Vs * NoL;
    }
    return saturate(sum * (2.0 * PI_IBL) / float(NUM));
}

#endif // IBL_INTEGRATE_SHEEN_HLSLI
