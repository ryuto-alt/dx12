// ShadowPcss.hlsli — PCSS（Percentage-Closer Soft Shadows）。
//
// 「ブロッカー探索 → 半影(ペナンブラ)幅の推定 → 可変幅 PCF」の 3 段。
// 接地部は鋭く、遮蔽物から離れるほど柔らかくなる（contact hardening）。
//
// ★カスケード境界で半影の太さが不連続にならない理由（設計の要）
//   CSM は正射なので、カスケード c のシャドウマップは
//     UV 1.0 = worldSize[c] メートル、深度 1.0 = worldSize[c] メートル
//   という同じスケールになっている（Application::ComputeCascades が
//   ortho 幅 = 2*radius、深度レンジ = 2*radius で作っているため）。
//   よって
//     penumbraWorld = (zR - zB) * worldSize * tanTheta
//     penumbraUV    = penumbraWorld / worldSize = (zR - zB) * tanTheta
//   と worldSize が約分され、**カスケードごとの補正が要らない**。
//   世界座標で見た半影の太さはカスケードをまたいでも連続する。
//   （NVIDIA の元論文の式は透視ライト前提なので、そのまま使うと平行光で破綻する）
//
// ★サンプリング
//   Vogel ディスク（黄金角スパイラル）+ Interleaved Gradient Noise による回転。
//   Vogel は「回転しても自分自身に写らない」性質があるので、ピクセルごとの回転で
//   バンディングがノイズへ変わる（Sterna 2018 / Godot / Unity HDRP と同じ流儀）。
//   TAA が有効なときだけ、フレーム連番 × 黄金比で位相をさらに回して時間方向に散らす。
//   TAA が無効なときにこれをやるとチラつくだけなので、C++ 側が位相 0 を送る。
//
// ★ブロッカー探索は SampleCmp が使えない（生の深度が要る）ので Load で直接読む。
//   探索半径を大きくしすぎると「一番効く遮蔽物を飛ばして影に穴が開く」ので、
//   既定は半影の上限テクセル数と同じにしてある。

#ifndef SHADOW_PCSS_HLSLI
#define SHADOW_PCSS_HLSLI

#define PCSS_BLOCKER_SAMPLES 16
#define PCSS_FILTER_SAMPLES  16

// 黄金角スパイラル（Vogel disk）。i/n を半径に、黄金角 2.399963 rad を角度に使う。
float2 PcssVogelDisk(int i, int n, float phi)
{
    float r     = sqrt((i + 0.5) / (float)n);
    float theta = i * 2.39996323 + phi;
    float s, c;
    sincos(theta, s, c);
    return float2(r * c, r * s);
}

// Interleaved Gradient Noise（Jorge Jimenez）。ピクセル座標だけで決まる空間ディザ。
float PcssIgn(float2 px)
{
    const float3 magic = float3(0.06711056, 0.00583715, 52.9829189);
    return frac(magic.z * frac(dot(px, magic.xy)));
}

