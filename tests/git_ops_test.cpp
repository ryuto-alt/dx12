// GitOps（project/GitOps.{h,cpp}）の結合テスト。一時フォルダに本物の git リポジトリを作って確かめる。
//   ・ステージ / ステージ解除 / ステージ済みだけのコミット
//   ・変更の破棄（退避へ入る・未追跡・新規追加・リネーム）と、退避が 20 回で整理されること
//   ・一時退避: push → 一覧 → sha で apply → drop。ほかの退避が混ざっても自分の物だけを扱う
//   ・履歴の読み込み（続きの読み込み・ファイルの履歴）/ コミットの変更ファイル / 旧版の取得 / revert / 指定コミットからのブランチ
//   ・マージドライバの登録（exe が変わったら書き直す・無効化・有効化）
//   ・シーンの競合の解決（ApplyConflictChoice → 書き込み → git add）
// git が無い環境ではスキップ（終了コード 0）。後始末は saferm::RemoveAll に base を渡す。

#include "core/SafeRemove.h"
#include "project/GitOps.h"
#include "project/SceneMerge.h"

#include <Windows.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace dx12e;
using namespace dx12e::gitops;

namespace
{
int g_failures = 0;
int g_checks = 0;
void Fail(const char* file, int line, const std::string& msg)
{
    std::printf("FAIL %s:%d: %s\n", file, line, msg.c_str());
    ++g_failures;
}
} // namespace

