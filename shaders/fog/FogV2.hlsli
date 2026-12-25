// FogV2.hlsli - W2-C7 LS-05a: froxel フォグ V2（version=2）の共通部。UNO_FOG_V2=1 の .cso だけが include する。
//   V1 の .cso はこのファイルを読まない（V1 の DXIL は 1 命令も変わらない）。
//
// リソースは全部バインドレス（ResourceDescriptorHeap。ルートシグネチャは CBV b0 / b1 + 静的サンプラだけ）。
// 位相関数は src/renderer/VolumetricFogMath.h と同じ式（HG + Draine の混合。球面の積分は 1）。
//
// ★FogCommon.hlsli を先に include すること（b0 の FogParams / HenyeyGreenstein / FogSanitize を使う）。

#ifndef FOG_V2_HLSLI
#define FOG_V2_HLSLI

#define FOG_V2_NONE 0xFFFFFFFFu

#define FOGV2_FLAG_STBN      1u    // STBN のジッタ（z）+ R2 列（xy）
#define FOGV2_FLAG_VARCLIP   2u    // 分散クリップ（時間フィルタ）
#define FOGV2_FLAG_CLOUD     4u    // 雲の影
#define FOGV2_FLAG_ATMOS     8u    // 大気の透過率で太陽を色づける
#define FOGV2_FLAG_DDGI      16u   // ambientMode=2 で DDGI を読める
#define FOGV2_FLAG_STATICCSM 32u   // 静的 CSM 層（C5）を読める
#define FOGV2_FLAG_SKYSH     64u   // 空の SH L1 を読める
#define FOGV2_FLAG_SPATIAL   128u  // 隣の froxel とならす（spatialFilter）

cbuffer FogV2Params : register(b1)
{
    uint4  gV2IdxA;      // x=動的 CSM（Texture2DArray）y=静的 CSM 層 z=クラスタ（t0..t2 の 3 本連番）w=スポット影 / ポイント影（2 本連番）
    uint4  gV2IdxB;      // x=雲の影マップ y=STBN（Texture2DArray<float>）z=空の SH（ByteAddressBuffer）w=大気の SRV ブロック先頭
    uint4  gV2IdxC;      // x=DDGI irradiance y=DDGI distance z=DDGI probe data w=未使用
    uint4  gV2Vol;       // x=X の UAV（散乱の出力 / 積分の出力）y=X の SRV z=履歴（前）の SRV w=履歴（次）の UAV
    uint4  gV2Vol2;      // x=履歴（次）の SRV y=SH 射影用の立方体 SRV z=SH の UAV w=未使用
    uint4  gV2Dims;      // x=スライス数 y=フレーム（ジッタ）z=フラグ w=ambientMode
    float4 gV2PhaseA;    // x=gHG y=gD z=alpha w=w（Draine の重み）
    float4 gV2Cloud;     // x=雲底[km] y=雲の厚さ[km] z=雲の影の強さ w=未使用
    float4 gV2Temporal;  // x=現フレームの比率 y=γ z=履歴を捨てる(1/0) w=未使用
    float4 gV2Ddgi[10];  // origin0 / spacing0(w=法線バイアス) / counts(w=カスケード数) / c1 / scroll0 / scroll1 / c2 / c3 / scroll2 / scroll3
    float4 gV2DdgiBias;  // x=viewBias y=normalBias z=空の SH に掛ける iblIntensity w=単位倍率
    float4x4 gV2StaticVP[3];   // 静的層のカスケードごとの world→clip（転置済み）
    float4 gV2StaticWrap[3];   // xy=窓の UV のずれ z=有効(1/0)
    float4 gV2Sh;        // x=SH 射影の立方体の mip y=立方体の面ごとのテクセル数 zw=未使用
};

SamplerState           g_linClamp      : register(s1);
SamplerComparisonState g_fogShadowSamp : register(s0);

// ---------------------------------------------------------------------------
// froxel の z をスライス数で正規化する版（FogCommon.hlsli の FroxelToViewPos は FROXEL_Z=64 固定）
// ---------------------------------------------------------------------------
float3 FogV2FroxelToViewPos(float3 coord)
{
    float2 uv  = coord.xy / float2(FROXEL_X, FROXEL_Y);
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float  vz  = FroxelWToViewZ(coord.z / float(gV2Dims.x));
    return float3(ndc.x * gProjParams.x * vz, ndc.y * gProjParams.y * vz, vz);
}