// uv      : シャドウマップ UV（既にカスケードへ射影済み）
// zRecv   : 受光点の深度（バイアス適用済み）
// svPos   : SV_Position.xy（ディザ用）
// 戻り値  : 0=完全に影 / 1=完全に照らされている
float SampleShadowPcss(Texture2DArray shadowMap, int cascade,
                       float2 uv, float zRecv, float2 svPos)
{
    const float texel    = shadowParams.x;          // 1/shadowMapSize
    const float mapSize  = 1.0 / max(texel, 1e-8);
    const float tanTheta = pcssParams.x;
    const float maxPenUV = pcssParams.y * texel;
    const float searchUV = pcssParams.w * texel;

    // 空間ディザ（IGN）+ 時間ディザ（フレーム連番 × 黄金比。TAA 無効時は 0）
    const float phi = (PcssIgn(svPos) + pcssParams.z) * 6.28318531;

    // ---- 1) ブロッカー探索 ----
    float blockerSum   = 0.0;
    float blockerCount = 0.0;
    [unroll]
    for (int i = 0; i < PCSS_BLOCKER_SAMPLES; ++i)
    {
        float2 suv = uv + PcssVogelDisk(i, PCSS_BLOCKER_SAMPLES, phi) * searchUV;
        int2   px  = (int2)(saturate(suv) * mapSize);
        float  d   = shadowMap.Load(int4(px, cascade, 0)).r;
        if (d < zRecv)
        {
            blockerSum   += d;
            blockerCount += 1.0;
        }
    }
    // 遮蔽物なし = 完全に照らされている（ここで抜けるのが PCSS が実用速度で動く理由）
    if (blockerCount < 0.5) return 1.0;

    const float zBlocker = blockerSum / blockerCount;

    // ---- 2) 半影幅の推定 ----
    // 下限を 0.75 テクセルにしてあるのは、接地部で半影が 0 になると
    // 1 タップ PCF＝ハードシャドウのジャギーが出るため。
    const float penUV = clamp((zRecv - zBlocker) * tanTheta, texel * 0.75, maxPenUV);

    // ---- 3) 可変幅 PCF ----
    // 探索と同じ位相だとサンプル点が重なるので 1 rad ずらす。
    float s = 0.0;
    [unroll]
    for (int j = 0; j < PCSS_FILTER_SAMPLES; ++j)
    {
        float2 o = PcssVogelDisk(j, PCSS_FILTER_SAMPLES, phi + 1.0) * penUV;
        s += shadowMap.SampleCmpLevelZero(g_shadowSampler,
                 float3(uv + o, (float)cascade), zRecv);
    }
    return s / (float)PCSS_FILTER_SAMPLES;
}

// 従来の 3x3 PCF（PCSS 無効時。**旧実装と 1 命令も変えていない**）。
float SampleShadowPcf3x3(Texture2DArray shadowMap, int cascade, float2 uv, float zRecv)
{
    float texel = shadowParams.x;
    float s = 0.0f;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    [unroll]
    for (int x = -1; x <= 1; ++x)
        s += shadowMap.SampleCmpLevelZero(g_shadowSampler,
                 float3(uv + float2(x, y) * texel, (float)cascade), zRecv);
    return s / 9.0f;
}

// worldPos がカスケード cascade の箱（光から見た xy と奥行き）の中に入っているか。
// 画面分割の副ビューは主ビューの視錐台に合わせたカスケードを借りるので、view 深度で選んだカスケードの
// 外に出ることがある。そのときは含む次のカスケードへ回す（ForwardShade.hlsli の CalcShadow）。
bool ShadowCascadeContains(int cascade, float3 worldPos)
{
    float4 lc   = mul(float4(worldPos, 1.0f), cascadeViewProj[cascade]);
    float3 proj = lc.xyz / lc.w;
    return abs(proj.x) <= 1.0f && abs(proj.y) <= 1.0f && proj.z <= 1.0f;
}

// カスケード 1 枚ぶんの影サンプリング（PCSS / 3x3 PCF の切り替え込み）。
// ★pcssParams.x <= 0 のとき、絵は従来と完全に同じになる。
// bias は「受光面のシャドウアクネ/ピーターパン調整」。従来 Forward/Skinned/Terrain は
// shadowParams.y を引き、ForwardGrid だけ 0 だったので、その差をそのまま引数にしてある。
float SampleShadowCascadeCommon(Texture2DArray shadowMap, int cascade,
                                float3 worldPos, float2 svPos, float bias)
{
    float4 lc   = mul(float4(worldPos, 1.0f), cascadeViewProj[cascade]);
    float3 proj = lc.xyz / lc.w;
    float2 uv   = proj.xy * 0.5f + 0.5f;
    uv.y = 1.0f - uv.y;
    if (uv.x < 0 || uv.x > 1 || uv.y < 0 || uv.y > 1) return 1.0f;
    // 光の向きの奥行きでカスケードの箱の外（遠い側）なら影なし。ここを見ないと、箱の外の点が
    //   クリア値 1.0 より奥と判定されて真っ黒になる（画面分割の副ビューで地面に黒いムラが出ていた）
    if (proj.z > 1.0f) return 1.0f;

    float current = proj.z - bias;

    [branch]
    if (pcssParams.x > 0.0)
        return SampleShadowPcss(shadowMap, cascade, uv, current, svPos);
    return SampleShadowPcf3x3(shadowMap, cascade, uv, current);
}

