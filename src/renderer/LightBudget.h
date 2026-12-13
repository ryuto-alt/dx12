#pragma once

// LightBudget.h — ライト収集の「効かないライトを数えない」判定と、上限超過の警告を 1 回だけ出す状態。
// ヘッダオンリー・GPU 非依存（tests/light_budget_test.cpp）。
//
// 背景: 明るさ 0 や range 0 のライトも配列と上限（合計 kMaxSceneLights / 副ビュー 64 灯）の枠を使っていたため、
//       効かないライトが増えただけで本物のライトが捨てられ、絵が真っ暗になった（MidnightLive: テレビの映像）。

#include "core/Types.h"

#include <algorithm>
#include <cmath>

namespace dx12e
{
namespace lightbudget
{

// ライトが絵に効くか。false なら収集しない（配列にも上限の数にも入れない）。
//   color × intensity の全成分が 0（絶対値の最大が 0）/ range が 0 以下 / NaN・Inf は効かない扱い。
//   負の明るさは「暗くするライト」としてあり得るので捨てない。
inline bool IsLightEffective(float r, float g, float b, float intensity, float range)
{
    if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b) || !std::isfinite(intensity) || !std::isfinite(range))
        return false;
    if (!(range > 0.0f)) return false;
    const float m = (std::max)({std::fabs(r), std::fabs(g), std::fabs(b)}) * std::fabs(intensity);
    return m > 0.0f;
}

// 上限超過の警告を「種類ごとに 1 回だけ」出すための状態。毎フレーム Update に捨てた数を渡す。
//   超過が出たフレームで 1 回だけ true。超過が kRearmFrames 連続で無くなったら再び警告できる
//   （シーンを替えて別の超過が出たときに気付けるように。ちらつきで毎フレーム出さないための猶予）。
struct OnceWarn
{
    static constexpr u32 kRearmFrames = 600;
    bool warned = false;
    u32  okFrames = 0;

    bool Update(u32 dropped)
    {
        if (dropped == 0)
        {
            if (warned && ++okFrames >= kRearmFrames) { warned = false; okFrames = 0; }
            return false;
        }
        okFrames = 0;
        if (warned) return false;
        warned = true;
        return true;
    }
};

} // namespace lightbudget
} // namespace dx12e
