// VfxLowRes.hlsl - UnoFX の半解像度の描画の周辺（W2-D3 / VFX-07）。式は src/renderer/vfx/VfxLowResMath.h と一対一で対応する。
//   CSDepthMinMax : 全解像度の深度（標準 Z）の 2x2 から、線形深度の最小と最大を R16G16_FLOAT へ書く（半解像度）。
//   PSDepthWrite  : 2x2 の NDC 深度の最大（奥）を SV_Depth へ書き、半解像度の D32 を作る（半解像度の組の描画に読み取り専用で張る）。
//   PSComposite   : 半解像度の RT（RGB = 前乗算の色 C、A = 透過率 T）を全解像度のシーンへ nearest-depth で合成する。出力 = (C, T)、ブレンド = scene * T + C。
//   PSCoverageUpsample : 同じアップサンプルで 1 - T を反応マスク（R8）へ書く（MAX のブレンド。PI-03 の被覆の口）。
// ルート: b0 = LowResCB（16 DWORD）、u0 = 縁の画素のカウンタ（root UAV。PS）、s0 = 線形クランプ
#include "../post/FullscreenTri.hlsli"

cbuffer LowResCB : register(b0)
{
    float4 d0;   // x = projA, y = projB, z = 正射（0 / 1）, w = 被覆の倍率（PSCoverageUpsample）
    uint4  i0;   // x = 全解像度の深度 SRV（NDC）, y = 半解像度の色 SRV, z = 最小 / 最大の SRV（R16G16F）, w = 最小 / 最大の UAV
    float4 dims; // x, y = 全解像度, z, w = 半解像度
    uint4  i1;   // x = 縁を数える（0 / 1）, y = smoothFar（float のビット。> 0 で SmoothWeights の合成）, z = 縁とみなす変化の大きさ（float のビット。PSEdgeMask）
}
RWByteAddressBuffer gEdgeCount : register(u0);
SamplerState gLinearClamp : register(s0);

static const float kEdgeRatio = 0.05;     // VfxLowResMath.h の kDepthEdgeRatio
static const float kFarLinear = 60000.0;  // 空（深度 1.0）の線形深度（half の範囲に収める）
static const float kCoverageMax = 0.9;

float LinearDepth(float d)
{
    if (d >= 1.0) return kFarLinear;
    float z;
    if (d0.z > 0.5) z = abs(d0.x) > 1e-12 ? (d - d0.y) / d0.x : 0.0;
    else { const float den = d - d0.x; z = abs(den) > 1e-8 ? d0.y / den : kFarLinear; }
    return clamp(z, 0.0, kFarLinear);
}

[numthreads(8, 8, 1)]
void CSDepthMinMax(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)dims.z || id.y >= (uint)dims.w) return;
    Texture2D<float> depth = ResourceDescriptorHeap[i0.x];
    RWTexture2D<float2> outMM = ResourceDescriptorHeap[i0.w];
    const int2 mx = int2((int)dims.x - 1, (int)dims.y - 1);
    float zmin = 1e30, zmax = 0.0;
    [unroll] for (int k = 0; k < 4; ++k)
    {
        const int2 p = min(int2(id.xy) * 2 + int2(k & 1, k >> 1), mx);
        const float z = LinearDepth(depth.Load(int3(p, 0)));
        zmin = min(zmin, z); zmax = max(zmax, z);
    }
    outMM[id.xy] = float2(zmin, zmax);
}

float PSDepthWrite(FSQuadVSOut i) : SV_Depth
{
    Texture2D<float> depth = ResourceDescriptorHeap[i0.x];
    const int2 mx = int2((int)dims.x - 1, (int)dims.y - 1);
    const int2 b = int2(i.pos.xy) * 2;
    float m = 0.0;
    [unroll] for (int k = 0; k < 4; ++k) m = max(m, depth.Load(int3(min(b + int2(k & 1, k >> 1), mx), 0)));
    return m;
}

// nearest-depth の選び方。戻り値: バイリニアなら true。false のとき texel に選んだ半解像度の整数座標を返す
bool PickLow(int2 fullPx, out int2 texel, out float2 uvHalf)
{
    Texture2D<float> depth = ResourceDescriptorHeap[i0.x];
    Texture2D<float2> mm = ResourceDescriptorHeap[i0.z];
    const float zFull = LinearDepth(depth.Load(int3(fullPx, 0)));
    const float2 h = (float2(fullPx) + 0.5) * 0.5 - 0.5;           // 半解像度のテクセル空間（整数 = テクセル中心）
    const int2 base = (int2)floor(h);
    const int2 hmax = int2((int)dims.z - 1, (int)dims.w - 1);
    float zl[4]; int2 tx[4];
    [unroll] for (int k = 0; k < 4; ++k)
    {
        tx[k] = clamp(base + int2(k & 1, k >> 1), int2(0, 0), hmax);
        zl[k] = mm.Load(int3(tx[k], 0)).x;
    }
    const float tol = abs(zFull) * kEdgeRatio;
    bool bil = true; float best = 1e38; int bi = 0;
    [unroll] for (int j = 0; j < 4; ++j)
    {
        const float dd = abs(zl[j] - zFull);
        if (dd > tol) bil = false;
        if (dd < best) { best = dd; bi = j; }
    }
    texel = tx[bi];
    uvHalf = (h + 0.5) / dims.zw;
    return bil;
}

