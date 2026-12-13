// GitLfsLocks の純ロジック（git lfs locks --json の解析・失敗の分類・パスの変換）。git / git-lfs は起動しない。

#include "project/GitLfsLocks.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace dx12e::gitlocks;

static int g_failures = 0;
static int g_checks   = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

static void Test_ParseArray()
{
    const std::string j = R"([
      {"id":"17","path":"assets/a.blend","owner":{"name":"Fred"},"locked_at":"2016-05-17T15:49:06+00:00"},
      {"id":"18","path":"assets\\b.psd","owner":"Anna","locked_at":"2016-05-18T00:00:00Z"},
      {"id":"19","path":"","owner":{"name":"X"}}
    ])";
    std::vector<LfsLock> out;
    CHECK(ParseLocksJson(j, out));
    CHECK(out.size() == 2);                      // path が空のものは捨てる
    CHECK(out[0].id == "17" && out[0].path == "assets/a.blend" && out[0].owner == "Fred");
    CHECK(out[0].lockedAt == "2016-05-17T15:49:06+00:00");
    CHECK(out[1].path == "assets/b.psd" && out[1].owner == "Anna");   // \ は / にそろえる
    CHECK(!out[0].mine);
}

static void Test_ParseVerify()
{
    const std::string j = R"({"ours":[{"id":"1","path":"a.hf","owner":{"name":"me"}}],
                              "theirs":[{"id":"2","path":"b.smsh","owner":{"name":"you"}}],"next_cursor":""})";
    std::vector<LfsLock> out;
    CHECK(ParseLocksJson(j, out));
    CHECK(out.size() == 2);
    CHECK(out[0].mine && out[0].path == "a.hf");
    CHECK(!out[1].mine && out[1].owner == "you");
}

static void Test_ParseBadAndEmpty()
{
    std::vector<LfsLock> out;
    CHECK(ParseLocksJson("[]", out) && out.empty());
    CHECK(ParseLocksJson(R"({"ours":[],"theirs":[]})", out) && out.empty());
    CHECK(!ParseLocksJson("not json", out) && out.empty());
    CHECK(!ParseLocksJson("", out));
    CHECK(!ParseLocksJson(R"({"foo":1})", out));
    CHECK(ParseLocksJson(R"([42, "x", {"id":3,"path":"p.bin"}])", out) && out.size() == 1 && out[0].id == "3");   // 数値の id
}

static void Test_Classify()
{
    std::string r;
    CHECK(ClassifyLocksFailure("git: 'lfs' is not a git command. See 'git --help'.", &r) == Availability::NoLfs);
    CHECK(ClassifyLocksFailure("error: Server does not support locking", &r) == Availability::Unsupported);
    CHECK(ClassifyLocksFailure("Locking is not supported by this server", &r) == Availability::Unsupported);
    CHECK(r.find("対応していません") != std::string::npos);
    // 404 は「権限がない」と「非対応」を区別できないので、どちらとも取れる文言にする
    CHECK(ClassifyLocksFailure("batch response: Repository or object not found: https://x/info/lfs/locks (404)", &r) == Availability::Unsupported);
    CHECK(r.find("権限がないか") != std::string::npos && r.find("非対応") != std::string::npos);
    CHECK(ClassifyLocksFailure("fatal: 'origin' does not appear to be a git repository", &r) == Availability::NoRemote);
    CHECK(ClassifyLocksFailure("batch response: Authentication required", &r) == Availability::Error && !r.empty());
    CHECK(ClassifyLocksFailure("", &r) == Availability::Error && !r.empty());
    CHECK(ClassifyLocksFailure("x", nullptr) == Availability::Error);
}

static void Test_PathAndFind()
{
    CHECK(ToRepoRelative("C:\\proj\\game", "C:\\proj\\game\\assets\\a.blend") == "assets/a.blend");
    CHECK(ToRepoRelative("C:/proj/game/", "c:/PROJ/game/assets/a.blend") == "assets/a.blend");   // 大文字小文字は区別しない・元の綴りを返す
    CHECK(ToRepoRelative("C:/proj/game", "C:/proj/game2/a.blend").empty());                    // 前方一致だけの別フォルダ
    CHECK(ToRepoRelative("C:/proj/game", "C:/other/a.blend").empty());
    CHECK(ToRepoRelative("C:/proj/game", "assets\\x.psd") == "assets/x.psd");
    CHECK(ToRepoRelative("C:/proj/game", "../x").empty());
    CHECK(ToRepoRelative("C:/proj/game", "C:/proj/game/../x").empty());

    std::vector<LfsLock> locks;
    ParseLocksJson(R"([{"id":"1","path":"Assets/Map.hf","owner":"a"}])", locks);
    CHECK(FindLock(locks, "assets/map.hf") != nullptr);
    CHECK(FindLock(locks, "assets/other.hf") == nullptr);
}

// --verify が使えない古い git-lfs: 自分の名前と owner を比べて自分のロックを見分ける。名前が分からなければ判定しない
static void Test_SelfDetect()
{
    // 候補: URL のユーザー名（git は共通名なので除く）・設定の名前・gh の名前。大文字小文字は同じ扱い・重複なし
    auto c = SelfNameCandidates("https://alice@github.com/o/r.git", { "Bob\n", "" }, "alice");
    CHECK(c.size() == 2 && c[0] == "alice" && c[1] == "Bob");
    CHECK(SelfNameCandidates("git@github.com:o/r.git", {}, "").empty());
    CHECK(SelfNameCandidates("ssh://git@github.com/o/r.git", {}, "").empty());
    CHECK(SelfNameCandidates("https://carol:secret@host/o/r", {}, "").size() == 1);
    CHECK(SelfNameCandidates("https://carol:secret@host/o/r", {}, "")[0] == "carol");
    CHECK(SelfNameCandidates("https://github.com/o/r", {}, "dave").size() == 1);

    std::vector<LfsLock> locks;
    ParseLocksJson(R"([{"id":"1","path":"a.bin","owner":{"name":"Alice"}},{"id":"2","path":"b.bin","owner":{"name":"Eve"}},{"id":"3","path":"c.bin"}])", locks);
    CHECK(locks.size() == 3);
    // 名前が 1 つも分からない: 判定できない（false）。mine は付けない
    CHECK(!MarkMine(locks, {}));
    CHECK(!locks[0].mine && !locks[1].mine && !locks[2].mine);
    // 分かれば owner と照合する（大文字小文字は無視）。owner が無いロックは自分扱いにしない
    CHECK(MarkMine(locks, { "alice" }));
    CHECK(locks[0].mine && !locks[1].mine && !locks[2].mine);

    // 判定できない結果は LockState::Locked（中立）、強制解除の持ち主も返さない
    LockService svc;
    LocksResult res;
    res.avail = Availability::Available;
    res.locks = locks;
    res.ownerKnown = false;
    svc.SetCacheForTest(res);
    CHECK(svc.StateFor("b.bin") == LockState::Locked);
    CHECK(svc.OtherOwnerOf("b.bin").empty());
    res.ownerKnown = true;
    svc.SetCacheForTest(res);
    CHECK(svc.StateFor("a.bin") == LockState::Mine);
    CHECK(svc.StateFor("b.bin") == LockState::Other);
    CHECK(svc.OtherOwnerOf("b.bin") == "Eve");
    CHECK(svc.StateFor("zzz.bin") == LockState::None);
}

int main()
{
    Test_SelfDetect();
    Test_ParseArray();
    Test_ParseVerify();
    Test_ParseBadAndEmpty();
    Test_Classify();
    Test_PathAndFind();
    std::printf("GitLfsLocksTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
