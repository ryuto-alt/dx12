// git の出力・コマンドラインに関する純関数（project/GitParse.{h,cpp}）の単体テスト。
//
// ・ParseStatusV2     … git status --porcelain=v2 --branch -z の解析（空白・記号・日本語・リネーム・競合の全組み合わせ・
//                        detached HEAD・upstream 無し）
// ・QuoteWindowsArg / BuildCommandLine … CommandLineToArgvW と同じ規則（\ の連続と " の扱い）。参照実装で往復も確かめる
// ・ClassifyPushError / MergeGitattributes / ToWebUrl / RepoNameFromUrl / IsValidBranchName ほか
//
// 外部テストフレームワークに依存しない（ctest が終了コードで合否を判定する）。プロセスは起動しない。

#include "project/GitParse.h"

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

using namespace dx12e::gitparse;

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

// 各レコードを NUL で終端して連結する（-z の出力と同じ形）
std::string Z(const std::vector<std::string>& recs)
{
    std::string s;
    for (const auto& r : recs) { s += r; s.push_back('\0'); }
    return s;
}

const char* kH = "0123456789abcdef0123456789abcdef01234567";

std::string Ordinary(const std::string& xy, const std::string& path)
{
    return "1 " + xy + " N... 100644 100644 100644 " + kH + " " + kH + " " + path;
}
std::string Renamed(const std::string& xy, const std::string& score, const std::string& path)
{
    return "2 " + xy + " N... 100644 100644 100644 " + kH + " " + kH + " " + score + " " + path;
}
std::string Unmerged(const std::string& xy, const std::string& path)
{
    return "u " + xy + " N... 100644 100644 100644 100644 " + kH + " " + kH + " " + kH + " " + path;
}

// ---------------------------------------------------------------------------
// ParseStatusV2
// ---------------------------------------------------------------------------
void Test_Status_Empty()
{
    const auto s = ParseStatusV2("");
    CHECK(s.entries.empty());
    CHECK(s.conflicts.empty());
    CHECK(!s.branch.detached);
    CHECK(!s.branch.hasUpstream);
    CHECK(s.branch.head.empty());
}

void Test_Status_BranchHeaders()
{
    const auto s = ParseStatusV2(Z({
        "# branch.oid abc123",
        "# branch.head feature/日本語",
        "# branch.upstream origin/feature/日本語",
        "# branch.ab +3 -12",
    }));
    CHECK_EQ(s.branch.oid, "abc123");
    CHECK_EQ(s.branch.head, "feature/日本語");
    CHECK_EQ(s.branch.upstream, "origin/feature/日本語");
    CHECK(s.branch.hasUpstream);
    CHECK(s.branch.hasAheadBehind);
    CHECK_INT(s.branch.ahead, 3);
    CHECK_INT(s.branch.behind, 12);
    CHECK(!s.branch.detached);
    CHECK(!s.branch.initial);
}

void Test_Status_DetachedHead()
{
    const auto s = ParseStatusV2(Z({
        "# branch.oid 0123abcd",
        "# branch.head (detached)",
    }));
    CHECK(s.branch.detached);
    CHECK(s.branch.head.empty());
    CHECK_EQ(s.branch.oid, "0123abcd");
    CHECK(!s.branch.hasUpstream);
    CHECK(!s.branch.hasAheadBehind);
}

void Test_Status_InitialCommitAndNoUpstream()
{
    const auto s = ParseStatusV2(Z({
        "# branch.oid (initial)",
        "# branch.head main",
    }));
    CHECK(s.branch.initial);
    CHECK(s.branch.oid.empty());
    CHECK_EQ(s.branch.head, "main");
    CHECK(!s.branch.hasUpstream);
    CHECK(s.branch.upstream.empty());
    CHECK_INT(s.branch.ahead, 0);
    CHECK_INT(s.branch.behind, 0);
}

void Test_Status_UpstreamGone()
{
    // upstream は設定されているが、リモート側が消えている（branch.ab が出ない）
    const auto s = ParseStatusV2(Z({
        "# branch.oid abc",
        "# branch.head main",
        "# branch.upstream origin/main",
    }));
    CHECK(s.branch.hasUpstream);
    CHECK(!s.branch.hasAheadBehind);
}

void Test_Status_AheadBehindZero()
{
    const auto s = ParseStatusV2(Z({ "# branch.head main", "# branch.upstream origin/main", "# branch.ab +0 -0" }));
    CHECK(s.branch.hasAheadBehind);
    CHECK_INT(s.branch.ahead, 0);
    CHECK_INT(s.branch.behind, 0);
}

void Test_Status_AheadBehindGarbage()
{
    const auto s = ParseStatusV2(Z({ "# branch.ab nonsense", "# branch.ab +x -y" }));
    CHECK(!s.branch.hasAheadBehind);
}

