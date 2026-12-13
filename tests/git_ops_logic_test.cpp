// Git 段階 2（画面側）の純関数（project/GitOpsLogic.{h,cpp}）の単体テスト。
//   ・退避（スタッシュ）の識別 / .gitattributes の行の追加・更新・削除 / merge.driver の設定文字列 / 破棄の退避先の名前
//   ・name-status の解析 / 差分の種別 / 状態の印 / ステータスバーの文言
// プロセスは起動しない。

#include "project/GitOpsLogic.h"

#include <cstdio>
#include <string>

using namespace dx12e::gitops;
namespace gp = dx12e::gitparse;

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

#define CHECK_EQ(actual, expected)                                                         \
    do {                                                                                   \
        ++g_checks;                                                                        \
        const std::string a_ = (actual);                                                   \
        const std::string e_ = (expected);                                                 \
        if (a_ != e_) Fail(__FILE__, __LINE__, "got [" + a_ + "] want [" + e_ + "]");      \
    } while (0)

namespace
{

void Test_DiscardNames()
{
    CHECK_EQ(DiscardStamp(2026, 12, 3, 4, 5, 6), "20261203_040506");
    CHECK_EQ(DiscardBackupRel("20261203_040506", "assets/a b/c.png"), ".dx12/discarded/20261203_040506/assets/a b/c.png");
    CHECK_EQ(DiscardBackupRel("20261203_040506", "assets\\x.lua"), ".dx12/discarded/20261203_040506/assets/x.lua");
    CHECK_EQ(DiscardBackupRel("20261203_040506", "../evil"), "");
    CHECK_EQ(DiscardBackupRel("20261203_040506", "/abs"), "");
    CHECK_EQ(DiscardBackupRel("20261203_040506", "C:/abs"), "");
    CHECK_EQ(DiscardBackupRel("20261203_040506", "a/../../b"), "");
    CHECK_EQ(DiscardBackupRel("", "a"), "");
    CHECK(IsSafeRelPath("assets/日本語/ファイル.json"));
    CHECK(!IsSafeRelPath(""));
    // 1 ファイルを指す安全なパス（ファイル単位の復元用。"." やフォルダ・ワイルドカードは拒む）
    CHECK(IsSafeFilePath("assets/scenes/main.json"));
    CHECK(IsSafeFilePath("assets/日本語/ファイル.json"));
    CHECK(!IsSafeFilePath(""));
    CHECK(!IsSafeFilePath("."));
    CHECK(!IsSafeFilePath("./"));
    CHECK(!IsSafeFilePath("./a.txt"));
    CHECK(!IsSafeFilePath("assets/"));
    CHECK(!IsSafeFilePath("assets\\"));
    CHECK(!IsSafeFilePath("assets/*.json"));
    CHECK(!IsSafeFilePath("a?.txt"));
    CHECK(!IsSafeFilePath("a[1].txt"));
    CHECK(!IsSafeFilePath("../a.txt"));
    CHECK(!IsSafeFilePath("/abs/a.txt"));
    CHECK(!IsSafeFilePath("a//b.txt"));
    CHECK(!IsSafeFilePath(std::string("a\nb.txt")));

    CHECK(IsDiscardStampName("20261203_040506"));
    CHECK(IsDiscardStampName("20261203_040506_2"));
    CHECK(!IsDiscardStampName("20261203_040506_"));
    CHECK(!IsDiscardStampName("notes"));
    CHECK(!IsDiscardStampName("2026120_3040506"));
}

void Test_DiscardPrune()
{
    std::vector<std::string> names;
    for (int i = 1; i <= 23; ++i) names.push_back(DiscardStamp(2026, 12, i, 10, 0, 0));
    names.push_back("keepme");   // 形が違うものは数えない・消さない
    const auto prune = DiscardSetsToPrune(names);
    CHECK(prune.size() == 3);
    CHECK_EQ(prune[0], "20261201_100000");
    CHECK_EQ(prune[2], "20261203_100000");
    CHECK(DiscardSetsToPrune({"20261201_100000"}).empty());
    // 同じ秒の 2 回目は別の回として数える
    std::vector<std::string> two = {"20261201_100000", "20261201_100000_2"};
    CHECK(DiscardSetsToPrune(two, 1).size() == 1);
}

void Test_StashMessage()
{
    CHECK_EQ(StashMessage("main", "2026-12-13 15:30:45"), "uno: main 2026-12-13 15:30:45");
    CHECK_EQ(StashMessage("", "2026-12-13 15:30:45"), "uno: (detached) 2026-12-13 15:30:45");
    CHECK_EQ(StashUserMessage("On main: uno: main 2026-12-13 15:30:45"), "uno: main 2026-12-13 15:30:45");
    CHECK_EQ(StashUserMessage("On feature/a: uno: x: y"), "uno: x: y");   // 最初の ": " だけで切る
    CHECK_EQ(StashUserMessage("WIP on main: 1234567 subject"), "1234567 subject");
    CHECK_EQ(StashUserMessage("custom"), "custom");
}

std::string StashZ(const char* sha, int n, const char* gs, long long t)
{
    std::string s = sha;
    s.push_back('\0');
    s += "stash@{" + std::to_string(n) + "}";
    s.push_back('\0');
    s += gs;
    s.push_back('\0');
    s += std::to_string(t);
    s.push_back('\0');
    return s;
}

void Test_StashList()
{
    const std::string a = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    const std::string b = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    const std::string c = "cccccccccccccccccccccccccccccccccccccccc";
    std::string z = StashZ(a.c_str(), 0, "On main: uno: main 2026-12-13 15:30:45", 1000)
                  + StashZ(b.c_str(), 1, "On other: uno: other 2026-12-13 15:00:00", 900)
                  + StashZ(c.c_str(), 2, "WIP on main: 1234567 hand made", 800);
    const auto list = ParseStashList(z);
    CHECK(list.size() == 3);
    CHECK(list[0].uno && list[1].uno && !list[2].uno);
    CHECK_EQ(list[0].ref, "stash@{0}");
    CHECK(list[0].time == 1000);
    CHECK_EQ(list[2].userMessage, "1234567 hand made");

    // 識別: sha（完全 / 7 桁以上の先頭一致）とメッセージ
    CHECK(FindStashIndex(list, b) == 1);
    CHECK(FindStashIndex(list, "cccccccc") == 2);
    CHECK(FindStashIndex(list, "cccccc") == -1);   // 短すぎる
    CHECK(FindStashIndex(list, "dddddddd") == -1);
    CHECK(FindStashByMessage(list, "uno: other 2026-12-13 15:00:00") == 1);
    CHECK(FindStashByMessage(list, "uno: nothing") == -1);

    // 同じメッセージが 2 件あれば新しい方（先頭側）
    std::string dup = StashZ(a.c_str(), 0, "On main: uno: m t", 2) + StashZ(b.c_str(), 1, "On main: uno: m t", 1);
    CHECK(FindStashByMessage(ParseStashList(dup), "uno: m t") == 0);

    // 他の worktree が push して位置がずれても sha で同じ退避を指せる
    std::string shifted = StashZ(c.c_str(), 0, "On x: other", 3) + StashZ(a.c_str(), 1, "On main: uno: main 2026-12-13 15:30:45", 1000);
    CHECK(FindStashIndex(ParseStashList(shifted), a) == 1);

    // 端数・空は捨てる
    CHECK(ParseStashList("").empty());
    std::string partial = StashZ(a.c_str(), 0, "On main: x", 1);
    partial.resize(partial.size() - 3);
    CHECK(ParseStashList(partial).size() == 0);
}

void Test_MergeDriverCommand()
{
    CHECK_EQ(BuildMergeDriverCommand("C:\\Program Files\\Uno\\DX12Engine.exe"),
             "\"C:/Program Files/Uno/DX12Engine.exe\" --git-merge-scene %O %A %B %P");
    CHECK_EQ(BuildMergeDriverCommand("C:/x/DX12Engine.exe"), "\"C:/x/DX12Engine.exe\" --git-merge-scene %O %A %B %P");
    CHECK_EQ(BuildMergeDriverCommand(""), "");
    CHECK_EQ(BuildMergeDriverCommand("C:/a\"b/e.exe"), "");
    CHECK_EQ(BuildMergeDriverCommand("C:/a$b/e.exe"), "");
    CHECK_EQ(BuildMergeDriverCommand("C:/a%b/e.exe"), "");

    const std::string want = BuildMergeDriverCommand("C:/x/DX12Engine.exe");
    CHECK(!MergeDriverNeedsUpdate(want + "\n", want));
    CHECK(MergeDriverNeedsUpdate("\"C:/old/DX12Engine.exe\" --git-merge-scene %O %A %B %P\n", want));
    CHECK(MergeDriverNeedsUpdate("", want));
}

void Test_GitattributesAdd()
{
    const std::string out = ApplySceneMergeAttributes("");
    CHECK_EQ(out, "assets/scenes/**/*.json merge=unoscene\n*.prefab merge=unoscene\n");
    CHECK(HasSceneMergeAttributes(out));
    CHECK_EQ(ApplySceneMergeAttributes(out), out);   // 冪等

    // 既存の行（LFS など）は壊さず、最終改行が無ければ補う
    const std::string lfs = "*.png filter=lfs diff=lfs merge=lfs -text\n*.fbx filter=lfs diff=lfs merge=lfs -text";
    const std::string r = ApplySceneMergeAttributes(lfs);
    CHECK(r.rfind(lfs + "\n", 0) == 0);
    CHECK(HasSceneMergeAttributes(r));

    // CRLF を踏襲する
    const std::string crlf = ApplySceneMergeAttributes("* text=auto\r\n");
    CHECK(crlf.find("\r\n*.prefab merge=unoscene\r\n") != std::string::npos);
    CHECK(crlf.find("\n*.prefab") == crlf.find("\r\n*.prefab") + 1);
}

void Test_GitattributesUpdate()
{
    // 同じパターンで別のドライバ（merge=other / merge=lfs）は書き換えない。merge 属性なしの行には足す。ほかの行は変えない
    const std::string in = "# comment\n*.prefab merge=other -diff\nassets/scenes/**/*.json text\n*.png binary\n";
    std::vector<std::string> foreign;
    const std::string out = ApplySceneMergeAttributes(in, {}, &foreign);
    CHECK_EQ(out, "# comment\n*.prefab merge=other -diff\nassets/scenes/**/*.json text merge=unoscene\n*.png binary\n");
    CHECK(!HasSceneMergeAttributes(out));
    CHECK_EQ(std::to_string(foreign.size()), "1");
    CHECK_EQ(foreign[0], "*.prefab merge=other");

    // merge=lfs の行は残す。同じパターンが別にあるなら、そちらは足さない（foreign に報告）
    const std::string lfs = "*.prefab filter=lfs merge=lfs -text\n";
    std::vector<std::string> f2;
    const std::string lo = ApplySceneMergeAttributes(lfs, {}, &f2);
    CHECK(lo.rfind(lfs, 0) == 0);
    CHECK(lo.find("assets/scenes/**/*.json merge=unoscene") != std::string::npos);
    CHECK(lo.find("*.prefab merge=unoscene") == std::string::npos);
    CHECK_EQ(f2[0], "*.prefab merge=lfs");

    // 後の行が前の行を上書きする: 最後の *.prefab が別のドライバなら「そろっている」と言わない
    CHECK(!HasSceneMergeAttributes("assets/scenes/**/*.json merge=unoscene\n*.prefab merge=unoscene\n*.prefab merge=lfs\n"));
    CHECK(HasSceneMergeAttributes("*.prefab merge=lfs\nassets/scenes/**/*.json merge=unoscene\n*.prefab merge=unoscene\n"));

    // 改行は行ごとに保つ（LF と CRLF が混ざっていても、足していない行は一字も変えない）
    const std::string mixed = "a text\r\nb text\n*.prefab -diff\r\nc text\r\n";
    const std::string mo = ApplySceneMergeAttributes(mixed);
    CHECK_EQ(mo, "a text\r\nb text\n*.prefab -diff merge=unoscene\r\nc text\r\nassets/scenes/**/*.json merge=unoscene\r\n");
    // 最終行に改行が無いときは、足す行の改行に合わせて補う
    CHECK_EQ(ApplySceneMergeAttributes("x text\r\ny text"), "x text\r\ny text\r\nassets/scenes/**/*.json merge=unoscene\r\n*.prefab merge=unoscene\r\n");
    CHECK_EQ(RemoveSceneMergeAttributes("a\r\nb merge=unoscene -diff\nc\r\n"), "a\r\nb -diff\nc\r\n");

    // skipMask: 0 番目の行（シーン JSON）だけ扱わない
    CHECK_EQ(ApplySceneMergeAttributes("", {}, nullptr, 1u), "*.prefab merge=unoscene\n");

    // サブフォルダのプロジェクト（prefix 付き）
    const std::string sub = ApplySceneMergeAttributes("", "game/");
    CHECK_EQ(sub, "game/assets/scenes/**/*.json merge=unoscene\ngame/**/*.prefab merge=unoscene\n");
    CHECK(HasSceneMergeAttributes(sub, "game/"));
    CHECK(!HasSceneMergeAttributes(sub));

    // 現在の登録から exe のパスを取り出す
    CHECK_EQ(MergeDriverExePath("\"C:/Program Files/Uno/DX12Engine.exe\" --git-merge-scene %O %A %B %P\n"), "C:/Program Files/Uno/DX12Engine.exe");
    CHECK_EQ(MergeDriverExePath("uno-merge %O"), "");

    // コメント行のパターンは対象にしない
    const std::string c = ApplySceneMergeAttributes("#*.prefab merge=other\n");
    CHECK(c.find("#*.prefab merge=other\n") == 0);
    CHECK(HasSceneMergeAttributes(c));

    // 一部だけある
    CHECK(!HasSceneMergeAttributes("*.prefab merge=unoscene\n"));
    CHECK(!HasSceneMergeAttributes(""));
}

void Test_GitattributesRemove()
{
    const std::string full = "*.png binary\nassets/scenes/**/*.json merge=unoscene\n*.prefab merge=unoscene -diff\n";
    const std::string out = RemoveSceneMergeAttributes(full);
    CHECK_EQ(out, "*.png binary\n*.prefab -diff\n");
    CHECK(!HasSceneMergeAttributes(out));
    CHECK_EQ(RemoveSceneMergeAttributes(RemoveSceneMergeAttributes(full)), out);
    CHECK_EQ(RemoveSceneMergeAttributes(ApplySceneMergeAttributes("")), "");
}

void Test_NameStatus()
{
    std::string z;
    auto add = [&](const std::string& s) { z += s; z.push_back('\0'); };
    add("M"); add("a.txt");
    add("R087"); add("old name.png"); add("new name.png");
    add("D"); add("日本語.lua");
    add("A"); add("dir/b.json");
    const auto v = ParseNameStatusZ(z);
    CHECK(v.size() == 4);
    CHECK(v[0].status == 'M' && v[0].path == "a.txt");
    CHECK(v[1].status == 'R' && v[1].oldPath == "old name.png" && v[1].path == "new name.png" && v[1].score == 87);
    CHECK(v[2].status == 'D' && v[2].path == "日本語.lua");
    CHECK(v[3].status == 'A');
    // 途中で切れた入力でも落ちない
    CHECK(ParseNameStatusZ(std::string("R100\0old", 8)).empty());
    CHECK(ParseNameStatusZ("").empty());
}

void Test_Classify()
{
    CHECK(ClassifyDiffPath("assets/scenes/main.json") == DiffKind::Scene);
    CHECK(ClassifyDiffPath("assets/scenes/main.parts/cell_0_0.json") == DiffKind::Scene);
    CHECK(ClassifyDiffPath("sub/assets/scenes/a.json") == DiffKind::Scene);
    CHECK(ClassifyDiffPath("assets/prefabs/door.prefab") == DiffKind::Scene);
    CHECK(ClassifyDiffPath("settings.json") == DiffKind::Text);
    CHECK(ClassifyDiffPath("assets/scripts/a.lua") == DiffKind::Text);
    CHECK(ClassifyDiffPath("assets/tex/A.PNG") == DiffKind::Image);
    CHECK(ClassifyDiffPath("assets/tex/a.dds") == DiffKind::Image);
    CHECK(ClassifyDiffPath("assets/models/a.glb") == DiffKind::Other);
    CHECK(ClassifyDiffPath("assets/sfx/a.wav") == DiffKind::Other);
    CHECK(ClassifyDiffPath("LICENSE") == DiffKind::Other);
}

gp::GitStatusEntry Entry(const char* path, char x, char y, gp::StatusKind k)
{
    gp::GitStatusEntry e;
    e.path = path; e.x = x; e.y = y; e.kind = k;
    return e;
}

void Test_Marks()
{
    CHECK(MarkFor(Entry("a", '.', 'M', gp::StatusKind::Ordinary)) == 'M');
    CHECK(MarkFor(Entry("a", 'M', '.', gp::StatusKind::Ordinary)) == 'M');
    CHECK(MarkFor(Entry("a", 'A', '.', gp::StatusKind::Ordinary)) == 'A');
    CHECK(MarkFor(Entry("a", '.', 'D', gp::StatusKind::Ordinary)) == 'D');
    CHECK(MarkFor(Entry("a", '?', '?', gp::StatusKind::Untracked)) == '?');
    CHECK(MarkFor(Entry("a", 'U', 'U', gp::StatusKind::Unmerged)) == 'U');
    CHECK(MarkFor(Entry("a", 'R', '.', gp::StatusKind::Renamed)) == 'R');

    std::vector<gp::GitStatusEntry> es = {
        Entry("assets/tex/a.png", '?', '?', gp::StatusKind::Untracked),
        Entry("assets/scenes/main.json", '.', 'M', gp::StatusKind::Ordinary),
        Entry("README.md", 'A', '.', gp::StatusKind::Ordinary),
    };
    const MarkMap m = BuildMarks(es);
    CHECK(m.files.at("README.md") == 'A');
    CHECK(m.dirs.at("assets") == 'M');         // 子の最大（M > ?）
    CHECK(m.dirs.at("assets/tex") == '?');
    CHECK(m.dirs.at("assets/scenes") == 'M');
    CHECK(m.dirs.count("README.md") == 0);
}

void Test_Badge()
{
    gp::GitStatusSnapshot s;
    s.branch.head = "main";
    s.branch.hasAheadBehind = true;
    s.branch.ahead = 1;
    s.branch.behind = 2;
    s.entries.resize(3);
    CHECK_EQ(BadgeText(MakeBranchBadge(s)), "main  ●3  ↑1 ↓2");

    gp::GitStatusSnapshot clean;
    clean.branch.head = "dev";
    CHECK_EQ(BadgeText(MakeBranchBadge(clean)), "dev");

    gp::GitStatusSnapshot det;
    det.branch.detached = true;
    det.branch.oid = "0123456789abcdef";
    CHECK_EQ(MakeBranchBadge(det).name, "(HEAD 0123456)");

    gp::GitStatusSnapshot init;
    init.branch.initial = true;
    CHECK_EQ(MakeBranchBadge(init).name, "(未コミット)");

    gp::GitStatusSnapshot behindOnly;
    behindOnly.branch.head = "x";
    behindOnly.branch.hasAheadBehind = true;
    behindOnly.branch.behind = 4;
    CHECK_EQ(BadgeText(MakeBranchBadge(behindOnly)), "x  ↓4");
}

} // namespace

