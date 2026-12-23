// RtReflectionV2.hlsl — RT 反射のデノイザ V2（RtSettings::reflectionDenoiseV2。既定 OFF）。
//
// V1（RtReflection.hlsl）との違い:
//   ・位置の復元をジッタ付きの行列で行う（深度と G-Buffer はジッタ付き。C++ が gInvViewProj / gInvProj に入れる）。
//     V1 は最大 0.5 画素ずれた位置からレイを撃つ。
//   ・履歴の再投影で、前のフレームとのジッタの差を引く。V1 は引かないので、履歴が画素の格子に貼り付く。
//   ・乱数は IGN ではなく STBN（空間・時間ともに高周波。空間フィルタで消えやすい）。
//   ・トレース → 前ぼかし → 時間蓄積 → 合成（後ぼかし）の順。蓄積の前にぼかすので、近傍の箱も履歴も落ち着く。
//   ・SSR はトレースの段で混ぜ、RT と一緒に平滑化する。粗い面では RT を優先し、レイが外れた所だけ SSR で埋める
//     （V1 は SSR を最後に重ねるので、SSR の半解像度の格子が、金属の網目になって残る。SSR を切ると網目は消える）。
//   ・ほぼ鏡の面（ノイズが無い）は履歴を使わない。残像が出ず、DLSS / TAA がそのまま解像する。
#define RR_V2 1
#include "RtReflection.hlsl"

float RrRough(float r)  { return saturate(r / max(gRoughMax, 1e-3)); }

// 粗さに比例した空間フィルタの半径(px)。鏡に近い面はほぼ 0。
float RrRadiusV2(float rough, float k)
{
    return gFilterRadius * k * smoothstep(0.03, 0.45, rough);
}

struct RrCenter { float3 N; float3 P; float rough; float viewZ; };

RrCenter RrLoadCenter(int2 fp, float d, float4 gb)
{
    RrCenter c;
    c.N = RrOctDecode(gb.xy);
    c.P = RrWorldFromDepth(float2(fp) + 0.5, d);
    c.rough = gb.z;
    c.viewZ = RrViewZ(float2(fp) + 0.5, d);
    return c;
}

// 隣の画素を混ぜてよいか（奥行き・法線・同じ平面・粗さ）。
float RrSampleWeight(RrCenter c, int2 tf, Texture2D<float> depthT, Texture2D<float4> gbT)
{
    const float dt = depthT.Load(int3(tf, 0));
    if (dt >= 1.0) return 0.0;
    const float4 gt = gbT.Load(int3(tf, 0));
    const float3 Pt = RrWorldFromDepth(float2(tf) + 0.5, dt);
    const float  wn = RrSqr(RrSqr(RrSqr(saturate(dot(RrOctDecode(gt.xy), c.N)))));
    const float  wp = exp(-abs(dot(Pt - c.P, c.N)) / max(0.01 * abs(c.viewZ), 1e-3));
    const float  wr = exp(-abs(gt.z - c.rough) * 16.0);
    return wn * wp * wr;
}

// 円盤 8 点（黄金角）。画素とフレームごとに STBN で回す。
float4 RrDisc8(Texture2D<float4> srcT, int2 hp, float4 sum, RrCenter c, float radius, float xi, int2 lim)
{
    Texture2D<float>  depthT = ResourceDescriptorHeap[gDepthSrv];
    Texture2D<float4> gbT    = ResourceDescriptorHeap[gGBufSrv];
    float wsum = 1.0;
    [unroll] for (int k = 0; k < 8; ++k)
    {
        const float r   = sqrt((float(k) + 0.5) / 8.0);
        float s, co;
        sincos(RR_2PI * xi + float(k) * 2.39996323, s, co);
        const int2 tp = hp + int2(round(float2(co, s) * r * radius));
        if (any(tp < 0) || any(tp >= lim)) continue;
        const float w = RrSampleWeight(c, tp * gScale, depthT, gbT) * exp(-1.5 * r * r);
        sum  += srcT.Load(int3(tp, 0)) * w;
        wsum += w;
    }
    return sum / wsum;
}