void Test_Status_OrdinaryEntries()
{
    const auto s = ParseStatusV2(Z({
        Ordinary(".M", "src/a.cpp"),
        Ordinary("M.", "src/b.cpp"),
        Ordinary("MM", "src/c.cpp"),
        Ordinary("A.", "new.txt"),
        Ordinary(".D", "gone.txt"),
        Ordinary("D.", "staged_gone.txt"),
        Ordinary("T.", "typechange"),
    }));
    CHECK_INT(s.entries.size(), 7);
    CHECK(s.conflicts.empty());

    CHECK_EQ(s.entries[0].path, "src/a.cpp");
    CHECK(s.entries[0].uiStatus == 'M');
    CHECK(!s.entries[0].staged);
    CHECK(s.entries[0].x == '.' && s.entries[0].y == 'M');

    CHECK(s.entries[1].uiStatus == 'M');
    CHECK(s.entries[1].staged);

    CHECK(s.entries[2].uiStatus == 'M');
    CHECK(s.entries[2].staged);

    CHECK(s.entries[3].uiStatus == 'A');
    CHECK(s.entries[3].staged);

    CHECK(s.entries[4].uiStatus == 'D');
    CHECK(!s.entries[4].staged);

    CHECK(s.entries[5].uiStatus == 'D');
    CHECK(s.entries[5].staged);

    CHECK(s.entries[6].uiStatus == 'M');   // タイプ変更は変更として見せる
    for (const auto& e : s.entries) CHECK(e.kind == StatusKind::Ordinary);
}

void Test_Status_PathsWithSpacesSymbolsJapanese()
{
    const std::vector<std::string> paths = {
        "assets/my file.png",
        "assets/日本語 ファイル (1) [最終].json",
        "a b  c.txt",                         // 空白が連続
        "dir with space/sub dir/x.lua",
        "weird#$%&'()+,;=@^_`{}~.txt",
        "back\\slash.txt",
        "quote\"in.txt",
        "arrow -> in name.txt",               // v1 ではリネームと誤解される形
        "trailing space .txt",
        "-leading-dash.txt",
        "tab\there.txt",
    };
    std::vector<std::string> recs;
    for (const auto& p : paths) recs.push_back(Ordinary(".M", p));
    const auto s = ParseStatusV2(Z(recs));
    CHECK_INT(s.entries.size(), paths.size());
    for (size_t i = 0; i < paths.size() && i < s.entries.size(); ++i)
        CHECK_EQ(s.entries[i].path, paths[i]);
}

void Test_Status_Untracked_And_Ignored()
{
    const auto s = ParseStatusV2(Z({
        "? new file.txt",
        "? 日本語/新規.txt",
        "! build/out.obj",
        Ordinary(".M", "tracked.txt"),
    }));
    CHECK_INT(s.entries.size(), 3);   // 無視ファイルは含めない
    CHECK_EQ(s.entries[0].path, "new file.txt");
    CHECK(s.entries[0].kind == StatusKind::Untracked);
    CHECK(s.entries[0].uiStatus == 'A');
    CHECK(!s.entries[0].staged);
    CHECK_EQ(s.entries[1].path, "日本語/新規.txt");
    CHECK_EQ(s.entries[2].path, "tracked.txt");
}

void Test_Status_Rename()
{
    // "2 ... R100 <新>\0<旧>\0"。新旧どちらにも空白・日本語・" -> " が入りうる
    const auto s = ParseStatusV2(Z({
        Renamed("R.", "R100", "new dir/新しい name.txt"), "old dir/古い name.txt",
        Ordinary(".M", "after.txt"),
    }));
    CHECK_INT(s.entries.size(), 2);          // 旧パスのレコードを別のエントリとして読まない
    CHECK_EQ(s.entries[0].path, "new dir/新しい name.txt");
    CHECK_EQ(s.entries[0].origPath, "old dir/古い name.txt");
    CHECK(s.entries[0].kind == StatusKind::Renamed);
    CHECK(s.entries[0].uiStatus == 'R');
    CHECK(s.entries[0].staged);
    CHECK_EQ(s.entries[1].path, "after.txt");
}

void Test_Status_RenameWithWorktreeModification()
{
    const auto s = ParseStatusV2(Z({
        Renamed("RM", "R095", "b.txt"), "a.txt",
        Renamed(".R", "R100", "c.txt"), "d.txt",
        Renamed("C.", "C100", "copy.txt"), "orig.txt",
    }));
    CHECK_INT(s.entries.size(), 3);
    CHECK(s.entries[0].uiStatus == 'R');
    CHECK(s.entries[0].staged);
    CHECK(s.entries[1].uiStatus == 'R');
    CHECK(!s.entries[1].staged);
    CHECK(s.entries[2].uiStatus == 'A');     // コピーは追加扱い
    CHECK_EQ(s.entries[2].origPath, "orig.txt");
}

void Test_Status_RenameTruncated()
{
    // 旧パスのレコードが欠けた壊れた入力でも落ちない
    const auto s = ParseStatusV2(Z({ Renamed("R.", "R100", "new.txt") }));
    CHECK_INT(s.entries.size(), 1);
    CHECK_EQ(s.entries[0].path, "new.txt");
    CHECK(s.entries[0].origPath.empty());
}

void Test_Status_UnmergedAllCombinations()
{
    const char* combos[] = { "UU", "AA", "DD", "AU", "UA", "UD", "DU" };
    std::vector<std::string> recs;
    for (const char* c : combos) recs.push_back(Unmerged(c, std::string("conf ") + c + ".txt"));
    const auto s = ParseStatusV2(Z(recs));
    CHECK_INT(s.entries.size(), 7);
    CHECK_INT(s.conflicts.size(), 7);
    for (size_t i = 0; i < s.entries.size(); ++i)
    {
        CHECK(s.entries[i].kind == StatusKind::Unmerged);
        CHECK(s.entries[i].uiStatus == 'U');
        CHECK(!s.entries[i].staged);
        CHECK_EQ(s.entries[i].path, std::string("conf ") + combos[i] + ".txt");
        CHECK_EQ(s.conflicts[i], s.entries[i].path);
        CHECK(s.entries[i].x == combos[i][0] && s.entries[i].y == combos[i][1]);
    }
}

