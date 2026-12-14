// D5-1: 時間倍率とコマ送りの純ロジック + GameClock の状態。ヘッダのみ（GPU 不要）。
#include "core/TimeControlLogic.h"
#include "core/GameClock.h"

#include <cmath>
#include <cstdio>

using namespace dx12e;

namespace { int g_failures = 0; }
#define CHECK(c) do { if (!(c)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static bool Near(float a, float b, float eps) { return std::fabs(a - b) <= eps; }

// 重力落下（半陰解法。物理と同じ「dt を渡して積分する」形）。実時間 frames フレームぶん落とした距離。
static float FallDistance(float scale, int frames, float realDt)
{
    float v = 0.0f, y = 0.0f;
    for (int i = 0; i < frames; ++i)
    {
        const float dt = timectl::SimDt(realDt, scale, /*fixedDtActive=*/false, /*stepNow=*/false);
        v += 9.81f * dt;
        y += v * dt;
    }
    return y;
}

int main()
{
    // 段
    CHECK(timectl::kScaleCount == 6);
    CHECK(timectl::ScaleIndex(0.5f) == 2);
    CHECK(timectl::ScaleIndex(1.0f) == 3);
    CHECK(timectl::ScaleIndex(3.0f) == -1);
    CHECK(Near(timectl::SnapScale(0.3f), 0.25f, 1e-6f));
    CHECK(Near(timectl::SnapScale(100.0f), 4.0f, 1e-6f));
    CHECK(Near(timectl::SnapScale(-1.0f), 0.1f, 1e-6f));
    CHECK(Near(timectl::SnapScale(std::nanf("")), 0.1f, 1e-6f));

    // 倍率 0.5 の落下距離: 実 1 秒（60 フレーム）で、シミュレーションは 0.5 秒ぶん。
    //   d ≈ g t^2 / 2 → 1 倍: 4.905 / 0.5 倍: 1.226（半陰解法の誤差ぶんは許容）
    const float d1  = FallDistance(1.0f, 60, 1.0f / 60.0f);
    const float dh  = FallDistance(0.5f, 60, 1.0f / 60.0f);
    CHECK(Near(d1, 4.905f, 0.1f));
    CHECK(Near(dh, 1.226f, 0.05f));
    CHECK(Near(dh / d1, 0.25f, 0.02f));   // 時間が半分 → 距離は 1/4
    // 0.5 倍で 2 倍の時間（120 フレーム）回せば 1 倍の 60 フレームと同じ所へ着く
    CHECK(Near(FallDistance(0.5f, 120, 1.0f / 60.0f), d1, 0.1f));

    // MCP の決定論ステップ中は倍率を掛けない（N*dt 秒の約束）
    CHECK(Near(timectl::SimDt(1.0f / 60.0f, 0.25f, true, false), 1.0f / 60.0f, 1e-9f));
    // コマ送りは常に 1/60（倍率・実 dt に関係なく）
    CHECK(Near(timectl::SimDt(0.0333f, 0.1f, false, true), 1.0f / 60.0f, 1e-9f));
    CHECK(Near(timectl::SimDt(0.0333f, 4.0f, false, true), 1.0f / 60.0f, 1e-9f));
    CHECK(Near(timectl::SimulatedSeconds(1.0f / 60.0f, 2.0f, 30), 1.0f, 1e-5f));

    // GameClock: 倍率は GetDeltaTime を変えない / 不正値は 1 に戻る
    GameClock c;
    CHECK(Near(c.TimeScale(), 1.0f, 1e-9f));
    c.SetTimeScale(0.25f);
    CHECK(Near(c.TimeScale(), 0.25f, 1e-9f));
    CHECK(Near(c.GetDeltaTime(), 0.0f, 1e-9f));
    c.SetTimeScale(-3.0f);
    CHECK(Near(c.TimeScale(), 1.0f, 1e-9f));

    // コマ送り要求は 1 回だけ消費される（1 要求 = 1 フレーム）
    CHECK(!c.ConsumeStep());
    c.RequestStep();
    c.RequestStep();   // 2 回押しても 1 フレーム
    CHECK(c.ConsumeStep());
    CHECK(!c.ConsumeStep());

    if (g_failures) { std::printf("time_control_test: %d failed\n", g_failures); return 1; }
    std::printf("time_control_test: ok\n");
    return 0;
}