// ===== UNO_SHADING_V2（W1-C6 LS-02a）: Epic の動的 CSM 用の Gather 版 PCSS ==========================================
//   V1 の .cso には 1 命令も入らない（UNO_SHADING_V2 を定義した .cso だけ）。使うのは ForwardShade.hlsli の SampleCascadeV2 だけ。
//   動的 CSM は 2048 の D16（SRV は R16_UNORM）。ブロッカー探索は GatherRed（1 回で 4 テクセル）、フィルタは GatherCmpRed（1 回で 4 つの比較）。
//   rawSamp = 比較ではない sampler（g_brdfSampler: LINEAR CLAMP。Gather はフィルタを使わない）。taps = フィルタのタップ数（8..32）。
#ifdef UNO_SHADING_V2
#define PCSS_GATHER_BLOCKER_TAPS 8
float SampleShadowPcssGather(Texture2DArray shadowMap, SamplerState rawSamp, int cascade,
                             float2 uv, float zRecv, float2 svPos, uint taps)
{
    const float texel    = shadowParams.x;
    const float tanTheta = pcssParams.x;
    const float maxPenUV = pcssParams.y * texel;
    const float searchUV = pcssParams.w * texel;
    const float phi = (PcssIgn(svPos) + pcssParams.z) * 6.28318531;

    // 1) ブロッカー探索（8 回 x 4 テクセル）
    float blockerSum = 0.0, blockerCount = 0.0;
    [unroll]
    for (int i = 0; i < PCSS_GATHER_BLOCKER_TAPS; ++i)
    {
        const float2 suv = uv + PcssVogelDisk(i, PCSS_GATHER_BLOCKER_TAPS, phi) * searchUV;
        const float4 d = shadowMap.GatherRed(rawSamp, float3(saturate(suv), (float)cascade));
        [unroll]
        for (int k = 0; k < 4; ++k)
        {
            if (d[k] < zRecv) { blockerSum += d[k]; blockerCount += 1.0; }
        }
    }
    if (blockerCount < 0.5) return 1.0;
    const float zBlocker = blockerSum / blockerCount;

    // 2) 半影幅（下限 0.75 テクセル）
    const float penUV = clamp((zRecv - zBlocker) * tanTheta, texel * 0.75, maxPenUV);

    // 3) 可変幅フィルタ（GatherCmpRed: 1 回で 2x2 の比較結果 4 つ）
    const uint n = clamp(taps, 8u, 32u);
    float s = 0.0;
    [loop]
    for (uint j = 0; j < n; ++j)
    {
        const float2 o = PcssVogelDisk((int)j, (int)n, phi + 1.0) * penUV;
        const float4 c = shadowMap.GatherCmpRed(g_shadowSampler, float3(uv + o, (float)cascade), zRecv);
        s += dot(c, float4(0.25, 0.25, 0.25, 0.25));
    }
    return s / (float)n;
}

// SampleShadowCascadeCommon の V2 版。gather = true かつ PCSS が有効（pcssParams.x > 0）のときだけ Gather の PCSS を使う。
float SampleShadowCascadeCommonV2(Texture2DArray shadowMap, SamplerState rawSamp, int cascade,
                                  float3 worldPos, float2 svPos, float bias, bool gather, uint taps)
{
    float4 lc   = mul(float4(worldPos, 1.0f), cascadeViewProj[cascade]);
    float3 proj = lc.xyz / lc.w;
    float2 uv   = proj.xy * 0.5f + 0.5f;
    uv.y = 1.0f - uv.y;
    if (uv.x < 0 || uv.x > 1 || uv.y < 0 || uv.y > 1) return 1.0f;
    if (proj.z > 1.0f) return 1.0f;
    const float current = proj.z - bias;
    [branch]
    if (pcssParams.x > 0.0)
    {
        [branch]
        if (gather) return SampleShadowPcssGather(shadowMap, rawSamp, cascade, uv, current, svPos, taps);
        return SampleShadowPcss(shadowMap, cascade, uv, current, svPos);
    }
    return SampleShadowPcf3x3(shadowMap, cascade, uv, current);
}

