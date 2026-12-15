#pragma once
// ===========================================================================
// ColorPipeline — Combine-LUT（W3-B4 / B5）の CPU 基準と、GPU の定数バッファ（CombineLutCB）の詰め方。
// ---------------------------------------------------------------------------
// EvalDisplay(...) は shaders/post/CombineLut.hlsl の EvalPipeline の写し（倍精度）。LUT の 1 格子点が焼く値と同じ。
//   片方を直したら両方直すこと。tests/color_pipeline_test.cpp（純関数）と tests/tonemap_gpu_test.cpp（GPU）が突き合わせる。
// PostProcessSettings だけに依存し、GPU は要らない。
// ===========================================================================
#include "renderer/ColorPipelineMath.h"
#include "renderer/PhotometricMath.h"
#include "renderer/PostProcessSettings.h"
#include "renderer/UnoDrt.h"

#include <cstdint>
#include <cstring>

namespace dx12e::color
{

// 設定 → パイプラインのパラメータ
struct PipelineParams
{
    int    tonemapper = 0;
    bool   gradeOn = false;          // enabled && cgV2On（マスターが OFF のときはグレーディングを掛けない）
    int    wbMode = 0;
    double wbTempK = 6500.0, wbTint = 0.0;
    GradeParams grade;
    photo::FilmParams film;
    int    agxLook = 0;
    double drtPeakNits = 100.0;
};

inline CcRegion RegionFromSettings(const DirectX::XMFLOAT3& sat, const DirectX::XMFLOAT3& con, const DirectX::XMFLOAT3& gam,
                                   const DirectX::XMFLOAT3& gain, const DirectX::XMFLOAT3& off)
{
    auto v = [](const DirectX::XMFLOAT3& f) { return V3{ f.x, f.y, f.z }; };
    CcRegion r;
    r.sat = v(sat); r.con = v(con); r.gam = v(gam); r.gain = v(gain); r.off = v(off);
    return r;
}

inline PipelineParams MakePipelineParams(const PostProcessSettings& s)
{
    PipelineParams p;
    p.tonemapper = s.tonemapper;
    p.gradeOn = s.enabled && s.cgV2On;
    p.wbMode = s.wbMode; p.wbTempK = s.wbTempK; p.wbTint = s.wbTint;
    p.grade.global = RegionFromSettings(s.ccGlobalSaturation, s.ccGlobalContrast, s.ccGlobalGamma, s.ccGlobalGain, s.ccGlobalOffset);
    p.grade.shadows = RegionFromSettings(s.ccShadowsSaturation, s.ccShadowsContrast, s.ccShadowsGamma, s.ccShadowsGain, s.ccShadowsOffset);
    p.grade.midtones = RegionFromSettings(s.ccMidtonesSaturation, s.ccMidtonesContrast, s.ccMidtonesGamma, s.ccMidtonesGain, s.ccMidtonesOffset);
    p.grade.highlights = RegionFromSettings(s.ccHighlightsSaturation, s.ccHighlightsContrast, s.ccHighlightsGamma, s.ccHighlightsGain, s.ccHighlightsOffset);
    p.grade.shadowsMax = s.ccShadowsMax; p.grade.highlightsMin = s.ccHighlightsMin; p.grade.highlightsMax = s.ccHighlightsMax;
    p.film = photo::FilmParams{ s.filmSlope, s.filmToe, s.filmShoulder, s.filmBlackClip, s.filmWhiteClip };
    p.agxLook = s.agxLook;
    p.drtPeakNits = s.drtPeakNits;
    return p;
}

// LUT を使う設定か（cgV2On || tonemapper >= 6。マスターが OFF のときの cgV2On は無効）
inline bool WantsCombineLut(const PostProcessSettings& s) { return (s.enabled && s.cgV2On) || s.tonemapper >= kTmAgxFull; }

// 表示の符号化（CombineLut.hlsl の UnoEncodeForDisplay）。0〜2 は pow(1/2.2)、3 以降は sRGB の OETF
inline V3 EncodeForDisplay(V3 lin, int tm)
{
    if (tm <= 2)
        return { std::pow((std::max)(lin.x, 0.0), 1.0 / 2.2), std::pow((std::max)(lin.y, 0.0), 1.0 / 2.2), std::pow((std::max)(lin.z, 0.0), 1.0 / 2.2) };
    return SrgbOetf(lin);
}

// 露出後のリニア Rec.709 → 表示（符号化後）の値。drt は tonemapper = 7 のときだけ使う（null なら 7 は 0 を返す）
inline V3 EvalDisplay(V3 sceneLin, const PipelineParams& p, const drt::Drt* drt)
{
    const int tm = p.tonemapper;
    V3 v = sceneLin;
    if (p.gradeOn)
    {
        const Mat3 wb = WhiteBalanceMatrix709(p.wbMode, p.wbTempK, p.wbTint);
        v = Mul(wb, v);
    }
    V3 ap1{};
    if (p.gradeOn || tm == 7)
    {
        ap1 = Mul(kRec709ToAp1, v);
        if (p.gradeOn)
        {
            ap1 = GradeAp1(ap1, p.grade);
            v = Mul(kAp1ToRec709, ap1);
        }
    }
    if (tm == 7)
    {
        if (!drt) return { 0, 0, 0 };
        const double in[3] = { (std::max)(ap1.x, 0.0), (std::max)(ap1.y, 0.0), (std::max)(ap1.z, 0.0) };
        double o[3];
        drt->Eval(in, o);
        return EncodeForDisplay({ o[0], o[1], o[2] }, tm);
    }
    v = { (std::max)(v.x, 0.0), (std::max)(v.y, 0.0), (std::max)(v.z, 0.0) };
    if (tm == 0) return { std::pow(AcesFilmCh(v.x), 1.0 / 2.2), std::pow(AcesFilmCh(v.y), 1.0 / 2.2), std::pow(AcesFilmCh(v.z), 1.0 / 2.2) };
    if (tm == 1) return AgxMinimalDisplay(v);
    if (tm == 2) return { std::pow(v.x, 1.0 / 2.2), std::pow(v.y, 1.0 / 2.2), std::pow(v.z, 1.0 / 2.2) };
    if (tm == kTmAgxFull) return EncodeForDisplay(AgxFullDisplayLinear(v, p.agxLook), tm);
    const photo::Rgb o = photo::ToneMapNewDisplay(tm, { static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z) }, p.film);
    return { o.r, o.g, o.b };
}

