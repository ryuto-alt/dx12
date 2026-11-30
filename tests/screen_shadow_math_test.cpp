// W2-C4 / LS-03: ScreenShadowMath の単体テスト。
// 光源が画面内・画面外・カメラの背後・無限遠の各条件で、ビューポートの全画素がちょうど 1 回ずつ覆われることを調べる。
#include "renderer/ScreenShadowMath.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace dx12e::ScreenShadowMath;

namespace { int g_failures = 0, g_checks = 0; }
#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } \
    } while (0)

namespace
{
// 全グループ・全レーンを数え、各画素の被覆回数から欠け・二重・範囲外を返す。
struct Result { long missing = 0, doubled = 0, outside = 0; };

Result Cover(const LightScreen& L, const Rect& vp, int wave)
{
    const int w = vp.Width(), h = vp.Height();
    std::vector<unsigned char> cnt(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
    Result r;
    const auto list = BuildDispatchList(L, vp, wave);
    for (const Dispatch& d : list)
    {
        for (uint32_t gx = 0; gx < d.groupsX; ++gx)
            for (uint32_t gy = 0; gy < d.groupsY; ++gy)
                for (int lane = 0; lane < wave; ++lane)
                {
                    int px = 0, py = 0;
                    if (!LanePixel(d, L, vp, wave, gx, gy, static_cast<uint32_t>(lane), px, py)) continue;
                    if (px < vp.x0 || px >= vp.x1 || py < vp.y0 || py >= vp.y1) { ++r.outside; continue; }
                    unsigned char& c = cnt[static_cast<size_t>(py - vp.y0) * static_cast<size_t>(w) + static_cast<size_t>(px - vp.x0)];
                    if (c < 255) ++c;
                }
    }
    for (unsigned char c : cnt)
    {
        if (c == 0) ++r.missing;
        else if (c > 1) ++r.doubled;
    }
    return r;
}

void ExpectExact(const char* name, const LightScreen& L, const Rect& vp, int wave)
{
    const Result r = Cover(L, vp, wave);
    if (r.missing || r.doubled || r.outside)
        std::printf("  [%s] L=(%d,%d) wave=%d missing=%ld doubled=%ld outside=%ld\n", name, L.x, L.y, wave, r.missing, r.doubled, r.outside);
    CHECK(r.missing == 0);
    CHECK(r.doubled == 0);
    CHECK(r.outside == 0);
}
} // namespace

int main()
{
    const Rect vp{0, 0, 160, 90};
    const Rect vpOff{37, 21, 37 + 131, 21 + 73};   // 原点がずれた奇数サイズ

    for (int wave : {32, 64})
    {
        // 画面内（中心・四隅・端・原点ずれ）
        ExpectExact("center", LightScreen{80, 45, false, true}, vp, wave);
        ExpectExact("corner00", LightScreen{0, 0, false, true}, vp, wave);
        ExpectExact("cornerMax", LightScreen{159, 89, false, true}, vp, wave);
        ExpectExact("edge", LightScreen{0, 45, false, true}, vp, wave);
        ExpectExact("off-center", LightScreen{100, 70, false, true}, vpOff, wave);
        // 画面外（各方向・斜め・遠方）
        ExpectExact("left", LightScreen{-300, 40, false, true}, vp, wave);
        ExpectExact("right", LightScreen{900, 40, false, true}, vp, wave);
        ExpectExact("above", LightScreen{70, -500, false, true}, vp, wave);
        ExpectExact("below", LightScreen{70, 700, false, true}, vp, wave);
        ExpectExact("diag", LightScreen{-50, -40, false, true}, vp, wave);
        ExpectExact("diag2", LightScreen{260, 150, false, true}, vpOff, wave);
        ExpectExact("far", LightScreen{-1000000, 123456, false, true}, vp, wave);
        ExpectExact("farOff", LightScreen{1048576, -1048576, false, true}, vpOff, wave);
        // カメラの背後（分割は同じ。反転は向きだけ）
        ExpectExact("behind-in", LightScreen{80, 45, true, true}, vp, wave);
        ExpectExact("behind-out", LightScreen{-200, 300, true, true}, vp, wave);
    }
    // 小さいビューポートで光源位置を全走査
    {
        const Rect small{0, 0, 17, 11};
        for (int y = -20; y <= 30; ++y)
            for (int x = -20; x <= 36; ++x)
                ExpectExact("sweep", LightScreen{x, y, false, true}, small, 8);
    }

    // ProjectLight: 前方・後方・無限遠
    {
        const Rect v{0, 0, 200, 100};
        const LightScreen a = ProjectLight(0.0f, 0.0f, 1.0f, v);
        CHECK(a.valid && !a.reversed && a.x == 100 && a.y == 50);
        const LightScreen b = ProjectLight(1.0f, 1.0f, 1.0f, v);   // 右上
        CHECK(b.x == 200 && b.y == 0);
        const LightScreen c = ProjectLight(0.5f, 0.0f, -1.0f, v);  // 背後: 鏡像 + 反転
        CHECK(c.valid && c.reversed && c.x == 50 && c.y == 50);
        const LightScreen d = ProjectLight(0.3f, 0.2f, 0.0f, v);   // w = 0: 無限遠
        CHECK(d.valid && d.x > 100000 && d.y < -1000);
        const LightScreen e = ProjectLight(0.0f, 0.0f, 0.0f, v);
        CHECK(e.valid && e.x == 100 && e.y == 50);
        const LightScreen f = ProjectLight(std::nanf(""), 0.0f, 1.0f, v);
        CHECK(!f.valid);
        ExpectExact("proj-front", a, v, 64);
        ExpectExact("proj-back", c, v, 64);
        ExpectExact("proj-inf", d, v, 64);
    }
    // 空・不正入力
    {
        const auto list = BuildDispatchList(LightScreen{}, vp, 64);
        for (const Dispatch& d : list) CHECK(d.Empty());
        const auto list2 = BuildDispatchList(LightScreen{1, 1, false, true}, Rect{0, 0, 0, 0}, 64);
        for (const Dispatch& d : list2) CHECK(d.Empty());
    }

    std::printf("screen_shadow_math_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
