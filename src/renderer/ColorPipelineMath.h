#pragma once
// ===========================================================================
// ColorPipelineMath — Combine-LUT（W3-B4 / B5）の CPU 基準。ヘッダオンリー・標準ライブラリのみ。
// ---------------------------------------------------------------------------
// shaders/post/ColorShaper.hlsli / ColorGrading.hlsli / CombineLut.hlsl は**この式の写し**。
// 片方を直したら両方直すこと（PhotometricMath.h と Tonemap.hlsli と同じ流儀）。tests/color_pipeline_test.cpp が
// 純関数を検証し、tests/tonemap_gpu_test.cpp が HLSL の LUT を GPU で作って、ここの解析式と突き合わせる。
//
// 並び（1 画素。入力 = 露出を掛けた後のリニア Rec.709 = uber のシーン色）:
//   ① 白の補正 / 色温度（Kelvin。Bradford の CAT。リニア Rec.709 の 3x3）
//   ② Rec.709 → AP1（ACEScg）
//   ③ ColorCorrect（UE と同じ式。Shadows / Midtones / Highlights の 3 領域 × Global）
//   ④ AP1 → トーンマッパの入力空間 → トーンマップ（ID 0〜7）→ 表示の符号化
// 3D LUT（32³ RGBA16F）はこの全部を 1 つの関数にして、シェーパー空間の格子点で評価したもの。
//
// 色温度の式の出典: Kang et al. 2002「Design of Advanced Color Temperature Control System for HDTV Applications」
//   （Planck 軌跡の xy の三次式。1667〜25000K）、CIE の昼光軌跡（D 系列。4000〜25000K）、Bradford の CAT。
//   どれも公開された式で、数値は文献のもの。
// ===========================================================================
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace dx12e::color
{

using Mat3 = std::array<double, 9>;   // 行優先: m[3*row + col]。列ベクトルに左から掛ける（out = M * in）
struct V3 { double x = 0, y = 0, z = 0; };

inline V3 Mul(const Mat3& m, V3 v)
{
    return { m[0] * v.x + m[1] * v.y + m[2] * v.z,
             m[3] * v.x + m[4] * v.y + m[5] * v.z,
             m[6] * v.x + m[7] * v.y + m[8] * v.z };
}
inline Mat3 Mul(const Mat3& a, const Mat3& b)
{
    Mat3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r[3 * i + j] = a[3 * i + 0] * b[0 + j] + a[3 * i + 1] * b[3 + j] + a[3 * i + 2] * b[6 + j];
    return r;
}
inline Mat3 Inverse(const Mat3& m)
{
    const double a = m[0], b = m[1], c = m[2], d = m[3], e = m[4], f = m[5], g = m[6], h = m[7], i = m[8];
    const double A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    const double det = a * A + b * B + c * C;
    const double id = 1.0 / det;
    return { A * id, -(b * i - c * h) * id, (b * f - c * e) * id,
             B * id, (a * i - c * g) * id, -(a * f - c * d) * id,
             C * id, -(a * h - b * g) * id, (a * e - b * d) * id };
}
inline constexpr Mat3 kIdentity3 = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };

// ---- 色空間の行列（tools/color/agx_matrices.py と同じ原色・白色点から導出した値）-----------------
// Rec.709（D65）→ XYZ
inline constexpr Mat3 kRec709ToXyz = { 0.4124564, 0.3575761, 0.1804375,
                                       0.2126729, 0.7151522, 0.0721750,
                                       0.0193339, 0.1191920, 0.9503041 };
// Rec.709（D65）→ AP1（ACEScg。D60。Bradford で適応済み）。shaders/post/Tonemap.hlsli の kAp0ToAp1 * kSrgbToAp0 と同じ
inline constexpr Mat3 kRec709ToAp1 = {  0.613097402338, 0.339523146239, 0.047379451323,
                                         0.070193722514, 0.916353878972, 0.013452398515,
                                         0.020615592887, 0.109569772923, 0.869814634190 };
