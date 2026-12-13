// GitCheckpoint（保存点）のテスト。
//  ・純ロジック: 間引き規則（数・日数・最新は必ず残す）/ ref 名
//  ・結合（本物の git・一時リポジトリ）:
//      作っても、ユーザーのブランチ・HEAD・インデックス・作業ツリー・状態が 1 バイトも変わらない
//      .gitignore と .dx12/ と 100MB 超のファイルは入らない／index.lock があっても作れる／変更が無ければ作らない
//      復元（全部・選んだファイルだけ）・復元前の保存点・保存点以外のコミットは断る／間引き
//      保存点は push されない（push / push --all / GitIntegration::Push のどれでも origin に refs/uno が届かない）
// git が無ければ結合部分はスキップ。一時フォルダは saferm で消す。

#include "project/GitCheckpoint.h"
#include "project/GitIntegration.h"
#include "core/SafeRemove.h"

#include <Windows.h>

#include <atomic>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace dx12e;
using namespace dx12e::gitcheckpoint;

static int g_failures = 0;
static int g_checks   = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)
#define CHECK_EQ(actual, expected) do { ++g_checks; const std::string a_ = (actual), e_ = (expected); \
    if (a_ != e_) { std::printf("FAIL %s:%d: got [%s] want [%s]\n", __FILE__, __LINE__, a_.c_str(), e_.c_str()); ++g_failures; } } while (0)

static void Test_Prune()
{
    const std::int64_t now = 1'000'000'000;
    const std::int64_t day = 86400;
    PruneConfig cfg;
    cfg.maxCount = 3; cfg.maxDays = 14;

    // 数: 新しい 3 件だけ残す（入力の順は問わない）
    std::vector<std::int64_t> t = { now - 5, now - 1, now - 4, now - 2, now - 3 };
    auto k = SelectKeep(t, now, cfg);
    CHECK(k.size() == 5);
    CHECK(k[1] && k[3] && k[4]);          // now-1, now-2, now-3
    CHECK(!k[0] && !k[2]);                // now-5, now-4

    // 日数: 14 日より古いものは消す（境界の 14 日ちょうどは残す）
    std::vector<std::int64_t> d = { now - 1 * day, now - 14 * day, now - 14 * day - 1, now - 30 * day };
    PruneConfig c2; c2.maxCount = 100; c2.maxDays = 14;
    auto kd = SelectKeep(d, now, c2);
    CHECK(kd[0] && kd[1] && !kd[2] && !kd[3]);

    // いちばん新しい 1 件は、古くても必ず残す
    auto kn = SelectKeep({ now - 100 * day }, now, c2);
    CHECK(kn.size() == 1 && kn[0]);
    auto kn2 = SelectKeep({ now - 100 * day, now - 200 * day }, now, c2);
    CHECK(kn2[0] && !kn2[1]);

    // maxCount が 0 以下でも最新 1 件は残る
    PruneConfig c3; c3.maxCount = 0; c3.maxDays = 14;
    auto k3 = SelectKeep({ now - 1, now - 2 }, now, c3);
    CHECK(k3[0] && !k3[1]);

    CHECK(SelectKeep({}, now, c2).empty());

    // 既定値
    PruneConfig def;
    CHECK(def.maxCount == 200 && def.maxDays == 14);

    // 既定の 200 件 / 14 日
    std::vector<std::int64_t> many;
    for (int i = 0; i < 250; ++i) many.push_back(now - i * 60);
    auto km = SelectKeep(many, now, def);
    int kept = 0;
    for (bool b : km) kept += b ? 1 : 0;
    CHECK(kept == 200);
}

