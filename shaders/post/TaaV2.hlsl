// TaaV2.hlsl - TAA v2 の解決（compute。quality=1）。W2-BD-B2。
//   参考: Karis 2014（Blackman-Harris の Gauss 近似）/ Jimenez 2016（Catmull-Rom 5 タップ）/ Salvi（分散クリップ）
//   V1（TAA.hlsl）は変えない。ここは別の CS で、TaaPass::ResolveV2 だけが使う。
//   しきい値はすべて TaaV2CB（C++ 側は TaaV2 / TaauMath.h の定数）から来る。シェーダへ数値を直書きしない。
//   CPU 参照: src/renderer/TaauMath.h（ReconstructWeight / IsDisoccluded / NextStability / StableGamma / FeedbackV2）。
//
//   8x8 の出力タイル + 1px の縁 = 10x10 を groupshared に載せる（色は YCoCg、深度は生の深度）。
//   出力: u0 = 新しい履歴（rgb + a = 安定度）、u1 = 今の線形深度（次フレームの prevZ）。

cbuffer TaaV2CB : register(b0)
{
    float4x4 invViewProj;    // 現（非ジッタ）viewProj の逆行列（転置済み）
    float4x4 prevViewProj;   // 前（非ジッタ）viewProj（転置済み）
    float4   sizeInv;        // xy = RT の px サイズ, zw = 1/サイズ
    float4   jitterFlags;    // xy = ジッタ（内部 px。サンプルの位置のずれ）, z = historyValid, w = reactiveValid
    float4   fb;             // x = feedbackMin, y = feedbackMax, z = varianceGamma, w = disoccRelDepth
    float4   st;             // x = velFeedbackPx, y = stableGammaMin, z = stableFrames, w = stableLumaRel
}

Texture2D<float4> gScene    : register(t0);   // 現フレーム HDR（ジッタ込み）
Texture2D<float>  gDepth    : register(t1);   // 生の深度（標準 Z: 0 = near）
Texture2D<float2> gVelocity : register(t2);   // 現 UV - 前 UV
Texture2D<float4> gHistory  : register(t3);   // 前の履歴（rgb + 安定度）
Texture2D<float>  gPrevZ    : register(t4);   // 前の線形深度
Texture2D<float>  gReactive : register(t5);   // リアクティブ（R8）。reactiveValid=0 のときは読まない
RWTexture2D<float4> gOutHist : register(u0);
RWTexture2D<float>  gOutZ    : register(u1);
SamplerState gLinear : register(s0);
SamplerState gPoint  : register(s1);

groupshared float3 s_col[100];
groupshared float  s_dep[100];

float3 RGB_YCoCg(float3 c)
{
    return float3( c.x * 0.25 + c.y * 0.5 + c.z * 0.25,
                   c.x * 0.5              - c.z * 0.5,
                  -c.x * 0.25 + c.y * 0.5 - c.z * 0.25);
}
float3 YCoCg_RGB(float3 c) { return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }

float3 ClipAABB(float3 aabbMin, float3 aabbMax, float3 q)
{
    float3 pClip = 0.5 * (aabbMax + aabbMin);
    float3 eClip = 0.5 * (aabbMax - aabbMin) + 1e-5;
    float3 vClip = q - pClip;
    float3 aUnit = abs(vClip / eClip);
    float  maUnit = max(aUnit.x, max(aUnit.y, aUnit.z));
    return (maUnit > 1.0) ? (pClip + vClip / maUnit) : q;
}

// 線形深度（ビュー空間の z）。invViewProj を (ndc, depth, 1) に掛けた w は 1/z になる。
float LinearZ(float2 uv, float depth)
{
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float  w = dot(invViewProj[3], float4(ndc, depth, 1.0));
    return 1.0 / max(abs(w), 1e-6);
}

// Jimenez の 5 タップ Catmull-Rom（角の 4 タップを省く）。rgb + 安定度（a はバイリニアで足す）。
float4 SampleHistory5(float2 uv)
{
    const float2 size = sizeInv.xy, invSize = sizeInv.zw;
    float2 samplePos = uv * size;
    float2 texPos1 = floor(samplePos - 0.5) + 0.5;
    float2 f  = samplePos - texPos1;
    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    float2 w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2;
    float2 offset12 = w2 / max(w12, 1e-6);
    float2 tp0  = (texPos1 - 1.0) * invSize;
    float2 tp3  = (texPos1 + 2.0) * invSize;
    float2 tp12 = (texPos1 + offset12) * invSize;
    float4 r = 0;
    r += gHistory.SampleLevel(gLinear, float2(tp12.x, tp0.y),  0) * (w12.x * w0.y);
    r += gHistory.SampleLevel(gLinear, float2(tp0.x,  tp12.y), 0) * (w0.x  * w12.y);
    r += gHistory.SampleLevel(gLinear, float2(tp12.x, tp12.y), 0) * (w12.x * w12.y);
    r += gHistory.SampleLevel(gLinear, float2(tp3.x,  tp12.y), 0) * (w3.x  * w12.y);
    r += gHistory.SampleLevel(gLinear, float2(tp12.x, tp3.y),  0) * (w12.x * w3.y);
    float wsum = (w12.x * w0.y) + (w0.x * w12.y) + (w12.x * w12.y) + (w3.x * w12.y) + (w12.x * w3.y);
    r /= max(wsum, 1e-6);   // 4 隅を省いた分の重みを正規化で戻す
    r.rgb = max(r.rgb, 0.0);
    r.a = saturate(gHistory.SampleLevel(gLinear, uv, 0).a);
    return r;
}