void Test_Status_UnmergedMixedWithOthers()
{
    const auto s = ParseStatusV2(Z({
        Ordinary(".M", "a.txt"),
        Unmerged("UU", "b b.txt"),
        "? c.txt",
        Unmerged("AA", "d.txt"),
    }));
    CHECK_INT(s.entries.size(), 4);
    CHECK_INT(s.conflicts.size(), 2);
    CHECK_EQ(s.conflicts[0], "b b.txt");
    CHECK_EQ(s.conflicts[1], "d.txt");
}

void Test_Status_GarbageAndTruncated()
{
    // 知らない行・短すぎる行・途中で切れた行は読み飛ばし、読める所までは読む
    const auto s = ParseStatusV2(Z({
        "garbage line",
        "1 .M",
        "?",
        "? ",
        "u UU short",
        Ordinary(".M", "ok.txt"),
    }));
    CHECK_INT(s.entries.size(), 1);
    CHECK_EQ(s.entries[0].path, "ok.txt");

    // 最後の NUL が無い入力
    const auto t = ParseStatusV2(Ordinary(".M", "no-terminator.txt"));
    CHECK_INT(t.entries.size(), 1);
    CHECK_EQ(t.entries[0].path, "no-terminator.txt");
}

void Test_Status_FullRealisticSample()
{
    const auto s = ParseStatusV2(Z({
        "# branch.oid 4fa1e2c0d1",
        "# branch.head main",
        "# branch.upstream origin/main",
        "# branch.ab +1 -2",
        Ordinary("M.", "src/core/Application.cpp"),
        Renamed("R.", "R100", "assets/models/new.glb"), "assets/models/old.glb",
        Unmerged("UU", "assets/scenes/main.json"),
        "? tools/新規スクリプト.ps1",
    }));
    CHECK_EQ(s.branch.head, "main");
    CHECK_INT(s.branch.ahead, 1);
    CHECK_INT(s.branch.behind, 2);
    CHECK_INT(s.entries.size(), 4);
    CHECK_INT(s.conflicts.size(), 1);
}

// ---------------------------------------------------------------------------
// QuoteWindowsArg / BuildCommandLine
// ---------------------------------------------------------------------------

// CommandLineToArgvW（MSVC の CRT）と同じ規則の参照実装（テスト用）。
std::vector<std::string> ParseCommandLine(const std::string& cmd)
{
    std::vector<std::string> out;
    size_t i = 0;
    const size_t n = cmd.size();
    while (i < n)
    {
        while (i < n && (cmd[i] == ' ' || cmd[i] == '\t')) ++i;
        if (i >= n) break;
        std::string arg;
        bool inQuote = false;
        while (i < n)
        {
            size_t bs = 0;
            while (i < n && cmd[i] == '\\') { ++bs; ++i; }
            if (i < n && cmd[i] == '"')
            {
                arg.append(bs / 2, '\\');
                if (bs % 2 == 1) { arg.push_back('"'); ++i; }          // \" は文字としての "
                else { inQuote = !inQuote; ++i; }                      // 区切りの "
                continue;
            }
            arg.append(bs, '\\');
            if (i >= n) break;
            if (!inQuote && (cmd[i] == ' ' || cmd[i] == '\t')) break;
            arg.push_back(cmd[i]);
            ++i;
        }
        out.push_back(arg);
    }
    return out;
}

void Test_Quote_Basic()
{
    CHECK_EQ(QuoteWindowsArg(""), "\"\"");
    CHECK_EQ(QuoteWindowsArg("abc"), "abc");
    CHECK_EQ(QuoteWindowsArg("a b"), "\"a b\"");
    CHECK_EQ(QuoteWindowsArg("a\tb"), "\"a\tb\"");
    CHECK_EQ(QuoteWindowsArg("a\nb"), "\"a\nb\"");
    CHECK_EQ(QuoteWindowsArg("日本語"), "日本語");
    CHECK_EQ(QuoteWindowsArg("日本 語"), "\"日本 語\"");
    CHECK_EQ(QuoteWindowsArg("--format=%(refname:short)"), "--format=%(refname:short)");
}

void Test_Quote_Backslashes()
{
    // 空白も " も無ければ \ はそのまま
    CHECK_EQ(QuoteWindowsArg("C:\\dir\\file.txt"), "C:\\dir\\file.txt");
    CHECK_EQ(QuoteWindowsArg("a\\"), "a\\");
    CHECK_EQ(QuoteWindowsArg("a\\\\"), "a\\\\");
    // 引用するとき、末尾の \ の連続は閉じ " の前で 2 倍
    CHECK_EQ(QuoteWindowsArg("a b\\"), "\"a b\\\\\"");
    CHECK_EQ(QuoteWindowsArg("a b\\\\"), "\"a b\\\\\\\\\"");
    CHECK_EQ(QuoteWindowsArg("C:\\path with space\\"), "\"C:\\path with space\\\\\"");
    // 途中の \ は 2 倍にしない
    CHECK_EQ(QuoteWindowsArg("a b\\c"), "\"a b\\c\"");
    CHECK_EQ(QuoteWindowsArg("a b\\\\c"), "\"a b\\\\c\"");
}

