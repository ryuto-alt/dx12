#include "project/GitOps.h"

#include "core/AtomicFile.h"
#include "core/Logger.h"
#include "core/SafeRemove.h"
#include "scene/SceneFormatV2.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

namespace dx12e::gitops
{

namespace fs = std::filesystem;

namespace
{

fs::path P(const std::string& utf8) { return atomicfile::PathFromUtf8(utf8); }

GitResult Fail(const std::string& message)
{
    GitResult r;
    r.exitCode = 1;
    r.output = r.err = message;
    return r;
}

GitResult Run(const std::string& root, std::vector<std::string> args, const GitRunOptions& opt)
{
    return GitIntegration::RunGitArgs(root, args, opt);
}

bool ReadFileAll(const fs::path& p, std::string& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

std::string NowStamp()
{
    const std::time_t t = std::time(nullptr);
    std::tm tmv{};
    localtime_s(&tmv, &t);
    return DiscardStamp(tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
}

std::string NowText()
{
    const std::time_t t = std::time(nullptr);
    std::tm tmv{};
    localtime_s(&tmv, &t);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tmv);
    return buf;
}

std::vector<std::string> PathArgs(const std::vector<std::string>& head, const std::vector<std::string>& paths)
{
    std::vector<std::string> a = head;
    a.push_back("--");
    for (const auto& p : paths) a.push_back(p);
    return a;
}

bool HasCommits(const std::string& root)
{
    return GitIntegration::RunGitArgs(root, { "rev-parse", "--verify", "-q", "HEAD" }).ok();
}

// 退避フォルダ（<root>/.dx12/discarded）の古い回を整理する
void PruneDiscarded(const fs::path& discardedRoot)
{
    std::error_code ec;
    std::vector<std::string> names;
    for (fs::directory_iterator it(discardedRoot, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_directory(ec)) names.push_back(atomicfile::Utf8FromPath(it->path().filename()));
    for (const std::string& n : DiscardSetsToPrune(names))
    {
        std::error_code rec;
        saferm::RemoveAll(discardedRoot / P(n), rec, discardedRoot);
    }
}

} // namespace

// ---------------------------------------------------------------- ステージ

GitResult Stage(const std::string& root, const std::vector<std::string>& paths, const GitRunOptions& opt)
{
    if (paths.empty()) return Fail("対象がありません");
    // -A: 削除もステージする
    return Run(root, PathArgs({ "add", "-A" }, paths), opt);
}

GitResult Unstage(const std::string& root, const std::vector<std::string>& paths, const GitRunOptions& opt)
{
    if (paths.empty()) return Fail("対象がありません");
    if (HasCommits(root)) return Run(root, PathArgs({ "restore", "--staged" }, paths), opt);
    return Run(root, PathArgs({ "rm", "--cached", "-r", "-q", "-f" }, paths), opt);   // 最初のコミット前は HEAD が無い
}

GitResult CommitStaged(const std::string& root, const std::string& message, const GitRunOptions& baseOpt)
{
    GitIntegration::EnsureIdentity(root);
    const GitStatusResult st = GitIntegration::QueryStatus(root, true, baseOpt.cancel);
    if (!st.ok)
    {
        GitResult r = Fail("状態を取得できなかったため、大きいファイルの検査ができません。コミットを中止しました。\n" + st.error);
        return r;
    }
    gitparse::GitStatusSnapshot staged;
    staged.branch = st.snap.branch;
    for (const auto& e : st.snap.entries)
        if (e.staged) staged.entries.push_back(e);

    std::vector<GitLargeFile> blocked, warned;
    bool lfsMissing = false;
    GitIntegration::FindLargeFiles(root, staged, blocked, warned, &lfsMissing);
    if (!blocked.empty())
    {
        GitResult r;
        r.exitCode = kGitExitLargeFile;
        r.largeBlocked = std::move(blocked);
        r.largeWarned = std::move(warned);
        r.output = "100MB 以上のファイルがあるため、コミットを中止しました（GitHub は 100MB を超えるファイルを受け付けません）:\n";
        for (const auto& f : r.largeBlocked) r.output += "  " + f.path + "（" + std::to_string(f.size / (1024 * 1024)) + " MB）\n";
        if (lfsMissing) r.output += "このリポジトリは LFS で管理する設定ですが、git の LFS が有効になっていません（git lfs install が必要です）。\n";
        r.output += "Git LFS で管理するか、ステージから外してください。\n";
        r.err = r.output;
        return r;
    }
    GitRunOptions opt = baseOpt;
    opt.stdinData = message;
    GitResult c = Run(root, { "commit", "-F", "-" }, opt);
    c.largeWarned = std::move(warned);
    return c;
}

// ---------------------------------------------------------------- 破棄

DiscardItem DiscardItemFromEntry(const gitparse::GitStatusEntry& e)
{
    DiscardItem d;
    d.path = e.path;
    d.origPath = e.origPath;
    if (e.kind == gitparse::StatusKind::Untracked) d.kind = DiscardKind::Untracked;
    else if (e.x == 'A' || e.kind == gitparse::StatusKind::Renamed) d.kind = DiscardKind::AddedToIndex;
    else d.kind = DiscardKind::Tracked;
    return d;
}

GitResult Discard(const std::string& root, const std::vector<DiscardItem>& items, std::string* backupDir, const GitRunOptions& opt)
{
    if (items.empty()) return Fail("対象がありません");
    for (const auto& it : items)
        if (!IsSafeRelPath(it.path) || (!it.origPath.empty() && !IsSafeRelPath(it.origPath)))
            return Fail("安全でないパスが含まれています: " + it.path);

    // 1) 退避（失敗したら何も破棄しない）
    std::string stamp = NowStamp();
    const fs::path discardedRoot = P(root) / L".dx12" / L"discarded";
    std::error_code ec;
    for (int n = 2; fs::exists(discardedRoot / P(stamp), ec) && n < 100; ++n) stamp = NowStamp() + "_" + std::to_string(n);
    const fs::path dir = discardedRoot / P(stamp);
    int saved = 0;
    for (const auto& it : items)
    {
        const fs::path src = P(root) / P(it.path);
        if (!fs::is_regular_file(src, ec)) continue;   // 削除された変更など、今は中身が無いもの
        const fs::path dst = dir / P(it.path);
        fs::create_directories(dst.parent_path(), ec);
        if (ec) return Fail("退避先を作れませんでした: " + atomicfile::Utf8FromPath(dst.parent_path()));
        fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
        if (ec) return Fail("退避できなかったため、破棄を中止しました: " + it.path);
        ++saved;
    }
    if (backupDir && saved > 0) *backupDir = atomicfile::Utf8FromPath(dir);

    // 2) 破棄
    std::vector<std::string> restore, removeIdx;
    GitResult last;
    last.exitCode = 0;
    std::string log;
    for (const auto& it : items)
    {
        switch (it.kind)
        {
        case DiscardKind::Untracked:
        {
            std::error_code rec;
            fs::remove(P(root) / P(it.path), rec);
            if (rec) { log += "削除できませんでした: " + it.path + "\n"; last.exitCode = 1; }
            break;
        }
        case DiscardKind::AddedToIndex:
            removeIdx.push_back(it.path);
            if (!it.origPath.empty()) restore.push_back(it.origPath);
            break;
        case DiscardKind::Tracked:
            restore.push_back(it.path);
            break;
        }
    }
    if (!removeIdx.empty())
    {
        GitResult r = Run(root, PathArgs({ "rm", "-f", "-q" }, removeIdx), opt);
        log += r.output;
        if (!r.ok()) last.exitCode = r.exitCode;
    }
    if (!restore.empty())
    {
        GitResult r = Run(root, PathArgs({ "restore", "--source=HEAD", "--staged", "--worktree" }, restore), opt);
        log += r.output;
        if (!r.ok()) last.exitCode = r.exitCode;
    }
    PruneDiscarded(discardedRoot);
    last.output = log.empty() ? "破棄しました" : log;
    last.err = last.output;
    return last;
}

// ---------------------------------------------------------------- 退避

GitResult StashPush(const std::string& root, const std::string& branch, std::string* outSha, std::string* outMessage, const GitRunOptions& opt)
{
    const std::string msg = StashMessage(branch, NowText());
    if (outMessage) *outMessage = msg;
    if (outSha) outSha->clear();
    GitIntegration::EnsureIdentity(root);
    const std::vector<StashEntry> before = StashList(root, opt.cancel);
    GitResult r = Run(root, { "stash", "push", "-u", "-m", msg }, opt);
    if (!r.ok()) return r;
    // 変更が無いと git は何も作らず成功で終わる（メッセージは言語で変わるので、一覧に「前に無かった自分の退避」が増えたかで判断する。
    // 同じ秒に 2 回押されてメッセージが同じでも、sha が違うので取り違えない）
    const std::vector<StashEntry> list = StashList(root, opt.cancel);
    int found = -1;
    for (size_t k = 0; k < list.size() && found < 0; ++k)
    {
        if (list[k].userMessage != msg) continue;
        bool existed = false;
        for (const auto& b : before) if (b.sha == list[k].sha) { existed = true; break; }
        if (!existed) found = static_cast<int>(k);
    }
    if (found < 0)
    {
        r.output = "退避する変更がありません";
        return r;
    }
    if (outSha) *outSha = list[static_cast<size_t>(found)].sha;
    return r;
}

std::vector<StashEntry> StashList(const std::string& root, const std::atomic<bool>* cancel)
{
    GitRunOptions opt;
    opt.cancel = cancel;
    const GitResult r = Run(root, { "stash", "list", "-z", "--format=%H%x00%gd%x00%gs%x00%ct" }, opt);
    if (!r.ok()) return {};
    return ParseStashList(r.out);
}

GitResult StashDrop(const std::string& root, const std::string& sha)
{
    const std::vector<StashEntry> list = StashList(root);
    const int i = FindStashIndex(list, sha);
    if (i < 0) return Fail("その退避は見つかりません（すでに削除されたか、別の操作で動きました）");
    const std::string ref = list[static_cast<size_t>(i)].ref;
    // 直前の確認: 位置が動いて別の退避を指していないか
    const GitResult v = Run(root, { "rev-parse", "--verify", "-q", ref }, {});
    std::string cur = v.out;
    while (!cur.empty() && (cur.back() == '\n' || cur.back() == '\r')) cur.pop_back();
    if (!v.ok() || cur != list[static_cast<size_t>(i)].sha) return Fail("退避の位置が変わったため、削除を中止しました。もう一度開き直してください");
    return Run(root, { "stash", "drop", ref }, {});
}

GitResult StashApply(const std::string& root, const std::string& sha, bool dropAfter, const GitRunOptions& opt)
{
    const std::vector<StashEntry> list = StashList(root, opt.cancel);
    const int i = FindStashIndex(list, sha);
    if (i < 0) return Fail("その退避は見つかりません");
    const std::string full = list[static_cast<size_t>(i)].sha;
    GitResult r = Run(root, { "stash", "apply", full }, opt);
    if (!r.ok()) return r;   // 競合などで失敗したときは退避を残す
    if (dropAfter)
    {
        const GitResult d = StashDrop(root, full);
        r.output += d.ok() ? "\n退避を削除しました" : "\n（退避の削除に失敗: " + d.output + "）";
    }
    return r;
}

// ---------------------------------------------------------------- 履歴

LogPage ReadLog(const std::string& root, int skip, int count, const std::string& path, const std::atomic<bool>* cancel)
{
    LogPage page;
    GitRunOptions opt;
    opt.cancel = cancel;
    std::vector<std::string> args = { "log", "--topo-order", "-z", "--format=%H%x00%P%x00%an%x00%ae%x00%at%x00%D%x00%s",
                                      "-n", std::to_string(count), "--skip", std::to_string(skip) };
    if (path.empty())
    {
        args.push_back("--branches"); args.push_back("--remotes"); args.push_back("--tags"); args.push_back("HEAD");
    }
    else
    {
        args.push_back("--follow");
        args.push_back("HEAD");
        args.push_back("--");
        args.push_back(path);
    }
    const GitResult r = Run(root, args, opt);
    if (!r.ok())
    {
        // まだコミットが無い
        if (r.output.find("does not have any commits") != std::string::npos || r.output.find("unknown revision") != std::string::npos)
        {
            page.ok = true;
            return page;
        }
        page.error = r.output;
        return page;
    }
    page.ok = true;
    page.commits = githistory::ParseGitLog(r.out);
    page.hasMore = static_cast<int>(page.commits.size()) >= count;
    return page;
}

std::vector<NameStatus> CommitChanges(const std::string& root, const githistory::GitCommit& c, const std::atomic<bool>* cancel)
{
    GitRunOptions opt;
    opt.cancel = cancel;
    GitResult r;
    if (c.parents.empty())
        r = Run(root, { "diff-tree", "--root", "--no-commit-id", "--name-status", "-r", "-z", "-M", c.hash }, opt);
    else
        r = Run(root, { "diff", "--name-status", "-z", "-M", c.parents[0], c.hash }, opt);
    if (!r.ok()) return {};
    return ParseNameStatusZ(r.out);
}

std::vector<NameStatus> DiffNameStatus(const std::string& root, const std::string& fromRev, const std::string& toRev, const std::atomic<bool>* cancel)
{
    GitRunOptions opt;
    opt.cancel = cancel;
    const GitResult r = Run(root, { "diff", "--name-status", "-z", "-M", fromRev, toRev }, opt);
    if (!r.ok()) return {};
    return ParseNameStatusZ(r.out);
}

// ---------------------------------------------------------------- ファイルの旧版

BlobResult ReadBlobAt(const std::string& root, const std::string& rev, const std::string& path, std::uint64_t maxBytes, const std::atomic<bool>* cancel)
{
    BlobResult b;
    if (!IsSafeRelPath(path)) { b.error = "安全でないパス"; return b; }
    if (rev.empty())
    {
        std::error_code ec;
        const fs::path full = P(root) / P(path);
        if (!fs::is_regular_file(full, ec)) { b.missing = true; return b; }
        b.size = static_cast<std::uint64_t>(fs::file_size(full, ec));
        if (b.size > maxBytes) { b.tooLarge = true; return b; }
        if (!ReadFileAll(full, b.data)) { b.error = "読めませんでした"; return b; }
        b.ok = true;
        return b;
    }
    const std::string spec = (rev == ":" ? std::string(":") : rev + ":") + path;
    GitRunOptions opt;
    opt.cancel = cancel;
    const GitResult sz = Run(root, { "cat-file", "-s", spec }, opt);
    if (!sz.ok()) { b.missing = true; return b; }
    b.size = static_cast<std::uint64_t>(std::strtoull(sz.out.c_str(), nullptr, 10));
    const bool maybePointer = b.size < 1024;
    if (b.size > maxBytes) { b.tooLarge = true; return b; }
    GitRunOptions big = opt;
    big.timeoutMs = 120000;
    const GitResult blob = Run(root, { "cat-file", "blob", spec }, big);
    if (!blob.ok()) { b.error = blob.output; return b; }
    b.data = blob.out;
    if (maybePointer && b.data.rfind("version https://git-lfs.github.com/spec/v1", 0) == 0)
    {
        const size_t p = b.data.find("\nsize ");
        std::uint64_t real = 0;
        if (p != std::string::npos) real = static_cast<std::uint64_t>(std::strtoull(b.data.c_str() + p + 6, nullptr, 10));
        if (real > maxBytes) { b.tooLarge = true; b.size = real; b.data.clear(); return b; }
        GitRunOptions so = big;
        so.stdinData = b.data;
        const GitResult sm = Run(root, { "lfs", "smudge" }, so);
        if (sm.ok() && !sm.out.empty() && sm.out.rfind("version https://git-lfs.github.com/spec/v1", 0) != 0)
        {
            b.data = sm.out;
            b.size = b.data.size();
        }
        else
        {
            b.lfsPointer = true;
            b.size = real;
        }
    }
    b.ok = true;
    return b;
}

// ---------------------------------------------------------------- コミットへの操作

GitResult RevertCommit(const std::string& root, const std::string& sha, bool isMerge, const GitRunOptions& opt)
{
    if (!gitparse::IsSafeGitArgument(sha)) return Fail("コミットの指定が正しくありません");
    GitIntegration::EnsureIdentity(root);
    std::vector<std::string> args = { "revert", "--no-edit" };
    if (isMerge) { args.push_back("-m"); args.push_back("1"); }
    args.push_back(sha);
    GitResult r = Run(root, args, opt);
    if (!r.ok())
    {
        // 競合などで途中に残った revert は、作業ツリーを元に戻して終える（窓から完了できないため）
        if (GitIntegration::GetRepoState(root) == GitRepoState::Reverting)
        {
            const GitResult ab = Run(root, { "revert", "--abort" }, opt);
            r.output += "\n（競合したため、取り消しを中止して元の状態へ戻しました）\n" + ab.output;
        }
    }
    return r;
}

GitResult CreateBranchAt(const std::string& root, const std::string& name, const std::string& sha, const GitRunOptions& opt)
{
    if (!gitparse::IsValidBranchName(name)) return Fail("ブランチ名として使えません: " + name);
    if (!gitparse::IsSafeGitArgument(sha)) return Fail("コミットの指定が正しくありません");
    return Run(root, { "checkout", "-b", name, sha }, opt);
}

GitResult RestoreFileAt(const std::string& root, const std::string& sha, const std::string& path, const GitRunOptions& opt)
{
    if (!gitparse::IsSafeGitArgument(sha) || !IsSafeRelPath(path)) return Fail("指定が正しくありません");
    // 戻す前の今の中身を退避しておく
    std::string stamp = NowStamp();
    const fs::path src = P(root) / P(path);
    std::error_code ec;
    if (fs::is_regular_file(src, ec))
    {
        const fs::path dst = P(root) / L".dx12" / L"discarded" / P(stamp) / P(path);
        fs::create_directories(dst.parent_path(), ec);
        fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
        if (ec) return Fail("退避できなかったため、戻す操作を中止しました");
        PruneDiscarded(P(root) / L".dx12" / L"discarded");
    }
    return Run(root, { "restore", "--source=" + sha, "--staged", "--worktree", "--", path }, opt);
}

// ---------------------------------------------------------------- マージドライバ

SceneMergeState QuerySceneMerge(const std::string& root, const std::string& exePath)
{
    SceneMergeState s;
    const GitResult d = Run(root, { "config", "--local", "--get", std::string("merge.") + kSceneMergeDriverName + ".driver" }, {});
    s.driverOk = d.ok() && !MergeDriverNeedsUpdate(d.out, BuildMergeDriverCommand(exePath));
    std::string attrs;
    ReadFileAll(P(root) / L".gitattributes", attrs);
    s.attributesOk = HasSceneMergeAttributes(attrs);
    const GitResult off = Run(root, { "config", "--local", "--get", "uno.scenemerge" }, {});
    s.userDisabled = off.ok() && gitparse::ConfigValueIsSet(off.out) && off.out.find("off") != std::string::npos;
    return s;
}

GitResult EnsureSceneMerge(const std::string& root, const std::string& exePath, bool force)
{
    const std::string cmd = BuildMergeDriverCommand(exePath);
    if (cmd.empty()) return Fail("実行ファイルのパスをマージドライバに登録できません: " + exePath);
    const SceneMergeState before = QuerySceneMerge(root, exePath);
    if (before.userDisabled && !force) return Fail("シーンのマージは無効にされています");
    GitResult r;
    r.exitCode = 0;
    const std::string key = std::string("merge.") + kSceneMergeDriverName;
    if (!before.driverOk)
    {
        r = Run(root, { "config", "--local", key + ".driver", cmd }, {});
        if (!r.ok()) return r;
        r = Run(root, { "config", "--local", key + ".name", "Uno Engine scene merge" }, {});
        if (!r.ok()) return r;
    }
    if (!before.attributesOk)
    {
        std::string attrs;
        ReadFileAll(P(root) / L".gitattributes", attrs);
        const std::string next = ApplySceneMergeAttributes(attrs);
        if (next != attrs)
        {
            const auto wr = atomicfile::WriteFile(P(root) / L".gitattributes", next);
            if (!wr.ok) return Fail(".gitattributes を書けませんでした: " + wr.error);
        }
    }
    if (before.userDisabled) Run(root, { "config", "--local", "--unset", "uno.scenemerge" }, {});
    r.exitCode = 0;
    r.output = "シーンのマージを有効にしました";
    return r;
}

GitResult DisableSceneMerge(const std::string& root)
{
    const std::string key = std::string("merge.") + kSceneMergeDriverName;
    Run(root, { "config", "--local", "--unset", key + ".driver" }, {});
    Run(root, { "config", "--local", "--unset", key + ".name" }, {});
    GitResult r = Run(root, { "config", "--local", "uno.scenemerge", "off" }, {});
    if (r.ok()) r.output = "シーンのマージを無効にしました";
    return r;
}

// ---------------------------------------------------------------- シーンの競合

std::vector<SceneConflictFile> ListSceneConflictFiles(const std::string& root)
{
    std::vector<SceneConflictFile> out;
    const fs::path dir = P(root) / L".dx12" / L"merge-conflicts";
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return out;
    std::vector<fs::path> files;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec) && it->path().extension() == L".json") files.push_back(it->path());
    std::sort(files.begin(), files.end());
    for (const fs::path& f : files)
    {
        std::string text;
        if (!ReadFileAll(f, text)) continue;
        const nlohmann::json doc = nlohmann::json::parse(text, nullptr, false);
        if (!doc.is_object() || !doc.contains("scene") || !doc["scene"].is_string() || !doc.contains("conflicts")) continue;
        SceneConflictFile cf;
        cf.scene = doc["scene"].get<std::string>();
        cf.listPath = atomicfile::Utf8FromPath(f);
        if (!IsSafeRelPath(cf.scene)) continue;
        if (!scenemerge::ConflictsFromJson(doc["conflicts"], cf.conflicts) || cf.conflicts.empty()) continue;
        out.push_back(std::move(cf));
    }
    return out;
}

GitResult ResolveSceneConflicts(const std::string& root, const SceneConflictFile& file, const std::vector<bool>& takeTheirs, const GitRunOptions& opt)
{
    if (takeTheirs.size() != file.conflicts.size()) return Fail("選択の数が競合の数と合いません");
    if (!IsSafeRelPath(file.scene)) return Fail("安全でないパスです");
    const fs::path scenePath = P(root) / P(file.scene);
    std::string text;
    if (!ReadFileAll(scenePath, text)) return Fail("シーンのファイルを読めません: " + file.scene);
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF)
        text.erase(0, 3);
    nlohmann::json merged = nlohmann::json::parse(text, nullptr, false);
    if (!merged.is_object()) return Fail("シーンのファイルを JSON として読めません: " + file.scene);

    const bool asV2 = scenefmt::IsV2(merged);
    scenefmt::InflateScene(merged);
    scenefmt::NormalizeFloats(merged);
    std::string notFound;
    for (size_t i = 0; i < file.conflicts.size(); ++i)
    {
        if (!scenemerge::ApplyConflictChoice(merged, file.conflicts[i], takeTheirs[i]))
            notFound += "  " + file.conflicts[i].entityName + "\n";
    }
    if (!notFound.empty()) return Fail("次のエンティティがシーンに見つからないため、書き込みを中止しました:\n" + notFound);

    const std::string outText = scenemerge::SerializeMerged(std::move(merged), asV2);
    const auto wr = atomicfile::WriteFile(scenePath, outText);
    if (!wr.ok) return Fail("シーンを書けませんでした: " + wr.error);

    std::error_code ec;
    fs::remove(P(file.listPath), ec);
    GitResult add = Run(root, { "add", "--", file.scene }, opt);
    if (!add.ok()) return add;
    add.output = "シーンの競合を解決しました: " + file.scene;
    return add;
}

} // namespace dx12e::gitops
