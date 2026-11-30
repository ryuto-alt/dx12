#pragma once
// ===========================================================================
// VolumetricFogMath.h — W2-C7 LS-05a（フォグ V2）の CPU 参照（GPU 不要。ヘッダのみ）。
//   shaders/fog/FogV2.hlsli の位相関数・時間フィルタの係数と同じ式。片方を直したら両方直す。
//   tests/fog_v2_math_test.cpp が性質（球面の積分 = 1、均質媒質の閉形式、係数の範囲）を固定する。
//
// 位相関数（version=2）: Henyey-Greenstein の 1 ローブではなく、HG と Draine の混合
//   p(cosθ) = (1 - w) * HG(cosθ; gHG) + w * Draine(cosθ; gD, α)
//   Jendersie & d'Eon「An Approximate Mie Scattering Function for Fog and Cloud Rendering」（SIGGRAPH 2023 Talks）が
//   示す、水滴の直径 d[µm] から 4 つの係数（gHG / gD / α / w）を決める近似式を使う。式から自作した（コードは写していない）。
//   どちらのローブも球面上の積分が 1 なので、w が [0,1] にある限り混合も 1（係数の近似が外れても正規化は壊れない）。
// ===========================================================================
#include <algorithm>
#include <cmath>

namespace dx12e::fogmath
{

inline constexpr double kPi = 3.14159265358979323846;

// 水滴の直径の有効範囲[µm]。近似式の当てはめの範囲（5〜50）。外は端へクランプする（d <= 1.67 で式が発散するため）。
inline constexpr float kDropletMinUm = 5.0f;
inline constexpr float kDropletMaxUm = 50.0f;

// Henyey-Greenstein（球面上の積分は 1）。cosθ = dot(-V, L)（V = froxel→カメラ / L = froxel→光）。
inline double HenyeyGreenstein(double c, double g)
{
    // 分母は (1-g)² + 2g(1-c)（= 1+g²-2gc と同じ。c≈1 での桁落ちを避ける）。
    // ★V1 の HenyeyGreenstein は d を 1e-4 で下から押さえている。g≈0.99（V2 の水滴の前方ローブ）では最小値 (1-g)² が 1e-4 を下回り、
    //   ピークが切られて積分が 0.7 へ落ちる。V2 は押さえを 1e-12 にする。
    const double g2 = g * g;
    const double omg = 1.0 - g;
    const double d  = (std::max)(omg * omg + 2.0 * g * (1.0 - c), 1e-12);
    return (1.0 - g2) / (4.0 * kPi * d * std::sqrt(d));
}

// Draine（2003）。p = (1-g²)/(4π (1 + α(1+2g²)/3)) * (1 + α cos²θ) / (1 + g² - 2g cosθ)^{3/2}（球面上の積分は 1）。
inline double Draine(double c, double g, double alpha)
{
    const double g2   = g * g;
    const double omg  = 1.0 - g;
    const double d    = (std::max)(omg * omg + 2.0 * g * (1.0 - c), 1e-12);
    const double norm = (1.0 - g2) / (4.0 * kPi * (1.0 + alpha * (1.0 + 2.0 * g2) / 3.0));
    return norm * (1.0 + alpha * c * c) / (d * std::sqrt(d));
}

struct MiePhaseParams
{
    float gHg  = 0.0f;   // HG ローブの非等方性（前方の鋭いピーク）
    float gD   = 0.0f;   // Draine ローブの非等方性
    float alpha = 0.0f;  // Draine ローブの後方の暈（glory / fogbow 側）の強さ
    float w    = 0.0f;   // Draine ローブの重み（0..1）
};

// 水滴の直径[µm] → 4 つの係数。d は [5, 50] へクランプ。
inline MiePhaseParams MiePhaseFromDiameter(float dUm)
{
    const double d = (std::min)((std::max)(static_cast<double>(dUm), static_cast<double>(kDropletMinUm)),
                                static_cast<double>(kDropletMaxUm));
    MiePhaseParams p;
    p.gHg   = static_cast<float>(std::exp(-0.0990567 / (d - 1.67154)));
    p.gD    = static_cast<float>(std::exp(-2.20679 / (d + 3.91029) - 0.428934));
    p.alpha = static_cast<float>(std::exp(3.62489 - 8.29288 / (d + 5.52825)));
    const double w = std::exp(-0.599085 / (d - 0.641583) - 0.665888);
    p.w     = static_cast<float>((std::min)((std::max)(w, 0.0), 1.0));
    return p;
}

inline double MiePhase(double c, const MiePhaseParams& p)
{
    return (1.0 - p.w) * HenyeyGreenstein(c, p.gHg) + p.w * Draine(c, p.gD, p.alpha);
}

// 位相関数の球面上の積分（軸対称なので 2π ∫ p(c) dc）。1 に近いほど正規化されている。
//   前方（c=1）の鋭いピーク（g≈0.99 の HG は幅 (1-g)² 程度）を取りこぼさないよう、c = 1 - 2 x^4 と置換して前方を細かく刻む（中点則 n 分割）。
template <class F>
inline double IntegrateSphere(F&& phase, int n = 400000)
{
    double s = 0.0;
    const double h = 1.0 / n;
    for (int i = 0; i < n; ++i)
    {
        const double x = (i + 0.5) * h;
        const double x3 = x * x * x;
        const double c = 1.0 - 2.0 * x3 * x;
        s += phase(c) * 8.0 * x3;
    }
    return 2.0 * kPi * s * h;
}

// 均質媒質・平行光・光の遮蔽なし・視線が長さ dist[m] の区間を通るときの単一散乱の閉形式（ボリュームの内側の入射 = 0）。
//   L = Es * σs * p(cosθ) * (1 - exp(-σt * dist)) / σt        （光の透過率は区間の中で 1 と置く）
inline double HomogeneousSingleScatter(double lightE, double sigmaS, double sigmaT, double phase, double dist)
{
    if (sigmaT <= 0.0) return 0.0;
    return lightE * sigmaS * phase * (1.0 - std::exp(-sigmaT * dist)) / sigmaT;
}

// 時間フィルタ: 履歴を μ ± γσ の箱へクランプする 1 チャンネル分（シェーダの FogClipHistory と同じ式）。
inline float ClipToBox(float hist, float mean, float sigma, float gamma)
{
    const float lo = mean - gamma * sigma;
    const float hi = mean + gamma * sigma;
    return (std::min)((std::max)(hist, lo), hi);
}

// 時間フィルタの混ぜ率（現フレームの比率）。base = 通常（Epic 0.05）。太陽が動いた / 色が変わった直後は burstFrames 残る間 0.5。
inline constexpr int   kTemporalBurstFrames = 4;
inline constexpr float kTemporalBurstBlend  = 0.5f;
inline constexpr float kSunMoveDegrees      = 0.5f;
inline constexpr float kSunColorChange      = 0.05f;
inline float TemporalBlend(float base, int burstFramesLeft)
{
    return burstFramesLeft > 0 ? (std::max)(base, kTemporalBurstBlend) : base;
}

// スライス数（Epic 128 / High 96 / それ以下 64）。PerfDegrade が 96 へ落とす値は kDegradedSlices。
inline constexpr int kSlicesEpic = 128, kSlicesHigh = 96, kSlicesLow = 64, kDegradedSlices = 96;

} // namespace dx12e::fogmath