void Test_Quote_Quotes()
{
    CHECK_EQ(QuoteWindowsArg("\""), "\"\\\"\"");
    CHECK_EQ(QuoteWindowsArg("a\"b"), "\"a\\\"b\"");
    CHECK_EQ(QuoteWindowsArg("say \"hi\""), "\"say \\\"hi\\\"\"");
    // " の直前の \ は 2 倍にして、" を \" にする
    CHECK_EQ(QuoteWindowsArg("a\\\"b"), "\"a\\\\\\\"b\"");        // a \ " b
    CHECK_EQ(QuoteWindowsArg("a\\\\\"b"), "\"a\\\\\\\\\\\"b\"");   // a \\ " b
    CHECK_EQ(QuoteWindowsArg("\\\""), "\"\\\\\\\"\"");            // \ "
}

void Test_Quote_RoundTrip()
{
    const std::vector<std::string> nasty = {
        "", "a", "a b", "a  b", " ", "  lead", "trail ",
        "\\", "\\\\", "\\\\\\", "a\\", "a b\\", "a b\\\\", "a b\\\\\\",
        "\"", "\"\"", "\\\"", "\\\\\"", "\\\\\\\"", "a\"b", "a \"b\" c", "a\\\"b c",
        "C:\\Program Files\\Git\\bin\\git.exe", "\\\\server\\share\\dir name\\",
        "tab\there", "line1\nline2", "mix \\\" \\\\ \"\" end\\",
        "日本語 のパス\\", "コミット \"メッセージ\" です\\",
        "--format=%(refname:short)", "-m", "--", "a=b c", "x\\ y",
    };
    const std::string cmd = BuildCommandLine("git", nasty);
    const auto back = ParseCommandLine(cmd);
    CHECK_INT(back.size(), nasty.size() + 1);
    if (back.size() == nasty.size() + 1)
    {
        CHECK_EQ(back[0], "git");
        for (size_t i = 0; i < nasty.size(); ++i) CHECK_EQ(back[i + 1], nasty[i]);
    }

    // 1 個ずつでも往復する
    for (const auto& a : nasty)
    {
        const auto one = ParseCommandLine(BuildCommandLine("x", { a }));
        CHECK_INT(one.size(), 2);
        if (one.size() == 2) CHECK_EQ(one[1], a);
    }
}

void Test_BuildCommandLine()
{
    CHECK_EQ(BuildCommandLine("git", {}), "git");
    CHECK_EQ(BuildCommandLine("git", { "status", "--short" }), "git status --short");
    CHECK_EQ(BuildCommandLine("git", { "commit", "-m", "a b" }), "git commit -m \"a b\"");
    CHECK_EQ(BuildCommandLine("C:\\Program Files\\Git\\git.exe", { "log" }), "\"C:\\Program Files\\Git\\git.exe\" log");
    CHECK_EQ(BuildCommandLine("git", { "clone", "--", "https://x/y.git", "C:\\dir with space\\repo\\" }),
             "git clone -- https://x/y.git \"C:\\dir with space\\repo\\\\\"");
}

// ---------------------------------------------------------------------------
// ClassifyPushError
// ---------------------------------------------------------------------------
void Test_ClassifyPushError()
{
    CHECK(ClassifyPushError("") == PushErrorKind::None);
    CHECK(ClassifyPushError("  \n") == PushErrorKind::None);
    CHECK(ClassifyPushError("To github.com:o/r.git\n   abc..def  main -> main\n") == PushErrorKind::None);

    CHECK(ClassifyPushError(
        "To https://github.com/o/r.git\n ! [rejected]        main -> main (non-fast-forward)\n"
        "error: failed to push some refs to 'https://github.com/o/r.git'\n"
        "hint: Updates were rejected because the tip of your current branch is behind\n")
        == PushErrorKind::NonFastForward);
    CHECK(ClassifyPushError(" ! [rejected] main -> main (fetch first)\n") == PushErrorKind::NonFastForward);

    CHECK(ClassifyPushError(
        "remote: error: File big.bin is 150.00 MB; this exceeds GitHub's file size limit of 100.00 MB\n"
        "remote: error: GH001: Large files detected. You may want to try Git Large File Storage\n"
        "To https://github.com/o/r.git\n ! [remote rejected] main -> main (pre-receive hook declined)\n"
        "error: failed to push some refs\n") == PushErrorKind::LargeFile);

    CHECK(ClassifyPushError("fatal: Authentication failed for 'https://github.com/o/r.git/'\n") == PushErrorKind::Auth);
    CHECK(ClassifyPushError("fatal: could not read Username for 'https://github.com': terminal prompts disabled\n")
          == PushErrorKind::Auth);
    CHECK(ClassifyPushError("git@github.com: Permission denied (publickey).\nfatal: Could not read from remote repository.\n")
          == PushErrorKind::Auth);
    CHECK(ClassifyPushError("remote: Repository not found.\nfatal: repository 'https://github.com/o/r.git/' not found\n")
          == PushErrorKind::Auth);
    CHECK(ClassifyPushError("fatal: unable to access 'https://x/': The requested URL returned error: 403\n")
          == PushErrorKind::Auth);

    CHECK(ClassifyPushError(
        "fatal: The current branch topic has no upstream branch.\nTo push the current branch and set the remote as upstream, use\n"
        "    git push --set-upstream origin topic\n") == PushErrorKind::NoUpstream);

    CHECK(ClassifyPushError("fatal: unable to access 'https://github.com/o/r.git/': Could not resolve host: github.com\n")
          == PushErrorKind::Network);
    CHECK(ClassifyPushError("fatal: unable to access 'https://x/': Failed to connect to x port 443 after 21000 ms: Timed out\n")
          == PushErrorKind::Network);
    CHECK(ClassifyPushError("error: RPC failed; curl 55 Send failure\nfatal: the remote end hung up unexpectedly\n")
          == PushErrorKind::Network);

    CHECK(ClassifyPushError("error: something unexpected happened\n") == PushErrorKind::Other);
    CHECK(ClassifyPushError("fatal: bad object HEAD\n") == PushErrorKind::Other);

    // 大文字小文字は問わない
    CHECK(ClassifyPushError("FATAL: AUTHENTICATION FAILED") == PushErrorKind::Auth);
    // 大きいファイルの拒否は、non-fast-forward の文言が混じっていても大きいファイルを優先する
    CHECK(ClassifyPushError("GH001: Large files detected\n ! [remote rejected] (non-fast-forward)") == PushErrorKind::LargeFile);
}