inline constexpr Mat3 kAp1ToRec709 = {  1.7050509927, -0.6217921207, -0.0832588720,
                                        -0.1302564175,  1.1408047366, -0.0105483191,
                                        -0.0240033568, -0.1289689761,  1.1529723329 };
inline constexpr V3 kAp1Y = { 0.2722287168, 0.6740817658, 0.0536895174 };   // AP1 の輝度係数

inline double Luma709(V3 c) { return 0.2126729 * c.x + 0.7151522 * c.y + 0.0721750 * c.z; }
inline double LumaAp1(V3 c) { return kAp1Y.x * c.x + kAp1Y.y * c.y + kAp1Y.z * c.z; }

// ---- シェーパー（Combine-LUT の入力軸。shaders/post/ColorShaper.hlsli と同じ）-------------------
// lin(u) = 0.18 * 2^((u - 0.5) * 22) - c,  c = 0.18 * 2^-11（u = 0 がちょうど 0。上端 u = 1 は約 368.6）
inline constexpr double kShaperMid   = 0.18;
inline constexpr double kShaperStops = 22.0;
inline constexpr double kShaperC     = 0.18 / 2048.0;
inline constexpr int    kLutSize     = 48;   // Combine-LUT の一辺（ColorShaper.hlsli の COMBINE_LUT_SIZE / CombineLutPass.cpp の kLutSize と同じ）

inline double ShaperToLinear(double u) { return kShaperMid * std::exp2((u - 0.5) * kShaperStops) - kShaperC; }
inline double LinearToShaper(double x)
{
    x = (std::max)(x, 0.0);
    return std::log2((x + kShaperC) / kShaperMid) / kShaperStops + 0.5;
}
// u（0..1）→ LUT のテクスチャ座標（テクセルの中心を u = i/(N-1) に合わせる）
inline double ShaperToLutCoord(double u, int n = kLutSize) { return u * (n - 1.0) / n + 0.5 / n; }

// ---- 色温度（Kelvin）-------------------------------------------------------------------------
struct Xy { double x = 0, y = 0; };
inline constexpr Xy kD65 = { 0.3127, 0.3290 };

inline double ClampKelvin(double t) { return (std::min)((std::max)(t, 1500.0), 25000.0); }

// Planck 軌跡（Kang 2002 の三次式。1667〜25000K。範囲外は端へ丸める）
inline Xy PlanckXy(double t)
{
    t = (std::min)((std::max)(t, 1667.0), 25000.0);
    const double t2 = t * t, t3 = t2 * t;
    Xy r;
    if (t <= 4000.0)
        r.x = -0.2661239e9 / t3 - 0.2343589e6 / t2 + 0.8776956e3 / t + 0.179910;
    else
        r.x = -3.0258469e9 / t3 + 2.1070379e6 / t2 + 0.2226347e3 / t + 0.240390;
    const double x = r.x, x2 = x * x, x3 = x2 * x;
    if (t <= 2222.0)
        r.y = -1.1063814 * x3 - 1.34811020 * x2 + 2.18555832 * x - 0.20219683;
    else if (t <= 4000.0)
        r.y = -0.9549476 * x3 - 1.37418593 * x2 + 2.09137015 * x - 0.16748867;
    else
        r.y = 3.0817580 * x3 - 5.87338670 * x2 + 3.75112997 * x - 0.37001483;
    return r;
}

// CIE 昼光軌跡（D 系列。4000〜25000K）
inline Xy DaylightXy(double t)
{
    t = (std::min)((std::max)(t, 4000.0), 25000.0);
    const double t2 = t * t, t3 = t2 * t;
    Xy r;
    if (t <= 7000.0)
        r.x = -4.6070e9 / t3 + 2.9678e6 / t2 + 0.09911e3 / t + 0.244063;
    else
        r.x = -2.0064e9 / t3 + 1.9018e6 / t2 + 0.24748e3 / t + 0.237040;
    r.y = -3.000 * r.x * r.x + 2.870 * r.x - 0.275;
    return r;
}