// ===== W2-C6 LS-02b: High（RT なし）の太陽影 = 動的 CSM（2048 D16）+ 静的層（4096 D16。C5 のトロイダルなキャッシュ）の両方を引き、可視率は min =====
//   静的層は slot11 の t49（R16_UNORM の Texture2DArray × 3 カスケード）。カスケードごとの行列 / 窓のラップ / 有効マスクは
//   _clusterReserved[12..23]（C++ の PfSlot::CsmStaticMat / CsmStaticWrap0 / Wrap1 / Info と同じ並び）。mask == 0 のフレームは 1 命令も読まない。
//   窓 UV（0..1）に frac(uv + wrap) をかけるとテクスチャ UV。2x2 の足跡が継ぎ目（UV 0 / 1）にかかる画素だけ Load で自前にラップする。
Texture2DArray<float> g_csmStatic : register(t49);

struct CsmStaticFrame
{
    float4 cx, cy, cz;   // 行列の列（x_ndc = dot(float4(p,1), cx)）
    float2 wrap;
    float  res;
};
CsmStaticFrame CsmStaticLoad(int c)
{
    CsmStaticFrame f;
    f.cx = _clusterReserved[12 + 3 * c];
    f.cy = _clusterReserved[13 + 3 * c];
    f.cz = _clusterReserved[14 + 3 * c];
    f.wrap = (c == 0) ? _clusterReserved[21].xy : ((c == 1) ? _clusterReserved[21].zw : _clusterReserved[22].xy);
    f.res = _clusterReserved[22].w;
    return f;
}
// ワールド位置 → (窓 UV.xy, 深度 0..1)。動的の SampleShadowCascadeCommon と同じ向き（uv.y = 1 - (ndc.y*0.5+0.5)）。
float3 CsmStaticProject(CsmStaticFrame f, float3 p)
{
    const float4 q = float4(p, 1.0);
    return float3(dot(q, f.cx) * 0.5 + 0.5, 0.5 - dot(q, f.cy) * 0.5, dot(q, f.cz));
}
// ワールド位置の画素微分 → (窓 UV.xy, 深度) の画素微分（行列の線形部分）。
float3 CsmStaticDeriv(CsmStaticFrame f, float3 dp)
{
    return float3(0.5 * dot(dp, f.cx.xyz), -0.5 * dot(dp, f.cy.xyz), dot(dp, f.cz.xyz));
}
// 2x2 の足跡の 4 つの深度（Gather と同じ足跡。継ぎ目にかかるときは Load でラップ）。
float4 CsmStaticDepth4(CsmStaticFrame f, int c, float2 uvWin, SamplerState rawSamp)
{
    const float2 uv = frac(uvWin + f.wrap);
    const float2 t0 = floor(uv * f.res - 0.5);
    [branch] if (all(t0 >= 0.0) && all(t0 + 1.0 < f.res))
        return g_csmStatic.GatherRed(rawSamp, float3(uv, (float)c));
    const int ri = (int)f.res;
    const int2 i0 = (int2)t0;
    const int2 a = ((i0 % ri) + ri) % ri;
    const int2 b = ((i0 + int2(1, 1)) % ri + ri) % ri;
    return float4(g_csmStatic.Load(int4(a.x, a.y, c, 0)), g_csmStatic.Load(int4(b.x, a.y, c, 0)),
                  g_csmStatic.Load(int4(b.x, b.y, c, 0)), g_csmStatic.Load(int4(a.x, b.y, c, 0)));
}
// 2x2 の比較結果の平均（g_shadowSampler は LESS_EQUAL: ref <= 保存深度 で 1）。
float CsmStaticCmp(CsmStaticFrame f, int c, float2 uvWin, float zRef, SamplerState rawSamp)
{
    const float2 uv = frac(uvWin + f.wrap);
    const float2 t0 = floor(uv * f.res - 0.5);
    [branch] if (all(t0 >= 0.0) && all(t0 + 1.0 < f.res))
        return dot(g_csmStatic.GatherCmpRed(g_shadowSampler, float3(uv, (float)c), zRef), float4(0.25, 0.25, 0.25, 0.25));
    const float4 d = CsmStaticDepth4(f, c, uvWin, rawSamp);
    return dot((float4)(zRef <= d), float4(0.25, 0.25, 0.25, 0.25));
}
// 受光面の深度の UV 勾配（Isidoro 2006）。dDx / dDy = (du, dv, dz) の画素微分。renderer/EpicCsm.h の ReceiverPlaneGradient と同じ式。
float2 ReceiverPlaneGradient(float3 dDx, float3 dDy)
{
    const float det = dDx.x * dDy.y - dDx.y * dDy.x;
    if (abs(det) < 1.0e-16) return float2(0.0, 0.0);
    return float2(dDx.z * dDy.y - dDx.y * dDy.z, dDx.x * dDy.z - dDx.z * dDy.x) / det;
}