// ---------------------------------------------------------------------------
// MergeGitattributes
// ---------------------------------------------------------------------------
void Test_MergeGitattributes_Basic()
{
    CHECK_EQ(MergeGitattributes("", { "*.png filter=lfs" }), "*.png filter=lfs\n");
    CHECK_EQ(MergeGitattributes("", { "a", "b" }), "a\nb\n");
    CHECK_EQ(MergeGitattributes("a\n", { "a" }), "a\n");               // 既にある → そのまま
    CHECK_EQ(MergeGitattributes("a\n", { "a", "b" }), "a\nb\n");
    CHECK_EQ(MergeGitattributes("a\nb\n", { "b", "c", "a" }), "a\nb\nc\n");
    CHECK_EQ(MergeGitattributes("", {}), "");
    CHECK_EQ(MergeGitattributes("x\n", {}), "x\n");
}

void Test_MergeGitattributes_NoTrailingNewline()
{
    CHECK_EQ(MergeGitattributes("a", { "b" }), "a\nb\n");
    CHECK_EQ(MergeGitattributes("a", { "a" }), "a");                    // 足す物が無ければ一字も変えない
    CHECK_EQ(MergeGitattributes("# comment", { "x" }), "# comment\nx\n");
}

void Test_MergeGitattributes_Crlf()
{
    CHECK_EQ(MergeGitattributes("a\r\nb\r\n", { "c" }), "a\r\nb\r\nc\r\n");
    CHECK_EQ(MergeGitattributes("a\r\nb", { "c" }), "a\r\nb\r\nc\r\n");
    CHECK_EQ(MergeGitattributes("a\r\nb\r\n", { "b" }), "a\r\nb\r\n");   // \r を無視して一致させる
}

void Test_MergeGitattributes_Whitespace()
{
    CHECK_EQ(MergeGitattributes("a  \nb\n", { "a" }), "a  \nb\n");       // 行末の空白は無視して一致
    CHECK_EQ(MergeGitattributes("  a\n", { "a" }), "  a\n");
    CHECK_EQ(MergeGitattributes("a\n", { "a   " }), "a\n");
    CHECK_EQ(MergeGitattributes("a\n", { "", "  ", "b" }), "a\nb\n");    // 空の行は足さない
    CHECK_EQ(MergeGitattributes("a\n\n\n", { "b" }), "a\n\n\nb\n");     // 既存の空行はそのまま
}

void Test_MergeGitattributes_DuplicatesInWanted()
{
    CHECK_EQ(MergeGitattributes("", { "a", "a", "b", "a" }), "a\nb\n");
}

void Test_MergeGitattributes_Lfs()
{
    const std::string line = LfsAttributeLine("*.png");
    CHECK_EQ(line, "*.png filter=lfs diff=lfs merge=lfs -text");
    // 1 行・1 パターンだけ。改行・制御文字を含むパターンは行にしない（別の属性を紛れ込ませられない）
    CHECK_EQ(LfsAttributeLine("*.png\n* -filter"), "");
    CHECK_EQ(LfsAttributeLine(std::string("*.png\r")), "");
    CHECK_EQ(LfsAttributeLine(std::string("a\0b", 3)), "");
    CHECK(IsSafeLfsPattern("*.png"));
    CHECK(IsSafeLfsPattern("assets/big/*.bin"));
    CHECK(!IsSafeLfsPattern(""));
    CHECK(!IsSafeLfsPattern("*.png\n* -text"));
    CHECK(!IsSafeLfsPattern("*.png filter=x"));
    CHECK(!IsSafeLfsPattern("#comment"));
    CHECK(!IsSafeLfsPattern("a\tb"));
    CHECK(!IsSafeLfsPattern("\"quoted\""));
    std::vector<std::string> wanted;
    for (const auto& p : DefaultLfsPatterns()) wanted.push_back(LfsAttributeLine(p));
    const std::string once = MergeGitattributes("* text=auto\n", wanted);
    const std::string twice = MergeGitattributes(once, wanted);
    CHECK_EQ(once, twice);                                              // 冪等
    CHECK(once.rfind("* text=auto\n", 0) == 0);
    CHECK(once.find("*.png filter=lfs diff=lfs merge=lfs -text\n") != std::string::npos);
    CHECK(once.find("*.gltf") == std::string::npos);                     // テキストの形式は入れない
    CHECK(once.find("*.obj") == std::string::npos);
}

