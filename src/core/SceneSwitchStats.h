#pragma once
// シーン切替の計測の集計（純ロジック。SceneSwitchProfile.h の Record を材料にする）。
//   SummarizeMs  … フレーム間隔の p50 / p99 / 最大 / 平均（分位点は SplashPresenter.h の Percentile と同じ直線補間）
//   Median       … 複数回の測定の中央値（3 回の中央値の表に使う）
//   MergeWaitIdle… 同じ呼び出し元（ファイル・行）を 1 行にまとめ、件数→待ち時間の順に並べる
//   TopAssets    … 同じパスを合算して、重い順に n 件
//   MedianBy     … Record の配列から指定の値の中央値
#include "core/SceneSwitchProfile.h"
#include "core/SplashPresenter.h"   // splash::Percentile

#include <algorithm>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace dx12e::sceneswitch
{

struct IntervalStats
{
    size_t count = 0;
    double p50Ms = 0, p99Ms = 0, maxMs = 0, meanMs = 0;
};

inline IntervalStats SummarizeMs(const std::vector<double>& v)
{
    IntervalStats s;
    s.count = v.size();
    if (v.empty()) return s;
    double sum = 0, mx = v[0];
    for (double x : v) { sum += x; mx = std::max(mx, x); }
    s.p50Ms = splash::Percentile(v, 0.50);
    s.p99Ms = splash::Percentile(v, 0.99);
    s.maxMs = mx;
    s.meanMs = sum / static_cast<double>(v.size());
    return s;
}

inline double Median(std::vector<double> v)
{
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return (n % 2) ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

template <class F>
inline double MedianBy(const std::vector<Record>& recs, F&& f)
{
    std::vector<double> v;
    v.reserve(recs.size());
    for (const Record& r : recs) v.push_back(static_cast<double>(f(r)));
    return Median(std::move(v));
}

inline std::vector<WaitIdleSiteRec> MergeWaitIdle(const std::vector<WaitIdleSiteRec>& in)
{
    std::map<std::pair<std::string, uint32_t>, WaitIdleSiteRec> m;
    for (const auto& s : in)
    {
        auto& d = m[{s.file, s.line}];
        if (d.count == 0) { d.file = s.file; d.function = s.function; d.line = s.line; }
        d.count += s.count;
        d.totalMs += s.totalMs;
        d.maxMs = std::max(d.maxMs, s.maxMs);
    }
    std::vector<WaitIdleSiteRec> out;
    for (auto& kv : m) out.push_back(std::move(kv.second));
    std::sort(out.begin(), out.end(), [](const WaitIdleSiteRec& a, const WaitIdleSiteRec& b) {
        if (a.count != b.count) return a.count > b.count;
        return a.totalMs > b.totalMs;
    });
    return out;
}

inline std::vector<AssetLoad> TopAssets(const std::vector<AssetLoad>& in, size_t n)
{
    std::map<std::pair<std::string, std::string>, AssetLoad> m;
    for (const auto& a : in)
    {
        auto& d = m[{a.kind, a.path}];
        if (d.path.empty()) { d.kind = a.kind; d.path = a.path; }
        d.ms += a.ms;
    }
    std::vector<AssetLoad> out;
    for (auto& kv : m) out.push_back(std::move(kv.second));
    std::sort(out.begin(), out.end(), [](const AssetLoad& a, const AssetLoad& b) { return a.ms > b.ms; });
    if (out.size() > n) out.resize(n);
    return out;
}

} // namespace dx12e::sceneswitch
