// VfxSort.hlsl - UnoFX のグローバルソート（W2-D2 / VFX-04b）。
//   CSSortKeys          : 粒子 1 個ごとに 64bit のキー（uint2）を作り、wave でまとめた 1 回の InterlockedAdd で追記する（主ビューだけ）
//   CSBitonicLocal      : 2,048 件ごと（1 グループ 1,024 スレッド、LDS 16KB）に k = 2..2048 の全段を LDS で行う。末尾の詰め物（0xFFFFFFFF）もここで書き出す
//   CSBitonicGlobal     : k >= 4096 かつ j > 1024 の 1 段（件数 / 2 スレッド）
//   CSBitonicMergeLocal : k >= 4096 の j = 1024..1 の 11 段を LDS でまとめて行う
//   CSSortArgs          : 追記の件数から ExecuteIndirect の DRAW の引数（頂点 6、インスタンス数 = 件数）を書き、件数を 0 へ戻す（次のフレームの追記に備える）
// キー（昇順に並べ、先頭から描く）: hi = (sortPriority << 28) | (q20 << 8)、lo = プールの添字（18bit）| instIdx << 24。
//   lo が粒子ごとに一意なので全順序が決まる（追記の順＝アトミックの順が変わっても結果は同じ）。src/renderer/vfx/VfxSort.h の PackSortKey と同じ式。
// ルートシグネチャ（VfxSortGpu.h の CreateSortRootSignature と一致）:
//   b0 = SortCB（8 DWORD）, t0 = gSortInst（root SRV）, t1 = gPool（root SRV）, u0 = gKeys（root UAV）, u1 = gMeta（root UAV）, b1 = SimViewCB（root CBV）
#define UNO_VFX_NO_OPS
#include "VfxCommon.hlsli"

cbuffer SortCB : register(b0)
{
    uint4 sA;   // x = N（並べる件数。2 の冪）, y = k, z = j, w = インスタンスの数
    uint4 sB;   // x = 追記のスレッド数（生存の上限の合計）
};

// SimViewCB（VfxCollision.hlsli の b1 と同じ並び。ここでは深度の SRV などは使わない）
cbuffer SimViewCB : register(b1)
{
    float4x4 svViewProj;
    float4x4 svInvViewProj;
    float4   svViewRowZ;
    float4   svScreen;
    uint4    svU;
    float4   svNF;     // x = near
    float4   svCam;    // xyz = カメラ位置, w = sortFar
};

struct SortInst
{
    uint cum;        // この前のインスタンスの生存の上限の累積和（スレッド番号 → インスタンスの二分探索の鍵）
    uint base;       // プールの先頭
    uint limit;      // 生存の上限（min(spawned, cap)）。slot はこの未満だけ見る
    uint instIdx;    // 描画のインスタンスの表の添字
    uint priority;   // 0..15
    uint mode;       // 0 viewDepth, 1 viewDistance, 2 oldestFirst
    uint pad0; uint pad1;
};

StructuredBuffer<SortInst>  gSortInst : register(t0);
StructuredBuffer<GPart>     gPool     : register(t1);
RWStructuredBuffer<uint2>   gKeys     : register(u0);
RWStructuredBuffer<uint>    gMeta     : register(u1);   // [0] = 追記の件数, [4..7] = DRAW の引数（頂点数, インスタンス数, 先頭の頂点, 先頭のインスタンス）

static const uint2 kPad = uint2(0xFFFFFFFFu, 0xFFFFFFFFu);
static const float kQ20Max = 1048575.0;   // 2^20 - 1

bool KeyLess(uint2 a, uint2 b) { return a.x != b.x ? a.x < b.x : a.y < b.y; }

// 奥ほど小さい（先に描く）。VfxSort.h の QuantizeDepth20 と同じ式。z < near は最も手前（最大）へ丸める
uint QuantDepth20(float z, float nearZ, float sortFar)
{
    const float n = max(nearZ, 1.0e-4);
    const float f = max(sortFar, n * 1.0001);
    const float x = log2(max(z, n) / n) / log2(f / n);
    return (uint)floor((1.0 - saturate(x)) * kQ20Max + 0.5);
}