// ---------------------------------------------------------------------------
// 位相関数（HG + Draine）
// ---------------------------------------------------------------------------
// ★V1 の HenyeyGreenstein（FogCommon.hlsli）は分母を 1e-4 で押さえているので、g≈0.99 の前方ローブのピーク（最小 (1-g)²）を切る。
//   V2 は (1-g)² + 2g(1-c) の形（c≈1 の桁落ちを避ける）で、押さえは 1e-9。VolumetricFogMath.h と同じ式。
float FogV2Hg(float c, float g)
{
    float g2 = g * g;
    float omg = 1.0 - g;
    float d = max(omg * omg + 2.0 * g * (1.0 - c), 1e-9);
    return (1.0 - g2) / (4.0 * FOG_PI * d * sqrt(d));
}
float FogV2Draine(float c, float g, float a)
{
    float g2   = g * g;
    float omg  = 1.0 - g;
    float d    = max(omg * omg + 2.0 * g * (1.0 - c), 1e-9);
    float norm = (1.0 - g2) / (4.0 * FOG_PI * (1.0 + a * (1.0 + 2.0 * g2) / 3.0));
    return norm * (1.0 + a * c * c) / (d * sqrt(d));
}
float FogV2Phase(float c)
{
    return lerp(FogV2Hg(c, gV2PhaseA.x), FogV2Draine(c, gV2PhaseA.y, gV2PhaseA.z), gV2PhaseA.w);
}

// ---------------------------------------------------------------------------
// 太陽の影: min(静的層, 動的 CSM)。どちらも比較サンプラのバイリニア = 2x2 の PCF
// ---------------------------------------------------------------------------
float FogV2SampleDynamicCsm(float3 worldPos, float viewDepth)
{
    if (gCascadeSplits.x > 1.0e8) return 1.0;
    Texture2DArray<float> csm = ResourceDescriptorHeap[gV2IdxA.x];
    int c = 3;
    [unroll] for (int i = 0; i < 4; ++i) { if (viewDepth <= gCascadeSplits[i]) { c = i; break; } }
    float4 lc = mul(float4(worldPos, 1.0), gCascadeViewProj[c]);
    if (lc.w <= 0.0) return 1.0;
    float3 proj = lc.xyz / lc.w;
    float2 uv   = proj.xy * 0.5 + 0.5;
    uv.y = 1.0 - uv.y;
    if (any(uv < 0.0) || any(uv > 1.0)) return 1.0;
    return csm.SampleCmpLevelZero(g_fogShadowSamp, float3(uv, (float)c), proj.z - gShadowParams.y);
}

float FogV2SampleStaticCsm(float3 worldPos, float viewDepth)
{
    if ((gV2Dims.z & FOGV2_FLAG_STATICCSM) == 0u || gV2IdxA.y == FOG_V2_NONE) return 1.0;
    // 動的 CSM と同じ段の選び方（静的層は 3 段。第 4 段の遠方は静的層なし）。窓の外 / 無効な段は 1。
    int c = 3;
    [unroll] for (int i = 0; i < 4; ++i) { if (viewDepth <= gCascadeSplits[i]) { c = i; break; } }
    if (c > 2) return 1.0;
    float4 wrap = gV2StaticWrap[c];
    if (wrap.z < 0.5) return 1.0;
    float4 lc = mul(float4(worldPos, 1.0), gV2StaticVP[c]);
    float3 proj = lc.xyz / max(lc.w, 1e-6);
    float2 uv = float2(proj.x * 0.5 + 0.5, 0.5 - proj.y * 0.5);   // 窓の相対 UV（画素行 = ライト空間 y）
    if (any(uv < 0.0) || any(uv > 1.0) || proj.z < 0.0 || proj.z > 1.0) return 1.0;
    Texture2DArray<float> stat = ResourceDescriptorHeap[gV2IdxA.y];
    float2 tuv = frac(uv + wrap.xy);
    return stat.SampleCmpLevelZero(g_fogShadowSamp, float3(tuv, (float)c), proj.z - gShadowParams.y);
}

float FogV2SunShadow(float3 worldPos, float viewDepth)
{
    return min(FogV2SampleDynamicCsm(worldPos, viewDepth), FogV2SampleStaticCsm(worldPos, viewDepth));
}