// 軌跡上の点。T < 4000K は Planck、T >= 5000K は昼光、その間は滑らかに混ぜる（4000K で段差を出さないため）
inline Xy LocusXy(double t)
{
    t = ClampKelvin(t);
    if (t < 4000.0) return PlanckXy(t);
    const Xy d = DaylightXy(t);
    if (t >= 5000.0) return d;
    // 4000〜5000K は Planck から昼光へ滑らかに移す
    const double k = (t - 4000.0) / 1000.0, w = k * k * (3.0 - 2.0 * k);
    const Xy pT = PlanckXy(t);
    return { pT.x + (d.x - pT.x) * w, pT.y + (d.y - pT.y) * w };
}

// CIE 1960 UCS（等色差に近い。Tint のずらしに使う）
inline void XyToUv(Xy c, double& u, double& v)
{
    const double d = -2.0 * c.x + 12.0 * c.y + 3.0;
    u = 4.0 * c.x / d; v = 6.0 * c.y / d;
}
inline Xy UvToXy(double u, double v)
{
    const double d = 2.0 * u - 8.0 * v + 4.0;
    return { 3.0 * u / d, 2.0 * v / d };
}

inline constexpr double kTintScaleUv = 0.05;   // tint = ±1 での uv のずれ（Duv）
inline constexpr double kWbReferenceK = 6500.0;

// 軌跡 + Tint（-1..1。正 = マゼンタ側 = 軌跡の下）
inline Xy WhitePoint(double tempK, double tint)
{
    const Xy base = LocusXy(tempK);
    if (tint == 0.0) return base;
    const Xy a = LocusXy(tempK * 0.98), b = LocusXy(tempK * 1.02);
    double ua, va, ub, vb, u0, v0;
    XyToUv(a, ua, va); XyToUv(b, ub, vb); XyToUv(base, u0, v0);
    double tu = ub - ua, tv = vb - va;
    const double len = std::sqrt(tu * tu + tv * tv);
    if (len < 1e-12) return base;
    tu /= len; tv /= len;
    double nu = -tv, nv = tu;
    if (nv > 0.0) { nu = -nu; nv = -nv; }   // マゼンタ = v が小さい側
    return UvToXy(u0 + nu * kTintScaleUv * tint, v0 + nv * kTintScaleUv * tint);
}

inline V3 XyToXyz(Xy c) { return { c.x / c.y, 1.0, (1.0 - c.x - c.y) / c.y }; }

// Bradford の CAT（XYZ → XYZ）。src の白を dst の白へ写す
inline Mat3 BradfordCat(Xy src, Xy dst)
{
    const Mat3 m = { 0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296 };
    const V3 s = Mul(m, XyToXyz(src)), d = Mul(m, XyToXyz(dst));
    const Mat3 diag = { d.x / s.x, 0, 0, 0, d.y / s.y, 0, 0, 0, d.z / s.z };
    return Mul(Inverse(m), Mul(diag, m));
}

enum WbMode : int
{
    kWbCorrect     = 0,   // 白の補正: 「T の光で撮った白」を中立へ（UE の既定の White Balance）
    kWbColorTemp   = 1,   // 色温度: 中立を T の白へ（UE の Color Temperature）
};

// リニア Rec.709 の 3x3。6500K / Tint 0 は厳密に恒等
inline Mat3 WhiteBalanceMatrix709(int mode, double tempK, double tint)
{
    if (ClampKelvin(tempK) == kWbReferenceK && tint == 0.0) return kIdentity3;
    const Xy ref = LocusXy(kWbReferenceK);
    const Xy target = WhitePoint(tempK, tint);
    const Mat3 cat = (mode == kWbColorTemp) ? BradfordCat(ref, target) : BradfordCat(target, ref);
    return Mul(Inverse(kRec709ToXyz), Mul(cat, kRec709ToXyz));
}

// ---- ColorCorrect（UE と同じ式。AP1 上）-----------------------------------------------------
struct CcRegion
{
    V3 sat{1, 1, 1}, con{1, 1, 1}, gam{1, 1, 1}, gain{1, 1, 1}, off{0, 0, 0};
};
struct GradeParams
{
    CcRegion global, shadows, midtones, highlights;
    double shadowsMax = 0.09, highlightsMin = 0.5, highlightsMax = 1.0;
};