// 静的層だけの 3x3 PCF（PCSS 無効 / Gather 無効のとき）。
float SampleStaticPcf3x3(CsmStaticFrame f, int c, float3 sp, float2 grad, bool planeOn, SamplerState rawSamp)
{
    const float inv = 1.0 / f.res;
    const float maxB = 3.0 * inv * 8.0;
    float s = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y)
    [unroll] for (int x = -1; x <= 1; ++x)
    {
        const float2 o = float2(x, y) * inv;
        const float zb = planeOn ? clamp(dot(grad, o), -maxB, maxB) : 0.0;
        s += CsmStaticCmp(f, c, sp.xy + o, sp.z + zb, rawSamp);
    }
    return s / 9.0;
}

// 動的 + 静的の Gather PCSS。ブロッカー探索は両方の GatherRed、半影は「受光点から最も近い（= 光に近い）ブロッカー」の距離（メートル）で決め、
//   各層は自分の UV 幅へ換算して可変幅フィルタ。ブロッカーが見つからなかった層は 1。戻り値は min(動的, 静的)。
//   zRecv = 動的の受光深度（バイアス適用済み）、sp = (静的の窓 UV.xy, 静的の受光深度（バイアス適用済み）)、sdx / sdy = sp の画素微分。
float SampleShadowPcssGatherDual(Texture2DArray shadowMap, SamplerState rawSamp, int cascade,
                                 float2 uv, float zRecv, float2 svPos, uint taps,
                                 CsmStaticFrame sf, float3 sp, float3 sdx, float3 sdy, bool planeOn)
{
    const float texel    = shadowParams.x;
    const float tanTheta = pcssParams.x;
    const float texelW   = _clusterReserved[3][cascade];                 // 動的の 1 テクセル [m]
    const float dynSpan  = texelW / max(texel, 1e-8);                    // 動的の窓 / 奥行きの長さ [m]
    const float winM     = texelW * _clusterReserved[23].x * sf.res;     // 静的の窓の一辺 [m]
    const float zSpanS   = max(_clusterReserved[23].y, 1e-3);            // 静的の奥行きの長さ [m]
    const float phi = (PcssIgn(svPos) + pcssParams.z) * 6.28318531;
    const bool  sOk = all(sp.xy >= 0.0) && all(sp.xy <= 1.0) && sp.z <= 1.0;

    // 1) ブロッカー探索
    float sumD = 0.0, cntD = 0.0, sumS = 0.0, cntS = 0.0;
    const float searchD = pcssParams.w * texel;
    const float searchS = pcssParams.w * texelW / winM;
    [unroll]
    for (int i = 0; i < PCSS_GATHER_BLOCKER_TAPS; ++i)
    {
        const float2 vd = PcssVogelDisk(i, PCSS_GATHER_BLOCKER_TAPS, phi);
        const float4 d = shadowMap.GatherRed(rawSamp, float3(saturate(uv + vd * searchD), (float)cascade));
        [unroll] for (int k = 0; k < 4; ++k) { if (d[k] < zRecv) { sumD += d[k]; cntD += 1.0; } }
        [branch] if (sOk)
        {
            const float4 e = CsmStaticDepth4(sf, cascade, sp.xy + vd * searchS, rawSamp);
            [unroll] for (int m = 0; m < 4; ++m) { if (e[m] < sp.z) { sumS += e[m]; cntS += 1.0; } }
        }
    }
    if (cntD + cntS < 0.5) return 1.0;

    // 2) 半影幅 [m]（最も光に近いブロッカー = 距離が最大のもの）
    float distM = 0.0;
    if (cntD > 0.5) distM = max(distM, (zRecv - sumD / cntD) * dynSpan);
    if (cntS > 0.5) distM = max(distM, (sp.z - sumS / cntS) * zSpanS);
    const float penM = distM * tanTheta;

    // 3) 可変幅フィルタ（層ごと）
    const uint n = clamp(taps, 8u, 32u);
    float vis = 1.0;
    if (cntD > 0.5)
    {
        const float penUV = clamp(penM / dynSpan, texel * 0.75, pcssParams.y * texel);
        float s = 0.0;
        [loop] for (uint j = 0; j < n; ++j)
        {
            const float2 o = PcssVogelDisk((int)j, (int)n, phi + 1.0) * penUV;
            s += dot(shadowMap.GatherCmpRed(g_shadowSampler, float3(uv + o, (float)cascade), zRecv), float4(0.25, 0.25, 0.25, 0.25));
        }
        vis = s / (float)n;
    }
    if (cntS > 0.5)
    {
        const float penUV = clamp(penM / winM, 0.75 / sf.res, pcssParams.y * texelW / winM);
        const float2 grad = planeOn ? ReceiverPlaneGradient(sdx, sdy) : float2(0.0, 0.0);
        const float maxB = 2.0 * penUV * winM / zSpanS;
        float s = 0.0;
        [loop] for (uint j2 = 0; j2 < n; ++j2)
        {
            const float2 o = PcssVogelDisk((int)j2, (int)n, phi + 1.0) * penUV;
            const float zb = planeOn ? clamp(dot(grad, o), -maxB, maxB) : 0.0;
            s += CsmStaticCmp(sf, cascade, sp.xy + o, sp.z + zb, rawSamp);
        }
        vis = min(vis, s / (float)n);
    }
    return vis;
}

