#pragma once
// ScreenShadowMath.h - W2-C4 / LS-03 波面方式の画面空間影の、GPU に依らない算術（純関数）。
//
// 手法の出典は講演資料の記述（光源を画面へ投影し、投影点から放射状に画面を掃く。1 つのウェーブが線に沿った
// 画素を担当し、深度を共有メモリへ読む）。配布コードの関数名・構造は参照していない。ここは自作の分割で、
// 「全画素をちょうど 1 回だけ覆う」ことを単体テスト（tests/screen_shadow_math_test.cpp）で保証する。
//
// 分割: 光源の投影点 L（整数画素）を中心に、画面を 8 区画へ分ける。
//   (主軸 x / y) x (主軸方向の符号 +/-) x (副軸方向の符号 +/-)。
//   画素 (px,py) の差 (dx,dy)=(px-Lx,py-Ly) について、|dx| >= |dy| なら x 主軸、そうでなければ y 主軸（同値は x 側）。
//   主軸の差の大きさを a、副軸の差の大きさを b とする（a >= b。y 主軸は a > b）。符号は dx / dy が 0 以上かどうか（0 は + 側）。
//   1 区画 = 1 回のディスパッチ。スレッドグループ (gx, gy) は「主軸の差 a = aMin + gx」の列の、
//   「副軸の差 b = bMin + gy*waveSize .. +waveSize-1」の 1 本の帯を担当する（1 グループ = 1 ウェーブ）。
//   帯の上の画素は同じ a の列に並び、光源側へ主軸を 1 画素ずつ進んで同じ勾配の列を共有する。
//
// 光源が画面の後ろ（clip.w < 0）のときは、投影点を鏡像（x/w, y/w）として置き、「光源へ向かう」画面上の向きを反転する
// （reversed）。分割そのものは変わらない（画素の担当の割り当てだけが分割で、向きはシェーダが決める）。
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace dx12e::ScreenShadowMath
{

struct Rect
{
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // [x0,x1) x [y0,y1)
    int Width()  const { return x1 - x0; }
    int Height() const { return y1 - y0; }
};

// 光源の投影点（整数画素）と向き。
struct LightScreen
{
    int  x = 0, y = 0;
    bool reversed = false;   // true = 光源は画面の後ろ。画面上では投影点から「遠ざかる」向きが光源側
    bool valid    = false;
    float fx = 0.0f, fy = 0.0f;   // 丸める前の投影点（クランプ済み）。向きの計算に使う（分割は整数の x, y）
};

// 区画 1 つぶんのディスパッチ（groupsX x groupsY グループ。0 なら何もしない）。
struct Dispatch
{
    uint32_t sector  = 0;   // bit0 = 主軸の符号が負 / bit1 = 副軸の符号が負 / bit2 = y 主軸
    int32_t  aMin    = 0;   // gx = 0 の列の主軸の差 a
    int32_t  bMin    = 0;   // gy = 0 の帯の先頭の副軸の差 b
    uint32_t groupsX = 0;   // 列の数
    uint32_t groupsY = 0;   // 帯の数
    bool Empty() const { return groupsX == 0 || groupsY == 0; }
    bool YMajor()   const { return (sector & 4u) != 0; }
    bool MajorNeg() const { return (sector & 1u) != 0; }
    bool MinorNeg() const { return (sector & 2u) != 0; }
};

constexpr int kSectorCount = 8;

// 投影点のクランプ（無限遠の太陽・w ≒ 0 で桁が溢れないように。画面の何千倍も外は同じ向きの平行線と見なせる）。
constexpr float kMaxLightPx = 1048576.0f;

// クリップ座標 (x, y, w) から投影点を作る。w < 0 は反転、w ≒ 0 は無限遠（向きを保って大きく外へ置く）。
inline LightScreen ProjectLight(float clipX, float clipY, float clipW, const Rect& vp)
{
    LightScreen r{};
    if (!std::isfinite(clipX) || !std::isfinite(clipY) || !std::isfinite(clipW)) return r;
    const float aw = std::fabs(clipW);
    r.reversed = clipW < 0.0f;
    float nx, ny;
    if (aw < 1e-7f)
    {
        // 無限遠: (x, y) の向きに十分遠い点。x = y = 0 なら画面の中心（向きが定まらない）。
        const float len = std::sqrt(clipX * clipX + clipY * clipY);
        if (len < 1e-20f) { nx = 0.0f; ny = 0.0f; }
        else              { nx = clipX / len * 1.0e7f; ny = clipY / len * 1.0e7f; }
    }
    else
    {
        // w < 0 のときは符号付きの除算（鏡像）。反転の向きは reversed が持つ。
        nx = clipX / clipW;
        ny = clipY / clipW;
    }
    const float px = static_cast<float>(vp.x0) + (nx * 0.5f + 0.5f) * static_cast<float>(vp.Width());
    const float py = static_cast<float>(vp.y0) + (0.5f - ny * 0.5f) * static_cast<float>(vp.Height());
    r.fx = std::clamp(px, -kMaxLightPx, kMaxLightPx);
    r.fy = std::clamp(py, -kMaxLightPx, kMaxLightPx);
    // 連続座標（画素の縁が整数）→ 画素の番号（中心が整数）は -0.5。最も近い番号 = floor(f)。
    r.x = static_cast<int>(std::floor(r.fx));
    r.y = static_cast<int>(std::floor(r.fy));
    r.valid = true;
    return r;
}

// 区画 s の画素 (a, b) → 画面の画素。a / b の範囲の検査はしない（呼び出し側が wedge の条件を見る）。
inline void SectorPixel(uint32_t sector, const LightScreen& L, int a, int b, int& px, int& py)
{
    const int sMaj = (sector & 1u) ? -1 : 1;
    const int sMin = (sector & 2u) ? -1 : 1;
    if (sector & 4u) { px = L.x + sMin * b; py = L.y + sMaj * a; }   // y 主軸: 主軸は y
    else             { px = L.x + sMaj * a; py = L.y + sMin * b; }
}

namespace detail
{
// 画面の閉区間 [lo, hi]（画素）に収まる a（符号 s、中心 c）の範囲: c + s*a in [lo, hi]。
inline bool AxisRange(int c, int s, int lo, int hi, int& aLo, int& aHi)
{
    if (s > 0) { aLo = lo - c; aHi = hi - c; }
    else       { aLo = c - hi; aHi = c - lo; }
    return aLo <= aHi;
}
} // namespace detail

// 光源の投影点と画面（ビューポート）から、8 区画のディスパッチを作る。waveSize = 1 グループのスレッド数（既定 64）。
inline std::array<Dispatch, kSectorCount> BuildDispatchList(const LightScreen& L, const Rect& vp, int waveSize = 64)
{
    std::array<Dispatch, kSectorCount> out{};
    if (!L.valid || vp.Width() <= 0 || vp.Height() <= 0 || waveSize <= 0) return out;
    for (uint32_t s = 0; s < kSectorCount; ++s)
    {
        const bool yMajor   = (s & 4u) != 0;
        const bool majorNeg = (s & 1u) != 0;
        const bool minorNeg = (s & 2u) != 0;
        const int  sMaj = majorNeg ? -1 : 1;
        const int  sMin = minorNeg ? -1 : 1;
        // 主軸 / 副軸の画面上の範囲
        int aLo, aHi, bLo, bHi;
        const int majC = yMajor ? L.y : L.x, minC = yMajor ? L.x : L.y;
        const int majLo = yMajor ? vp.y0 : vp.x0, majHi = (yMajor ? vp.y1 : vp.x1) - 1;
        const int minLo = yMajor ? vp.x0 : vp.y0, minHi = (yMajor ? vp.x1 : vp.y1) - 1;
        if (!detail::AxisRange(majC, sMaj, majLo, majHi, aLo, aHi)) continue;
        if (!detail::AxisRange(minC, sMin, minLo, minHi, bLo, bHi)) continue;
        // 符号の側の下限: 正側は 0 以上、負側は 1 以上（0 は + 側）。
        aLo = std::max(aLo, majorNeg ? 1 : 0);
        bLo = std::max(bLo, minorNeg ? 1 : 0);
        // wedge: x 主軸は b <= a、y 主軸は b < a。a の下限は b の下限から、b の上限は a の上限から決まる。
        const int slack = yMajor ? 1 : 0;
        aLo = std::max(aLo, bLo + slack);
        bHi = std::min(bHi, aHi - slack);
        if (aLo > aHi || bLo > bHi) continue;
        Dispatch d{};
        d.sector  = s;
        d.aMin    = aLo;
        d.bMin    = bLo;
        d.groupsX = static_cast<uint32_t>(static_cast<int64_t>(aHi) - aLo + 1);
        d.groupsY = static_cast<uint32_t>((static_cast<int64_t>(bHi) - bLo + waveSize) / waveSize);
        out[s] = d;
    }
    return out;
}

// グループ (gx, gy) のレーン lane が担当する画素。担当が無いレーン（wedge の外・画面の外）は false。
// GPU（ScreenSpaceShadow.hlsl の CSMain）は同じ式を使う。
inline bool LanePixel(const Dispatch& d, const LightScreen& L, const Rect& vp, int waveSize,
                      uint32_t gx, uint32_t gy, uint32_t lane, int& px, int& py)
{
    if (d.Empty() || gx >= d.groupsX || gy >= d.groupsY) return false;
    const int a = d.aMin + static_cast<int>(gx);
    const int b = d.bMin + static_cast<int>(gy) * waveSize + static_cast<int>(lane);
    if (b > a - (d.YMajor() ? 1 : 0)) return false;   // wedge の外
    SectorPixel(d.sector, L, a, b, px, py);
    return px >= vp.x0 && px < vp.x1 && py >= vp.y0 && py < vp.y1;
}

} // namespace dx12e::ScreenShadowMath