#define CHECK(cond)                                                \
    do {                                                           \
        ++g_checks;                                                \
        if (!(cond)) Fail(__FILE__, __LINE__, "CHECK(" #cond ")"); \
    } while (0)

#define CHECK_EQ(actual, expected)                                                    \
    do {                                                                              \
        ++g_checks;                                                                   \
        const std::string a_ = (actual);                                              \
        const std::string e_ = (expected);                                            \
        if (a_ != e_) Fail(__FILE__, __LINE__, "got [" + a_ + "] want [" + e_ + "]"); \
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
fs::path P(const std::string& u) { return fs::path(ToWide(u)); }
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

GitResult G(const std::string& dir, const std::vector<std::string>& args) { return GitIntegration::RunGitArgs(dir, args); }

void CommitFile(const std::string& dir, const std::string& rel, const std::string& text, const std::string& msg)
{
    WriteText(P(dir) / P(rel), text);
    CHECK(G(dir, { "add", "--", rel }).ok());
    CHECK(G(dir, { "commit", "-q", "-m", msg }).ok());
}

const gitparse::GitStatusEntry* FindEntry(const gitparse::GitStatusSnapshot& s, const std::string& path)
{
    for (const auto& e : s.entries) if (e.path == path) return &e;
    return nullptr;
}

gitparse::GitStatusSnapshot Status(const std::string& dir)
{
    return GitIntegration::QueryStatus(dir).snap;
}

// ---------------------------------------------------------------------------
void Test_StageAndCommit(const std::string& repo)
{
    CommitFile(repo, "base.txt", "base\n", "first");
    WriteText(P(repo) / "a.txt", "a\n");
    WriteText(P(repo) / "b.txt", "b\n");
    WriteText(P(repo) / P("sub dir/日本語.txt"), "c\n");

    CHECK(Stage(repo, { "a.txt", "sub dir/日本語.txt" }).ok());
    auto s = Status(repo);
    const auto* a = FindEntry(s, "a.txt");
    const auto* b = FindEntry(s, "b.txt");
    const auto* c = FindEntry(s, "sub dir/日本語.txt");
    CHECK(a && a->staged && b && !b->staged && c && c->staged);

    CHECK(Unstage(repo, { "a.txt" }).ok());
    s = Status(repo);
    CHECK(FindEntry(s, "a.txt") && !FindEntry(s, "a.txt")->staged);

    // ステージ済みだけをコミット（b と a は残る）
    const GitResult cm = CommitStaged(repo, "only staged\n\n本文 \"quoted\"");
    CHECK(cm.ok());
    s = Status(repo);
    CHECK(FindEntry(s, "a.txt") && FindEntry(s, "b.txt"));
    CHECK(!FindEntry(s, "sub dir/日本語.txt"));
    CHECK_EQ(Trim(G(repo, { "log", "-1", "--format=%s" }).out), "only staged");

    // 削除のステージ
    fs::remove(P(repo) / "base.txt");
    CHECK(Stage(repo, { "base.txt" }).ok());
    CHECK(FindEntry(Status(repo), "base.txt")->staged);
    CHECK(Unstage(repo, { "base.txt" }).ok());
    CHECK(!FindEntry(Status(repo), "base.txt")->staged);
    CHECK(G(repo, { "checkout", "--", "base.txt" }).ok());

    // 何もステージしていない
    CHECK(!CommitStaged(repo, "nothing").ok());
    CHECK(G(repo, { "add", "-A" }).ok());
    CHECK(G(repo, { "commit", "-q", "-m", "rest" }).ok());
}

void Test_Discard(const std::string& repo)
{
    // 変更（追跡）・未追跡・新規追加（ステージ済み）
    CHECK_EQ(ReadText(P(repo) / "a.txt"), "a\n");
    WriteText(P(repo) / "a.txt", "changed\n");
    WriteText(P(repo) / "untracked.txt", "u\n");
    WriteText(P(repo) / "added.txt", "added\n");
    CHECK(Stage(repo, { "added.txt" }).ok());

    std::vector<DiscardItem> items;
    for (const auto& e : Status(repo).entries) items.push_back(DiscardItemFromEntry(e));
    CHECK(items.size() == 3);
    std::string backup;
    const GitResult r = Discard(repo, items, &backup);
    CHECK(r.ok());
    CHECK(Status(repo).entries.empty());
    CHECK_EQ(ReadText(P(repo) / "a.txt"), "a\n");
    CHECK(!fs::exists(P(repo) / "untracked.txt"));
    CHECK(!fs::exists(P(repo) / "added.txt"));

    // 退避に破棄前の中身が入っている
    CHECK(!backup.empty());
    CHECK_EQ(ReadText(P(backup) / "a.txt"), "changed\n");
    CHECK_EQ(ReadText(P(backup) / "untracked.txt"), "u\n");
    CHECK_EQ(ReadText(P(backup) / "added.txt"), "added\n");
    CHECK(U(P(backup)).find(".dx12") != std::string::npos);

    // 安全でないパスは何もしない
    DiscardItem bad; bad.path = "../x";
    CHECK(!Discard(repo, { bad }).ok());

    // 退避は 20 回で整理される
    const fs::path droot = P(repo) / ".dx12" / "discarded";
    for (int i = 1; i <= 25; ++i)
    {
        char name[32];
        std::snprintf(name, sizeof(name), "20200101_0000%02d", i);
        fs::create_directories(droot / name);
    }
    WriteText(P(repo) / "a.txt", "again\n");
    items.clear();
    for (const auto& e : Status(repo).entries) items.push_back(DiscardItemFromEntry(e));
    CHECK(Discard(repo, items).ok());
    int dirs = 0;
    for (const auto& e : fs::directory_iterator(droot)) { (void)e; ++dirs; }
    CHECK(dirs == 20);
    CHECK(!fs::exists(droot / "20200101_000001"));   // 古い順に消える
    CHECK(fs::exists(droot / "20200101_000025"));
}

void Test_Stash(const std::string& repo)
{
    // 他のセッション（別の worktree）が作った退避を模す
    WriteText(P(repo) / "other.txt", "other\n");
    CHECK(G(repo, { "stash", "push", "-u", "-m", "someone else" }).ok());

    WriteText(P(repo) / "a.txt", "stashed change\n");
    WriteText(P(repo) / "new file.txt", "new\n");
    std::string sha, msg;
    const GitResult push = StashPush(repo, "main", &sha, &msg);
    CHECK(push.ok());
    CHECK(sha.size() == 40);
    CHECK(msg.rfind("uno: main ", 0) == 0);
    CHECK(Status(repo).entries.empty());

    // そのあと別のセッションがさらに push して位置が動いても、sha で自分の退避を指せる
    WriteText(P(repo) / "other2.txt", "other2\n");
    CHECK(G(repo, { "stash", "push", "-u", "-m", "someone else 2" }).ok());

    auto list = StashList(repo);
    CHECK(list.size() == 3);
    const int mine = FindStashIndex(list, sha);
    CHECK(mine == 1);
    CHECK(list[static_cast<size_t>(mine)].uno);
    int unoCount = 0;
    for (const auto& e : list) if (e.uno) ++unoCount;
    CHECK(unoCount == 1);

    // 変更が無いときの push
    std::string sha2;
    const GitResult none = StashPush(repo, "main", &sha2);
    if (!(none.ok() && sha2.empty())) std::printf("  none: exit=%d sha=[%s] out=[%s]\n", none.exitCode, sha2.c_str(), none.output.c_str());
    CHECK(none.ok() && sha2.empty());

    // 適用 → 成功したらその項目だけ drop
    const GitResult ap = StashApply(repo, sha);
    CHECK(ap.ok());
    CHECK_EQ(ReadText(P(repo) / "a.txt"), "stashed change\n");
    CHECK(fs::exists(P(repo) / "new file.txt"));
    list = StashList(repo);
    CHECK(list.size() == 2);
    CHECK(FindStashIndex(list, sha) == -1);
    for (const auto& e : list) CHECK(!e.uno);   // ほかの人の退避は残っている

    // 競合で適用できないときは退避を残す
    WriteText(P(repo) / "a.txt", "x\n");
    CHECK(G(repo, { "add", "a.txt" }).ok());
    CHECK(G(repo, { "commit", "-q", "-m", "x" }).ok());
    WriteText(P(repo) / "a.txt", "y\n");
    std::string sha3;
    CHECK(StashPush(repo, "main", &sha3).ok());
    WriteText(P(repo) / "a.txt", "z\n");   // 未コミットの変更と重なる
    const GitResult bad = StashApply(repo, sha3);
    CHECK(!bad.ok());
    CHECK(FindStashIndex(StashList(repo), sha3) >= 0);
    CHECK(G(repo, { "checkout", "--", "a.txt" }).ok());
    CHECK(StashDrop(repo, sha3).ok());
    CHECK(FindStashIndex(StashList(repo), sha3) == -1);
    CHECK(!StashDrop(repo, sha3).ok());   // 二重に消さない

    // 後始末: ほかの退避を消す
    while (!StashList(repo).empty()) CHECK(G(repo, { "stash", "drop" }).ok());
    CHECK(G(repo, { "checkout", "--", "." }).ok());
    CHECK(G(repo, { "clean", "-fdq" }).ok());
}

void Test_Log(const std::string& repo)
{
    for (int i = 0; i < 6; ++i) CommitFile(repo, "log.txt", "v" + std::to_string(i) + "\n", "log " + std::to_string(i));
    auto p1 = ReadLog(repo, 0, 4);
    CHECK(p1.ok && p1.commits.size() == 4 && p1.hasMore);
    CHECK_EQ(p1.commits[0].subject, "log 5");
    auto p2 = ReadLog(repo, 4, 4);
    CHECK(p2.ok && p2.commits.size() == 4);
    CHECK(p2.commits[0].hash != p1.commits[0].hash);
    const auto all = ReadLog(repo, 0, 500);
    CHECK(all.ok && !all.hasMore);
    // HEAD のブランチ名が装飾に入る
    bool head = false;
    for (const auto& r : all.commits[0].refs) if (r.isHead) head = true;
    CHECK(head);

    // ファイルの履歴
    const auto fl = ReadLog(repo, 0, 100, "log.txt");
    CHECK(fl.ok && fl.commits.size() == 6);
    const auto fl2 = ReadLog(repo, 0, 100, "a.txt");
    CHECK(fl2.ok && !fl2.commits.empty() && fl2.commits.size() < all.commits.size());

    // コミットの変更ファイル
    const auto ch = CommitChanges(repo, all.commits[0]);
    CHECK(ch.size() == 1 && ch[0].path == "log.txt" && ch[0].status == 'M');
    const auto root = CommitChanges(repo, all.commits.back());
    CHECK(!root.empty() && root[0].status == 'A');

    // 旧版の取得
    const auto old = ReadBlobAt(repo, all.commits[3].hash, "log.txt", 1024);
    CHECK(old.ok && old.data == "v2\n");
    CHECK(ReadBlobAt(repo, "HEAD", "nope.txt", 1024).missing);
    CHECK(ReadBlobAt(repo, "", "log.txt", 1024).ok);
    CHECK(ReadBlobAt(repo, "", "log.txt", 1).tooLarge);
    CHECK(ReadBlobAt(repo, "HEAD", "log.txt", 1).tooLarge);
    WriteText(P(repo) / "log.txt", "dirty\n");
    CHECK(G(repo, { "add", "log.txt" }).ok());
    CHECK_EQ(ReadBlobAt(repo, ":", "log.txt", 1024).data, "dirty\n");
    CHECK_EQ(ReadBlobAt(repo, "HEAD", "log.txt", 1024).data, "v5\n");
    CHECK(G(repo, { "reset", "-q", "--hard" }).ok());

    // ファイルをその版に戻す（コミットはしない・今の中身は退避へ）
    WriteText(P(repo) / "log.txt", "mine\n");
    CHECK(RestoreFileAt(repo, all.commits[3].hash, "log.txt").ok());
    CHECK_EQ(ReadText(P(repo) / "log.txt"), "v2\n");
    CHECK(G(repo, { "reset", "-q", "--hard" }).ok());

    // revert
    const std::string headBefore = Trim(G(repo, { "rev-parse", "HEAD" }).out);
    CHECK(RevertCommit(repo, headBefore, false).ok());
    CHECK_EQ(ReadText(P(repo) / "log.txt"), "v4\n");
    CHECK(Trim(G(repo, { "rev-parse", "HEAD" }).out) != headBefore);

    // 指定コミットからのブランチ
    CHECK(!CreateBranchAt(repo, "bad name", headBefore).ok());
    CHECK(CreateBranchAt(repo, "feature/from-old", all.commits[3].hash).ok());
    CHECK_EQ(Trim(G(repo, { "rev-parse", "--abbrev-ref", "HEAD" }).out), "feature/from-old");
    CHECK_EQ(Trim(G(repo, { "rev-parse", "HEAD" }).out), all.commits[3].hash);
    CHECK(G(repo, { "checkout", "-q", "main" }).ok());
}

void Test_MergeDriver(const std::string& repo)
{
    const std::string exe1 = "C:\\Program Files\\Uno\\DX12Engine.exe";
    const std::string exe2 = "D:\\other\\DX12Engine.exe";
    CHECK(!QuerySceneMerge(repo, exe1).enabled());

    CHECK(EnsureSceneMerge(repo, exe1).ok());
    SceneMergeState st = QuerySceneMerge(repo, exe1);
    CHECK(st.driverOk && st.attributesOk && st.enabled());
    CHECK_EQ(Trim(G(repo, { "config", "--local", "--get", "merge.unoscene.driver" }).out),
             "\"C:/Program Files/Uno/DX12Engine.exe\" --git-merge-scene %O %A %B %P");
    CHECK(!Trim(G(repo, { "config", "--local", "--get", "merge.unoscene.name" }).out).empty());
    const std::string attrs = ReadText(P(repo) / ".gitattributes");
    CHECK(attrs.find("assets/scenes/**/*.json merge=unoscene") != std::string::npos);

    // 冪等（.gitattributes が変わらない）
    CHECK(EnsureSceneMerge(repo, exe1).ok());
    CHECK_EQ(ReadText(P(repo) / ".gitattributes"), attrs);

    // exe の場所が変わったら書き直す
    CHECK(!QuerySceneMerge(repo, exe2).driverOk);
    CHECK(EnsureSceneMerge(repo, exe2).ok());
    CHECK(QuerySceneMerge(repo, exe2).enabled());
    CHECK_EQ(Trim(G(repo, { "config", "--local", "--get", "merge.unoscene.driver" }).out),
             "\"D:/other/DX12Engine.exe\" --git-merge-scene %O %A %B %P");

    // 既存の .gitattributes の行を壊さない
    WriteText(P(repo) / ".gitattributes", "*.png filter=lfs diff=lfs merge=lfs -text\n*.prefab merge=old\n");
    CHECK(EnsureSceneMerge(repo, exe2).ok());
    const std::string a2 = ReadText(P(repo) / ".gitattributes");
    CHECK(a2.find("*.png filter=lfs diff=lfs merge=lfs -text\n") == 0);
    CHECK(a2.find("*.prefab merge=unoscene\n") != std::string::npos);
    CHECK(a2.find("merge=old") == std::string::npos);

    // 無効化 → 自動の再登録はしない → 明示で有効に戻せる
    CHECK(DisableSceneMerge(repo).ok());
    st = QuerySceneMerge(repo, exe2);
    CHECK(st.userDisabled && !st.driverOk && !st.enabled());
    CHECK(!EnsureSceneMerge(repo, exe2).ok());
    CHECK(!QuerySceneMerge(repo, exe2).driverOk);
    CHECK(EnsureSceneMerge(repo, exe2, /*force=*/true).ok());
    CHECK(QuerySceneMerge(repo, exe2).enabled());
}

void Test_SceneConflict(const std::string& repo)
{
    using nlohmann::json;
    auto scene = [](double x, const char* name2) {
        json s = json::object();
        s["version"] = 1;
        s["entities"] = json::array({
            json{{"guid", "0000000000000001"}, {"name", "Door"}, {"transform", {{"position", json::array({x, 0.0, 0.0})}}}},
            json{{"guid", "0000000000000002"}, {"name", name2}},
        });
        return s;
    };
    const json base = scene(0, "Lamp");
    const json ours = scene(1, "Lamp");
    const json theirs = scene(2, "LampTheirs");   // Door.transform.position は競合、Lamp の名前は相手だけ
    const scenemerge::MergeResult mr = scenemerge::Merge(base, ours, theirs);
    CHECK(mr.conflicts.size() == 1);

    // マージドライバが書いた形のファイルを置く
    const std::string rel = "assets/scenes/door.json";
    WriteText(P(repo) / P(rel), scenemerge::SerializeMerged(mr.merged, false));
    json list = json::object();
    list["format"] = 1;
    list["scene"] = rel;
    list["resolution"] = "ours";
    list["conflicts"] = scenemerge::ConflictsToJson(mr.conflicts);
    const fs::path listPath = P(repo) / ".dx12" / "merge-conflicts" / "assets%2Fscenes%2Fdoor.json.json";
    WriteText(listPath, list.dump(2));

    const auto files = ListSceneConflictFiles(repo);
    CHECK(files.size() == 1);
    CHECK(files[0].scene == rel && files[0].conflicts.size() == 1);

    // 相手の値を選ぶ
    const GitResult r = ResolveSceneConflicts(repo, files[0], { true });
    CHECK(r.ok());
    const json after = json::parse(ReadText(P(repo) / P(rel)));
    CHECK(after["entities"][0]["transform"]["position"][0] == 2.0);
    CHECK(after["entities"][1]["name"] == "LampTheirs");   // 競合でなかった相手の変更は保たれる
    CHECK(!fs::exists(listPath));
    CHECK(ListSceneConflictFiles(repo).empty());
    const auto* e = FindEntry(Status(repo), rel);
    CHECK(e && e->staged);   // git add 済み

    // 選択の数が合わない・安全でないパス
    SceneConflictFile bad = files[0];
    CHECK(!ResolveSceneConflicts(repo, bad, {}).ok());
    bad.scene = "../x.json";
    CHECK(!ResolveSceneConflicts(repo, bad, { false }).ok());
}

} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // 異常終了しても途中経過を残す
    if (!GitIntegration::IsGitAvailable())
    {
        std::printf("git が見つからないため GitOpsTests をスキップします\n");
        return 0;
    }
    std::error_code ec;
    const fs::path tempBase = fs::temp_directory_path(ec);
    if (ec || tempBase.empty())
    {
        std::printf("一時フォルダを取得できないためスキップします\n");
        return 0;
    }
    const std::string stamp = std::to_string(GetCurrentProcessId()) + "_" + std::to_string(static_cast<long long>(GetTickCount64()));
    const fs::path root = tempBase / ("dx12_git_ops_test_" + stamp);
    const std::string repo = U(root / L"ops リポジトリ");
    fs::create_directories(P(repo), ec);

    CHECK(GitIntegration::Init(repo, false).ok());
    CHECK(G(repo, { "config", "user.name", "Test User" }).ok());
    CHECK(G(repo, { "config", "user.email", "test@example.com" }).ok());
    CHECK(G(repo, { "config", "core.autocrlf", "false" }).ok());
    CHECK(G(repo, { "config", "commit.gpgsign", "false" }).ok());

    std::printf("stage\n");    Test_StageAndCommit(repo);
    std::printf("discard\n");  Test_Discard(repo);
    std::printf("stash\n");    Test_Stash(repo);
    std::printf("log\n");      Test_Log(repo);
    std::printf("driver\n");   Test_MergeDriver(repo);
    std::printf("conflict\n"); Test_SceneConflict(repo);

    {
        std::error_code rmEc;
        saferm::RemoveAll(root, rmEc, tempBase);
        if (rmEc || fs::exists(root, rmEc)) std::printf("WARN: 一時フォルダを消せませんでした: %s\n", U(root).c_str());
    }
    std::printf("GitOps: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