// 領域の値に Global を掛け合わせる（Offset だけ足す）
inline CcRegion CombineRegion(const CcRegion& g, const CcRegion& r)
{
    auto mulv = [](V3 a, V3 b) { return V3{ a.x * b.x, a.y * b.y, a.z * b.z }; };
    CcRegion o;
    o.sat = mulv(g.sat, r.sat); o.con = mulv(g.con, r.con); o.gam = mulv(g.gam, r.gam); o.gain = mulv(g.gain, r.gain);
    o.off = { g.off.x + r.off.x, g.off.y + r.off.y, g.off.z + r.off.z };
    return o;
}

inline double Smoothstep(double e0, double e1, double x)
{
    if (e1 <= e0) return x >= e1 ? 1.0 : 0.0;
    const double t = (std::min)((std::max)((x - e0) / (e1 - e0), 0.0), 1.0);
    return t * t * (3.0 - 2.0 * t);
}

inline double CcChannel(double v, double luma, double sat, double con, double gam, double gain, double off)
{
    v = (std::max)(0.0, luma + (v - luma) * sat);                       // 彩度
    v = std::pow((std::max)(v / 0.18, 1e-30), con) * 0.18;              // コントラスト（中間灰 0.18 を軸。HLSL の pow(0, 0) = NaN を避けるため下限を置く）
    v = std::pow(v, 1.0 / (std::max)(gam, 1e-4));                       // ガンマ
    return v * gain + off;                                              // ゲイン / オフセット
}
inline V3 ColorCorrect(V3 c, const CcRegion& r)
{
    const double luma = LumaAp1(c);
    return { CcChannel(c.x, luma, r.sat.x, r.con.x, r.gam.x, r.gain.x, r.off.x),
             CcChannel(c.y, luma, r.sat.y, r.con.y, r.gam.y, r.gain.y, r.off.y),
             CcChannel(c.z, luma, r.sat.z, r.con.z, r.gam.z, r.gain.z, r.off.z) };
}

struct RegionWeights { double s, m, h; };
inline RegionWeights ShadowMidHighWeights(double luma, const GradeParams& p)
{
    const double ws = 1.0 - Smoothstep(0.0, p.shadowsMax, luma);
    const double wh = Smoothstep(p.highlightsMin, p.highlightsMax, luma);
    return { ws, 1.0 - ws - wh, wh };
}

// AP1 のシーン色 → グレーディング後の AP1
inline V3 GradeAp1(V3 c, const GradeParams& p)
{
    const RegionWeights w = ShadowMidHighWeights(LumaAp1(c), p);
    const V3 s = ColorCorrect(c, CombineRegion(p.global, p.shadows));
    const V3 m = ColorCorrect(c, CombineRegion(p.global, p.midtones));
    const V3 h = ColorCorrect(c, CombineRegion(p.global, p.highlights));
    return { s.x * w.s + m.x * w.m + h.x * w.h,
             s.y * w.s + m.y * w.m + h.y * w.h,
             s.z * w.s + m.z * w.m + h.z * w.h };
}

// ---- 従来のトーンマップ（ID 0 / 1 / 2）の CPU 写し（PostProcess.hlsl の ACESFilm / TonemapAgX / ToneMapGamma）-----
inline double Sat01(double x) { return (std::min)((std::max)(x, 0.0), 1.0); }

inline double SrgbOetf(double x)
{
    x = Sat01(x);
    return x <= 0.0031308 ? 12.92 * x : 1.055 * std::pow(x, 1.0 / 2.4) - 0.055;
}
inline V3 SrgbOetf(V3 c) { return { SrgbOetf(c.x), SrgbOetf(c.y), SrgbOetf(c.z) }; }

inline double AcesFilmCh(double x)
{
    const double a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return Sat01((x * (a * x + b)) / (x * (c * x + d) + e));
}