void Test_DefaultLfsPatterns()
{
    const auto& p = DefaultLfsPatterns();
    auto has = [&](const char* s) { for (const auto& x : p) if (x == s) return true; return false; };
    for (const char* want : { "*.png", "*.jpg", "*.jpeg", "*.tga", "*.dds", "*.ktx2", "*.hdr", "*.exr", "*.psd",
                              "*.wav", "*.ogg", "*.mp3", "*.flac", "*.glb", "*.fbx", "*.blend", "*.bin",
                              "*.hf", "*.smsh", "*.splat", "*.unopak", "*.pak", "*.mp4", "*.ttf", "*.otf" })
        CHECK(has(want));
    CHECK(!has("*.gltf"));
    CHECK(!has("*.obj"));
}

void Test_ParseLfsPatterns()
{
    const auto p = ParseLfsPatterns(
        "# comment\n"
        "* text=auto\n"
        "*.png filter=lfs diff=lfs merge=lfs -text\n"
        "  *.wav\tfilter=lfs diff=lfs\r\n"
        "*.txt text\n"
        "assets/big/** filter=lfs\n"
        "*.png filter=lfs\n"            // 重複
        "*.dds filter=other\n");
    CHECK_INT(p.size(), 3);
    if (p.size() == 3)
    {
        CHECK_EQ(p[0], "*.png");
        CHECK_EQ(p[1], "*.wav");
        CHECK_EQ(p[2], "assets/big/**");
    }
    CHECK(ParseLfsPatterns("").empty());
}

void Test_ParseCheckAttr()
{
    std::string z;
    auto add = [&](const char* path, const char* attr, const char* value) {
        z += path; z.push_back('\0'); z += attr; z.push_back('\0'); z += value; z.push_back('\0');
    };
    add("a.png", "filter", "lfs");
    add("b dir/big file.bin", "filter", "unspecified");
    add("日本語.psd", "filter", "lfs");
    const auto p = ParseCheckAttrLfsPaths(z);
    CHECK_INT(p.size(), 2);
    if (p.size() == 2) { CHECK_EQ(p[0], "a.png"); CHECK_EQ(p[1], "日本語.psd"); }
    CHECK(ParseCheckAttrLfsPaths("").empty());
    CHECK(ParseCheckAttrLfsPaths(std::string("a\0filter\0", 9)).empty());   // 途中で切れた入力
}

// ---------------------------------------------------------------------------
// LFS で管理するパターン（パスだけ / 拡張子ごと・エスケープ）
// ---------------------------------------------------------------------------
void Test_EscapeGitattributesPattern()
{
    CHECK_EQ(EscapeGitattributesPattern("/assets/a.json"), "/assets/a.json");
    CHECK_EQ(EscapeGitattributesPattern("/assets/a b.json"), "\"/assets/a b.json\"");           // 空白 → C 形式の引用
    CHECK_EQ(EscapeGitattributesPattern("/a/x*y[1].bin"), "/a/x\\*y\\[1].bin");               // glob の特殊文字は \ で打ち消す
    CHECK_EQ(EscapeGitattributesPattern("/a/q\"x y"), "\"/a/q\\\"x y\"");                      // 引用の中の " は \"
    CHECK_EQ(EscapeGitattributesPattern("#note.txt"), "\\#note.txt");
    CHECK_EQ(EscapeGitattributesPattern("!x"), "\\!x");
    CHECK_EQ(EscapeGitattributesPattern("/a/日本語 ファイル.json"), "\"/a/日本語 ファイル.json\"");
}

void Test_LfsPatternForFile()
{
    CHECK_EQ(LfsPatternForFile("assets/tex/big.png"), "*.png");                 // 画像などは拡張子ごと
    CHECK_EQ(LfsPatternForFile("assets/models/a b.FBX"), "*.FBX");
    CHECK_EQ(LfsPatternForFile("assets/scenes/huge.json"), "/assets/scenes/huge.json");     // 文字のファイルはパスだけ
    CHECK_EQ(LfsPatternForFile("assets\\scripts\\x.lua"), "/assets/scripts/x.lua");         // '\' は '/' に
    CHECK_EQ(LfsPatternForFile("assets/mat/a b.dxmat"), "\"/assets/mat/a b.dxmat\"");       // 空白はエスケープ
    CHECK_EQ(LfsPatternForFile("data/LICENSEBIG"), "/data/LICENSEBIG");                     // 拡張子なし
    CHECK_EQ(LfsPatternForFile("data/trail."), "/data/trail.");
    CHECK(IsTextLikePath("a/b.prefab"));
    CHECK(IsTextLikePath("a/b.JSON"));
    CHECK(!IsTextLikePath("a/b.png"));
    CHECK(!IsTextLikePath("a/json"));       // 拡張子ではなくファイル名
    // 書いたパターンを読み戻せる（空白入りも）
    const std::string attrs = LfsAttributeLine(LfsPatternForFile("assets/mat/a b.dxmat")) + "\n"
                            + LfsAttributeLine(LfsPatternForFile("assets/scenes/huge.json")) + "\n";
    const auto pats = ParseLfsPatterns(attrs);
    CHECK_INT(pats.size(), 2);
    if (pats.size() == 2) { CHECK_EQ(pats[0], "/assets/mat/a b.dxmat"); CHECK_EQ(pats[1], "/assets/scenes/huge.json"); }
}