static void Test_Names()
{
    CHECK_EQ(RefPrefix("abcd1234", "main"), "refs/uno/checkpoints/abcd1234/main/");
    CHECK_EQ(RefPrefix("abcd1234", "feature/a"), "refs/uno/checkpoints/abcd1234/feature/a/");
    CHECK_EQ(RefPrefix("abcd1234", ""), "refs/uno/checkpoints/abcd1234/_detached/");
    CHECK(!IsTooLarge(100ull * 1024 * 1024));
    CHECK(IsTooLarge(100ull * 1024 * 1024 + 1));

    // ref 名: 13 桁ゼロ埋めの epoch_ms + "-" + 乱数。名前順 = 時刻順
    const std::string a = MakeRefName(RefPrefix("w", "main"), 1'700'000'000'123, "abc12");
    CHECK_EQ(a, "refs/uno/checkpoints/w/main/1700000000123-abc12");
    const std::string fewDigits = MakeRefName(RefPrefix("w", "main"), 99'999'999'999, "x");   // 桁が少なくてもゼロ埋め
    CHECK(fewDigits < a);
    std::string wt, br; std::int64_t ms = 0;
    CHECK(ParseRefName(a, wt, br, ms) && wt == "w" && br == "main" && ms == 1'700'000'000'123);
    CHECK(ParseRefName(MakeRefName(RefPrefix("w", "feature/a"), 5, "r"), wt, br, ms) && br == "feature/a" && ms == 5);
    CHECK(!ParseRefName("refs/heads/main", wt, br, ms));
    CHECK(!ParseRefName("refs/uno/checkpoints/main", wt, br, ms));       // 旧形式（1 本の ref）は保存点として扱わない
    CHECK(!ParseRefName("refs/uno/checkpoints/w/main/notatime", wt, br, ms));

    // worktree の識別子: 大文字小文字・区切り・末尾の / の違いは同じ。別の場所は別
    CHECK_EQ(WorktreeIdFromGitDir("C:\\Repo\\.git"), WorktreeIdFromGitDir("c:/repo/.git/"));
    CHECK(WorktreeIdFromGitDir("C:/repo/.git") != WorktreeIdFromGitDir("C:/repo/.git/worktrees/x"));
    CHECK(WorktreeIdFromGitDir("C:/repo/.git").size() == 8);
}

// push に保存点が混ざる設定の検出
static void Test_PushLeak()
{
    CHECK(DetectPushLeak("").empty());
    CHECK(DetectPushLeak("remote.origin.push refs/heads/*:refs/heads/*\n").empty());
    CHECK(DetectPushLeak("remote.origin.push main\n").empty());
    CHECK(DetectPushLeak("remote.origin.push HEAD\n").empty());
    CHECK(DetectPushLeak("remote.origin.mirror false\n").empty());
    CHECK(!DetectPushLeak("remote.origin.push +refs/*:refs/*\n").empty());
    CHECK(!DetectPushLeak("remote.origin.push refs/uno/*:refs/uno/*\n").empty());
    CHECK(!DetectPushLeak("remote.origin.mirror true\n").empty());
    CHECK(!DetectPushLeak("remote.up.mirror yes\nremote.origin.push main\n").empty());
    CHECK(DetectPushLeak("remote.origin.mirror true\n").find("mirror") != std::string::npos);
    CHECK(DetectPushLeak("remote.origin.push +refs/*:refs/*\r\n").find("refs/*") != std::string::npos);
}

// ---- 結合 ----

static std::string U(const fs::path& p) { const std::u8string s = p.u8string(); return std::string(s.begin(), s.end()); }
static std::string Trim(std::string s)
{
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}
static void WriteText(const fs::path& p, const std::string& t)
{
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream o(p, std::ios::binary);
    o << t;
}
static std::string ReadText(const fs::path& p)
{
    std::ifstream i(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(i)), std::istreambuf_iterator<char>());
}
static GitResult G(const fs::path& dir, const std::vector<std::string>& args) { return GitIntegration::RunGitArgs(U(dir), args); }
static std::string Out(const fs::path& dir, const std::vector<std::string>& args) { return G(dir, args).out; }

// ユーザーから見える git の状態を 1 つの文字列にする
static std::string Fingerprint(const fs::path& dir)
{
    std::string s;
    s += "HEAD=" + Trim(Out(dir, { "rev-parse", "HEAD" })) + "\n";
    s += "BRANCH=" + Trim(Out(dir, { "symbolic-ref", "--short", "HEAD" })) + "\n";
    s += "HEADS=" + Out(dir, { "for-each-ref", "--format=%(refname) %(objectname)", "refs/heads", "refs/tags" }) + "\n";
    s += "INDEX=" + Out(dir, { "ls-files", "-s" }) + "\n";
    s += "STATUS=" + Out(dir, { "status", "--porcelain=v2", "--branch", "--untracked-files=all" }) + "\n";
    s += "STASH=" + Out(dir, { "stash", "list" }) + "\n";
    return s;
}