void Test_PorcelainPaths()
{
    CHECK_EQ(RepoRelToProjectRel("", "a/b.txt"), "a/b.txt");
    CHECK_EQ(RepoRelToProjectRel("game/", "game/assets/a.png"), "assets/a.png");
    CHECK_EQ(RepoRelToProjectRel("game/", "other/a.png"), "");    // プロジェクトの外
    CHECK_EQ(RepoRelToProjectRel("game/", "game/"), "");
    CHECK_EQ(RepoRelToProjectRel("game/", "gamex/a.png"), "");    // 名前が前方一致しているだけ
    CHECK_EQ(ProjectRelToRepoRel("game/", "assets/a.png"), "game/assets/a.png");
    CHECK_EQ(ProjectRelToRepoRel("", "a.png"), "a.png");
}

void Test_DiscardCapacity()
{
    CHECK(JudgeDiscardSize(0) == DiscardSizeVerdict::Ok);
    CHECK(JudgeDiscardSize(kDiscardConfirmBytes) == DiscardSizeVerdict::Ok);
    CHECK(JudgeDiscardSize(kDiscardConfirmBytes + 1) == DiscardSizeVerdict::NeedConfirm);
    CHECK(HasFreeSpaceFor(100, kDiscardFreeMarginBytes + 100));
    CHECK(!HasFreeSpaceFor(100, kDiscardFreeMarginBytes + 99));
    CHECK(!HasFreeSpaceFor(200, 100));

    const std::uint64_t G = 1ull << 30;
    // 合計 7GB（2 + 3 + 2）> 5GB: いちばん古い回を消せば 5GB になる
    std::vector<DiscardSetSize> s = { { "20261213_000003", 2 * G }, { "20261213_000001", 2 * G }, { "20261213_000002", 3 * G } };
    const std::vector<std::string> p = DiscardSetsToPruneBySize(s);
    CHECK_EQ(std::to_string(p.size()), "1");
    CHECK_EQ(p[0], "20261213_000001");
    // 1 回だけで上限を超えていても、新しい回は消さない
    CHECK(DiscardSetsToPruneBySize({ { "20261213_000001", 9 * G } }).empty());
    // 形の違う名前は無視
    CHECK(DiscardSetsToPruneBySize({ { "junk", 9 * G }, { "20261213_000001", G } }).empty());
    // 上限以内なら何も消さない
    CHECK(DiscardSetsToPruneBySize({ { "20261213_000001", 2 * G }, { "20261213_000002", 3 * G } }).empty());
}