// ① トレース + SSR の合成（事前乗算）
float4 TraceV2PS(FSQuadVSOut i) : SV_TARGET
{
    const int2 fp = int2(i.pos.xy) * gScale;
    const float4 rt = TracePS(i);
    if (gGBufValid < 0.5 || !RrInsideViewport(float2(fp) + 0.5)) return rt;
    Texture2D<float4> gbT  = ResourceDescriptorHeap[gGBufSrv];
    Texture2D<float4> ssrT = ResourceDescriptorHeap[gSsrSrv];
    const float4 ssr = ssrT.Load(int3(fp, 0));
    // レイが外れたのに SSR が当たっている = TLAS に居ない物（粒子など）。SSR をそのまま使う
    const float a = saturate(ssr.a) * (sRrMiss ? 1.0 : RrSsrTrust(gbT.Load(int3(fp, 0)).z));
    return float4(ssr.rgb * a, a) + (1.0 - a) * rt;
}

// ② 前ぼかし（トレース解像度）。入力 = トレース
float4 PreBlurV2PS(FSQuadVSOut i) : SV_TARGET
{
    const int2 hp = int2(i.pos.xy), fp = hp * gScale;
    Texture2D<float4> srcT   = ResourceDescriptorHeap[gTraceSrv];
    const float4 cur = srcT.Load(int3(hp, 0));
    if (gGBufValid < 0.5) return cur;
    Texture2D<float>  depthT = ResourceDescriptorHeap[gDepthSrv];
    Texture2D<float4> gbT    = ResourceDescriptorHeap[gGBufSrv];
    const float d = depthT.Load(int3(fp, 0));
    if (d >= 1.0) return cur;
    const RrCenter c = RrLoadCenter(fp, d, gbT.Load(int3(fp, 0)));
    const float radius = RrRadiusV2(c.rough, 3.0);
    if (radius < 0.5 || c.rough > gRoughMax) return cur;
    return RrDisc8(srcT, hp, cur, c, radius, RrStbn(hp, uint2(11u, 37u)).x, int2(gHalfSize));
}

// ③ 時間蓄積（トレース解像度）。入力 = 前ぼかしの結果（trace の枠）と履歴
float4 TemporalV2PS(FSQuadVSOut i) : SV_TARGET
{
    const int2 hp = int2(i.pos.xy), fp = hp * gScale;
    Texture2D<float4> curT = ResourceDescriptorHeap[gTraceSrv];
    const float4 cur = curT.Load(int3(hp, 0));
    if (gHistValid < 0.5) return cur;

    Texture2D<float4> gbT = ResourceDescriptorHeap[gGBufSrv];
    const float rough  = gbT.Load(int3(fp, 0)).z;
    const float settle = smoothstep(0.03, 0.12, rough);   // 0 = ほぼ鏡
    Texture2D<float4> ssrT = ResourceDescriptorHeap[gSsrSrv];
    const float ssrA = saturate(ssrT.Load(int3(fp, 0)).a);   // SSR はほぼ鏡でも格子が出るので、少しだけ溜める
    if (settle <= 0.0 && ssrA <= 0.0) return cur;

    Texture2D<float2> velT = ResourceDescriptorHeap[gVelSrv];
    const float2 vel = velT.Load(int3(fp, 0));
    // 今の画素が写しているのは (uv - 今のジッタ)。前のフレームで同じ点が載っていた画素は (それ - 動き + 前のジッタ)。
    const float2 uv  = (float2(fp) + 0.5) / gFullSize;
    const float2 puv = uv - vel - gJitterUv + gPrevJitterUv;
    if (any(puv < 0.0) || any(puv > 1.0)) return cur;

    // 近傍の箱。粗い面では 3 画素おきに広く見る（小さい光源はまれにしか当たらず、狭い箱だと
    // 1 本も当たらないフレームで履歴が暗い側へ切り捨てられ、まだらが残る）
    const float wide   = smoothstep(0.25, 0.35, rough);
    const int   stride = wide > 0.0 ? 3 : 1;
    const float moving = saturate(length(vel * gFullSize) * 0.5);
    float4 m1 = 0.0, m2 = 0.0;
    [unroll] for (int y = -2; y <= 2; ++y)
    [unroll] for (int x = -2; x <= 2; ++x)
    {
        const float4 c = curT.Load(int3(clamp(hp + int2(x, y) * stride, int2(0, 0), int2(gHalfSize) - 1), 0));
        m1 += c; m2 += c * c;
    }
    m1 /= 25.0; m2 /= 25.0;
    const float4 sigma = sqrt(max(m2 - m1 * m1, 0.0));
    const float  gamma = lerp(lerp(2.0, 3.5, wide), 1.25, moving);
    const float4 lo = m1 - gamma * sigma, hi = m1 + gamma * sigma;

    Texture2D<float4> histT = ResourceDescriptorHeap[gHistSrv];
    // 履歴の画素の中心 = 担当するフル解像度の画素の中心（ハーフでは左上の画素なので 0.5 画素ずれる）
    const float2 hpuv = (puv * gFullSize - 0.5) / float(gScale) + 0.5;
    const float4 hraw = histT.SampleLevel(gLinearClamp, hpuv / gHalfSize, 0);
    const float4 hist = clamp(hraw, lo, hi);

    // 箱から外れた履歴（映っている物が動いた）と、画面の動きがある画素は、今のフレームを強める
    const float  off    = length(hraw.rgb - hist.rgb) / max(length(sigma.rgb) + 0.05 * length(m1.rgb), 1e-5);
    float alpha = lerp(lerp(1.0, 0.25, ssrA), lerp(0.06, 0.035, wide), settle);
    alpha = max(alpha, moving * lerp(0.5, 0.12, smoothstep(0.15, 0.35, rough)));
    alpha = max(alpha, 0.35 * saturate(off * 0.5));
    return lerp(hist, cur, alpha);
}