inline V3 AgxPolynomial(V3 v)
{
    auto f = [](double x)
    {
        const double x2 = x * x, x4 = x2 * x2;
        return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232;
    };
    return { f(v.x), f(v.y), f(v.z) };
}
inline constexpr double kAgxMinEv = -12.47393, kAgxMaxEv = 4.026069;

// 既存の ID 1（Wrensch のフィット。ガンマ空間の値を返す）
inline V3 AgxMinimalDisplay(V3 c)
{
    const Mat3 agx = { 0.842479062253094, 0.0784335999999992, 0.0792237451477643,
                       0.0423282422610123, 0.878468636469772, 0.0791661274605434,
                       0.0423756549057051, 0.0784336, 0.879142973793104 };
    const Mat3 inv = { 1.19687900512017, -0.0980208811401368, -0.0990297440797205,
                       -0.0528968517574562, 1.15190312990417, -0.0989611768448433,
                       -0.0529716355144438, -0.0980434501171241, 1.15107367264116 };
    V3 v = Mul(agx, V3{ (std::max)(c.x, 0.0), (std::max)(c.y, 0.0), (std::max)(c.z, 0.0) });
    auto enc = [](double x) { return ((std::min)((std::max)(std::log2(x), kAgxMinEv), kAgxMaxEv) - kAgxMinEv) / (kAgxMaxEv - kAgxMinEv); };
    v = { enc(v.x), enc(v.y), enc(v.z) };
    v = AgxPolynomial(v);
    v = Mul(inv, v);
    return { Sat01(v.x), Sat01(v.y), Sat01(v.z) };
}

// ---- AgX 完全版（ID 6）-----------------------------------------------------------------------
// 作業空間 = Rec.2020。inset / outset は「原色ごとの縮小量と回転角」から導出する（tools/color/agx_matrices.py と同じ式）。
// 導出: 原色を白色点（D65）の方へ s だけ縮め、白色点まわりに θ 度回した原色の RGB→XYZ を N とすると、
//        inset = inv(M2020) * N（2020 の座標で「値をより小さい色域の座標とみなす」＝彩度を落とす）。
//        outset = inv(inv(M2020) * N_out)（outset のパラメータで同じ作りをして逆行列）。
struct AgxPrimaryParams { double scale[3]; double rotateDeg[3]; };
// ★値は Uno 自作の選び方（第三者の AgX の行列・パラメータは使っていない）。tools/color/agx_matrices.py の INSET / OUTSET と同じにすること。
inline constexpr AgxPrimaryParams kAgxInset  = { { 0.12, 0.12, 0.12 }, { 2.0, -1.0, 3.0 } };
inline constexpr AgxPrimaryParams kAgxOutset = { { 0.10, 0.10, 0.10 }, { -1.5, 0.8, -2.0 } };

inline Mat3 RgbToXyzFromPrimaries(const Xy prim[3], Xy white)
{
    const V3 r = XyToXyz(prim[0]), g = XyToXyz(prim[1]), b = XyToXyz(prim[2]);
    const Mat3 cols = { r.x, g.x, b.x, r.y, g.y, b.y, r.z, g.z, b.z };
    const V3 s = Mul(Inverse(cols), XyToXyz(white));
    return { r.x * s.x, g.x * s.y, b.x * s.z, r.y * s.x, g.y * s.y, b.y * s.z, r.z * s.x, g.z * s.y, b.z * s.z };
}
inline Mat3 Rec2020ToXyz()
{
    const Xy p[3] = { { 0.708, 0.292 }, { 0.170, 0.797 }, { 0.131, 0.046 } };
    return RgbToXyzFromPrimaries(p, kD65);
}
inline Mat3 AgxScaledRgbToXyz(const AgxPrimaryParams& a)
{
    const Xy base[3] = { { 0.708, 0.292 }, { 0.170, 0.797 }, { 0.131, 0.046 } };
    Xy p[3];
    for (int i = 0; i < 3; ++i)
    {
        const double dx = (base[i].x - kD65.x) * (1.0 - a.scale[i]);
        const double dy = (base[i].y - kD65.y) * (1.0 - a.scale[i]);
        const double th = a.rotateDeg[i] * 3.14159265358979323846 / 180.0;
        p[i] = { kD65.x + std::cos(th) * dx - std::sin(th) * dy, kD65.y + std::sin(th) * dx + std::cos(th) * dy };
    }
    return RgbToXyzFromPrimaries(p, kD65);
}
// 2020 座標どうしの inset / outset 行列
inline Mat3 AgxInset2020() { return Mul(Inverse(Rec2020ToXyz()), AgxScaledRgbToXyz(kAgxInset)); }
inline Mat3 AgxOutset2020() { return Inverse(Mul(Inverse(Rec2020ToXyz()), AgxScaledRgbToXyz(kAgxOutset))); }
// リニア Rec.709 → inset 後の 2020 座標 / outset 後の 2020 座標 → リニア Rec.709（シェーダが持つ行列）
inline Mat3 AgxSrgbToInset() { return Mul(AgxInset2020(), Mul(Inverse(Rec2020ToXyz()), kRec709ToXyz)); }
inline Mat3 AgxOutsetToSrgb() { return Mul(Inverse(kRec709ToXyz), Mul(Rec2020ToXyz(), AgxOutset2020())); }