void Test_StashMessageParts()
{
    CHECK_EQ(StashMessage("main", "2026-12-13 15:30:45", "wt1"), "uno: main 2026-12-13 15:30:45 [wt:wt1]");
    CHECK_EQ(StashBranchOf("uno: main 2026-12-13 15:30:45 [wt:wt1]"), "main");
    CHECK_EQ(StashBranchOf("uno: feature/a 2026-12-13 15:30:45"), "feature/a");
    CHECK_EQ(StashBranchOf("uno: (detached) 2026-12-13 15:30:45"), "");
    CHECK_EQ(StashBranchOf("custom message"), "");
    CHECK_EQ(StashWorktreeOf("uno: main 2026-12-13 15:30:45 [wt:wt1]"), "wt1");
    CHECK_EQ(StashWorktreeOf("uno: main 2026-12-13 15:30:45"), "");
}

int main()
{
    Test_PorcelainPaths();
    Test_DiscardCapacity();
    Test_StashMessageParts();
    Test_DiscardNames();
    Test_DiscardPrune();
    Test_StashMessage();
    Test_StashList();
    Test_MergeDriverCommand();
    Test_GitattributesAdd();
    Test_GitattributesUpdate();
    Test_GitattributesRemove();
    Test_NameStatus();
    Test_Classify();
    Test_Marks();
    Test_Badge();
    std::printf("GitOpsLogic: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
