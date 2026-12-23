#pragma once
// ===========================================================================
// 品質の実行時の調整（「自動」の段が掛ける）。
//   ・上限（重さを抑える）と、引き上げ（余った GPU 時間を画質へ回す）の 2 種類。実際に使う値 = min(上限, max(シーンの値, 引き上げ))。
//   ・使っている機能の値だけを変える。OFF の機能は ON にしない。シーンファイルには書かない（別の GPU で開けば、その GPU の段になる）。
//   ・既定は全項目「調整なし」= 何も変えない（「自動」を選ばなければ、絵は 1 ビットも変わらない）。
//   ・値の正は budgets/quality_presets.json の auto.tiers[].tune（renderer/QualityAuto.h が読む）。ここに数値を書かない。
//   欄を足すとき: ここへ欄を 1 行 + 下の関数に 1 行（または読む側で ActiveQualityTuning() を見る）+ gen_budgets.mjs の TUNE_KEYS。
//   ヘッダのみ・軽い（どのパスからも include してよい）。読み書きはメインスレッドだけ。
// ===========================================================================
#include <algorithm>
#include <cstdint>
#include <limits>

namespace dx12e
{

struct QualityTuning
{
    // ---- 上限 ----
    float rtReflectMaxRoughness = (std::numeric_limits<float>::max)();   // RT 反射を撃つ粗さ
    bool  rtReflectHalfRes      = false;                                 // true = RT 反射を必ず半解像度にする
    float ddgiBudgetMs          = (std::numeric_limits<float>::max)();   // DDGI の更新に使う GPU 時間
    int   fogSlices             = (std::numeric_limits<int>::max)();     // 体積フォグ V2 の奥行きの分割
    int   cloudSteps            = (std::numeric_limits<int>::max)();     // 雲のレイマーチの歩数
    int   dlssQuality           = 0;                                     // これより高い品質にしない（upscale::DlssQuality の値。0 = DLAA が最高）
    // ---- 引き上げ ----
    bool  rtReflectFullRes      = false;                                 // true = RT 反射をフル解像度にする（rtReflectHalfRes が優先）
    float ddgiBudgetMinMs       = 0.0f;
    int   fogSlicesMin          = 0;
    int   cloudStepsMin         = 0;
    int   dlssQualityMin        = (std::numeric_limits<int>::max)();     // 最低でもこの品質にする（値が小さいほど高品質）

    // ---- 出力の大きさで決める ----
    int   dlaaMaxPixels         = 0;                                     // > 0 のとき、出力の画素数がこれ以下なら DLAA、超えたら Quality まで（Balanced 以下を選んでいれば触らない）

    bool operator==(const QualityTuning&) const = default;
};

inline QualityTuning& ActiveQualityTuning()
{
    static QualityTuning tuning;
    return tuning;
}

namespace qualitytuning
{
inline int FogSlices(int v)   { const QualityTuning& q = ActiveQualityTuning(); return (std::min)((std::max)(v, q.fogSlicesMin), q.fogSlices); }
inline int CloudSteps(int v)  { const QualityTuning& q = ActiveQualityTuning(); return (std::min)((std::max)(v, q.cloudStepsMin), q.cloudSteps); }
inline int DlssQuality(int v) { const QualityTuning& q = ActiveQualityTuning(); return (std::max)((std::min)(v, q.dlssQualityMin), q.dlssQuality); }
// DLSS の品質は必ずこちらで決める。out = アップスケールの出力。内部解像度（ComputeRenderSizes）と機能の作成・評価（m_postW / m_postH）が
// 同じ出力を渡せば必ず同じ品質になる。食い違うと、機能の寸法が合わず毎フレーム作り直しになる。
inline int DlssQuality(int v, std::uint32_t outW, std::uint32_t outH)
{
    const int maxPixels = ActiveQualityTuning().dlaaMaxPixels;
    if (maxPixels > 0 && v <= 1) v = (static_cast<std::uint64_t>(outW) * outH <= static_cast<std::uint64_t>(maxPixels)) ? 0 : 1;
    return DlssQuality(v);
}

// RtSettings / DdgiSettings（型を引き込まないためテンプレート）。
template <class RtS> RtS Rt(RtS s)
{
    const QualityTuning& q = ActiveQualityTuning();
    s.reflectionMaxRoughness = (std::min)(s.reflectionMaxRoughness, q.rtReflectMaxRoughness);
    s.reflectionHalfRes      = (s.reflectionHalfRes && !q.rtReflectFullRes) || q.rtReflectHalfRes;
    return s;
}
template <class DdgiS> DdgiS Ddgi(DdgiS s)
{
    const QualityTuning& q = ActiveQualityTuning();
    s.budgetMs = (std::min)((std::max)(s.budgetMs, q.ddgiBudgetMinMs), q.ddgiBudgetMs);
    return s;
}
} // namespace qualitytuning

} // namespace dx12e
