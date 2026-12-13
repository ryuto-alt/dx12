#pragma once

// git の出力・コマンドラインに関する純関数（プロセスを起動しない・Win32 に依存しない）。
// 単体テストは tests/git_parse_test.cpp。

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dx12e::gitparse
{

// ---- git status --porcelain=v2 --branch -z --untracked-files=all の解析 ----

struct GitBranchInfo
{
    std::string oid;                 // 現在のコミット。"(initial)"（コミット無し）のときは空
    std::string head;                // ブランチ名。detached のときは空
    std::string upstream;            // 追跡先（例 "origin/main"）。無ければ空
    int         ahead  = 0;          // upstream より先行しているコミット数（hasAheadBehind のときだけ有効）
    int         behind = 0;
    bool        initial        = false;  // まだコミットが無い
    bool        detached       = false;
    bool        hasUpstream    = false;  // branch.upstream 行があった
    bool        hasAheadBehind = false;  // branch.ab 行があった（upstream が消えていると無い）
};

enum class StatusKind
{
    Ordinary,    // "1"
    Renamed,     // "2"（リネームまたはコピー）
    Unmerged,    // "u"
    Untracked,   // "?"
    Ignored,     // "!"
};

struct GitStatusEntry
{
    std::string path;                // リポジトリ相対。区切りは '/'
    std::string origPath;            // リネーム・コピー元（それ以外は空）
    char        x = '.';             // index 側（'.' は変化なし）。untracked は '?'
    char        y = '.';             // 作業ツリー側
    StatusKind  kind = StatusKind::Ordinary;
    char        uiStatus = 'M';      // 表示用 1 文字: 'A' 追加/未追跡 'M' 変更 'D' 削除 'R' リネーム 'U' 競合
    bool        staged = false;      // index に乗っている変更か（未追跡・競合は false）
};

struct GitStatusSnapshot
{
    GitBranchInfo              branch;
    std::vector<GitStatusEntry> entries;     // 無視ファイル（!）は含めない
    std::vector<std::string>    conflicts;   // 未マージのパス
};

// z は status の出力そのまま（NUL 区切り）。壊れた・途中で切れた入力は読める所までを返す。
GitStatusSnapshot ParseStatusV2(std::string_view z);

// ---- Windows のコマンドライン ----

// CommandLineToArgvW / MSVC の CRT と同じ規則で 1 引数を引用する。
// 空・空白・タブ・改行・" を含むときだけ "..." で囲み、" の直前の \ の連続は 2 倍にして \" にする。
// 末尾の \ の連続は閉じ " の前で 2 倍にする。
std::string QuoteWindowsArg(std::string_view arg);

// exe と引数の配列から 1 本のコマンドラインを作る（各要素を QuoteWindowsArg して空白で連結）。
std::string BuildCommandLine(std::string_view exe, const std::vector<std::string>& args);

// ---- プッシュの失敗の分類 ----

enum class PushErrorKind
{
    None,
    NonFastForward,   // 先行されている（先にプル）
    LargeFile,        // 100MB を超えるファイル（GitHub が拒否）
    Auth,             // 認証・権限
    NoUpstream,       // 追跡先が未設定
    Network,          // 接続できない
    Other,
};

PushErrorKind ClassifyPushError(std::string_view output);

// ---- .gitattributes / .gitignore のような「1 行 1 項目」のファイルへの追記 ----

// existing に無い行だけを wantedLines から足した文字列を返す。比較は行末の空白と \r を無視した完全一致。
// 既存の改行（\n / \r\n）を踏襲し、末尾に改行が無ければ補ってから足す。足す物が無ければ existing をそのまま返す。
std::string MergeGitattributes(std::string_view existing, const std::vector<std::string>& wantedLines);

// LFS の既定の対象（拡張子ごとの "*.png" 形式）
const std::vector<std::string>& DefaultLfsPatterns();

// "*.png" から ".gitattributes" の 1 行（"*.png filter=lfs diff=lfs merge=lfs -text"）を作る。
// 必ず 1 行・1 パターン。改行や制御文字（\0 など）を含むパターンは空文字を返す（MergeGitattributes は空行を足さない）。
std::string LfsAttributeLine(std::string_view pattern);
// 外から（MCP など）渡された LFS のパターンとして安全か: 空でない・260 文字以下・制御文字と空白と " を含まない・# で始まらない
bool IsSafeLfsPattern(std::string_view pattern);

// .gitattributes の本文から、filter=lfs が付いているパターンを取り出す
std::vector<std::string> ParseLfsPatterns(std::string_view gitattributes);

// git check-attr -z --stdin filter の出力（path NUL attr NUL value NUL ...）から、filter=lfs のパスを集める
std::vector<std::string> ParseCheckAttrLfsPaths(std::string_view z);

// .gitattributes のパターン 1 個を書ける形にする。* ? [ \ は \ で打ち消し、空白・タブ・" を含むときは
// 全体を C 形式の "..." で囲む（先頭の # と ! も打ち消す）。パスそのものを LFS に載せるときに使う。
std::string EscapeGitattributesPattern(std::string_view literalPath);

// 文字として読めるファイル（.json / .prefab / .lua / .dxmat / .md など）の拡張子か。
// 大きいテキストを拡張子ごと LFS に載せると、同じ拡張子の小さい設定ファイルまで巻き込まれる。
bool IsTextLikePath(std::string_view path);

// 「LFS で管理」で .gitattributes に書くパターン。文字のファイル・拡張子の無いファイルはそのパスだけ（"/path"）、
// それ以外（.png / .fbx など）は拡張子ごと（"*.ext"）。
std::string LfsPatternForFile(std::string_view relPath);

// ---- ブランチの一覧（git for-each-ref --format=%(refname) refs/heads refs/remotes/origin）----

struct GitBranchRef
{
    std::string name;            // "feature/a"（origin/ は付けない）
    bool        local  = false;  // refs/heads にある
    bool        remote = false;  // refs/remotes/origin にある
};

// 1 行 1 ref（完全名）。origin/HEAD は捨て、同じ名前はローカルとリモートを 1 件にまとめる。出現順を保つ。
std::vector<GitBranchRef> ParseBranchRefs(std::string_view forEachRefOutput);

// マージ・件数の計算に渡す名前。ローカルがあれば name、リモートにしか無ければ "origin/name"。どちらも無ければ name のまま。
std::string MergeRefFor(const std::vector<GitBranchRef>& refs, std::string_view name);

// ---- 実行ファイルの探索 ----

// PATH のような ';' 区切りの一覧から、使ってよいフォルダだけを取り出す。
// 空・"."・相対パスのエントリは捨てる（カレントフォルダの git.exe を実行しないため）。
std::vector<std::string> SplitSearchPath(std::string_view pathList);

// ---- git の出力の判定 ----

// git config --get の出力（1 行）が「設定されている」か。空白だけなら false。
bool ConfigValueIsSet(std::string_view output);

// ---- URL・ブランチ名 ----

std::string RepoNameFromUrl(const std::string& url);
std::string ToWebUrl(const std::string& remoteUrl);
bool        IsValidBranchName(const std::string& name);

// クローン・リモート設定に渡してよい URL / ref か（空・先頭が '-'・制御文字を含むものは不可）
bool IsSafeGitArgument(std::string_view value);

// ---- 大きいファイルの判定 ----

constexpr std::uint64_t kLargeFileBlockBytes = 100ull * 1024 * 1024;   // GitHub が拒否する上限
constexpr std::uint64_t kLargeFileWarnBytes  = 50ull * 1024 * 1024;    // 警告だけ出す

enum class SizeVerdict { Ok, Warn, Block };
SizeVerdict ClassifyFileSize(std::uint64_t bytes);

} // namespace dx12e::gitparse