// ASC CDL（slope / offset / power / saturation）。look = 0 Base / 1 Punchy / 2 Golden（Blender の AgX の look と同じ値）
struct AgxLook { V3 slope, offset, power; double sat; };
inline AgxLook AgxLookParams(int look)
{
    switch (look)
    {
    case 1:  return { { 1, 1, 1 }, { 0, 0, 0 }, { 1.35, 1.35, 1.35 }, 1.4 };
    case 2:  return { { 1.0, 0.9, 0.5 }, { 0, 0, 0 }, { 0.8, 0.8, 0.8 }, 1.3 };
    default: return { { 1, 1, 1 }, { 0, 0, 0 }, { 1, 1, 1 }, 1.0 };
    }
}

// ID 6。入力 = リニア Rec.709、出力 = 表示のリニア Rec.709（符号化の前）
inline V3 AgxFullDisplayLinear(V3 c, int look)
{
    static const Mat3 kIn = AgxSrgbToInset();
    static const Mat3 kOut = AgxOutsetToSrgb();
    V3 v = Mul(kIn, V3{ (std::max)(c.x, 0.0), (std::max)(c.y, 0.0), (std::max)(c.z, 0.0) });
    auto enc = [](double x) { return ((std::min)((std::max)(std::log2((std::max)(x, 1e-10)), kAgxMinEv), kAgxMaxEv) - kAgxMinEv) / (kAgxMaxEv - kAgxMinEv); };
    v = AgxPolynomial({ enc(v.x), enc(v.y), enc(v.z) });
    const AgxLook l = AgxLookParams(look);
    if (look != 0)
    {
        auto cdl = [&](double x, double s, double o, double p) { return std::pow((std::max)(x * s + o, 0.0), p); };
        v = { cdl(v.x, l.slope.x, l.offset.x, l.power.x), cdl(v.y, l.slope.y, l.offset.y, l.power.y), cdl(v.z, l.slope.z, l.offset.z, l.power.z) };
        const double y = Luma709(v);
        v = { y + (v.x - y) * l.sat, y + (v.y - y) * l.sat, y + (v.z - y) * l.sat };
    }
    v = Mul(kOut, V3{ (std::max)(v.x, 0.0), (std::max)(v.y, 0.0), (std::max)(v.z, 0.0) });
    // ガンマ 2.2 のエンコードをリニアへ戻す（AgX の S 字の出力は 2.2 の見た目の空間）
    return { std::pow((std::max)(v.x, 0.0), 2.2), std::pow((std::max)(v.y, 0.0), 2.2), std::pow((std::max)(v.z, 0.0), 2.2) };
}

// ---- トーンマッパの ID ------------------------------------------------------------------------
inline constexpr int kTmAgxFull = 6;
inline constexpr int kTmUnoDrt  = 7;
inline constexpr int kTmCountAll = 8;

}  // namespace dx12e::color