// ---------------------------------------------------------------------------
// ブランチ一覧（ローカル / リモートの区別）
// ---------------------------------------------------------------------------
void Test_ParseBranchRefs()
{
    const std::string out =
        "refs/heads/main\n"
        "refs/heads/feature/a\n"
        "refs/remotes/origin/HEAD\n"
        "refs/remotes/origin/main\n"
        "refs/remotes/origin/feature/a\n"
        "refs/remotes/origin/remote-only\n"
        "refs/remotes/origin/x/y\r\n"
        "refs/remotes/upstream/z\n"      // origin 以外は対象外
        "refs/tags/v1\n"
        "\n";
    const auto refs = ParseBranchRefs(out);
    CHECK_INT(refs.size(), 4);   // main, feature/a, remote-only, x/y
    auto find = [&](const char* n) -> const GitBranchRef* {
        for (const auto& r : refs) if (r.name == n) return &r;
        return nullptr;
    };
    const GitBranchRef* m = find("main");
    CHECK(m && m->local && m->remote);
    const GitBranchRef* ro = find("remote-only");
    CHECK(ro && !ro->local && ro->remote);
    const GitBranchRef* xy = find("x/y");
    CHECK(xy && !xy->local && xy->remote);
    CHECK(find("HEAD") == nullptr);
    CHECK(find("z") == nullptr);
    CHECK_EQ(refs.empty() ? "" : refs[0].name, "main");          // 出現順を保つ
    CHECK(ParseBranchRefs("").empty());

    // マージに渡す名前: ローカルがあればそのまま、リモートにしか無ければ origin/ を付ける
    CHECK_EQ(MergeRefFor(refs, "main"), "main");
    CHECK_EQ(MergeRefFor(refs, "feature/a"), "feature/a");
    CHECK_EQ(MergeRefFor(refs, "remote-only"), "origin/remote-only");
    CHECK_EQ(MergeRefFor(refs, "x/y"), "origin/x/y");
    CHECK_EQ(MergeRefFor(refs, "origin/other"), "origin/other");   // 一覧に無い名前はそのまま
}

// ---------------------------------------------------------------------------
// PATH の分解（カレントフォルダ・相対パスを実行ファイルの探索に使わない）
// ---------------------------------------------------------------------------
void Test_SplitSearchPath()
{
    const auto p = SplitSearchPath("C:\\Windows\\System32;;.;relative\\bin; D:\\Tools ;\"C:\\Program Files\\Git\\cmd\";\\\\server\\share;\\onlyroot;bin;.\\x;./y;C:;C:foo");
    CHECK_INT(p.size(), 4);
    if (p.size() == 4)
    {
        CHECK_EQ(p[0], "C:\\Windows\\System32");
        CHECK_EQ(p[1], "D:\\Tools");
        CHECK_EQ(p[2], "C:\\Program Files\\Git\\cmd");
        CHECK_EQ(p[3], "\\\\server\\share");
    }
    CHECK(SplitSearchPath("").empty());
    CHECK(SplitSearchPath(";;").empty());
}

void Test_ConfigValueIsSet()
{
    CHECK(ConfigValueIsSet("git-lfs smudge -- %f\n"));
    CHECK(!ConfigValueIsSet(""));
    CHECK(!ConfigValueIsSet(" \r\n\t"));
}

// ---------------------------------------------------------------------------
// URL / ブランチ名
// ---------------------------------------------------------------------------
void Test_ToWebUrl()
{
    CHECK_EQ(ToWebUrl("https://github.com/ryuto-alt/dx12.git"), "https://github.com/ryuto-alt/dx12");
    CHECK_EQ(ToWebUrl("https://github.com/ryuto-alt/dx12"), "https://github.com/ryuto-alt/dx12");
    CHECK_EQ(ToWebUrl("http://github.com/owner/repo.git"), "https://github.com/owner/repo");
    CHECK_EQ(ToWebUrl("git@github.com:owner/repo.git"), "https://github.com/owner/repo");
    CHECK_EQ(ToWebUrl("ssh://git@github.com/owner/repo.git"), "https://github.com/owner/repo");
    CHECK_EQ(ToWebUrl("  https://github.com/owner/repo/  \n"), "https://github.com/owner/repo");
    CHECK_EQ(ToWebUrl("https://github.com/owner/repo.git/"), "https://github.com/owner/repo");
    CHECK_EQ(ToWebUrl(""), "");
    CHECK_EQ(ToWebUrl("   "), "");
    CHECK_EQ(ToWebUrl("https://gitlab.com/owner/repo.git"), "");
    CHECK_EQ(ToWebUrl("not a url"), "");
    CHECK_EQ(ToWebUrl("https://github.com/"), "");
    CHECK_EQ(ToWebUrl("git@github.com:"), "");
}

void Test_RepoNameFromUrl()
{
    CHECK_EQ(RepoNameFromUrl("https://github.com/owner/repo.git"), "repo");
    CHECK_EQ(RepoNameFromUrl("https://github.com/owner/repo"), "repo");
    CHECK_EQ(RepoNameFromUrl("https://github.com/owner/repo/"), "repo");
    CHECK_EQ(RepoNameFromUrl("git@github.com:owner/repo.git"), "repo");
    CHECK_EQ(RepoNameFromUrl("git@github.com:repo.git"), "repo");
    CHECK_EQ(RepoNameFromUrl("  https://x/y/z.git \n"), "z");
    CHECK_EQ(RepoNameFromUrl("repo"), "repo");
    CHECK_EQ(RepoNameFromUrl("https://github.com/owner/日本語.git"), "日本語");
    CHECK_EQ(RepoNameFromUrl(""), "");
    CHECK_EQ(RepoNameFromUrl("C:\\local\\repos\\proj.git"), "proj");     // ローカルパス（Windows）
    CHECK_EQ(RepoNameFromUrl("C:\\local\\repos\\proj.git\\"), "proj");
}

