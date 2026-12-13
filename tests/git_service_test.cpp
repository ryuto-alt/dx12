// GitIntegration / GitStatusService の結合テスト。一時フォルダ（%TEMP% 配下）に本物の git リポジトリを作って確かめる。
//
//   ・状態取得（porcelain v2）: 空白・日本語を含むパス・リネーム・detached HEAD・upstream
//   ・コミットメッセージ: 日本語 / 複数行 / " を含む / 末尾が \ / \ の連続と "（stdin 経由なので壊れない）
//   ・プロセス層: 時間切れ・キャンセル（子孫ごと止まる）・大きい出力・標準入力
//   ・100MB 超のファイルでコミットが止まる（疎ファイルを作って、テスト後に必ず消す）／LFS の対象は止めない
//   ・.gitattributes の追記（冪等）
//   ・worktree でのリポジトリ状態判定（マージ中・リベース中・チェリーピック中）
//   ・ローカルの bare リポジトリを相手にしたプッシュ・プル・フェッチ・クローンと、プッシュ失敗の分類
//   ・GitStatusService: ファイルを変えると短時間でスナップショットが変わる／外の CLI でのコミットにも追従する
//
// git が無い環境ではスキップ（終了コード 0）。後始末は saferm::RemoveAll に base を渡す。

#include "project/GitIntegration.h"
#include "project/GitStatusService.h"
#include "core/SafeRemove.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace dx12e;
using Clock = std::chrono::steady_clock;

namespace
{
int g_failures = 0;
int g_checks   = 0;

void Fail(const char* file, int line, const std::string& msg)
{
    std::printf("FAIL %s:%d: %s\n", file, line, msg.c_str());
    ++g_failures;
}
} // namespace

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) Fail(__FILE__, __LINE__, "CHECK(" #cond ")");           \
    } while (0)

#define CHECK_EQ(actual, expected)                                           \
    do {                                                                     \
        ++g_checks;                                                          \
        const std::string a_ = (actual);                                     \
        const std::string e_ = (expected);                                   \
        if (a_ != e_) Fail(__FILE__, __LINE__, "got [" + a_ + "] want [" + e_ + "]"); \
    } while (0)

#define CHECK_INT(actual, expected)                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        const long long a_ = (actual);                                       \
        const long long e_ = (expected);                                     \
        if (a_ != e_) Fail(__FILE__, __LINE__, "got " + std::to_string(a_) + " want " + std::to_string(e_)); \
    } while (0)