// ---- GPU の定数バッファ（shaders/post/CombineLut.hlsl の cbuffer CombineLutCB と同じ並び。432 バイト）----
struct CombineLutCB
{
    float wb[3][4];
    int   modes[4];       // tonemapper, gradeOn, agxLook, _
    float film0[4];       // slope, toe, shoulder, blackClip
    float film1[4];       // whiteClip, _, _, _
    float weights[4];     // shadowsMax, highlightsMin, highlightsMax, _
    float cc[20][4];      // [領域 * 5 + 項目]（領域: Global / Shadows / Midtones / Highlights。項目: 彩度 / コントラスト / ガンマ / ゲイン / オフセット）
};
static_assert(sizeof(CombineLutCB) == 27 * 16, "CombineLutCB must be 27 float4");

inline CombineLutCB MakeCombineLutCB(const PipelineParams& p)
{
    CombineLutCB cb{};
    const Mat3 wb = p.gradeOn ? WhiteBalanceMatrix709(p.wbMode, p.wbTempK, p.wbTint) : kIdentity3;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) cb.wb[r][c] = static_cast<float>(wb[3 * r + c]);
    cb.modes[0] = p.tonemapper; cb.modes[1] = p.gradeOn ? 1 : 0; cb.modes[2] = p.agxLook;
    cb.film0[0] = p.film.slope; cb.film0[1] = p.film.toe; cb.film0[2] = p.film.shoulder; cb.film0[3] = p.film.blackClip;
    cb.film1[0] = p.film.whiteClip;
    cb.weights[0] = static_cast<float>(p.grade.shadowsMax); cb.weights[1] = static_cast<float>(p.grade.highlightsMin);
    cb.weights[2] = static_cast<float>(p.grade.highlightsMax);
    const CcRegion* regs[4] = { &p.grade.global, &p.grade.shadows, &p.grade.midtones, &p.grade.highlights };
    for (int r = 0; r < 4; ++r)
    {
        const V3 items[5] = { regs[r]->sat, regs[r]->con, regs[r]->gam, regs[r]->gain, regs[r]->off };
        for (int i = 0; i < 5; ++i)
        {
            cb.cc[r * 5 + i][0] = static_cast<float>(items[i].x);
            cb.cc[r * 5 + i][1] = static_cast<float>(items[i].y);
            cb.cc[r * 5 + i][2] = static_cast<float>(items[i].z);
        }
    }
    return cb;
}

// LUT の再生成のきっかけ（FNV-1a）。トーンマッパの ID・film*・グレーディングの欄・AgX の look・DRT のピーク。
// 露出は入っていない（uber が LUT の前で掛けるので、露出を変えても作り直さない）。
inline uint64_t CombineLutKey(const PipelineParams& pIn)
{
    PipelineParams p = pIn;   // 結果に効かない欄は既定へ丸める（余計に作り直さない）
    if (p.tonemapper != 3) p.film = photo::FilmParams{};
    if (p.tonemapper != kTmAgxFull) p.agxLook = 0;
    if (!p.gradeOn) { p.wbMode = 0; p.wbTempK = 6500.0; p.wbTint = 0.0; p.grade = GradeParams{}; }
    const CombineLutCB cb = MakeCombineLutCB(p);
    uint64_t h = 1469598103934665603ull;
    const auto* b = reinterpret_cast<const unsigned char*>(&cb);
    for (size_t i = 0; i < sizeof(cb); ++i) { h ^= b[i]; h *= 1099511628211ull; }
    const double peak = (p.tonemapper == 7) ? p.drtPeakNits : 0.0;
    const auto* q = reinterpret_cast<const unsigned char*>(&peak);
    for (size_t i = 0; i < sizeof(peak); ++i) { h ^= q[i]; h *= 1099511628211ull; }
    return h;
}

} // namespace dx12e::color
