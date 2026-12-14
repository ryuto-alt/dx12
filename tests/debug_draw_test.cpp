// D5-2: Lua debug.* の受け皿 DebugDrawQueue の純ロジック。ヘッダのみ（GPU 不要）。
#include "core/DebugDrawQueue.h"

#include <cstdio>

using namespace dx12e;

namespace { int g_failures = 0; }
#define CHECK(c) do { if (!(c)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static const DirectX::XMFLOAT3 kO{0, 0, 0}, kX{1, 0, 0}, kRed{1, 0, 0};

int main()
{
    // 無効なら何も溜めない（配布・表示 OFF ＝ ゴールデン不変の根拠）
    {
        DebugDrawQueue q;
        CHECK(!q.Enabled());
        q.AddLine(kO, kX, kRed, 1.0f, false);
        q.AddSphere(kO, 1.0f, kRed, 1.0f, false);
        q.AddBox(kO, kX, kO, kRed, 1.0f, true);
        q.AddArrow(kO, kX, kRed, 1.0f, true);
        q.AddText(kO, "x", kRed, 1.0f, false);
        CHECK(q.Empty());
        CHECK(q.lines().empty() && q.texts().empty());
    }
    // 形ごとの線の本数
    {
        DebugDrawQueue q; q.SetEnabled(true);
        q.AddLine(kO, kX, kRed, 0, false);                 CHECK(q.lines().size() == 1);
        q.Clear(); q.AddBox(kO, kX, kO, kRed, 0, false);   CHECK(q.lines().size() == 12);
        q.Clear(); q.AddSphere(kO, 1.0f, kRed, 0, false, 16); CHECK(q.lines().size() == 48);   // 3 円 x 16
        q.Clear(); q.AddArrow(kO, kX, kRed, 0, false);     CHECK(q.lines().size() == 5);       // 軸 + 鏃 4 本
        q.Clear(); q.AddArrow(kO, kO, kRed, 0, false);     CHECK(q.lines().size() == 1);       // 長さ 0 は軸だけ（NaN を出さない）
    }
    // 寿命: sec=0 は次の Tick で消える / sec>0 は秒で減る / 一時停止（Tick が呼ばれない）中は残る
    {
        DebugDrawQueue q; q.SetEnabled(true);
        q.AddLine(kO, kX, kRed, 0.0f, false);
        q.AddLine(kO, kX, kRed, 1.0f, false);
        q.AddText(kO, "a", kRed, 0.0f, false);
        q.AddText(kO, "b", kRed, 1.0f, true);
        CHECK(q.lines().size() == 2 && q.texts().size() == 2);   // 追加した同じフレームは見える
        q.Tick(0.4f);
        CHECK(q.lines().size() == 1 && q.texts().size() == 1);   // 1 フレームものは消え、1 秒ものは残る
        q.Tick(0.4f);
        CHECK(q.lines().size() == 1);
        q.Tick(0.4f);                                             // 合計 1.2 秒 > 1 秒
        CHECK(q.Empty());
    }
    // 負・NaN の秒は 1 フレーム扱い
    {
        DebugDrawQueue q; q.SetEnabled(true);
        q.AddLine(kO, kX, kRed, -5.0f, false);
        q.AddLine(kO, kX, kRed, std::nanf(""), false);
        q.Tick(0.016f);
        CHECK(q.Empty());
    }
    // 本数の上限
    {
        DebugDrawQueue q; q.SetEnabled(true);
        for (std::size_t i = 0; i < DebugDrawQueue::kMaxLines + 50; ++i) q.AddLine(kO, kX, kRed, 5.0f, false);
        CHECK(q.lines().size() == DebugDrawQueue::kMaxLines);
        CHECK(q.dropped() == 50);
        for (std::size_t i = 0; i < DebugDrawQueue::kMaxTexts + 5; ++i) q.AddText(kO, "t", kRed, 5.0f, false);
        CHECK(q.texts().size() == DebugDrawQueue::kMaxTexts);
        q.Tick(0.0f);
        CHECK(q.dropped() == 0);
        q.AddText(kO, std::string(1000, 'x'), kRed, 1.0f, false);
        // 満杯なので入らない。空にしてから長さを確認
        q.Clear(); q.AddText(kO, std::string(1000, 'x'), kRed, 1.0f, false);
        CHECK(q.texts()[0].msg.size() == DebugDrawQueue::kMaxTextLen);
    }
    // 無効化で全部消える（Play 停止・OFF 切替）
    {
        DebugDrawQueue q; q.SetEnabled(true);
        q.AddLine(kO, kX, kRed, 10.0f, true);
        q.SetEnabled(false);
        CHECK(q.Empty());
    }
    // Flatten: 深度あり / なしを分けて出す
    {
        DebugDrawQueue q; q.SetEnabled(true);
        q.AddLine(kO, kX, kRed, 1.0f, false);
        q.AddLine(kO, kX, kRed, 1.0f, true);
        q.AddLine(kO, kX, kRed, 1.0f, true);
        int plain = 0, dep = 0;
        q.Flatten(false, [&](const auto&, const auto&, const auto&) { ++plain; });
        q.Flatten(true,  [&](const auto&, const auto&, const auto&) { ++dep; });
        CHECK(plain == 1 && dep == 2);
    }

    if (g_failures) { std::printf("debug_draw_test: %d failed\n", g_failures); return 1; }
    std::printf("debug_draw_test: ok\n");
    return 0;
}