static std::string TreeFiles(const fs::path& dir, const std::string& commit)
{
    return Out(dir, { "ls-tree", "-r", "--name-only", commit });
}

static bool Has(const std::string& text, const std::string& line)
{
    size_t pos = 0;
    while (pos < text.size())
    {
        size_t e = text.find('\n', pos);
        if (e == std::string::npos) e = text.size();
        if (Trim(text.substr(pos, e - pos)) == line) return true;
        pos = e + 1;
    }
    return false;
}

static void Test_Integration(const fs::path& root)
{
    const fs::path repo = root / "repo";
    const std::string R = U(repo);
    fs::create_directories(repo);
    G(repo, { "init", "-q", "-b", "main" });
    G(repo, { "config", "user.name", "t" });
    G(repo, { "config", "user.email", "t@example.com" });
    G(repo, { "config", "core.autocrlf", "false" });
    G(repo, { "config", "commit.gpgsign", "false" });

    // 初回コミット前（unborn）でも作れる
    std::printf("[step] unborn\n");
    WriteText(repo / "early.txt", "early\n");
    {
        CreateResult e = Create(R, "最初");
        std::printf("[step] unborn created\n");
        CHECK(e.ok && e.created);
        CHECK(Has(TreeFiles(repo, e.commit), "early.txt"));
        CHECK(Trim(Out(repo, { "rev-parse", "--verify", "--quiet", "HEAD" })).empty());   // HEAD は未作成のまま
        // 1 つの保存点 = 1 本の ref（refs/uno/checkpoints/<worktree>/<ブランチ>/<epoch_ms>-<乱数>）。親は無い
        const std::string refs = Out(repo, { "for-each-ref", "--format=%(refname)", "refs/uno/checkpoints/" });
        CHECK(Trim(refs).rfind("refs/uno/checkpoints/", 0) == 0 && refs.find("/main/") != std::string::npos);
        CHECK(Trim(Out(repo, { "rev-parse", "--verify", "--quiet", e.commit + "^" })).empty());
        auto el = List(R);
        CHECK(el.size() == 1 && el[0].commit == e.commit && el[0].ref == Trim(refs));
        for (const Info& i : el) G(repo, { "update-ref", "-d", i.ref });
    }
    fs::remove(repo / "early.txt");

    WriteText(repo / ".gitignore", "ignored.txt\n");
    WriteText(repo / "a.txt", "a1\n");
    WriteText(repo / "dir" / fs::path(u8"テスト 日本語.txt"), "jp\n");
    G(repo, { "add", "-A" });
    G(repo, { "commit", "-q", "-m", "base" });

    // 作業ツリーを散らかす: 変更・ステージ済みの新規・未追跡・無視・.dx12・大きいファイル
    WriteText(repo / "a.txt", "a2 changed\n");
    WriteText(repo / "staged.txt", "staged\n");
    G(repo, { "add", "staged.txt" });
    WriteText(repo / "untracked.txt", "u\n");
    WriteText(repo / "ignored.txt", "ignored\n");
    WriteText(repo / ".dx12" / "state.bin", "dx12");
    {
        std::ofstream big(repo / "big.bin", std::ios::binary);
        big << "x";
    }
    std::error_code ec;
    fs::resize_file(repo / "big.bin", 100ull * 1024 * 1024 + 1, ec);
    CHECK(!ec);

    std::printf("[step] scattered\n");
    const std::string before = Fingerprint(repo);
    const std::string a_before = ReadText(repo / "a.txt");

    CreateResult c1 = Create(R, "テスト1");
    CHECK(c1.ok && c1.created && !c1.commit.empty());
    CHECK(c1.skippedLarge == 1 && c1.skipped.size() == 1 && c1.skipped[0] == "big.bin");
    CHECK(c1.warnings.empty());
    CHECK(c1.pushLeakWarning.empty());
    CHECK_EQ(Fingerprint(repo), before);                 // ユーザーの状態は変わらない
    CHECK_EQ(ReadText(repo / "a.txt"), a_before);
    const std::string files1 = TreeFiles(repo, c1.commit);
    CHECK(Has(files1, "a.txt") && Has(files1, "staged.txt") && Has(files1, "untracked.txt") && Has(files1, "dir/テスト 日本語.txt"));
    CHECK(!Has(files1, "ignored.txt"));
    CHECK(!Has(files1, ".dx12/state.bin"));
    CHECK(!Has(files1, "big.bin"));
    CHECK_EQ(Trim(Out(repo, { "show", c1.commit + ":a.txt" })), "a2 changed");
    // 一時インデックスが残らない
    {
        int leftover = 0;
        for (const auto& e : fs::directory_iterator(repo / ".git"))
            if (e.path().filename().string().rfind("uno-checkpoint-", 0) == 0) ++leftover;
        CHECK(leftover == 0);
    }

    std::printf("[step] c1 done\n");
    // 変更が無ければ作らない
    CreateResult c1b = Create(R, "テスト1b");
    CHECK(c1b.ok && !c1b.created && c1b.unchanged && c1b.commit == c1.commit);

    // 本物の .git/index.lock があっても作れる（一時インデックスなので衝突しない）。ユーザーのロックは触らない
    WriteText(repo / ".git" / "index.lock", "");
    WriteText(repo / "untracked.txt", "u2\n");
    CreateResult c2 = Create(R, "ロック中");
    CHECK(c2.ok && c2.created);
    CHECK(fs::exists(repo / ".git" / "index.lock"));
    fs::remove(repo / ".git" / "index.lock", ec);
    CHECK(Trim(Out(repo, { "rev-parse", "--verify", "--quiet", c2.commit + "^" })).empty());   // 鎖にしない（親なし）
    CHECK(c2.commit != c1.commit);

    // 一覧（新しい順）。入らなかった大きいファイルの記録も読める
    auto list = List(R);
    CHECK(list.size() == 2);
    CHECK(list.size() == 2 && list[0].commit == c2.commit && list[0].reason == "ロック中" && list[1].reason == "テスト1");
    CHECK(list.size() == 2 && list[0].time >= list[1].time && list[0].time > 1'600'000'000);
    CHECK(list.size() == 2 && list[1].skippedCount == 1 && list[1].skipped.size() == 1 && list[1].skipped[0] == "big.bin");
    CHECK(list.size() == 2 && list[0].skippedCount == 1);   // 2 つ目にも大きいファイルは入っていない
    CHECK(ListBranches(R).size() == 1);
    CHECK(List(R, "main", 1).size() == 1);

    // ブランチを切り替えても、ブランチごとの保存点は別（detached は _detached）
    CHECK(List(R, "other").empty());

    // 新規作成は旧値に全ゼロの OID を渡す compare-and-swap: 同じ名前の ref が既にあれば失敗し、上書きしない
    {
        const std::string zero(c2.commit.size(), '0');
        CHECK(!G(repo, { "update-ref", list[0].ref, c1.commit, zero }).ok());
        CHECK_EQ(Trim(Out(repo, { "rev-parse", list[0].ref })), c2.commit);
        // 間引きの delete は旧値つき: 旧値が違えばトランザクション全体が失敗し、1 つも消えない
        GitRunOptions o;
        o.stdinData = "delete " + list[0].ref + " " + list[0].commit + "\ndelete " + list[1].ref + " " + c2.commit + "\n";
        CHECK(!GitIntegration::RunGitArgs(R, { "update-ref", "--stdin" }, o).ok());
        CHECK(List(R).size() == 2);
    }

    // ブランチ名に / が入っても、別ブランチの保存点と混ざらない
    G(repo, { "branch", "feature/a" });
    {
        // 今のブランチ main の保存点が feature/a の一覧に出ない・feature の一覧にも出ない
        CHECK(List(R, "feature/a").empty());
        CHECK(List(R, "feature").empty());
    }

    // 復元: 全部
    WriteText(repo / "a.txt", "a3 later\n");
    fs::remove(repo / "untracked.txt");
    WriteText(repo / "later.txt", "later\n");
    auto diff = DiffToWorkTree(R, c2.commit);
    bool sawA = false, sawStaged = false;
    for (const auto& d : diff) { if (d.path == "a.txt" && d.status == 'M') sawA = true; if (d.path == "staged.txt") sawStaged = true; }
    CHECK(sawA);
    (void)sawStaged;
    const std::string idxBefore = Out(repo, { "ls-files", "-s" });
    GitResult rr = Restore(R, c2.commit, {});
    CHECK(rr.ok());
    CHECK(rr.output.find("保存点に入らない大きいファイルは戻しません: big.bin") != std::string::npos);
    CHECK(fs::exists(repo / "big.bin") && fs::file_size(repo / "big.bin") == 100ull * 1024 * 1024 + 1);   // 入らなかった大きいファイルは触らない
    CHECK_EQ(ReadText(repo / "a.txt"), "a2 changed\n");
    CHECK_EQ(ReadText(repo / "untracked.txt"), "u2\n");        // 消えていた未追跡ファイルが戻る
    CHECK(fs::exists(repo / "later.txt"));                      // 保存点に無いファイルは消さない
    CHECK_EQ(Out(repo, { "ls-files", "-s" }), idxBefore);       // インデックスは触らない
    auto list2 = List(R);
    CHECK(list2.size() == 3 && list2[0].reason == "復元の前");   // 復元の前の状態も保存点になっている
    CHECK(list2.size() == 3 && Trim(Out(repo, { "show", list2[0].commit + ":a.txt" })) == "a3 later");   // 復元前の内容が取り戻せる

    // 復元: 選んだファイルだけ
    WriteText(repo / "a.txt", "a4\n");
    WriteText(repo / "untracked.txt", "u4\n");
    GitResult rp = Restore(R, c2.commit, { "a.txt" });
    CHECK(rp.ok());
    CHECK_EQ(ReadText(repo / "a.txt"), "a2 changed\n");
    CHECK_EQ(ReadText(repo / "untracked.txt"), "u4\n");

    // 保存点ではないコミットは戻さない
    const std::string head = Trim(Out(repo, { "rev-parse", "HEAD" }));
    GitResult bad = Restore(R, head, {});
    CHECK(!bad.ok());
    GitResult bad2 = Restore(R, "not-a-hash", {});
    CHECK(!bad2.ok());
    CHECK_EQ(ReadText(repo / "a.txt"), "a2 changed\n");

    // 保存点は push されない
    const fs::path bare = root / "origin.git";
    fs::create_directories(bare);
    G(bare, { "init", "-q", "--bare", "-b", "main" });
    G(repo, { "remote", "add", "origin", U(bare) });
    G(repo, { "push", "-q", "origin", "main" });
    G(repo, { "push", "-q", "--all", "origin" });
    G(repo, { "push", "-q", "--tags", "origin" });
    GitResult pushed = GitIntegration::Push(R, true);
    CHECK(pushed.ok());
    CHECK(Out(bare, { "for-each-ref" }).find("refs/uno") == std::string::npos);
    CHECK(Out(bare, { "for-each-ref" }).find("refs/heads/main") != std::string::npos);
    const std::string fetchSpec = Out(repo, { "config", "--get-all", "remote.origin.fetch" });
    CHECK(fetchSpec.find("uno") == std::string::npos);
    // fetch / clone でも来ない
    G(repo, { "fetch", "-q", "origin" });
    CHECK(Out(repo, { "for-each-ref", "refs/remotes" }).find("uno") == std::string::npos);
    const fs::path clone = root / "clone";
    G(root, { "clone", "-q", U(bare), U(clone) });
    CHECK(Out(clone, { "for-each-ref" }).find("refs/uno") == std::string::npos);

    // push に保存点が混ざる設定（refs/* の push refspec）があっても、Git 窓の push は明示した refspec だけを送る
    G(repo, { "config", "remote.origin.push", "+refs/*:refs/*" });
    CHECK(!PushLeakRisk(R).empty());
    {
        CreateResult lk = Create(R, "漏れ警告", CreateOptions{ false });
        CHECK(lk.ok && !lk.pushLeakWarning.empty());
    }
    (void)GitIntegration::Push(R, true);
    CHECK(Out(bare, { "for-each-ref" }).find("refs/uno") == std::string::npos);
    G(repo, { "config", "--unset-all", "remote.origin.push" });
    G(repo, { "config", "remote.origin.mirror", "true" });
    CHECK(PushLeakRisk(R).find("mirror") != std::string::npos);
    (void)GitIntegration::Push(R, true);
    CHECK(Out(bare, { "for-each-ref" }).find("refs/uno") == std::string::npos);
    G(repo, { "config", "--unset-all", "remote.origin.mirror" });
    CHECK(PushLeakRisk(R).empty());

    // 100MB 超の追跡ファイル: 保存点に入らない（インデックスの古い版が入るだけ）ので、「すべて戻す」でも触らない
    {
        std::printf("[step] big tracked\n");
        G(repo, { "add", "big.bin" });
        G(repo, { "commit", "-q", "-m", "add big" });
        std::error_code re;
        fs::resize_file(repo / "big.bin", 100ull * 1024 * 1024 + 7, re);
        CHECK(!re);
        WriteText(repo / "a.txt", "a5\n");
        CreateResult bg = Create(R, "大きい追跡ファイル");
        CHECK(bg.ok && bg.created && bg.skippedLarge == 1 && bg.skipped[0] == "big.bin");
        auto bl = List(R);
        CHECK(!bl.empty() && bl[0].commit == bg.commit && bl[0].skippedCount == 1);
        GitResult ra = Restore(R, bg.commit, {});
        CHECK(ra.ok());
        CHECK(ra.output.find("保存点に入らない大きいファイルは戻しません") != std::string::npos);
        CHECK(fs::exists(repo / "big.bin") && fs::file_size(repo / "big.bin") == 100ull * 1024 * 1024 + 7);
        // 選んで戻す場合も同じ（big.bin を選んでも戻さない）
        GitResult rb = Restore(R, bg.commit, { "big.bin" });
        CHECK(fs::file_size(repo / "big.bin") == 100ull * 1024 * 1024 + 7);
        CHECK(rb.output.find("big.bin") != std::string::npos);
        fs::resize_file(repo / "big.bin", 100ull * 1024 * 1024 + 1, re);
        G(repo, { "checkout", "--", "big.bin" });
    }

    // add の一部失敗: 読めないファイル（他のプロセスが排他で開いている）があると add --ignore-errors は非 0 で終わる。
    //   Create は警告に残す。「復元の前」の保存点がそれでは不完全なので、Restore は何も戻さずに中止する
    {
        std::printf("[step] add failure\n");
        WriteText(repo / "locked.txt", "locked\n");
        HANDLE h = CreateFileW((repo / "locked.txt").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        WriteText(repo / "a.txt", "a6 before failing restore\n");
        CreateResult lc = Create(R, "ロックされたファイルあり");
        CHECK(lc.ok);
        CHECK(!lc.warnings.empty());
        GitResult rf = Restore(R, c2.commit, {});
        CHECK(!rf.ok());
        CHECK(rf.output.find("中止") != std::string::npos);
        CHECK_EQ(ReadText(repo / "a.txt"), "a6 before failing restore\n");   // 何も戻していない
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        fs::remove(repo / "locked.txt", ec);
        // 解消すれば戻せる
        GitResult rok = Restore(R, c2.commit, { "a.txt" });
        CHECK(rok.ok());
        CHECK_EQ(ReadText(repo / "a.txt"), "a2 changed\n");
    }

    // 落ちたプロセスが残した一時インデックスは、次の作成のときに消える（生きているプロセスのものは消さない）
    {
        WriteText(repo / ".git" / "uno-checkpoint-4000000000-1.idx", "stale");
        WriteText(repo / ".git" / ("uno-checkpoint-" + std::to_string(GetCurrentProcessId()) + "-9999.idx"), "mine");
        WriteText(repo / "a.txt", "a7 touch\n");
        CHECK(CleanStaleTempIndexes(U(repo / ".git")) == 1);
        CHECK(!fs::exists(repo / ".git" / "uno-checkpoint-4000000000-1.idx"));
        CHECK(fs::exists(repo / ".git" / ("uno-checkpoint-" + std::to_string(GetCurrentProcessId()) + "-9999.idx")));
        fs::remove(repo / ".git" / ("uno-checkpoint-" + std::to_string(GetCurrentProcessId()) + "-9999.idx"), ec);
    }

    // 時間切れ: 上限 1ms なら、作れずに timedOut で返る（操作は続けられる）
    {
        WriteText(repo / "a.txt", "a8 timeout\n");
        CreateOptions to; to.timeoutMs = 1;
        CreateResult tr = Create(R, "時間切れ", to);
        CHECK(!tr.ok && tr.timedOut);
        const std::atomic<bool> cancelled{true};
        CreateOptions co; co.cancel = &cancelled;
        CreateResult cr = Create(R, "中止", co);
        CHECK(!cr.ok && cr.cancelled);
    }

    // 間引き: 古い保存点を作り直して減らす
    PruneConfig pc;
    pc.maxCount = 2; pc.maxDays = 14; pc.minDrop = 1;
    const auto before2 = List(R);
    const int total = int(before2.size());
    CHECK(total >= 4);
    const std::string tipTree = before2.empty() ? std::string() : before2[0].tree;
    const std::string tipRef = before2.empty() ? std::string() : before2[0].ref;
    const int dropped = Prune(R, "", pc, std::int64_t(std::time(nullptr)));
    CHECK(dropped == total - 2);
    auto after = List(R);
    CHECK(after.size() == 2);
    // ref は残したものだけ（鎖の作り直しは無い。消したものの ref だけが消える）
    CHECK(Trim(Out(repo, { "for-each-ref", "--format=x", "refs/uno/checkpoints/" })).size() == 3);   // "x\nx" = 3 文字
    CHECK(!after.empty() && after[0].tree == tipTree && after[0].ref == tipRef);   // 最新はそのまま
    // 間引いた分の ref は全部ここに無く、残ったものの commit は変わっていない
    for (const Info& k : after)
    {
        bool found = false;
        for (const Info& b : before2) if (b.ref == k.ref && b.commit == k.commit) found = true;
        CHECK(found);
    }
    // minDrop 未満なら何もしない
    PruneConfig pc2; pc2.maxCount = 1; pc2.minDrop = 10;
    CHECK(Prune(R, "", pc2, std::int64_t(std::time(nullptr))) == 0);
    CHECK(List(R).size() == 2);

    // 最後にユーザーの状態がまだ変わっていないこと（復元で触った a.txt 以外）
    CHECK_EQ(Trim(Out(repo, { "symbolic-ref", "--short", "HEAD" })), "main");
}

// エンジンが作る .gitignore は ".dx12/" を載せる。除外指定した .dx12 が ignore にも載っていると git add は
// 「無視されているパスです」と非 0 で終わるが、これは「入らなかったファイル」ではない（警告にすると復元が中止される）。
static void Test_IgnoredDx12(const fs::path& root)
{
    const fs::path repo = root / "repo_dx12ignore";
    const std::string R = U(repo);
    fs::create_directories(repo);
    G(repo, { "init", "-q", "-b", "main" });
    G(repo, { "config", "user.name", "t" });
    G(repo, { "config", "user.email", "t@example.com" });
    G(repo, { "config", "commit.gpgsign", "false" });
    WriteText(repo / ".gitignore", ".dx12/\n");
    WriteText(repo / "a.txt", "a1\n");
    G(repo, { "add", "-A" });
    G(repo, { "commit", "-q", "-m", "base" });
    WriteText(repo / "a.txt", "a2\n");
    WriteText(repo / ".dx12" / "state.bin", "dx12");
    CreateResult c = Create(R, "dx12 を ignore");
    CHECK(c.ok && c.created);
    CHECK(c.warnings.empty());
    CHECK(!Has(TreeFiles(repo, c.commit), ".dx12/state.bin"));
    // 復元（「復元の前」の保存点を作って中止しない）
    WriteText(repo / "a.txt", "a3\n");
    const GitResult r = Restore(R, c.commit, {});
    CHECK(r.ok());
    CHECK_EQ(Trim(ReadText(repo / "a.txt")), "a2");
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Test_Prune();
    Test_Names();
    Test_PushLeak();

    if (!GitIntegration::IsGitAvailable()) { std::printf("git が無いので結合テストをスキップ\n"); }
    else
    {
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        const fs::path tempBase = fs::path(tmp);
        const fs::path root = tempBase / (L"uno_ckpt_test_" + std::to_wstring(GetCurrentProcessId()));
        std::error_code ec;
        saferm::RemoveAll(root, ec, tempBase);
        fs::create_directories(root, ec);
        Test_Integration(root);
        Test_IgnoredDx12(root);
        saferm::RemoveAll(root, ec, tempBase);
    }
    std::printf("GitCheckpointTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