// ---------------------------------------------------------------------------
// 雲の影（CloudMarch.hlsl の ShadowMapCS / PSShadowApply と同じ配置。太陽に垂直な正射のマップ）
//   大気のパラメータ（gCamPos / gCamAlt / gLightDir）は AT_BINDLESS の AtLoadParams が読む。
// ---------------------------------------------------------------------------
#define AT_BINDLESS
#define gAtSrvBase gV2IdxB.w
#define AT_SAMPLER g_linClamp
#define gSunDir gAtSunDirStatic   // FogParams の gSunDir（光が進む向き）と名前が衝突するので大気側だけ改名する
#include "../atmosphere/AtmosphereCommon.hlsli"
#undef gSunDir

void FogV2ShadowBasis(float3 L, out float3 right, out float3 up)
{
    float3 a = (abs(L.y) < 0.99) ? float3(0, 1, 0) : float3(1, 0, 0);
    right = normalize(cross(a, L));
    up = cross(L, right);
}

float FogV2CloudShadow(float3 wp)
{
    if ((gV2Dims.z & FOGV2_FLAG_CLOUD) == 0u || gV2IdxB.x == FOG_V2_NONE) return 1.0;
    float3 L = normalize(gLightDir);
    if (L.y <= 0.02 || gV2Cloud.z <= 0.0) return 1.0;
    float3 right, up;
    FogV2ShadowBasis(L, right, up);
    const float3 A = float3(gCamPos.x, gCamPos.y - gCamAlt * 1000.0, gCamPos.z);
    const float halfM = 6000.0;                                  // CloudRenderer::kShadowHalfKm
    const float res = 512.0;                                     // CloudRenderer::kShadowRes
    const float texelM = 2.0 * halfM / res;
    const float cu = floor(dot(A, right) / texelM) * texelM;
    const float cv = floor(dot(A, up) / texelM) * texelM;
    float2 uv = float2((dot(wp, right) - cu) / (2.0 * halfM) + 0.5, (dot(wp, up) - cv) / (2.0 * halfM) + 0.5);
    float2 e2 = min(uv, 1.0 - uv);
    float edge = saturate(min(e2.x, e2.y) / 0.08);
    float hP = gCamAlt + (wp.y - gCamPos.y) * 0.001;             // 受け手の標高[km]
    float fade = 1.0 - smoothstep(gV2Cloud.x, gV2Cloud.x + 0.6 * gV2Cloud.y, hP);
    float s = gV2Cloud.z * edge * fade;
    if (s <= 0.0) return 1.0;
    Texture2D<float> sm = ResourceDescriptorHeap[gV2IdxB.x];
    float T = sm.SampleLevel(g_linClamp, uv, 0);
    return lerp(1.0, T, s);
}

// 大気の透過率で太陽を色づける: 点 P の太陽方向の透過率 / カメラ位置の透過率（太陽の色は既にカメラ高度の透過率を含む）
float3 FogV2SunTint(float3 wp, float3 L)
{
    if ((gV2Dims.z & FOGV2_FLAG_ATMOS) == 0u) return float3(1, 1, 1);
    float rC = gBottomR + gCamAlt;
    float3 tCam = AtTransmittanceToLight(float3(0, rC, 0), L);
    if (max(tCam.x, max(tCam.y, tCam.z)) < 1.0e-5) return float3(1, 1, 1);
    float3 pAt = float3(0, rC + (wp.y - gCamPos.y) * 0.001, 0);
    float3 tP = AtTransmittanceToLight(pAt, L);
    return saturate(tP / max(tCam, float3(1.0e-5, 1.0e-5, 1.0e-5)));
}

// ---------------------------------------------------------------------------
// 環境散乱
// ---------------------------------------------------------------------------
// 空の SH L1（ByteAddressBuffer 48B: c00 / c1-1 / c10 / c11 の RGB）の等方成分 = 平均放射輝度 = c00 / (4π Y00)
float3 FogV2SkyAmbient()
{
    if ((gV2Dims.z & FOGV2_FLAG_SKYSH) == 0u || gV2IdxB.z == FOG_V2_NONE) return gAmbient * FOG_ISOTROPIC_PHASE;
    ByteAddressBuffer sh = ResourceDescriptorHeap[gV2IdxB.z];
    float3 c00 = asfloat(sh.Load3(0));
    return max(c00 * 0.28209479, 0.0) * gV2DdgiBias.z;   // DDGI 側は iblIntensity 焼き込み済みなので空の SH にも掛けて単位を揃える（ForwardShade と同じ）
}