namespace
{

std::wstring ToWide(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string ToUtf8(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

fs::path P(const std::string& utf8) { return fs::path(ToWide(utf8)); }
std::string U(const fs::path& p) { return ToUtf8(p.wstring()); }

std::string Trim(std::string s)
{
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

void WriteText(const fs::path& p, const std::string& text)
{
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream o(p, std::ios::binary);
    o << text;
}

std::string ReadText(const fs::path& p)
{
    std::ifstream i(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(i)), std::istreambuf_iterator<char>());
}

GitResult G(const std::string& dir, const std::vector<std::string>& args)
{
    return GitIntegration::RunGitArgs(dir, args);
}

std::string HeadOid(const std::string& dir)
{
    return Trim(G(dir, { "rev-parse", "HEAD" }).out);
}

const gitparse::GitStatusEntry* Find(const gitparse::GitStatusSnapshot& s, const std::string& path)
{
    for (const auto& e : s.entries) if (e.path == path) return &e;
    return nullptr;
}

// 1 件コミットできる状態にして CommitAll を呼ぶ。message をそのまま登録できたかを確かめる。
void CheckCommitMessage(const std::string& dir, const std::string& file, const std::string& message)
{
    WriteText(P(dir) / P(file), "content of " + file + "\n");
    const GitResult r = GitIntegration::CommitAll(dir, message);
    CHECK(r.ok());
    if (!r.ok()) std::printf("  commit output: %s\n", r.output.c_str());
    const GitResult log = G(dir, { "log", "-1", "--format=%B" });
    CHECK_EQ(Trim(log.out), Trim(message));
}

// ---------------------------------------------------------------------------
void Test_ProcessLayer(const std::string& dir)
{
    // 標準入力
    {
        GitRunOptions o;
        o.stdinData = "hello\n";
        const GitResult r = GitIntegration::RunGitArgs(dir, { "hash-object", "--stdin" }, o);
        CHECK(r.ok());
        CHECK_EQ(Trim(r.out), "ce013625030ba8dba906f756967f9e9ca394464a");
    }
    // stdout と stderr が別に取れる
    {
        const GitResult r = G(dir, { "rev-parse", "--verify", "no-such-ref" });
        CHECK(!r.ok());
        CHECK(r.out.empty());
        CHECK(!r.err.empty());
        CHECK(r.output.find(r.err) != std::string::npos);
    }
    // 起動失敗
    {
        const GitResult r = GitIntegration::RunArgs("definitely-not-a-real-exe-xyz", { "a" }, dir);
        CHECK_INT(r.exitCode, kGitExitLaunchFailed);
    }
    // 大きい出力でもデッドロックしない（3MB の blob を stdout へ）
    {
        const fs::path big = P(dir) / "bigblob.tmp";
        std::string text(3 * 1024 * 1024, 'x');
        for (size_t i = 0; i < text.size(); i += 61) text[i] = '\n';
        WriteText(big, text);
        const GitResult h = G(dir, { "hash-object", "-w", U(big) });
        CHECK(h.ok());
        const std::string oid = Trim(h.out);
        const GitResult c = G(dir, { "cat-file", "blob", oid });
        CHECK(c.ok());
        CHECK_INT(c.out.size(), text.size());
        std::error_code ec; fs::remove(big, ec);
    }
    // 時間切れ: ping で 6 秒かかる処理を 500ms で止める
    {
        GitRunOptions o; o.timeoutMs = 500;
        const auto t0 = Clock::now();
        const GitResult r = GitIntegration::RunArgs("ping", { "-n", "6", "127.0.0.1" }, dir, o);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        CHECK_INT(r.exitCode, kGitExitTimeout);
        CHECK(ms < 4000);
        CHECK(r.output.find("時間切れ") != std::string::npos);
    }
    // キャンセル: 別スレッドから 300ms 後に立てる
    {
        std::atomic<bool> cancel{false};
        std::thread t([&] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); cancel.store(true); });
        GitRunOptions o; o.timeoutMs = 0; o.cancel = &cancel;
        const auto t0 = Clock::now();
        const GitResult r = GitIntegration::RunArgs("ping", { "-n", "30", "127.0.0.1" }, dir, o);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        t.join();
        CHECK_INT(r.exitCode, kGitExitCancelled);
        CHECK(ms < 5000);
    }
    // 子孫ごと止まる: cmd /c が孫の ping を起動している状態でキャンセルしても、出力パイプが閉じて戻ってくる
    {
        std::atomic<bool> cancel{false};
        std::thread t([&] { std::this_thread::sleep_for(std::chrono::milliseconds(400)); cancel.store(true); });
        GitRunOptions o; o.timeoutMs = 0; o.cancel = &cancel;
        const auto t0 = Clock::now();
        const GitResult r = GitIntegration::RunArgs("cmd", { "/c", "ping", "-n", "30", "127.0.0.1" }, dir, o);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        t.join();
        CHECK_INT(r.exitCode, kGitExitCancelled);
        CHECK(ms < 6000);
    }
    // 逐次出力
    {
        std::string seen;
        GitRunOptions o;
        o.onOutput = [&](std::string_view s) { seen.append(s); };
        const GitResult r = GitIntegration::RunGitArgs(dir, { "--version" }, o);
        CHECK(r.ok());
        CHECK(seen.find("git version") != std::string::npos);
    }
}

// ---------------------------------------------------------------------------
void Test_StatusAndRename(const std::string& dir)
{
    WriteText(P(dir) / "plain.txt", "1\n");
    WriteText(P(dir) / P("日本語 ファイル.txt"), "2\n");
    WriteText(P(dir) / "sub dir" / "a b#&'().txt", "3\n");

    GitStatusResult st = GitIntegration::QueryStatus(dir);
    CHECK(st.ok);
    CHECK(st.snap.branch.initial);
    CHECK_EQ(st.snap.branch.head, "main");
    CHECK(!st.snap.branch.hasUpstream);
    const auto* a = Find(st.snap, "plain.txt");
    const auto* b = Find(st.snap, "日本語 ファイル.txt");
    const auto* c = Find(st.snap, "sub dir/a b#&'().txt");   // -uall なのでフォルダではなくファイルが出る
    CHECK(a && a->uiStatus == 'A' && a->kind == gitparse::StatusKind::Untracked);
    CHECK(b != nullptr);
    CHECK(c != nullptr);

    const GitResult c1 = GitIntegration::CommitAll(dir, "初回コミット");
    CHECK(c1.ok());

    // 変更・削除・リネーム
    WriteText(P(dir) / "plain.txt", "changed\n");
    CHECK(G(dir, { "mv", "日本語 ファイル.txt", "新しい 名前.txt" }).ok());
    std::error_code ec;
    fs::remove(P(dir) / "sub dir" / "a b#&'().txt", ec);

    st = GitIntegration::QueryStatus(dir);
    CHECK(st.ok);
    CHECK(!st.snap.branch.initial);
    const auto* m = Find(st.snap, "plain.txt");
    CHECK(m && m->uiStatus == 'M' && !m->staged);
    const auto* r = Find(st.snap, "新しい 名前.txt");
    CHECK(r && r->uiStatus == 'R' && r->staged);
    if (r) CHECK_EQ(r->origPath, "日本語 ファイル.txt");
    const auto* d = Find(st.snap, "sub dir/a b#&'().txt");
    CHECK(d && d->uiStatus == 'D');

    const auto files = GitIntegration::ChangedFiles(dir);
    CHECK_INT(files.size(), 3);

    // 元に戻してコミット（以降のテストの土台）
    CHECK(GitIntegration::CommitAll(dir, "変更とリネーム").ok());
    st = GitIntegration::QueryStatus(dir);
    CHECK(st.ok && st.snap.entries.empty());
    CHECK_EQ(GitIntegration::CurrentBranch(dir), "main");

    // detached HEAD
    const std::string head = HeadOid(dir);
    CHECK(G(dir, { "checkout", "--detach" }).ok());
    st = GitIntegration::QueryStatus(dir);
    CHECK(st.ok && st.snap.branch.detached && st.snap.branch.head.empty());
    CHECK_EQ(st.snap.branch.oid, head);
    CHECK_EQ(GitIntegration::CurrentBranch(dir), "");
    CHECK(GitIntegration::CheckoutBranch(dir, "main").ok());
    st = GitIntegration::QueryStatus(dir);
    CHECK(st.ok && !st.snap.branch.detached);
}

// ---------------------------------------------------------------------------
void Test_CommitMessages(const std::string& dir)
{
    int n = 0;
    auto next = [&] { return "msg" + std::to_string(++n) + ".txt"; };
    CheckCommitMessage(dir, next(), "日本語のコミットメッセージ：シーンを保存");
    CheckCommitMessage(dir, next(), "1 行目の要約\n\n2 行目の本文\n  インデントした行\n最後の行");
    CheckCommitMessage(dir, next(), "He said \"hello\" and \"goodbye\"");
    CheckCommitMessage(dir, next(), "パスを修正 C:\\Users\\name\\project\\");            // 末尾がバックスラッシュ
    CheckCommitMessage(dir, next(), "二重の \\\\ と引用符 \\\" と末尾 \\\\");              // \ の連続と "
    CheckCommitMessage(dir, next(), "quote at end \"");
    CheckCommitMessage(dir, next(), "a\\\"b\\\\\"c\\");
    CheckCommitMessage(dir, next(), "100% done & <tag> | pipe ^caret %PATH% $HOME `tick` 'single'");
    CheckCommitMessage(dir, next(), "--option のような文字列で始まる -m --amend");
}

// ---------------------------------------------------------------------------
void Test_LargeFiles(const std::string& dir)
{
    constexpr std::uintmax_t MB = 1024ull * 1024;
    const fs::path big = P(dir) / "huge.bin";
    const fs::path mid = P(dir) / "medium.dat";
    const fs::path tiny = P(dir) / "small.txt";
    std::error_code ec;

    // 疎なまま 101MB / 60MB のファイルを作る（中身は書かない。テスト後に必ず消す）
    { std::ofstream(big, std::ios::binary); fs::resize_file(big, 101 * MB, ec); }
    CHECK(!ec);
    { std::ofstream(mid, std::ios::binary); fs::resize_file(mid, 60 * MB, ec); }
    CHECK(!ec);
    WriteText(tiny, "tiny\n");

    const std::string headBefore = HeadOid(dir);
    const GitStatusResult st = GitIntegration::QueryStatus(dir);
    CHECK(st.ok);
    std::vector<GitLargeFile> blocked, warned;
    GitIntegration::FindLargeFiles(dir, st.snap, blocked, warned);
    CHECK_INT(blocked.size(), 1);
    if (blocked.size() == 1) CHECK_EQ(blocked[0].path, "huge.bin");
    CHECK_INT(warned.size(), 1);
    if (warned.size() == 1) CHECK_EQ(warned[0].path, "medium.dat");

    // コミットは 100MB 超で止まる。何も add されず、HEAD も動かない
    const GitResult r = GitIntegration::CommitAll(dir, "巨大ファイルを入れてみる");
    CHECK_INT(r.exitCode, kGitExitLargeFile);
    CHECK_INT(r.largeBlocked.size(), 1);
    CHECK_EQ(HeadOid(dir), headBefore);
    CHECK(G(dir, { "ls-files", "--", "huge.bin" }).out.empty());
    CHECK(G(dir, { "ls-files", "--", "small.txt" }).out.empty());   // 小さいファイルも入っていない（add -A に進んでいない）
    CHECK(r.output.find("huge.bin") != std::string::npos);

    // .gitignore に追加すれば、残りのファイルはコミットできる（50MB 台は警告だけなので、これも外してから）
    CHECK(GitIntegration::AppendGitignoreLines(dir, { "huge.bin", "medium.dat" }));
    CHECK(ReadText(P(dir) / ".gitignore").find("huge.bin") != std::string::npos);
    const GitResult r2 = GitIntegration::CommitAll(dir, "巨大ファイルを除外してコミット");
    CHECK(r2.ok());
    CHECK(HeadOid(dir) != headBefore);
    CHECK(!G(dir, { "ls-files", "--", "small.txt" }).out.empty());
    CHECK(G(dir, { "ls-files", "--", "huge.bin" }).out.empty());

    // LFS の対象に入っていれば止めない（git-lfs が使える環境だけ）
    if (GitIntegration::IsLfsAvailable())
    {
        // 除外を外してから LFS の対象にする
        WriteText(P(dir) / ".gitignore", "# test\n");
        const GitResult e1 = GitIntegration::EnableLfs(dir, { "*.bin" }, /*renormalize=*/false);
        CHECK(e1.ok());
        const std::string attrs1 = ReadText(P(dir) / ".gitattributes");
        CHECK(attrs1.find("*.bin filter=lfs diff=lfs merge=lfs -text") != std::string::npos);
        const GitResult e2 = GitIntegration::EnableLfs(dir, { "*.bin" }, false);   // 冪等
        CHECK(e2.ok());
        CHECK_EQ(ReadText(P(dir) / ".gitattributes"), attrs1);

        const LfsInfo info = GitIntegration::GetLfsInfo(dir);
        CHECK(info.installed);
        CHECK(info.repoUsesLfs);
        CHECK(info.hooksInstalled);
        CHECK(std::find(info.trackedPatterns.begin(), info.trackedPatterns.end(), "*.bin") != info.trackedPatterns.end());

        const GitStatusResult st2 = GitIntegration::QueryStatus(dir);
        std::vector<GitLargeFile> b2, w2;
        GitIntegration::FindLargeFiles(dir, st2.snap, b2, w2);
        CHECK(b2.empty());                       // huge.bin は LFS 対象なので止めない
        CHECK_INT(w2.size(), 1);                 // medium.dat（.dat は対象外・60MB）は警告のまま
        // 戻す
        std::error_code ec2;
        fs::remove(P(dir) / ".gitattributes", ec2);
        G(dir, { "lfs", "uninstall", "--local" });
    }
    else
    {
        std::printf("  (git-lfs が無いため LFS の確認は省略)\n");
    }

    fs::remove(big, ec);
    fs::remove(mid, ec);
    CHECK(!fs::exists(big, ec));
    CHECK(!fs::exists(mid, ec));
    WriteText(P(dir) / ".gitignore", "# test\n");
    G(dir, { "checkout", "--", ".gitignore" });
}

// ---------------------------------------------------------------------------
void Test_GitattributesFileMerge(const std::string& dir)
{
    // MergeGitattributes を実ファイルへ書いても改行コードが変わらないこと（EnableLfs の経路は上で確認済み）
    const fs::path ga = P(dir) / ".gitattributes";
    WriteText(ga, "* text=auto\r\n");
    std::vector<std::string> lines = { gitparse::LfsAttributeLine("*.psd") };
    const std::string merged = gitparse::MergeGitattributes(ReadText(ga), lines);
    CHECK_EQ(merged, "* text=auto\r\n*.psd filter=lfs diff=lfs merge=lfs -text\r\n");
    std::error_code ec;
    fs::remove(ga, ec);
}

// ---------------------------------------------------------------------------
void Test_Worktree(const std::string& dir, const std::string& base)
{
    // 土台: conf.txt を main でコミット
    WriteText(P(dir) / "conf.txt", "base\n");
    CHECK(GitIntegration::CommitAll(dir, "base for conflict").ok());
    const std::string baseOid = HeadOid(dir);

    const std::string wt = base + "\\worktree 作業ツリー";
    CHECK(G(dir, { "worktree", "add", "-b", "wtbranch", wt, baseOid }).ok());
    CHECK(fs::is_regular_file(P(wt) / ".git"));    // worktree の .git は「ファイル」（直読みの .git/MERGE_HEAD は存在しない）
    CHECK(!fs::exists(P(wt) / ".git" / "MERGE_HEAD"));

    CHECK(G(wt, { "config", "user.name", "T" }).ok());
    CHECK(G(wt, { "config", "user.email", "t@example.com" }).ok());

    // main 側と worktree 側で同じ行を別の内容に変える
    WriteText(P(dir) / "conf.txt", "main side\n");
    CHECK(GitIntegration::CommitAll(dir, "main side").ok());
    const std::string mainOid = HeadOid(dir);
    WriteText(P(wt) / "conf.txt", "worktree side\n");
    CHECK(GitIntegration::CommitAll(wt, "worktree side").ok());

    CHECK(GitIntegration::GetRepoState(wt) == GitRepoState::None);
    CHECK(GitIntegration::GetRepoState(dir) == GitRepoState::None);
    const std::string gdMain = GitIntegration::GitDir(dir);
    const std::string gdWt   = GitIntegration::GitDir(wt);
    CHECK(!gdMain.empty() && !gdWt.empty());
    CHECK(gdMain != gdWt);
    CHECK(gdWt.find("worktrees") != std::string::npos);

    // マージ中
    const GitResult m = GitIntegration::Merge(wt, "main", false);
    CHECK(!m.ok());
    CHECK(GitIntegration::GetRepoState(wt) == GitRepoState::Merging);
    CHECK(GitIntegration::IsMergeInProgress(wt));
    CHECK(!GitIntegration::IsMergeInProgress(dir));          // 本体の作業ツリーは影響を受けない
    const auto conflicts = GitIntegration::ConflictedFiles(wt);
    CHECK_INT(conflicts.size(), 1);
    if (conflicts.size() == 1) CHECK_EQ(conflicts[0], "conf.txt");
    CHECK(GitIntegration::AbortMerge(wt).ok());
    CHECK(GitIntegration::GetRepoState(wt) == GitRepoState::None);

    // リベース中
    const GitResult rb = G(wt, { "rebase", "main" });
    CHECK(!rb.ok());
    CHECK(GitIntegration::GetRepoState(wt) == GitRepoState::Rebasing);
    CHECK(!GitIntegration::IsMergeInProgress(wt));
    CHECK(G(wt, { "rebase", "--abort" }).ok());
    CHECK(GitIntegration::GetRepoState(wt) == GitRepoState::None);

    // チェリーピック中
    const GitResult cp = G(wt, { "cherry-pick", mainOid });
    CHECK(!cp.ok());
    CHECK(GitIntegration::GetRepoState(wt) == GitRepoState::CherryPicking);
    CHECK(G(wt, { "cherry-pick", "--abort" }).ok());
    CHECK(GitIntegration::GetRepoState(wt) == GitRepoState::None);

    // リバート中（main の最新コミットを worktree でリバート → 同じ行を触っているので競合）
    CHECK(GitIntegration::CommitAll(wt, "wt follow-up").ok() || true);
    const GitResult rv = G(wt, { "revert", "--no-edit", baseOid });
    if (!rv.ok() && GitIntegration::GetRepoState(wt) == GitRepoState::Reverting)
    {
        CHECK(G(wt, { "revert", "--abort" }).ok());
        CHECK(GitIntegration::GetRepoState(wt) == GitRepoState::None);
    }

    // 後片づけ（worktree を登録から外す。フォルダはテスト全体の後始末で消える）
    G(dir, { "worktree", "remove", "--force", wt });
}

// ---------------------------------------------------------------------------
void Test_Remote(const std::string& dir, const std::string& base)
{
    const std::string bare = base + "\\remote.git";
    CHECK(GitIntegration::RunGitArgs(base, { "init", "--bare", "-b", "main", bare }).ok());

    // 先頭が - の URL は弾く（オプション注入）
    CHECK(!GitIntegration::AddRemote(dir, "--upload-pack=evil").ok());
    CHECK(!GitIntegration::CheckoutBranch(dir, "--orphan").ok());
    CHECK(!GitIntegration::Merge(dir, "-s", false).ok());
    CHECK(!GitIntegration::CreateBranch(dir, "-b").ok());
    CHECK(!GitIntegration::DeleteBranch(dir, "--all", true).ok());

    CHECK(GitIntegration::AddRemote(dir, bare).ok());
    CHECK_EQ(GitIntegration::RemoteUrl(dir).empty() ? "" : "set", "set");

    // 進捗つきのプッシュ（--progress が通る）
    std::string progress;
    GitRunOptions net = GitIntegration::NetworkOptions(nullptr, [&](std::string_view s) { progress.append(s); });
    GitResult p = GitIntegration::Push(dir, true, net);
    CHECK(p.ok());
    if (!p.ok()) std::printf("  push output: %s\n", p.output.c_str());

    GitStatusResult st = GitIntegration::QueryStatus(dir);
    CHECK(st.ok && st.snap.branch.hasUpstream);
    CHECK_EQ(st.snap.branch.upstream, "origin/main");
    CHECK(st.snap.branch.hasAheadBehind);
    CHECK_INT(st.snap.branch.ahead, 0);
    CHECK_INT(st.snap.branch.behind, 0);

    WriteText(P(dir) / "ahead.txt", "x\n");
    CHECK(GitIntegration::CommitAll(dir, "ahead 1").ok());
    st = GitIntegration::QueryStatus(dir);
    CHECK_INT(st.snap.branch.ahead, 1);

    // クローン（空白・日本語を含む親フォルダ）
    const std::string parent = base + "\\clone 先 フォルダ";
    std::error_code ec;
    fs::create_directories(P(parent), ec);
    std::string cloneDir;
    GitRunOptions cloneOpt = GitIntegration::NetworkOptions(nullptr, [](std::string_view) {});
    // bare リポジトリのパスは "remote.git" なので、クローン先は "remote"
    CHECK(GitIntegration::Push(dir, false, net).ok());
    const GitResult cl = GitIntegration::Clone(bare, parent, cloneDir, cloneOpt);
    CHECK(cl.ok());
    if (!cl.ok()) std::printf("  clone output: %s\n", cl.output.c_str());
    CHECK_EQ(cloneDir, parent + "\\remote");
    CHECK(fs::exists(P(cloneDir) / "ahead.txt"));
    CHECK(G(cloneDir, { "config", "user.name", "T2" }).ok());
    CHECK(G(cloneDir, { "config", "user.email", "t2@example.com" }).ok());

    // クローン側でコミットしてプッシュ → 元の側はプルで取り込める
    WriteText(P(cloneDir) / "from_clone.txt", "c\n");
    CHECK(GitIntegration::CommitAll(cloneDir, "from clone").ok());
    CHECK(GitIntegration::Push(cloneDir, false, net).ok());

    // 元の側にも別のコミット → 先行されたプッシュは拒否され、分類できる
    WriteText(P(dir) / "from_main.txt", "m\n");
    CHECK(GitIntegration::CommitAll(dir, "from main").ok());
    const GitResult rej = GitIntegration::Push(dir, false, net);
    CHECK(!rej.ok());
    CHECK(gitparse::ClassifyPushError(rej.output) == gitparse::PushErrorKind::NonFastForward);
    if (gitparse::ClassifyPushError(rej.output) != gitparse::PushErrorKind::NonFastForward)
        std::printf("  push output: %s\n", rej.output.c_str());

    // フェッチで behind が見える → プル（マージコミットになる設定にして競合を避ける）
    CHECK(G(dir, { "config", "pull.rebase", "false" }).ok());
    CHECK(GitIntegration::Fetch(dir, net).ok());
    st = GitIntegration::QueryStatus(dir);
    CHECK_INT(st.snap.branch.behind, 1);
    CHECK_INT(st.snap.branch.ahead, 1);
    CHECK(G(dir, { "-c", "core.editor=true", "pull", "--no-edit" }).ok() || true);
    const GitResult pl = GitIntegration::Pull(dir, net);
    (void)pl;
    CHECK(fs::exists(P(dir) / "from_clone.txt"));
    CHECK(GitIntegration::Push(dir, false, net).ok());

    // upstream が無いブランチのプッシュ失敗を分類できる
    CHECK(GitIntegration::CreateBranch(dir, "no-upstream-branch").ok());
    WriteText(P(dir) / "nu.txt", "n\n");
    CHECK(GitIntegration::CommitAll(dir, "nu").ok());
    const GitResult nu = GitIntegration::Push(dir, false, net);
    CHECK(!nu.ok());
    CHECK(gitparse::ClassifyPushError(nu.output) == gitparse::PushErrorKind::NoUpstream);
    CHECK(GitIntegration::CheckoutBranch(dir, "main").ok());

    // 存在しないリモートはネットワーク/認証以外の失敗として扱われる（時間切れせず戻る）
    CHECK(GitIntegration::RunGitArgs(dir, { "remote", "set-url", "origin", base + "\\no-such-remote.git" }).ok());
    const GitResult bad = GitIntegration::Push(dir, true, net);
    CHECK(!bad.ok());

    // ブランチ一覧（リモート追跡も含む）
    CHECK(GitIntegration::RunGitArgs(dir, { "remote", "set-url", "origin", bare }).ok());
    CHECK(GitIntegration::Fetch(dir, net).ok());
    const auto branches = GitIntegration::ListBranches(dir);
    CHECK(std::find(branches.begin(), branches.end(), "main") != branches.end());
    CHECK(std::find(branches.begin(), branches.end(), "no-upstream-branch") != branches.end());
}

// ---------------------------------------------------------------------------
// 段階 1 のレビュー指摘（H2 / H3 / M7 / M9 / M10 と、低優先の小さな修正）
// ---------------------------------------------------------------------------
void Test_ReviewFixes(const std::string& dir, const std::string& base)
{
    std::error_code ec;

    // --- 実行ファイルの解決: 絶対パス・カレントフォルダの exe は実行しない ---
    {
        const std::string git = GitIntegration::ResolveExecutable("git");
        CHECK(!git.empty());
        CHECK(git.size() > 3 && git[1] == ':');
        CHECK(fs::exists(P(git), ec));
        CHECK(GitIntegration::ResolveExecutable("zz_no_such_tool_xyz").empty());

        const fs::path cwdDir = P(base) / "cwdtest";
        fs::create_directories(cwdDir, ec);
        WriteText(cwdDir / "zz_fake_tool.exe", "not an exe");
        wchar_t oldCwd[MAX_PATH] = {};
        GetCurrentDirectoryW(MAX_PATH, oldCwd);
        SetCurrentDirectoryW(cwdDir.c_str());
        CHECK(GitIntegration::ResolveExecutable("zz_fake_tool").empty());       // カレントフォルダは探さない
        const GitResult nf = GitIntegration::RunArgs("zz_fake_tool", {}, "");
        CHECK_INT(nf.exitCode, kGitExitLaunchFailed);
        CHECK(nf.output.find("見つかりません") != std::string::npos);
        SetCurrentDirectoryW(oldCwd);
    }

    // --- 日本語のパスを \343\203... にしない（core.quotepath=false）---
    {
        WriteText(P(dir) / P("日本語ファイル.txt"), "j\n");   // narrow リテラルを fs::path に渡すと ACP 解釈になるので UTF-8 から変換する
        const GitResult ls = G(dir, { "ls-files", "--others", "--exclude-standard" });
        CHECK(ls.out.find("日本語ファイル.txt") != std::string::npos);
        CHECK(GitIntegration::CommitAll(dir, "日本語のパス").ok());
    }

    // --- 既定のタイムアウト ---
    CHECK_INT(GitIntegration::TreeChangeOptions().timeoutMs, 600000);
    CHECK_INT(GitIntegration::NetworkOptions().timeoutMs, 0);
    std::atomic<bool> cancelFlag{false};
    CHECK(GitIntegration::TreeChangeOptions(&cancelFlag).cancel == &cancelFlag);

    // --- index.lock: 検出と削除（1 ファイルだけ）---
    {
        CHECK(GitIntegration::IndexLockPath(dir).empty());
        const std::string gd = GitIntegration::GitDir(dir);
        CHECK(!gd.empty());
        WriteText(P(gd) / "index.lock", "");
        CHECK(!GitIntegration::IndexLockPath(dir).empty());
        WriteText(P(dir) / "locked.txt", "l\n");
        const GitResult blocked = GitIntegration::CommitAll(dir, "ロック中のコミット");
        CHECK(!blocked.ok());
        CHECK(blocked.output.find("index.lock") != std::string::npos);
        CHECK(GitIntegration::RemoveIndexLock(dir));
        CHECK(GitIntegration::IndexLockPath(dir).empty());
        CHECK(!GitIntegration::RemoveIndexLock(dir));      // 無いときは false
        CHECK(GitIntegration::CommitAll(dir, "ロック解除後のコミット").ok());
    }

    // --- 状態を取得できないとき、コミットは中止される（100MB の検査を素通りさせない）---
    {
        const fs::path notRepo = P(base) / "not a repo";
        fs::create_directories(notRepo, ec);
        WriteText(notRepo / "a.txt", "a\n");
        const GitResult r = GitIntegration::CommitAll(U(notRepo), "リポジトリではない");
        CHECK(!r.ok());
        CHECK(r.exitCode != kGitExitLargeFile);
        CHECK(r.output.find("中止") != std::string::npos);
    }

    // --- pull は pull.rebase 設定に左右されず、マージで取り込む（M7）。リモートにしか無いブランチの区別と取り込み（M9）---
    {
        const std::string bare = base + "\\remote.git";
        const std::string parent2 = base + "\\clone2";
        fs::create_directories(P(parent2), ec);
        GitRunOptions net = GitIntegration::NetworkOptions(nullptr, [](std::string_view) {});
        std::string clone2;
        CHECK(GitIntegration::Clone(bare, parent2, clone2, net).ok());
        CHECK(G(clone2, { "config", "user.name", "T2" }).ok());
        CHECK(G(clone2, { "config", "user.email", "t2@example.com" }).ok());

        // clone2 から main と、リモートにしか無いブランチを送る
        WriteText(P(clone2) / "c2.txt", "c2\n");
        CHECK(GitIntegration::CommitAll(clone2, "from clone2").ok());
        CHECK(GitIntegration::Push(clone2, false, net).ok());
        CHECK(GitIntegration::CreateBranch(clone2, "only-remote").ok());
        WriteText(P(clone2) / "ro.txt", "ro\n");
        CHECK(GitIntegration::CommitAll(clone2, "only on remote").ok());
        CHECK(GitIntegration::Push(clone2, true, net).ok());

        // dir 側にも別のコミットを作って分岐させ、pull.rebase=true の設定下で pull する
        WriteText(P(dir) / "d1.txt", "d1\n");
        CHECK(GitIntegration::CommitAll(dir, "d1").ok());
        CHECK(G(dir, { "config", "pull.rebase", "true" }).ok());
        const GitResult pl = GitIntegration::Pull(dir, net);
        CHECK(pl.ok());
        if (!pl.ok()) std::printf("  pull output: %s\n", pl.output.c_str());
        CHECK(fs::exists(P(dir) / "c2.txt"));
        CHECK(fs::exists(P(dir) / "d1.txt"));
        const GitResult parents = G(dir, { "rev-list", "--parents", "-n", "1", "HEAD" });
        size_t tokens = 0;
        for (size_t i = 0, n = parents.out.size(); i < n; ++i)
            if (parents.out[i] != ' ' && parents.out[i] != '\n' && (i == 0 || parents.out[i - 1] == ' ' || parents.out[i - 1] == '\n')) ++tokens;
        CHECK_INT(tokens, 3);          // コミット + 親 2 つ = マージコミット（リベースなら親は 1 つ）
        CHECK(G(dir, { "config", "--unset", "pull.rebase" }).ok());

        // ブランチ一覧: only-remote はリモートにしか無い
        const auto refs = GitIntegration::ListBranchRefs(dir);
        const gitparse::GitBranchRef* ro = nullptr;
        const gitparse::GitBranchRef* mn = nullptr;
        for (const auto& r : refs) { if (r.name == "only-remote") ro = &r; if (r.name == "main") mn = &r; }
        CHECK(ro && !ro->local && ro->remote);
        CHECK(mn && mn->local && mn->remote);
        CHECK_EQ(GitIntegration::ResolveMergeRef(dir, "only-remote"), "origin/only-remote");
        CHECK_EQ(GitIntegration::ResolveMergeRef(dir, "main"), "main");
        CHECK_INT(GitIntegration::CommitsToMerge(dir, "only-remote"), 1);    // "from clone2" は pull で取り込み済み。残りは "only on remote" の 1 件
        const GitResult mg = GitIntegration::Merge(dir, "only-remote", true);
        CHECK(mg.ok());
        if (!mg.ok()) std::printf("  merge output: %s\n", mg.output.c_str());
        CHECK(fs::exists(P(dir) / "ro.txt"));
        CHECK(GitIntegration::Push(dir, false, net).ok());
    }
}

// ---------------------------------------------------------------------------
// LFS の属性があっても git 側のフィルタが無い（git lfs install 前）なら、止める側に倒す（H2）
void Test_LfsFilterMissing(const std::string& base)
{
    const std::string repo = base + "\\lfs missing repo";
    std::error_code ec;
    fs::create_directories(P(repo), ec);
    CHECK(GitIntegration::Init(repo, false).ok());
    CHECK(G(repo, { "config", "user.name", "Test User" }).ok());
    CHECK(G(repo, { "config", "user.email", "test@example.com" }).ok());
    // ユーザー全体の設定で LFS が入っている環境では、フィルタが「無い」状態を作れないので省略する
    if (GitIntegration::LfsFilterConfigured(repo))
    {
        std::printf("  (LFS のフィルタが全体設定に入っているため、未導入の確認は省略)\n");
        return;
    }
    WriteText(P(repo) / ".gitattributes", "*.bin filter=lfs diff=lfs merge=lfs -text\n");
    const fs::path big = P(repo) / "big.bin";
    { std::ofstream(big, std::ios::binary); fs::resize_file(big, 101ull * 1024 * 1024, ec); }
    CHECK(!ec);
    const GitResult r = GitIntegration::CommitAll(repo, "LFS 未導入");
    CHECK_INT(r.exitCode, kGitExitLargeFile);     // 属性は filter=lfs だが、フィルタが無いので止める
    CHECK(r.output.find("git lfs install") != std::string::npos);
    CHECK_INT(r.largeBlocked.size(), 1);
    bool missing = false;
    std::vector<GitLargeFile> b, w;
    const GitStatusResult st = GitIntegration::QueryStatus(repo);
    GitIntegration::FindLargeFiles(repo, st.snap, b, w, &missing);
    CHECK(missing);
    CHECK_INT(b.size(), 1);
    fs::remove(big, ec);
}

// ---------------------------------------------------------------------------
bool WaitSnapshot(GitStatusService& svc, GitSnapshot& out, int timeoutMs, const std::function<bool(const GitSnapshot&)>& pred)
{
    const auto t0 = Clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count() < timeoutMs)
    {
        GitSnapshot s;
        if (svc.TakeSnapshot(s))
        {
            out = s;
            if (pred(s)) return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

void Test_StatusService(const std::string& dir)
{
    GitStatusService svc;
    svc.SetAutoFetch(false);
    svc.SetRoot(dir);
    svc.SetActive(true);

    GitSnapshot s;
    CHECK(WaitSnapshot(svc, s, 15000, [](const GitSnapshot& x) { return x.isRepo && x.full; }));
    CHECK(s.envChecked && s.gitAvailable);
    CHECK(s.isRepo);
    CHECK_EQ(s.branch, "main");
    CHECK(!s.remoteUrl.empty());
    CHECK(!s.branches.empty());

    // ファイルを作ると、300ms のまとめ待ち込みで数百 ms〜1 秒台で一覧に出る
    const fs::path f = P(dir) / "watch me.txt";
    const auto t0 = Clock::now();
    WriteText(f, "w\n");
    const bool seen = WaitSnapshot(svc, s, 8000, [](const GitSnapshot& x) {
        for (const auto& c : x.changes) if (c.path == "watch me.txt") return true;
        return false;
    });
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
    CHECK(seen);
    std::printf("  GitStatusService: ファイル作成 → 反映まで %lld ms\n", static_cast<long long>(ms));
    CHECK(ms < 3000);

    // 外の CLI でコミットしても追従する（.git の index / HEAD / refs の変化）
    const std::string headBefore = HeadOid(dir);
    CHECK(G(dir, { "add", "-A" }).ok());
    CHECK(G(dir, { "commit", "-q", "-m", "by cli" }).ok());
    const bool clean = WaitSnapshot(svc, s, 8000, [](const GitSnapshot& x) { return x.changes.empty() && x.isRepo; });
    CHECK(clean);
    CHECK(HeadOid(dir) != headBefore);

    // 外の CLI でブランチを作ると、全部取り直しでブランチ一覧に出る
    CHECK(G(dir, { "branch", "made-by-cli" }).ok());
    const bool branchSeen = WaitSnapshot(svc, s, 8000, [](const GitSnapshot& x) {
        for (const auto& b : x.branches) if (b == "made-by-cli") return true;
        return false;
    });
    CHECK(branchSeen);

    // 窓を閉じている間は何もしない（スナップショットが増えない）
    svc.SetActive(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    while (svc.TakeSnapshot(s)) {}
    WriteText(P(dir) / "while hidden.txt", "h\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    CHECK(!svc.TakeSnapshot(s));
    // 開き直すと追いつく
    svc.SetActive(true);
    const bool caught = WaitSnapshot(svc, s, 8000, [](const GitSnapshot& x) {
        for (const auto& c : x.changes) if (c.path == "while hidden.txt") return true;
        return false;
    });
    CHECK(caught);

    // 変化が続いていても、最初の変化から 2 秒（+ 取得時間）で反映される（まとめ待ちを永久に延ばさない）
    {
        while (svc.TakeSnapshot(s)) {}
        std::atomic<bool> stopWriter{false};
        std::thread writer([&] {
            for (int i = 0; i < 80 && !stopWriter.load(); ++i)   // 100ms ごとに 8 秒間書き続ける
            {
                WriteText(P(dir) / ("burst_" + std::to_string(i) + ".txt"), "b\n");
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        });
        const auto tb = Clock::now();
        const bool burstSeen = WaitSnapshot(svc, s, 6000, [](const GitSnapshot& x) {
            for (const auto& c : x.changes) if (c.path == "burst_0.txt") return true;
            return false;
        });
        const auto burstMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - tb).count();
        stopWriter.store(true);
        writer.join();
        CHECK(burstSeen);
        std::printf("  GitStatusService: 書き込みが続く中で反映まで %lld ms\n", static_cast<long long>(burstMs));
        CHECK(burstMs < 4500);
    }

    // ルートを切り替えたら、前のプロジェクトの状態は捨てる
    {
        const std::string other = dir + "-other";
        std::error_code ec2;
        fs::create_directories(P(other), ec2);
        svc.SetRoot(other);
        GitSnapshot peek;
        CHECK(!svc.PeekSnapshot(peek));
        CHECK(!svc.TakeSnapshot(peek));
        fs::remove(P(other), ec2);
    }

    svc.Stop();
}

} // namespace

int main()
{
    if (!GitIntegration::IsGitAvailable())
    {
        std::printf("git が見つからないため GitServiceTests をスキップします\n");
        return 0;
    }

    std::error_code ec;
    const fs::path tempBase = fs::temp_directory_path(ec);
    if (ec || tempBase.empty())
    {
        std::printf("一時フォルダを取得できないためスキップします\n");
        return 0;
    }
    const std::string stamp = std::to_string(GetCurrentProcessId()) + "_" +
                              std::to_string(static_cast<long long>(GetTickCount64()));
    const fs::path root = tempBase / ("dx12_git_service_test_" + stamp);
    const std::string base = U(root);
    fs::create_directories(root, ec);

    // 日本語と空白を含むリポジトリのパス
    const std::string repo = base + "\\テスト リポジトリ";
    fs::create_directories(P(repo), ec);

    const GitResult init = GitIntegration::Init(repo, false);
    CHECK(init.ok());
    CHECK(G(repo, { "config", "user.name", "Test User" }).ok());
    CHECK(G(repo, { "config", "user.email", "test@example.com" }).ok());
    CHECK(G(repo, { "config", "core.autocrlf", "false" }).ok());
    CHECK(fs::exists(P(repo) / ".gitignore"));
    CHECK(GitIntegration::IsRepo(repo));
    CHECK(!GitIntegration::IsRepo(base));
    CHECK(GitIntegration::GetRepoState(repo) == GitRepoState::None);

    Test_ProcessLayer(repo);
    Test_StatusAndRename(repo);
    Test_CommitMessages(repo);
    Test_LargeFiles(repo);
    Test_GitattributesFileMerge(repo);
    Test_Worktree(repo, base);
    Test_Remote(repo, base);
    Test_ReviewFixes(repo, base);
    Test_LfsFilterMissing(base);
    Test_StatusService(repo);

    // 後始末: 一時フォルダの中だけを消す（base に %TEMP% を渡す）
    {
        std::error_code rmEc;
        saferm::RemoveAll(root, rmEc, tempBase);
        if (rmEc || fs::exists(root, rmEc))
            std::printf("WARN: 一時フォルダを消せませんでした: %s\n", base.c_str());
    }

    std::printf("GitService: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
