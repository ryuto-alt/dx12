// IblSetCache（設計書 §4.4）の単体テスト。D3D 非依存。
#include "renderer/IblSetCache.h"

#include <cstdio>
#include <cstdlib>

using dx12e::IblSetCache;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

int main()
{
    // キー: パス・パラメータが変われば別
    const uint64_t a = IblSetCache::MakeKey("a.hdr", 32, 128, 5);
    CHECK(a == IblSetCache::MakeKey("a.hdr", 32, 128, 5));
    CHECK(a != IblSetCache::MakeKey("b.hdr", 32, 128, 5));
    CHECK(a != IblSetCache::MakeKey("a.hdr", 64, 128, 5));
    CHECK(a != IblSetCache::MakeKey("a.hdr", 32, 256, 5));

    // 空き → 先頭から使う。アクティブは選ばない
    IblSetCache c;
    CHECK(c.Active() == IblSetCache::kNone);
    int t0 = c.PickBakeTarget(0);
    CHECK(t0 == 0);
    c.MarkBaked(t0, a, true, 1);
    c.Activate(t0, 1, 10);
    CHECK(c.Active() == 0);
    CHECK(c.Find(a) == 0);
    CHECK(c.PickBakeTarget(0) != 0);

    // 2 つ目を焼く。アクティブを切り替えると前のは退役（fence=20）
    const uint64_t b = IblSetCache::MakeKey("b.hdr", 32, 128, 5);
    int t1 = c.PickBakeTarget(0);
    CHECK(t1 == 1);
    c.MarkBaked(t1, b, true, 2);
    c.Activate(t1, 2, 20);
    CHECK(c.Get(0).retireFence == 20);
    // set0 は GPU が読んでいる間は焼き込み先にしない。set2 が空きなのでそれが選ばれる
    CHECK(c.PickBakeTarget(19) == 2);

    // 3 つ目
    const uint64_t d = IblSetCache::MakeKey("d.hdr", 32, 128, 5);
    c.MarkBaked(2, d, true, 3);
    c.Activate(2, 3, 30);   // set1 が fence 30 で退役
    CHECK(c.Get(1).retireFence == 30);
    // 全部埋まり: fence 完了済みなら LRU（set0 lastUse=1）
    CHECK(c.PickBakeTarget(100) == 0);
    // 完了前: set0(20) も set1(30) も読まれているかもしれない → 無し
    CHECK(c.PickBakeTarget(10) == IblSetCache::kNone);
    // 待つ相手は退役フェンスが最小の set0
    CHECK(c.PickOldestNonActive() == 0);
    // set0 の fence(20) だけ完了 → set0
    CHECK(c.PickBakeTarget(25) == 0);

    // 戻り: a は set0 にまだ有る → Find で引ける（焼き直し不要）
    CHECK(c.Find(a) == 0);
    c.Activate(0, 4, 40);
    CHECK(c.Active() == 0);
    CHECK(c.Get(2).retireFence == 40);

    // 揮発は最初に潰される（LRU より優先）
    c.MarkBaked(1, b, false, 99);   // set1 を揮発に（lastUse は新しい）
    CHECK(c.Find(b) == IblSetCache::kNone);
    CHECK(c.PickBakeTarget(1000) == 1);

    // 無効化: Find で引けなくなる
    c.Invalidate(a);
    CHECK(c.Find(a) == IblSetCache::kNone);

    c.InvalidateAll();
    CHECK(c.Find(d) == IblSetCache::kNone);

    if (g_fail == 0) std::printf("IblSetCache: all passed\n");
    return g_fail == 0 ? 0 : 1;
}
