#pragma once
// ===========================================================================
// 選択マーク（GG §5.4。W2-A7）の純関数。ImGui / entt / D3D に依存しない（tests/selection_marks_logic_test.cpp が直接呼ぶ）。
//   段（L / M / S / XS）と ±8 のヒステリシス、段ごとに描くものの表、寸法線に使う辺の選び方、札の位置、複数選択の上限。
// 長さは全部「論理 px」（物理 px ÷ ui::Scale）で渡す。描画側（SelectionMarks.cpp）が物理 px へ直す。
// ===========================================================================
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace dx12e::selmarks
{

// ---- 段 ----------------------------------------------------------------------------------------------------------
enum class Tier : std::uint8_t { XS = 0, S = 1, M = 2, L = 3 };

// 外接矩形の短辺（論理 px）の境界。[0] = XS/S、[1] = S/M、[2] = M/L。
// 初めて判定するとき（前の段が無いとき）は kNominal、段が決まっているときは上がる側 kUp・下がる側 kDown（ヒステリシス ±8）。
inline constexpr float kNominal[3] = {20.0f, 48.0f, 96.0f};
inline constexpr float kUp[3]      = {28.0f, 56.0f, 104.0f};
inline constexpr float kDown[3]    = {12.0f, 40.0f, 88.0f};

// 段の判定。prev = 前のフレームの段（hasPrev が false なら無視）。短辺が NaN / 負 / 0 のときは XS。
inline Tier ClassifyTier(float shortSidePx, Tier prev, bool hasPrev)
{
    if (!(shortSidePx > 0.0f)) return Tier::XS;
    int t = 0;
    if (!hasPrev)
    {
        while (t < 3 && shortSidePx >= kNominal[t]) ++t;
        return static_cast<Tier>(t);
    }
    t = static_cast<int>(prev);
    while (t < 3 && shortSidePx >= kUp[t]) ++t;        // 上がる: 上の境界の「上がる側」以上
    while (t > 0 && shortSidePx < kDown[t - 1]) --t;   // 下がる: 下の境界の「下がる側」未満
    return static_cast<Tier>(t);
}

// ---- 段ごとに描くもの（EXEC §2.6 A7 の受け入れ / DG2 の G51 の数）-------------------------------------------------------
//   L  : トンボ 4 本 + 寸法線 1 本 + 札 1 枚（寸法の札）
//   M  : トンボ 4 本 + 札 1 枚（寸法線なし。札は外接矩形の下に置く）
//   S  : トンボ 4 本だけ
//   XS : 輪郭だけ（SelectionOutline の仕事。ここでは何も描かない）
// ★GG final §5.4 の表は M の札が「ホバー中だけ」、S が「輪郭だけ（トンボなし）」で、EXEC の数字とずれる。実行パケットの受け入れ（G51）を
//   正にした。食い違いは報告に記した。表はここ 1 か所なので、GG の表へ寄せるときはこの 4 行だけを変える。
struct TierDraw
{
    bool tombo;
    bool dimLine;
    bool label;
};
inline constexpr TierDraw kTierDraw[4] = {
    /* XS */ {false, false, false},
    /* S  */ {true,  false, false},
    /* M  */ {true,  false, true},
    /* L  */ {true,  true,  true},
};
inline TierDraw DrawFor(Tier t) { return kTierDraw[static_cast<int>(t)]; }

// ---- 複数選択 ------------------------------------------------------------------------------------------------------
inline constexpr int   kManyThreshold    = 32;    // N > 32: 従の輪郭を 35% に
inline constexpr int   kHugeThreshold    = 256;   // N > 256: 従の輪郭を省く（合成外接矩形と件数の札だけ）
inline constexpr float kManyAlpha        = 0.35f;
inline constexpr float kCompositeTomboMin = 48.0f;   // 合成外接矩形の短辺がこれ以上のときだけトンボ 1 組
inline constexpr int   kMaxCompositeEntities = 1024; // 合成外接矩形の計算に使う選択の数の上限（毎フレームの上限。主は必ず入れる）

// 従の選択の輪郭の濃さの係数（1 / 0.35 / 0）。輪郭そのものは SelectionOutline（W3 の RM-W2B3）が引くので、ここは係数を決めるだけ。
inline float SecondaryAlpha(int n)
{
    if (n > kHugeThreshold) return 0.0f;
    if (n > kManyThreshold) return kManyAlpha;
    return 1.0f;
}

struct Plan
{
    bool tombo = false;
    bool dimLine = false;
    bool dimLabel = false;     // 寸法の札（L: 寸法線の札 / M: 外接矩形の下の札）
    bool nameLabel = false;    // 主の選択の名前の札（複数選択のとき）
    bool countLabel = false;   // 「×N」の札（複数選択のとき）
};

// 何を描くか。n = 選択の数、tier = 外接矩形（複数選択なら合成外接矩形）の段。
// hideLabels = カメラ操作中・太陽のドラッグ中・ブラシ中・ギズモのドラッグ中。寸法線と札を隠し、トンボだけ残す。
inline Plan MakePlan(int n, Tier tier, bool hideLabels, bool marksEnabled, bool gameView)
{
    Plan p;
    if (!marksEnabled || gameView || n <= 0) return p;
    if (n == 1)
    {
        const TierDraw d = DrawFor(tier);
        p.tombo    = d.tombo;
        p.dimLine  = d.dimLine && !hideLabels;
        p.dimLabel = d.label && !hideLabels;
        return p;
    }
    // 複数選択: 寸法線なし。トンボは合成外接矩形の短辺 >= 48（= M 以上）のときだけ 1 組。
    p.tombo      = tier >= Tier::M;
    p.countLabel = !hideLabels;
    p.nameLabel  = !hideLabels;
    return p;
}

// ---- 幾何 --------------------------------------------------------------------------------------------------------
struct V2
{
    float x = 0.0f, y = 0.0f;
};
inline V2 operator+(V2 a, V2 b) { return {a.x + b.x, a.y + b.y}; }
inline V2 operator-(V2 a, V2 b) { return {a.x - b.x, a.y - b.y}; }
inline V2 operator*(V2 a, float s) { return {a.x * s, a.y * s}; }
inline float Dot(V2 a, V2 b) { return a.x * b.x + a.y * b.y; }
inline float Len(V2 a) { return std::sqrt(a.x * a.x + a.y * a.y); }

struct Rect
{
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    float W() const { return x1 - x0; }
    float H() const { return y1 - y0; }
    V2 Center() const { return {(x0 + x1) * 0.5f, (y0 + y1) * 0.5f}; }
    bool Contains(V2 p) const { return p.x >= x0 && p.x <= x1 && p.y >= y0 && p.y <= y1; }
};
inline float ShortSide(const Rect& r) { return (std::min)(r.W(), r.H()); }

// AABB の 8 つの角（番号の bit 0 = x、bit 1 = y、bit 2 = z）の 12 本の辺。
inline constexpr int kBoxEdges[12][2] = {
    {0, 1}, {2, 3}, {4, 5}, {6, 7},   // x 方向
    {0, 2}, {1, 3}, {4, 6}, {5, 7},   // y 方向
    {0, 4}, {1, 5}, {2, 6}, {3, 7},   // z 方向
};
inline constexpr int EdgeAxis(int edgeIndex) { return edgeIndex / 4; }   // 0 = x / 1 = y / 2 = z

inline constexpr float kDimAxisToleranceDeg = 20.0f;   // 垂直か水平から 20° 以内に見える辺

// 辺が画面の水平か垂直から tolDeg 度以内か。長さ 0 は false。
inline bool NearAxisAligned(V2 a, V2 b, float tolDeg = kDimAxisToleranceDeg)
{
    const float dx = std::fabs(b.x - a.x), dy = std::fabs(b.y - a.y);
    if (dx + dy <= 1e-6f) return false;
    const float k = std::tan(tolDeg * 3.14159265358979f / 180.0f);
    return dy <= dx * k || dx <= dy * k;
}

struct EdgeChoice
{
    bool valid = false;
    int  edge = -1;       // kBoxEdges の番号
    V2   p0, p1;          // 画面上の端点（論理 px）
    float lenPx = 0.0f;
};

// 寸法線にする辺: 「垂直か水平から 20° 以内に見える辺のうち画面に収まる最長」。
//   corners[8] = AABB の角の画面位置（論理 px）、cornerOk[8] = 角がカメラの前にあるか。
//   fit = 「画面に収まる」の矩形（ビューポートを内側へ縮めたもの）。両端がここに入る辺だけ。minLenPx 未満の辺は選ばない。
//   同じ長さなら番号の小さい方（決定論）。
inline EdgeChoice ChooseDimEdge(const V2 corners[8], const bool cornerOk[8], const Rect& fit, float minLenPx)
{
    EdgeChoice best;
    for (int i = 0; i < 12; ++i)
    {
        const int a = kBoxEdges[i][0], b = kBoxEdges[i][1];
        if (!cornerOk[a] || !cornerOk[b]) continue;
        if (!fit.Contains(corners[a]) || !fit.Contains(corners[b])) continue;
        if (!NearAxisAligned(corners[a], corners[b])) continue;
        const float len = Len(corners[b] - corners[a]);
        if (len < minLenPx) continue;
        if (!best.valid || len > best.lenPx + 1e-4f)
        {
            best.valid = true; best.edge = i; best.p0 = corners[a]; best.p1 = corners[b]; best.lenPx = len;
        }
    }
    return best;
}

// 辺の外向きの法線（画面上の単位ベクトル）。外接矩形の中心から遠ざかる側。辺が中心を通る（内積 0）ときは辺の向きの左側。
inline V2 OutwardNormal(V2 p0, V2 p1, V2 center)
{
    V2 d = p1 - p0;
    const float l = Len(d);
    if (l < 1e-6f) return {0.0f, -1.0f};
    d = d * (1.0f / l);
    V2 n{-d.y, d.x};
    const V2 mid = (p0 + p1) * 0.5f;
    const float s = Dot(n, mid - center);
    if (s < -1e-4f || (std::fabs(s) <= 1e-4f && n.y > 0.0f)) n = n * -1.0f;   // 内積 0 のときは上向き寄りに倒す（決定論）
    return n;
}

// 札（常に画面に水平）の中心: 寸法線の中点から法線方向へ「札の半幅の法線成分 + gap」。
//   半幅の法線成分 = |n.x| * w/2 + |n.y| * h/2（水平の矩形を法線へ射影した半径）。
inline V2 LabelCenter(V2 lineMid, V2 normal, float labelW, float labelH, float gapPx = 6.0f)
{
    const float half = std::fabs(normal.x) * labelW * 0.5f + std::fabs(normal.y) * labelH * 0.5f;
    return lineMid + normal * (half + gapPx);
}

// 札の矩形をビューポート（内側へ inset）へ収める。収まらないときは大きさそのまま左上へ寄せる。
inline Rect ClampRectInto(Rect r, const Rect& bounds)
{
    const float w = r.W(), h = r.H();
    float x = r.x0, y = r.y0;
    if (x + w > bounds.x1) x = bounds.x1 - w;
    if (y + h > bounds.y1) y = bounds.y1 - h;
    if (x < bounds.x0) x = bounds.x0;
    if (y < bounds.y0) y = bounds.y0;
    return {x, y, x + w, y + h};
}

// トンボ（腕 arm・外側へ offset）。外接矩形を offset だけ広げた矩形の 4 隅に、辺に沿って内向きの腕を伸ばす L 字。
//   腕は矩形の辺の半分を超えない（小さい矩形で腕が重ならない）。growth = 0..1（tomboDraw の描き込み。腕 0→arm）。
struct TomboArm
{
    V2 corner;
    V2 alongX;   // 隅から x 方向の腕の先
    V2 alongY;   // 隅から y 方向の腕の先
};
inline void MakeTombo(const Rect& r, float offset, float arm, float growth, TomboArm out[4])
{
    const Rect o{r.x0 - offset, r.y0 - offset, r.x1 + offset, r.y1 + offset};
    const float a = (std::min)(arm * std::clamp(growth, 0.0f, 1.0f), (std::min)(o.W(), o.H()) * 0.5f);
    out[0] = {{o.x0, o.y0}, {o.x0 + a, o.y0}, {o.x0, o.y0 + a}};
    out[1] = {{o.x1, o.y0}, {o.x1 - a, o.y0}, {o.x1, o.y0 + a}};
    out[2] = {{o.x1, o.y1}, {o.x1 - a, o.y1}, {o.x1, o.y1 - a}};
    out[3] = {{o.x0, o.y1}, {o.x0 + a, o.y1}, {o.x0, o.y1 - a}};
}

} // namespace dx12e::selmarks