void Test_IsValidBranchName()
{
    CHECK(IsValidBranchName("main"));
    CHECK(IsValidBranchName("feature/new-thing"));
    CHECK(IsValidBranchName("release_1.2.3"));
    CHECK(IsValidBranchName("日本語ブランチ"));
    CHECK(IsValidBranchName("a/b/c"));
    CHECK(IsValidBranchName("v1.0"));

    CHECK(!IsValidBranchName(""));
    CHECK(!IsValidBranchName("a b"));
    CHECK(!IsValidBranchName(" a"));
    CHECK(!IsValidBranchName("a\tb"));
    CHECK(!IsValidBranchName("-x"));
    CHECK(!IsValidBranchName("--force"));
    CHECK(!IsValidBranchName(".hidden"));
    CHECK(!IsValidBranchName("/lead"));
    CHECK(!IsValidBranchName("trail/"));
    CHECK(!IsValidBranchName("trail."));
    CHECK(!IsValidBranchName("a..b"));
    CHECK(!IsValidBranchName("x.lock"));
    CHECK(!IsValidBranchName("a@{b"));
    CHECK(!IsValidBranchName("a~b"));
    CHECK(!IsValidBranchName("a^b"));
    CHECK(!IsValidBranchName("a:b"));
    CHECK(!IsValidBranchName("a?b"));
    CHECK(!IsValidBranchName("a*b"));
    CHECK(!IsValidBranchName("a[b"));
    CHECK(!IsValidBranchName("a\\b"));
    CHECK(!IsValidBranchName("a\"b"));
    CHECK(!IsValidBranchName(std::string("a\x7f""b")));
    CHECK(!IsValidBranchName(std::string("a\0b", 3)));
}

void Test_IsSafeGitArgument()
{
    CHECK(IsSafeGitArgument("https://github.com/o/r.git"));
    CHECK(IsSafeGitArgument("git@github.com:o/r.git"));
    CHECK(IsSafeGitArgument("feature/x"));
    CHECK(IsSafeGitArgument("日本語"));
    CHECK(!IsSafeGitArgument(""));
    CHECK(!IsSafeGitArgument("-oProxyCommand=evil"));
    CHECK(!IsSafeGitArgument("--upload-pack=evil"));
    CHECK(!IsSafeGitArgument("a\nb"));
    CHECK(!IsSafeGitArgument(std::string("a\0b", 3)));
}

void Test_ClassifyFileSize()
{
    constexpr std::uint64_t MB = 1024ull * 1024;
    CHECK(ClassifyFileSize(0) == SizeVerdict::Ok);
    CHECK(ClassifyFileSize(50 * MB - 1) == SizeVerdict::Ok);
    CHECK(ClassifyFileSize(50 * MB) == SizeVerdict::Warn);
    CHECK(ClassifyFileSize(100 * MB - 1) == SizeVerdict::Warn);
    CHECK(ClassifyFileSize(100 * MB) == SizeVerdict::Block);
    CHECK(ClassifyFileSize(100 * MB + 1) == SizeVerdict::Block);
    CHECK(ClassifyFileSize(5000 * MB) == SizeVerdict::Block);
}

} // namespace

int main()
{
    Test_Status_Empty();
    Test_Status_BranchHeaders();
    Test_Status_DetachedHead();
    Test_Status_InitialCommitAndNoUpstream();
    Test_Status_UpstreamGone();
    Test_Status_AheadBehindZero();
    Test_Status_AheadBehindGarbage();
    Test_Status_OrdinaryEntries();
    Test_Status_PathsWithSpacesSymbolsJapanese();
    Test_Status_Untracked_And_Ignored();
    Test_Status_Rename();
    Test_Status_RenameWithWorktreeModification();
    Test_Status_RenameTruncated();
    Test_Status_UnmergedAllCombinations();
    Test_Status_UnmergedMixedWithOthers();
    Test_Status_GarbageAndTruncated();
    Test_Status_FullRealisticSample();

    Test_Quote_Basic();
    Test_Quote_Backslashes();
    Test_Quote_Quotes();
    Test_Quote_RoundTrip();
    Test_BuildCommandLine();

    Test_ClassifyPushError();

    Test_MergeGitattributes_Basic();
    Test_MergeGitattributes_NoTrailingNewline();
    Test_MergeGitattributes_Crlf();
    Test_MergeGitattributes_Whitespace();
    Test_MergeGitattributes_DuplicatesInWanted();
    Test_MergeGitattributes_Lfs();
    Test_DefaultLfsPatterns();
    Test_ParseLfsPatterns();
    Test_ParseCheckAttr();
    Test_EscapeGitattributesPattern();
    Test_LfsPatternForFile();
    Test_ParseBranchRefs();
    Test_SplitSearchPath();
    Test_ConfigValueIsSet();

    Test_ToWebUrl();
    Test_RepoNameFromUrl();
    Test_IsValidBranchName();
    Test_IsSafeGitArgument();
    Test_ClassifyFileSize();

    std::printf("GitParse: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
