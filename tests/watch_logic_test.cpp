// D5-3: ウォッチの純ロジック（履歴・範囲外・道筋の分解）と D5-4 の REPL 履歴。ヘッダのみ（GPU 不要）。
#include "editor/panels/WatchLogic.h"
#include "editor/panels/ReplHistory.h"

#include <cstdio>

using namespace dx12e;

namespace { int g_failures = 0; }
#define CHECK(c) do { if (!(c)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

int main()
{
    // ---- 履歴: 直近 10 秒だけ ----
    {
        watch::Series s;
        for (int i = 0; i <= 200; ++i) s.Push(i * 0.1, i);   // 0..20 秒
        CHECK(s.samples().back().t > 19.9);
        CHECK(s.samples().front().t >= 20.0 - watch::kWindowSec - 1e-9);
        CHECK(s.Size() <= 102);
        // 時間が戻ったら（Play のやり直し）捨てる
        s.Push(0.0, 5.0);
        CHECK(s.Size() == 1);
        // NaN は 0 に
        s.Push(0.1, std::nan(""));
        CHECK(s.samples().back().v == 0.0);
        // 縦軸: 全部同じ値でも幅 1
        watch::Series c; c.Push(0, 3); c.Push(1, 3);
        double lo, hi; CHECK(c.MinMax(lo, hi) && hi - lo >= 0.99);
        watch::Series e; CHECK(!e.MinMax(lo, hi));
    }
    // ---- 範囲外: 入→出の瞬間だけ発火（再開しても毎フレーム止まらない）----
    {
        watch::RangeCond r; r.enabled = true; r.lo = 0; r.hi = 10;
        CHECK(!r.Update(5));
        CHECK(r.Update(11));     // 出た瞬間
        CHECK(!r.Update(12));    // 出たまま = 発火しない
        CHECK(!r.Update(5));     // 戻る
        CHECK(r.Update(-1));     // また出た
        r.enabled = false;
        CHECK(!r.Update(100));
        watch::RangeCond a; a.enabled = true; a.lo = 0; a.hi = 1;
        CHECK(a.Update(2));      // 最初の値が既に範囲外でも 1 回は止まる
    }
    // ---- 道筋 ----
    {
        auto p = watch::ParsePath("Transform.position.y");
        CHECK(p.ok && p.comp == "Transform" && p.field == "position" && p.sub == 1);
        p = watch::ParsePath("PointLight.intensity");
        CHECK(p.ok && p.comp == "PointLight" && p.field == "intensity" && p.sub == -1);
        CHECK(watch::ParsePath("Transform.position.w").sub == 3);
        CHECK(!watch::ParsePath("Transform").ok);
        CHECK(!watch::ParsePath(".x").ok);
        CHECK(!watch::ParsePath("Transform.position.q").ok);
        CHECK(!watch::ParsePath("Transform.position.xy").ok);
        CHECK(!watch::ParsePath("A.").ok);
    }
    // ---- 表示 ----
    CHECK(watch::FormatValue(3.0) == "3");
    CHECK(watch::FormatValue(0.5) == "0.5");
    CHECK(watch::FormatValue(1234.56) == "1234.6");
    CHECK(watch::FormatValue(std::nan("")) == "nan");

    // ---- REPL の履歴（D5-4）----
    {
        repl::History h;
        CHECK(h.Prev("draft") == nullptr);          // 空
        h.Push("a"); h.Push("b"); h.Push("b"); h.Push(""); h.Push("c");
        CHECK(h.Size() == 3);                       // 連続の重複と空は積まない
        const std::string* p = h.Prev("typing");
        CHECK(p && *p == "c");
        CHECK(*h.Prev("x") == "b");
        CHECK(*h.Prev("x") == "a");
        CHECK(*h.Prev("x") == "a");                 // 先頭で止まる
        CHECK(*h.Next() == "b");
        CHECK(*h.Next() == "c");
        const std::string* d = h.Next();            // 一番新しい先を越えると書きかけへ戻る
        CHECK(d && *d == "typing");
        CHECK(h.Next() == nullptr);
        h.Push("d");                                // 積んだら位置はリセット
        CHECK(*h.Prev("") == "d");
        repl::History big;
        for (int i = 0; i < 500; ++i) big.Push("cmd" + std::to_string(i));
        CHECK(big.Size() == repl::History::kMax);
    }

    if (g_failures) { std::printf("watch_logic_test: %d failed\n", g_failures); return 1; }
    std::printf("watch_logic_test: ok\n");
    return 0;
}