float4 SampleLow(int2 fullPx, out bool edge)
{
    Texture2D<float4> low = ResourceDescriptorHeap[i0.y];
    int2 texel; float2 uvH;
    const bool bil = PickLow(fullPx, texel, uvH);
    edge = !bil;
    return bil ? low.SampleLevel(gLinearClamp, uvH, 0) : low.Load(int3(texel, 0));
}

// layers の合成（VfxLowResMath.h の SmoothWeights と同じ式）
float4 SampleLowSmooth(int2 fullPx, float zFar)
{
    Texture2D<float> depth = ResourceDescriptorHeap[i0.x];
    Texture2D<float2> mm = ResourceDescriptorHeap[i0.z];
    Texture2D<float4> low = ResourceDescriptorHeap[i0.y];
    const float zf = min(LinearDepth(depth.Load(int3(fullPx, 0))), zFar), tol = max(zf * kEdgeRatio, 1e-4);
    const float2 h = (float2(fullPx) + 0.5) * 0.5 - 0.5;
    const int2 base = (int2)floor(h + 0.5), hmax = int2((int)dims.z - 1, (int)dims.w - 1);
    const float2 f = h - float2(base);
    const float2 b[3] = { 0.25 - 0.5 * f, float2(0.5, 0.5), 0.25 + 0.5 * f };
    float4 s[9]; float tMax = 0.0;
    [unroll] for (int j = 0; j < 9; ++j)
    {
        s[j] = low.Load(int3(clamp(base + int2(j % 3 - 1, j / 3 - 1), int2(0, 0), hmax), 0));
        tMax = max(tMax, s[j].a);
    }
    const float open = saturate((tMax - 0.02) * 8.0);   // 奥が透けていなければ、奥の物の深さは見ない（VfxLowResMath.h の DepthMatters）
    float4 c = 0.0; float sum = 0.0;
    [unroll] for (int k = 0; k < 9; ++k)
    {
        const int2 t = clamp(base + int2(k % 3 - 1, k / 3 - 1), int2(0, 0), hmax);
        const float d = (min(mm.Load(int3(t, 0)).x, zFar) - zf) / tol, d2 = d * d * open;
        const float w = b[k % 3].x * b[k / 3].y / (1.0 + d2 * d2);
        c += s[k] * w; sum += w;
    }
    return c / sum;
}

// 縁だけ原寸で描き直す画素（.uvfx の refine）。3x3 の半解像度の中で、透けかたか明るさが大きく変わる所と、物の縁に煙が掛かる所
bool NeedsFull(int2 fullPx, float limit, float zFar)
{
    Texture2D<float2> mm = ResourceDescriptorHeap[i0.z];
    Texture2D<float4> low = ResourceDescriptorHeap[i0.y];
    const int2 base = fullPx / 2, hmax = int2((int)dims.z - 1, (int)dims.w - 1);
    float2 lo = 1e9, hi = 0.0; float zmin = 1e30, zmax = 0.0;
    [unroll] for (int k = 0; k < 9; ++k)
    {
        const int2 t = clamp(base + int2(k % 3 - 1, k / 3 - 1), int2(0, 0), hmax);
        const float4 c = low.Load(int3(t, 0));
        const float  y = dot(c.rgb, float3(0.30, 0.59, 0.11));
        const float2 v = float2(1.0 - c.a, y / (1.0 + y));                  // 白く飛ぶ明るさどうしの差は、画面では見えないので数えない
        const float2 z = min(mm.Load(int3(t, 0)), zFar);
        lo = min(lo, v); hi = max(hi, v); zmin = min(zmin, z.x); zmax = max(zmax, z.y);
    }
    if (hi.x < 0.03) return false;
    const float lum = (hi.y - lo.y) / (0.5 * (hi.y + lo.y) + 0.04);          // 暗い所の小さな差は数えない
    return max(hi.x - lo.x, 0.6 * lum) > limit || (zmax - zmin > zmin * kEdgeRatio && lo.x < 0.98);
}

void CountEdges(bool edge)
{
    if (i1.x == 0u) return;
    const uint n = WaveActiveCountBits(edge);
    if (n > 0u && WaveIsFirstLane()) { uint o; gEdgeCount.InterlockedAdd(0, n, o); }
}

float4 PSComposite(FSQuadVSOut i) : SV_Target
{
    bool edge = false;
    float4 c;
    if (asfloat(i1.y) > 0.0) c = SampleLowSmooth(int2(i.pos.xy), asfloat(i1.y));
    else c = SampleLow(int2(i.pos.xy), edge);   // rgb = C, a = T
    CountEdges(edge);
    if (all(c.rgb == 0.0) && c.a == 1.0) discard;        // この画素に半解像度の粒子は無い
    return c;
}

// 原寸の D32 へ、描き直す画素だけ 1 を書く（ほかは 0 のまま）
float PSEdgeMask(FSQuadVSOut i) : SV_Depth
{
    const bool e = NeedsFull(int2(i.pos.xy), asfloat(i1.z), asfloat(i1.y));
    CountEdges(e);
    if (!e) discard;
    return 1.0;
}

float4 PSCoverageUpsample(FSQuadVSOut i) : SV_Target
{
    bool edge;
    const float4 c = SampleLow(int2(i.pos.xy), edge);
    const float v = clamp((1.0 - c.a) * d0.w, 0.0, kCoverageMax);
    if (v <= 0.0) discard;
    return float4(v, 0, 0, 0);
}