[numthreads(8, 8, 1)]
void CSResolve(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint gi : SV_GroupIndex, uint3 dtid : SV_DispatchThreadID)
{
    const int2 size = int2(sizeInv.xy);
    const int2 origin = int2(gid.xy) * 8 - 1;

    // 10x10 を 64 スレッドで載せる。
    for (uint idx = gi; idx < 100; idx += 64)
    {
        int2 c = clamp(origin + int2(idx % 10, idx / 10), int2(0, 0), size - 1);
        s_col[idx] = RGB_YCoCg(max(gScene.Load(int3(c, 0)).rgb, 0.0));
        s_dep[idx] = gDepth.Load(int3(c, 0));
    }
    GroupMemoryBarrierWithGroupSync();

    if (any(int2(dtid.xy) >= size)) return;

    const int2   p   = int2(dtid.xy);
    const float2 uv  = (float2(p) + 0.5) * sizeInv.zw;
    const uint   ci  = (gtid.y + 1) * 10 + (gtid.x + 1);
    const float  depth = s_dep[ci];
    const bool   sky = depth >= 1.0 - 1e-6;

    // ---- 3x3: 最も手前の深度、統計、Blackman-Harris の再構成 ----
    float  bestD = depth;
    int2   bestOfs = int2(0, 0);
    float3 m1 = 0, m2 = 0, nmin = 1e30, nmax = -1e30;
    float3 recon = 0; float reconW = 0;
    float  statW = 0;
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            const uint  si = (gtid.y + 1 + y) * 10 + (gtid.x + 1 + x);
            const float3 c = s_col[si];
            const float  d = s_dep[si];
            if (d < bestD) { bestD = d; bestOfs = int2(x, y); }
            // 輝度の重み 1/(1+L)
            const float wl = 1.0 / (1.0 + max(c.x, 0.0));
            m1 += c * wl; m2 += c * c * wl; statW += wl;
            nmin = min(nmin, c); nmax = max(nmax, c);
            // ジッタを打ち消した距離: サンプル i の真の位置 = (i + 0.5) - jitter、出力の中心 = p + 0.5
            const float2 dd = float2(x, y) - jitterFlags.xy;
            const float  w = exp(-2.29 * dot(dd, dd));
            recon += c * w; reconW += w;
        }
    }
    const float3 center = recon / max(reconW, 1e-6);
    const float3 mu = m1 / max(statW, 1e-6);
    const float3 sigma = sqrt(max(m2 / max(statW, 1e-6) - mu * mu, 0.0));

    // ---- 速度（空は深度から作る。それ以外は最も手前の画素の速度）----
    float2 vel;
    if (sky)
    {
        float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
        float4 world = mul(invViewProj, float4(ndc, depth, 1.0));
        world /= (abs(world.w) > 1e-6 ? world.w : 1e-6);
        float4 pc = mul(prevViewProj, world);
        float2 prevNd = pc.xy / max(abs(pc.w), 1e-6);
        float2 prevUv = float2(prevNd.x * 0.5 + 0.5, 0.5 - prevNd.y * 0.5);
        vel = uv - prevUv;
    }
    else
    {
        vel = gVelocity.Load(int3(clamp(p + bestOfs, int2(0, 0), size - 1), 0));
    }
    const float velPx = length(vel * sizeInv.xy);
    const float2 histUv = uv - vel;
    bool histOk = jitterFlags.z > 0.5 && all(histUv > 0.0) && all(histUv < 1.0);

    // ---- 遮蔽解除（gather 方式）----
    const float linZ = LinearZ(uv, depth);
    bool disocc = false;
    if (histOk && !sky)
    {
        float4 pz = gPrevZ.GatherRed(gPoint, histUv);
        float prevZ = min(min(pz.x, pz.y), min(pz.z, pz.w));
        float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
        float4 world = mul(invViewProj, float4(ndc, depth, 1.0));
        world /= (abs(world.w) > 1e-6 ? world.w : 1e-6);
        float expectedZ = mul(prevViewProj, world).w;
        disocc = abs(expectedZ - prevZ) / max(expectedZ, 1e-6) > fb.w;
    }

    // ---- 履歴 ----
    float4 h = SampleHistory5(histUv);
    float3 hist = RGB_YCoCg(h.rgb);
    const float sPrev = disocc ? 0.0 : h.a;
    const float gamma = lerp(fb.z, st.y, sPrev);
    float3 cmin = max(mu - gamma * sigma, nmin);
    float3 cmax = min(mu + gamma * sigma, nmax);
    if (disocc) { cmin = nmin; cmax = nmax; }
    hist = ClipAABB(cmin, cmax, hist);
    if (!histOk || disocc) hist = center;   // 未初期化 / 無効な履歴の NaN を 0 倍で伝播させない

    // ---- 安定度 ----
    float sNew;
    if (!histOk || disocc) sNew = 0.0;
    else
    {
        float rel = abs(center.x - hist.x) / max(center.x, 1e-3);
        sNew = rel < st.w ? min(sPrev + 1.0 / max(st.z, 1.0), 1.0) : sPrev * 0.5;
    }

    // ---- ブレンド ----
    float reactive = (jitterFlags.w > 0.5) ? gReactive.Load(int3(p, 0)) : 0.0;
    float t = saturate(velPx / max(st.x, 1e-3));
    float feedback = lerp(fb.y, fb.x, t) * (1.0 - saturate(reactive));
    if (!histOk || disocc) feedback = 0.0;
    float wc = (1.0 - feedback) / (1.0 + max(center.x, 0.0));
    float wh = feedback         / (1.0 + max(hist.x, 0.0));
    float3 outc = YCoCg_RGB((center * wc + hist * wh) / max(wc + wh, 1e-5));

    gOutHist[p] = float4(max(outc, 0.0), sNew);
    gOutZ[p] = min(linZ, 60000.0);
}
