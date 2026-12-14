#pragma once
// ===========================================================================
// D5-3: ウォッチパネルの純ロジック（ImGui / registry 不要でテストできる）。
//   * 値の履歴（直近 kWindowSec 秒。小さなグラフ用）
//   * 範囲外の判定（入ったときだけ 1 回「出た」と言う＝再開しても毎フレーム止まり続けない）
//   * "Transform.position.y" のような道筋の分解
// ===========================================================================
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <deque>
#include <optional>
#include <string>
#include <string_view>

namespace dx12e::watch
{

constexpr double kWindowSec  = 10.0;
constexpr std::size_t kMaxSamples = 2400;   // 10 秒 x 240fps の余裕

struct Sample { double t = 0.0; double v = 0.0; };

// 直近 kWindowSec 秒だけ持つ履歴。t は単調増加（シミュレーションが進んだ秒の積算）を前提にする。
class Series
{
public:
    void Push(double t, double v)
    {
        if (!std::isfinite(v)) v = 0.0;
        if (!m_s.empty() && t < m_s.back().t) m_s.clear();   // 時間が戻った（Play のやり直し）
        m_s.push_back({ t, v });
        while (!m_s.empty() && t - m_s.front().t > kWindowSec) m_s.pop_front();
        while (m_s.size() > kMaxSamples) m_s.pop_front();
    }
    void Clear() { m_s.clear(); }
    bool Empty() const { return m_s.empty(); }
    std::size_t Size() const { return m_s.size(); }
    const std::deque<Sample>& samples() const { return m_s; }

    // グラフの縦軸の範囲。全部同じ値なら中心に幅 1 を作る（0 割りと潰れを避ける）。
    bool MinMax(double& lo, double& hi) const
    {
        if (m_s.empty()) return false;
        lo = hi = m_s.front().v;
        for (const Sample& s : m_s) { if (s.v < lo) lo = s.v; if (s.v > hi) hi = s.v; }
        if (hi - lo < 1e-9) { lo -= 0.5; hi += 0.5; }
        return true;
    }
private:
    std::deque<Sample> m_s;
};

// 範囲外で一時停止の設定。
struct RangeCond
{
    bool   enabled = false;
    double lo = 0.0, hi = 1.0;
    bool   wasOut = false;     // 前回の判定（入→出の瞬間だけ発火するための記憶）

    bool IsOut(double v) const { return v < lo || v > hi; }

    // 値を 1 つ与える。「範囲内 → 範囲外」へ変わった瞬間だけ true（一時停止を 1 回だけ要求する）。
    bool Update(double v)
    {
        if (!enabled) { wasOut = false; return false; }
        const bool out = IsOut(v);
        const bool fire = out && !wasOut;
        wasOut = out;
        return fire;
    }
};

// "Transform.position.y" → comp="Transform" field="position" sub=1。"Light.intensity" → sub=-1。
// sub は末尾が x/y/z/w のときだけ（フィールド名そのものが x のときはここでは扱わない＝meta の Vec3 の分解専用）。
struct ParsedPath { std::string comp, field; int sub = -1; bool ok = false; };

inline ParsedPath ParsePath(std::string_view path)
{
    ParsedPath r;
    const std::size_t d1 = path.find('.');
    if (d1 == std::string_view::npos || d1 == 0) return r;
    r.comp = std::string(path.substr(0, d1));
    std::string_view rest = path.substr(d1 + 1);
    const std::size_t d2 = rest.find('.');
    if (d2 == std::string_view::npos) { r.field = std::string(rest); r.ok = !r.field.empty(); return r; }
    r.field = std::string(rest.substr(0, d2));
    const std::string_view sub = rest.substr(d2 + 1);
    if (r.field.empty() || sub.size() != 1) return r;
    switch (sub[0]) { case 'x': r.sub = 0; break; case 'y': r.sub = 1; break; case 'z': r.sub = 2; break; case 'w': r.sub = 3; break; default: return r; }
    r.ok = true;
    return r;
}

// 数値の表示（桁を揃えすぎない）。整数に近ければ整数、それ以外は有効数字 4 桁くらい。
inline std::string FormatValue(double v)
{
    char b[48];
    if (!std::isfinite(v)) return "nan";
    if (std::fabs(v - std::round(v)) < 1e-9 && std::fabs(v) < 1e9) std::snprintf(b, sizeof(b), "%.0f", v);
    else if (std::fabs(v) >= 1000.0) std::snprintf(b, sizeof(b), "%.1f", v);
    else std::snprintf(b, sizeof(b), "%.4g", v);
    return b;
}

} // namespace dx12e::watch