// 動的 + 静的（SampleShadowCascadeCommonV2 の High 版）。pDyn / pStat = 動的 / 静的それぞれの受光側の法線オフセット済みのワールド位置。
//   動的の範囲外は 1（従来と同じ）。静的の窓の外は静的を無視する（動的だけ）。
float SampleShadowCascadeDualV2(Texture2DArray shadowMap, SamplerState rawSamp, int cascade,
                                float3 pDyn, float3 pStat, float3 dpdx, float3 dpdy, float2 svPos,
                                float bias, bool gather, uint taps, bool planeOn)
{
    float4 lc   = mul(float4(pDyn, 1.0f), cascadeViewProj[cascade]);
    float3 proj = lc.xyz / lc.w;
    float2 uv   = proj.xy * 0.5f + 0.5f;
    uv.y = 1.0f - uv.y;
    if (uv.x < 0 || uv.x > 1 || uv.y < 0 || uv.y > 1) return 1.0f;
    if (proj.z > 1.0f) return 1.0f;
    const float current = proj.z - bias;

    const CsmStaticFrame sf = CsmStaticLoad(cascade);
    float3 sp = CsmStaticProject(sf, pStat);
    const float dynSpan = _clusterReserved[3][cascade] / max(shadowParams.x, 1e-8);
    sp.z -= bias * dynSpan / max(_clusterReserved[23].y, 1e-3);   // 同じメートルのバイアス
    const float3 sdx = CsmStaticDeriv(sf, dpdx);
    const float3 sdy = CsmStaticDeriv(sf, dpdy);
    [branch] if (pcssParams.x > 0.0 && gather)
        return SampleShadowPcssGatherDual(shadowMap, rawSamp, cascade, uv, current, svPos, taps, sf, sp, sdx, sdy, planeOn);

    const float dyn = (pcssParams.x > 0.0) ? SampleShadowPcss(shadowMap, cascade, uv, current, svPos) : SampleShadowPcf3x3(shadowMap, cascade, uv, current);
    const bool sOk = all(sp.xy >= 0.0) && all(sp.xy <= 1.0) && sp.z <= 1.0;
    [branch] if (!sOk) return dyn;
    return min(dyn, SampleStaticPcf3x3(sf, cascade, sp, planeOn ? ReceiverPlaneGradient(sdx, sdy) : float2(0.0, 0.0), planeOn, rawSamp));
}
#endif // UNO_SHADING_V2

#endif // SHADOW_PCSS_HLSLI