float4 FogV2LoadProbeData(uint2 t)
{
    Texture2D<float4> pd = ResourceDescriptorHeap[gV2IdxC.z];
    return pd.Load(int3(int2(t), 0));
}
#define DDGI_PROBEDATA_LOAD(t) FogV2LoadProbeData(t)
#include "../ddgi/DdgiCommon.hlsli"

// DDGI の froxel 位置での 6 方向（±X ±Y ±Z）の平均 irradiance。conf = 格子の外へ向かうフェード（0 = DDGI なし）。
float3 FogV2DdgiMean(float3 wp, float3 camDir, out float conf)
{
    conf = 0.0;
    if ((gV2Dims.z & FOGV2_FLAG_DDGI) == 0u) return float3(0, 0, 0);
    Texture2D<float4> atlas = ResourceDescriptorHeap[gV2IdxC.x];
    Texture2D<float2> distAtlas = ResourceDescriptorHeap[gV2IdxC.y];

    const uint3 counts = uint3(gV2Ddgi[2].xyz);
    const uint  nCasc  = clamp(uint(gV2Ddgi[2].w), 1u, 4u);
    const uint3 atlasCounts = uint3(counts.x, counts.y, counts.z * nCasc);
    const uint  perCasc = counts.x * counts.y * counts.z;
    DdgiVol vols[4];
    vols[0] = DdgiMakeVol(gV2Ddgi[0].xyz, gV2Ddgi[1].xyz, counts, int3(gV2Ddgi[4].xyz), 0u);
    vols[1] = DdgiMakeVol(gV2Ddgi[3].xyz, gV2Ddgi[3].www, counts, int3(gV2Ddgi[5].xyz), perCasc);
    vols[2] = DdgiMakeVol(gV2Ddgi[6].xyz, gV2Ddgi[6].www, counts, int3(gV2Ddgi[8].xyz), perCasc * 2u);
    vols[3] = DdgiMakeVol(gV2Ddgi[7].xyz, gV2Ddgi[7].www, counts, int3(gV2Ddgi[9].xyz), perCasc * 3u);

    static const float3 kDirs[6] = { float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1) };
    float3 sum = 0.0;
    float  rem = 1.0;
    float  tot = 0.0;
    [loop]
    for (uint c = 0; c < nCasc; ++c)
    {
        if (rem <= 0.0) break;
        const bool  last  = (c + 1u >= nCasc);
        const float ratio = (c == 0u) ? 1.0 : vols[c].spacing.x / max(vols[0].spacing.x, 1e-4);
        // 等方な量なので法線は使わない。バイアスは視線方向だけ（N = 視線の逆向き）
        const DdgiTaps t = DdgiComputeTaps(distAtlas, g_linClamp, wp, -camDir, camDir, vols[c], atlasCounts,
                                           gV2DdgiBias.x * ratio, gV2DdgiBias.y * ratio, last ? 0.0 : DDGI_CASCADE_BLEND_CELLS);
        const float a = rem * t.conf * t.cover;
        rem -= a;
        if (a <= 0.0) continue;
        float3 m = 0.0;
        [unroll] for (uint k = 0; k < 6; ++k) m += DdgiFetchTaps(atlas, g_linClamp, t, atlasCounts, kDirs[k]).rgb;
        sum += m * (1.0 / 6.0) * a;
        tot += a;
    }
    if (tot <= 0.0) return float3(0, 0, 0);
    conf = saturate(tot);
    return (sum / tot) * gV2DdgiBias.w;
}

float3 FogV2Ambient(float3 wp, float3 camDir)
{
    const uint mode = gV2Dims.w;
    if (mode == 0u) return gAmbient * FOG_ISOTROPIC_PHASE;
    float3 sky = FogV2SkyAmbient();
    if (mode == 1u) return sky;
    float conf;
    float3 d = FogV2DdgiMean(wp, camDir, conf);
    return lerp(sky, d, conf);   // 格子の縁で空の SH と線形に混ぜる（DDGI は空の可視率を含むので掛け合わせない）
}

#endif // FOG_V2_HLSLI
