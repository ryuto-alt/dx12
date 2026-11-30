// 選択マーク（W2-A7）の純関数テスト。editor/viewport/SelectionMarksLogic.h（ヘッダオンリー・ImGui / GPU 不要）。
//   ・段の境界とヒステリシス（±8）・初回は公称の境界
//   ・段ごとに描くものの数（L: トンボ 4・寸法線 1・札 1 / M: トンボ 4・札 1 / S: トンボ 4 / XS: なし）・隠す条件・ゲームビュー・OFF
//   ・複数選択（N = 5 で「×5」の札 1 枚・寸法線なし・トンボは合成外接矩形の短辺 >= 48）と、N > 32 / > 256 の従の係数
//   ・寸法線の辺の選び方（20° 以内・画面に収まる最長・同じ長さは番号の小さい方）
//   ・札の位置（水平・法線方向・半幅の法線成分 + 6px）とトンボの腕
#include "editor/viewport/SelectionMarksLogic.h"

#include <cmath>
#include <cstdio>

using namespace dx12e::selmarks;

namespace { int g_failures = 0, g_checks = 0; }

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

namespace
{
bool Near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

void TestTierNominal()
{
    // 前の段が無い: 公称の境界（96 / 48 / 20、境界は上の段）
    CHECK(ClassifyTier(200, Tier::XS, false) == Tier::L);
    CHECK(ClassifyTier(96, Tier::XS, false) == Tier::L);
    CHECK(ClassifyTier(95.9f, Tier::XS, false) == Tier::M);
    CHECK(ClassifyTier(48, Tier::XS, false) == Tier::M);
    CHECK(ClassifyTier(47.9f, Tier::XS, false) == Tier::S);
    CHECK(ClassifyTier(20, Tier::XS, false) == Tier::S);
    CHECK(ClassifyTier(19.9f, Tier::XS, false) == Tier::XS);
    CHECK(ClassifyTier(0, Tier::L, false) == Tier::XS);
    CHECK(ClassifyTier(-5, Tier::L, false) == Tier::XS);
    CHECK(ClassifyTier(std::nanf(""), Tier::L, false) == Tier::XS);
}

void TestTierHysteresis()
{
    // 上がるときは +8（M→L は 104、S→M は 56、XS→S は 28）
    CHECK(ClassifyTier(100, Tier::M, true) == Tier::M);
    CHECK(ClassifyTier(103.9f, Tier::M, true) == Tier::M);
    CHECK(ClassifyTier(104, Tier::M, true) == Tier::L);
    CHECK(ClassifyTier(55.9f, Tier::S, true) == Tier::S);
    CHECK(ClassifyTier(56, Tier::S, true) == Tier::M);
    CHECK(ClassifyTier(27.9f, Tier::XS, true) == Tier::XS);
    CHECK(ClassifyTier(28, Tier::XS, true) == Tier::S);
    // 下がるときは -8（L→M は 88 未満、M→S は 40 未満、S→XS は 12 未満）
    CHECK(ClassifyTier(90, Tier::L, true) == Tier::L);
    CHECK(ClassifyTier(88, Tier::L, true) == Tier::L);
    CHECK(ClassifyTier(87.9f, Tier::L, true) == Tier::M);
    CHECK(ClassifyTier(41, Tier::M, true) == Tier::M);
    CHECK(ClassifyTier(39.9f, Tier::M, true) == Tier::S);
    CHECK(ClassifyTier(13, Tier::S, true) == Tier::S);
    CHECK(ClassifyTier(11.9f, Tier::S, true) == Tier::XS);
    // 公称の境界の上でも、下から来たときはまだ上がらない（ちらつき防止）
    CHECK(ClassifyTier(96, Tier::M, true) == Tier::M);
    CHECK(ClassifyTier(48, Tier::S, true) == Tier::S);
    // 上の段から来ると公称の境界の下でも残る
    CHECK(ClassifyTier(50, Tier::M, true) == Tier::M);
    CHECK(ClassifyTier(94, Tier::L, true) == Tier::L);
    // 大きく変わったときは何段でも飛ぶ
    CHECK(ClassifyTier(300, Tier::XS, true) == Tier::L);
    CHECK(ClassifyTier(2, Tier::L, true) == Tier::XS);
    // 揺れる短辺（100 ± 5）の列で、段が増減を繰り返さない
    Tier t = ClassifyTier(100, Tier::XS, false);   // L
    int flips = 0;
    for (int i = 0; i < 40; ++i)
    {
        const float s = 100.0f + ((i & 1) ? 5.0f : -5.0f);   // 95 / 105
        const Tier n = ClassifyTier(s, t, true);
        if (n != t) ++flips;
        t = n;
    }
    CHECK(flips == 0);
}

// 描く数: トンボ（4 本）・寸法線・札
int TomboCount(const Plan& p) { return p.tombo ? 4 : 0; }
int LabelCount(const Plan& p) { return (p.dimLabel ? 1 : 0) + (p.nameLabel ? 1 : 0) + (p.countLabel ? 1 : 0); }

void TestPlanSingle()
{
    const Plan L = MakePlan(1, Tier::L, false, true, false);
    CHECK(TomboCount(L) == 4 && L.dimLine && L.dimLabel && LabelCount(L) == 1);   // L: トンボ 4・寸法線 1・札 1
    const Plan M = MakePlan(1, Tier::M, false, true, false);
    CHECK(TomboCount(M) == 4 && !M.dimLine && M.dimLabel && LabelCount(M) == 1);  // M: トンボ 4・札 1
    const Plan S = MakePlan(1, Tier::S, false, true, false);
    CHECK(TomboCount(S) == 4 && !S.dimLine && LabelCount(S) == 0);                // S: トンボ 4 だけ
    const Plan X = MakePlan(1, Tier::XS, false, true, false);
    CHECK(TomboCount(X) == 0 && !X.dimLine && LabelCount(X) == 0);                // XS: 輪郭だけ
    // 隠す条件: 寸法線と札を隠してトンボだけ残す
    const Plan Lh = MakePlan(1, Tier::L, true, true, false);
    CHECK(TomboCount(Lh) == 4 && !Lh.dimLine && LabelCount(Lh) == 0);
    const Plan Mh = MakePlan(1, Tier::M, true, true, false);
    CHECK(TomboCount(Mh) == 4 && LabelCount(Mh) == 0);
    // ゲームビュー・OFF・選択なし: 全部 0
    for (Tier t : {Tier::L, Tier::M, Tier::S, Tier::XS})
    {
        const Plan g = MakePlan(1, t, false, true, true);
        CHECK(TomboCount(g) == 0 && !g.dimLine && LabelCount(g) == 0);
        const Plan off = MakePlan(1, t, false, false, false);
        CHECK(TomboCount(off) == 0 && !off.dimLine && LabelCount(off) == 0);
        const Plan none = MakePlan(0, t, false, true, false);
        CHECK(TomboCount(none) == 0 && !none.dimLine && LabelCount(none) == 0);
    }
}

void TestPlanMulti()
{
    // N = 5: 「×5」の札が 1 枚・寸法線なし。トンボは合成外接矩形の短辺 >= 48（M 以上）のときだけ 1 組
    const Plan big = MakePlan(5, Tier::L, false, true, false);
    CHECK(big.countLabel && !big.dimLine && !big.dimLabel && TomboCount(big) == 4);
    const Plan mid = MakePlan(5, Tier::M, false, true, false);
    CHECK(mid.countLabel && TomboCount(mid) == 4 && !mid.dimLine);
    const Plan small = MakePlan(5, Tier::S, false, true, false);
    CHECK(small.countLabel && TomboCount(small) == 0);
    CHECK(kCompositeTomboMin == kNominal[1]);   // 48 は M の下の境界と同じ
    const Plan hidden = MakePlan(5, Tier::L, true, true, false);
    CHECK(!hidden.countLabel && !hidden.nameLabel && TomboCount(hidden) == 4);
    const Plan game = MakePlan(5, Tier::L, false, true, true);
    CHECK(!game.countLabel && TomboCount(game) == 0);
    // 従の輪郭の係数
    CHECK(Near(SecondaryAlpha(2), 1.0f) && Near(SecondaryAlpha(32), 1.0f));
    CHECK(Near(SecondaryAlpha(33), 0.35f) && Near(SecondaryAlpha(256), 0.35f));
    CHECK(Near(SecondaryAlpha(257), 0.0f) && Near(SecondaryAlpha(100000), 0.0f));
}

void TestNearAxisAligned()
{
    CHECK(NearAxisAligned({0, 0}, {100, 0}));
    CHECK(NearAxisAligned({0, 0}, {0, -100}));
    CHECK(NearAxisAligned({0, 0}, {100, 36}));    // 19.8°
    CHECK(!NearAxisAligned({0, 0}, {100, 37}));   // 20.3°
    CHECK(NearAxisAligned({0, 0}, {36, 100}));
    CHECK(!NearAxisAligned({0, 0}, {100, 100}));  // 45°
    CHECK(!NearAxisAligned({5, 5}, {5, 5}));      // 長さ 0
}

// 画面上の 8 角を作る（z 方向の辺を dz だけ斜めにずらした箱）。bit 0 = x、bit 1 = y、bit 2 = z。
void MakeCorners(V2 c[8], float w, float h, V2 zShift)
{
    for (int i = 0; i < 8; ++i)
    {
        const float x = (i & 1) ? w : 0.0f, y = (i & 2) ? h : 0.0f;
        const V2 z = (i & 4) ? zShift : V2{0, 0};
        c[i] = {100.0f + x + z.x, 100.0f + y + z.y};
    }
}

void TestDimEdge()
{
    const Rect fit{16, 16, 984, 584};
    bool ok[8];
    for (bool& b : ok) b = true;
    V2 c[8];
    // 幅 200・高さ 120・奥行きは斜め 45°（辺は選ばれない）: x 辺（200）が最長
    MakeCorners(c, 200, 120, {40, -40});
    EdgeChoice e = ChooseDimEdge(c, ok, fit, 20);
    CHECK(e.valid && EdgeAxis(e.edge) == 0 && Near(e.lenPx, 200.0f));
    // 高さの方が長い箱: y 辺
    MakeCorners(c, 80, 300, {30, -30});
    e = ChooseDimEdge(c, ok, fit, 20);
    CHECK(e.valid && EdgeAxis(e.edge) == 1 && Near(e.lenPx, 300.0f));
    // 最長の辺が画面に収まらない（右端を超える）→ 次に長い辺
    MakeCorners(c, 200, 120, {40, -40});
    for (int i = 0; i < 8; ++i) if (i & 1) c[i].x += 2000.0f;   // x 辺の片端が画面の外
    e = ChooseDimEdge(c, ok, fit, 20);
    CHECK(e.valid && EdgeAxis(e.edge) == 1 && Near(e.lenPx, 120.0f));
    // 辺の端がカメラの後ろ → その辺は使わない
    MakeCorners(c, 200, 120, {40, -40});
    bool ok2[8];
    for (int i = 0; i < 8; ++i) ok2[i] = (i != 1 && i != 3 && i != 5 && i != 7);   // x の大きい側の角
    e = ChooseDimEdge(c, ok2, fit, 20);
    CHECK(!e.valid || EdgeAxis(e.edge) != 0);
    // 水平から 20° を超えて斜めに見える辺しか無い → 無し
    for (int i = 0; i < 8; ++i)
    {
        const float x = (i & 1) ? 100.0f : 0.0f, y = (i & 2) ? 100.0f : 0.0f, z = (i & 4) ? 1.0f : 0.0f;
        c[i] = {100.0f + 0.6f * x - 0.6f * y + z, 100.0f + 0.5f * x + 0.5f * y};   // x 辺 39.8°・y 辺 -39.8°（20° を超える）
    }
    e = ChooseDimEdge(c, ok, fit, 20);   // z 辺は 1px の水平だが minLen 未満
    CHECK(!e.valid);
    // 同じ長さなら番号の小さい方（決定論）
    MakeCorners(c, 100, 100, {0, 0});
    e = ChooseDimEdge(c, ok, fit, 20);
    CHECK(e.valid && e.edge == 0);
    // 外接矩形が小さすぎる（minLen 未満）→ 無し
    MakeCorners(c, 10, 10, {5, -5});
    e = ChooseDimEdge(c, ok, fit, 20);
    CHECK(!e.valid);
}

void TestLabelPlacement()
{
    // 水平な辺（上辺）。外接矩形の中心は辺の下 → 法線は上向き。札の中心 = 中点から (半高 + 6) だけ上
    const V2 center{300, 300};
    V2 n = OutwardNormal({200, 200}, {400, 200}, center);
    CHECK(Near(n.x, 0.0f) && Near(n.y, -1.0f));
    V2 lc = LabelCenter({300, 200}, n, 60.0f, 20.0f, 6.0f);
    CHECK(Near(lc.x, 300.0f) && Near(lc.y, 200.0f - (10.0f + 6.0f)));
    // 下辺: 下向き
    n = OutwardNormal({200, 400}, {400, 400}, center);
    CHECK(Near(n.y, 1.0f));
    // 垂直な辺（左辺）: 法線は左向き。札は水平のまま、半幅（30）の法線成分で左へ
    n = OutwardNormal({200, 200}, {200, 400}, center);
    CHECK(Near(n.x, -1.0f) && Near(n.y, 0.0f));
    lc = LabelCenter({200, 300}, n, 60.0f, 20.0f, 6.0f);
    CHECK(Near(lc.x, 200.0f - (30.0f + 6.0f)) && Near(lc.y, 300.0f));
    // 斜めの辺: 法線成分の半径 = |nx| * w/2 + |ny| * h/2
    n = OutwardNormal({200, 200}, {300, 100}, {250, 250});
    lc = LabelCenter({250, 150}, n, 60.0f, 20.0f, 6.0f);
    const float half = std::fabs(n.x) * 30.0f + std::fabs(n.y) * 10.0f;
    CHECK(Near(Len(lc - V2{250, 150}), half + 6.0f));
    // 辺が中心を通る（内積 0）: 決定論（上向き）
    n = OutwardNormal({200, 300}, {400, 300}, center);
    CHECK(Near(n.y, -1.0f));
    // クランプ: 札がビューポートから出ないよう寄せる
    const Rect bounds{4, 4, 996, 596};
    Rect r = ClampRectInto({-20, 590, 40, 610}, bounds);
    CHECK(Near(r.x0, 4.0f) && Near(r.y1, 596.0f) && Near(r.W(), 60.0f) && Near(r.H(), 20.0f));
}

void TestTombo()
{
    const Rect box{100, 100, 300, 250};
    TomboArm a[4];
    MakeTombo(box, 8.0f, 10.0f, 1.0f, a);
    CHECK(Near(a[0].corner.x, 92.0f) && Near(a[0].corner.y, 92.0f));       // 外へ 8
    CHECK(Near(a[0].alongX.x, 102.0f) && Near(a[0].alongY.y, 102.0f));     // 腕 10
    CHECK(Near(a[2].corner.x, 308.0f) && Near(a[2].corner.y, 258.0f));
    CHECK(Near(a[2].alongX.x, 298.0f) && Near(a[2].alongY.y, 248.0f));
    MakeTombo(box, 8.0f, 10.0f, 0.5f, a);                                   // 描き込みの途中: 腕 5
    CHECK(Near(a[1].alongX.x, 308.0f - 5.0f));
    MakeTombo(box, 8.0f, 10.0f, 0.0f, a);                                   // 腕 0
    CHECK(Near(a[0].alongX.x, a[0].corner.x));
    MakeTombo({0, 0, 4, 4}, 8.0f, 10.0f, 1.0f, a);                          // 小さい矩形: 腕は辺の半分を超えない（20 の半分 = 10 → 10）
    CHECK(Near(a[0].alongX.x - a[0].corner.x, 10.0f));
    MakeTombo({0, 0, 0, 0}, 1.0f, 10.0f, 1.0f, a);                          // 点: 辺 2 の半分 = 1
    CHECK(Near(a[0].alongX.x - a[0].corner.x, 1.0f));
}

void TestTables()
{
    // 表は 4 段ぶん・XS が空・上の段ほど描くものが増える
    int prev = -1;
    for (int i = 0; i < 4; ++i)
    {
        const TierDraw d = kTierDraw[i];
        const int n = (d.tombo ? 1 : 0) + (d.dimLine ? 1 : 0) + (d.label ? 1 : 0);
        CHECK(n >= prev);
        prev = n;
    }
    CHECK(!DrawFor(Tier::XS).tombo && DrawFor(Tier::L).dimLine);
    // ヒステリシスの幅は両側とも 8
    for (int i = 0; i < 3; ++i) { CHECK(Near(kUp[i] - kNominal[i], 8.0f)); CHECK(Near(kNominal[i] - kDown[i], 8.0f)); }
}
} // namespace

int main()
{
    TestTierNominal();
    TestTierHysteresis();
    TestPlanSingle();
    TestPlanMulti();
    TestNearAxisAligned();
    TestDimEdge();
    TestLabelPlacement();
    TestTombo();
    TestTables();
    std::printf("selection_marks_logic_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
