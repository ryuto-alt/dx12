#pragma once
// ===========================================================================
// UnoDrt — Uno の Display Rendering Transform（トーンマッパ ID 7）。CPU の純関数（標準ライブラリのみ）。
// ---------------------------------------------------------------------------
// ACES 2.0 Output Transform の公開文書（docs.acescentral.com の Technical Details: Rendering Overview /
// Tone Mapping / Chroma Compression / Gamut Compression / White Limiting）の考え方に沿った**自作**の実装。
// aces-output の CTL や OCIO のコードは写していない。式の出典:
//   ・トーンスケール = 文書「Tone Mapping」の Michaelis–Menten 型（ピーク輝度だけから制御値を出す）。
//     文書の表（100nit で 0.18 → 10.000 / 1.0 → 45.757 / 2.0 → 63.988nit、1000nit で 14.512 / 106.564 / 205.783nit）と一致することをテストで確かめる。
//   ・色の座標 JMh = Hellwig 2022（CAM16 系）を簡略化したもの: 順応は CAM16 の行列で完全順応（D65）、錐体の圧縮は
//     F_L の冪 0.42、背景比 0.2、周囲は average。a / b の補正項（e_t、N_c、N_bb）は省く。
//   ・J のトーンスケール → M を A（無彩色応答）の比で縮める（相対的な彩度を保つ）→ (J, M) 平面でガマットへ圧縮
//     （色相 h と J を固定して M を二分探索。文書のガマット圧縮の「J 一定で M だけ縮める」と同じ向き）。
//   ・白の制限 = 表示のピークで J をクリップ（無彩色軸は常にガマット内なので、明るい高彩度色は白へ抜ける）。
// 入力 = AP1（ACEScg）のリニア（0.18 = 中間灰）。出力 = 表示のリニア Rec.709（nit / 100。100nit のピークで白 = 1.0）。
// 表示の符号化は含めない（符号化は Combine-LUT の EncodeForDisplay だけ）。
// ===========================================================================
#include <cstdint>
#include <vector>

namespace dx12e::drt
{

inline constexpr int kTableSize = 65;   // DRT 表の一辺（入力は AP1 のリニアを Combine-LUT と同じシェーパーで符号化した値）

struct Tonescale
{
    double n = 100.0;      // ピーク輝度 [nit]
    double g = 1.15, t1 = 0.04;
    double m2 = 1.0, s2 = 1.0;
};
Tonescale MakeTonescale(double peakNits);
// Y = 0.18 が中間灰のシーン輝度 → 表示輝度 [nit]
double TonescaleNits(const Tonescale& ts, double y);

class Drt
{
public:
    explicit Drt(double peakNits);
    // ap1: AP1 のリニア 3 要素 → 表示のリニア Rec.709（nit / 100）
    void Eval(const double ap1[3], double out[3]) const;
    double PeakNormalized() const { return m_peak; }
    const Tonescale& GetTonescale() const { return m_ts; }

    // 無彩色軸の J ↔ Y（シーン輝度。1.0 = 基準白）。テスト・ツール用
    static double NeutralJ(double y);
    static double NeutralY(double j);

private:
    Tonescale m_ts;
    double m_peak = 1.0;   // peakNits / 100
};

// 65³ の表（RGBA float。x = R が最速、次が G、次が B。A = 1）。size^3 * 4 要素。threads <= 0 なら論理コア数（最大 8）
std::vector<float> BuildTable(double peakNits, int size = kTableSize, int threads = 0);

uint16_t FloatToHalf(float f);

}  // namespace dx12e::drt