// ④ 合成 + アップサンプル（フル解像度）。入力 = 時間蓄積の結果（filtered の枠）。出力は V1 と同じ形式
float4 CompositeV2PS(FSQuadVSOut i) : SV_TARGET
{
    const int2 px = int2(i.pos.xy);
    Texture2D<float4> ssrT = ResourceDescriptorHeap[gSsrSrv];
    const float4 ssr = ssrT.Load(int3(px, 0));
    if (gGBufValid < 0.5 || !RrInsideViewport(i.pos.xy)) return ssr;
    Texture2D<float>  depthT = ResourceDescriptorHeap[gDepthSrv];
    const float d = depthT.Load(int3(px, 0));
    if (d >= 1.0) return ssr;
    Texture2D<float4> gbT   = ResourceDescriptorHeap[gGBufSrv];
    Texture2D<float4> filtT = ResourceDescriptorHeap[gFilteredSrv];
    const float4 gb = gbT.Load(int3(px, 0));
    if (gb.z > gRoughMax) return ssr;
    const RrCenter c = RrLoadCenter(px, d, gb);

    float4 rt;
    if (gScale == 1) rt = filtT.Load(int3(px, 0));
    else
    {
        const float2 hpf = float2(px) / (float)gScale;   // 担当画素は左上
        const int2   h0  = int2(floor(hpf));
        const float2 fr  = hpf - float2(h0);
        float4 sum = 0.0; float wsum = 0.0;
        [unroll] for (int k = 0; k < 4; ++k)
        {
            const int2  o  = int2(k & 1, k >> 1);
            const int2  tp = min(h0 + o, int2(gHalfSize) - 1);
            const float w  = (o.x ? fr.x : 1.0 - fr.x) * (o.y ? fr.y : 1.0 - fr.y) * RrSampleWeight(c, tp * gScale, depthT, gbT) + 1e-5;
            sum += filtT.Load(int3(tp, 0)) * w; wsum += w;
        }
        rt = sum / wsum;
    }
    const float radius = RrRadiusV2(c.rough, 2.0);
    if (radius >= 0.5) rt = RrDisc8(filtT, px / gScale, rt, c, radius, RrStbn(px, uint2(29u, 5u)).y, int2(gHalfSize));

    const float a = saturate(rt.a);   // SSR はもう入っている（TraceV2PS）
    return (a <= 1e-4) ? float4(0.0, 0.0, 0.0, 0.0) : float4(rt.rgb / a, a);
}