[numthreads(128, 1, 1)]
void CSSortKeys(uint3 dtid : SV_DispatchThreadID)
{
    const uint t = dtid.x;
    bool valid = false;
    uint2 key = uint2(0, 0);
    if (t < sB.x)
    {
        // 自分のインスタンス: cum[i] <= t を満たす最大の i
        uint lo = 0, hi = sA.w - 1;
        while (lo < hi)
        {
            const uint mid = (lo + hi + 1u) >> 1;
            if (gSortInst[mid].cum <= t) lo = mid; else hi = mid - 1u;
        }
        const SortInst si = gSortInst[lo];
        const uint slot = t - si.cum;
        if (slot < si.limit)
        {
            const uint idx = si.base + slot;
            const GPart p = gPool[idx];
            if (p.life > 0.0 && p.age < p.life)
            {
                const float z = dot(svViewRowZ, float4(p.pos, 1.0));
                if (z > 0.0)   // カメラより前だけ
                {
                    uint q = 0;
                    if (si.mode == 3u)      q = 0;   // W2-D3: ソートなし（加算・sort:none を group の経路で描く。並べ替えず、プールの添字の順）
                    else if (si.mode == 2u) q =(uint)floor((1.0 - saturate(p.age / p.life)) * kQ20Max + 0.5);   // 古いほど小さい（先に描く）
                    else if (si.mode == 1u) q = QuantDepth20(length(p.pos - svCam.xyz), svNF.x, svCam.w);
                    else                    q = QuantDepth20(z, svNF.x, svCam.w);
                    key.x = (si.priority << 28) | (q << 8);
                    key.y = idx | (si.instIdx << 24);
                    valid = true;
                }
            }
        }
    }
    // wave でまとめた 1 回のアトミック（全レーンが通る。早期 return しない）
    const uint prefix = WavePrefixCountBits(valid);
    const uint total = WaveActiveCountBits(valid);
    uint first = 0;
    if (WaveIsFirstLane() && total > 0) InterlockedAdd(gMeta[0], total, first);
    first = WaveReadLaneFirst(first);
    if (valid)
    {
        const uint at = first + prefix;
        if (at < sA.x) gKeys[at] = key;
    }
}

groupshared uint2 gs[2048];

void CompareSwap(uint i, uint l, bool asc)
{
    const uint2 a = gs[i], b = gs[l];
    if (asc ? KeyLess(b, a) : KeyLess(a, b)) { gs[i] = b; gs[l] = a; }
}

// 組 t（0..N/2-1）の下側の添字
uint LowerIndex(uint t, uint j) { return ((t & ~(j - 1u)) << 1) | (t & (j - 1u)); }

[numthreads(1024, 1, 1)]
void CSBitonicLocal(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    const uint base = gid.x * 2048u;
    const uint count = gMeta[0];
    const uint a = base + gi, b = a + 1024u;
    gs[gi]         = a < count ? gKeys[a] : kPad;
    gs[gi + 1024u] = b < count ? gKeys[b] : kPad;
    GroupMemoryBarrierWithGroupSync();
    for (uint k = 2u; k <= 2048u; k <<= 1)
    {
        for (uint j = k >> 1; j > 0u; j >>= 1)
        {
            const uint i = LowerIndex(gi, j);
            CompareSwap(i, i | j, ((base + i) & k) == 0u);
            GroupMemoryBarrierWithGroupSync();
        }
    }
    gKeys[a] = gs[gi];
    gKeys[b] = gs[gi + 1024u];
}

[numthreads(256, 1, 1)]
void CSBitonicGlobal(uint3 dtid : SV_DispatchThreadID)
{
    const uint k = sA.y, j = sA.z;
    const uint i = LowerIndex(dtid.x, j);
    const uint l = i | j;
    const uint2 a = gKeys[i], b = gKeys[l];
    const bool asc = (i & k) == 0u;
    if (asc ? KeyLess(b, a) : KeyLess(a, b)) { gKeys[i] = b; gKeys[l] = a; }
}

[numthreads(1024, 1, 1)]
void CSBitonicMergeLocal(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    const uint base = gid.x * 2048u;
    const uint k = sA.y;
    const uint a = base + gi, b = a + 1024u;
    gs[gi] = gKeys[a];
    gs[gi + 1024u] = gKeys[b];
    GroupMemoryBarrierWithGroupSync();
    for (uint j = 1024u; j > 0u; j >>= 1)
    {
        const uint i = LowerIndex(gi, j);
        CompareSwap(i, i | j, ((base + i) & k) == 0u);
        GroupMemoryBarrierWithGroupSync();
    }
    gKeys[a] = gs[gi];
    gKeys[b] = gs[gi + 1024u];
}

[numthreads(1, 1, 1)]
void CSSortArgs()
{
    const uint count = min(gMeta[0], sA.x);
    gMeta[4] = 6u; gMeta[5] = count; gMeta[6] = 0u; gMeta[7] = 0u;
    gMeta[0] = 0u;   // 次のフレームの追記に備える（このあとの描画は引数だけを読む）
}
