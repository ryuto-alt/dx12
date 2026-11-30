#pragma once
// ===========================================================================
// UnoFX のグローバルソート（W2-D2 / VFX-04b）。D3D に依存しない純ロジック（tests/vfx_sort_key_test.cpp が直接リンクする）。
//   * キー（64bit。uint2 = hi, lo）。昇順に並べ、先頭から描く:
//       hi = (sortPriority << 28) | (q20 << 8) | 0
//       lo = プールの添字（18bit）| instIdx（8bit）<< 24
//     q20 は対数の深度を「奥ほど小さい」へ量子化した値（20bit）。sortPriority は大きいほど後（手前）に描く（深度より優先）。
//     lo が粒子ごとに一意なので、同じ深度でも全順序が決まる（GPU の追記の順＝アトミックの順に依存しない）。
//   * 並べ替えは Bitonic（shaders/vfx/VfxSort.hlsl）。計画（PlanSortPasses）と CPU の参照（CpuBitonicSort）は GPU と同じ添字の式。
//   * 上限 kSortMax を超えたら、カメラに近いインスタンスから順に入れる（SelectSortInstances）。入らなかったものは従来の経路で描く。
//   * W4 で 64k を超える用途が出たら、FidelityFX Parallel Sort（MIT）を同じキーで ISortBackend として差し込む。
// shaders/vfx/VfxSort.hlsl と一致させること（式・定数）。
// ===========================================================================
#include <cstddef>
#include <vector>

#include "core/Types.h"
#include "renderer/vfx/VfxTypes.h"

namespace dx12e::vfx
{

inline constexpr u32   kSortMax          = 65536;   // 並べる件数の上限（2 の冪）
inline constexpr u32   kSortLocalSize    = 2048;    // CSBitonicLocal の 1 グループの件数（1,024 スレッド x 2）
inline constexpr u32   kSortMaxInstances = 256;     // 対象のインスタンスの上限（lo の instIdx は 8bit）
inline constexpr u32   kSortPoolBits     = 18;      // lo の下位のプールの添字
inline constexpr u32   kSortPoolMask     = (1u << kSortPoolBits) - 1u;
inline constexpr u32   kSortQ20Max       = (1u << 20) - 1u;
inline constexpr float kSortFarMax       = 2000.0f; // ソートの深度の範囲の上限（m）
static_assert((1u << kSortPoolBits) == kPoolCapacity, "lo のプールの添字（18bit）が kPoolCapacity と合うこと");

struct SortKey
{
    u32 hi = 0, lo = 0;
    bool operator==(const SortKey& o) const { return hi == o.hi && lo == o.lo; }
};
inline constexpr SortKey kSortPad{0xFFFFFFFFu, 0xFFFFFFFFu};   // 詰め物（常に最後）

// 辞書順（hi、次に lo）。GPU の KeyLess と同じ
inline bool SortKeyLess(const SortKey& a, const SortKey& b) { return a.hi != b.hi ? a.hi < b.hi : a.lo < b.lo; }

// ソートの深度の範囲 = min(projFar, 2000m)。projFar が +inf / NaN / 0 以下でも有限（W6 以降の Reverse-Z や無限遠の far で log2(far/near) が発散しない）
float SortFar(float projFar);

// q20 = (1 - saturate(log2(z / near) / log2(sortFar / near))) * (2^20 - 1) を四捨五入。奥ほど小さい。z < near は最大（最も手前）。
// near <= 0 は 1e-4 に、sortFar <= near は near * 1.0001 に丸めて、結果を常に有限にする
u32 QuantizeDepth20(float z, float nearZ, float sortFar);
// oldestFirst: 寿命に対する年齢の割合（古いほど小さい＝先に描く）
u32 QuantizeAge20(float age, float life);

SortKey PackSortKey(u32 priority, u32 q20, u32 poolIndex, u32 instIdx);
struct UnpackedSortKey { u32 priority, q20, poolIndex, instIdx; };
UnpackedSortKey UnpackSortKey(const SortKey& k);

// モード。GPU の SortInst::mode と同じ値
enum class SortKeyMode : u32 { ViewDepth = 0, ViewDistance = 1, OldestFirst = 2 };
// アセットの sort と blend からソートの有無とモードを決める（auto: alpha は viewDepth、additive は none）。ソートしないなら false
bool ResolveSortMode(Blend blend, SortMode sort, SortKeyMode& out);

// ---- 並べ替えの計画 ----
// 並べる件数 N: 対象の cap の合計を 2 の冪へ切り上げる（最小 kSortLocalSize、上限 kSortMax）
u32 SortCapacity(u32 totalCap);

struct SortPass
{
    enum Kind : u32 { Local, Global, MergeLocal };
    Kind kind = Local;
    u32 k = 0;   // Global / MergeLocal の段の大きさ
    u32 j = 0;   // Global の距離（MergeLocal は 1024..1 を内部で行う）
};
// N は 2 の冪で kSortLocalSize 以上。N = 65,536 で 21 回（Local 1、k = 4096..65536 の 5 値で Global 1..5 + MergeLocal 1）
std::vector<SortPass> PlanSortPasses(u32 N);

// CPU の参照: PlanSortPasses の計画を GPU と同じ添字の式で実行する（計画の検証用）。keys.size() == N。
void CpuBitonicSort(std::vector<SortKey>& keys);

// ---- 上限を超えたときの選び方 ----
struct SortCandidate
{
    u32   id = 0;          // 呼び出し側の識別子
    u32   cap = 0;
    float distSq = 0.0f;   // カメラまでの距離の 2 乗
};
struct SortSelection
{
    std::vector<u32> sorted;     // ソート済みの描画へ入れる id（入力の順を保つ）
    std::vector<u32> overflow;   // 入らなかった id（従来の経路で描く）
    u32 totalCap = 0;            // sorted の cap の合計
};
// 合計が kSortMax 以下（かつ kSortMaxInstances 件以下）ならすべて入れる。超えるなら、近い順（同じ距離は入力の順）に、入る限り入れる
// （入らないものは飛ばして、次の小さいものを試す）。決定論（同じ入力 -> 同じ結果）
SortSelection SelectSortInstances(const std::vector<SortCandidate>& cands);

// 将来の差し替え口（FidelityFX Parallel Sort など）。同じキー（uint2）の列を昇順に並べる実装を、VfxSystem が選べるようにする。
class ISortBackend
{
public:
    virtual ~ISortBackend() = default;
    virtual const char* Name() const = 0;
    virtual u32 MaxCount() const = 0;
};

} // namespace dx12e::vfx
