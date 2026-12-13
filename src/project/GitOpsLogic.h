#pragma once

// Git 機能強化 段階 2（画面側）の純関数（プロセスを起動しない・Win32 に依存しない）。単体テストは tests/git_ops_logic_test.cpp。
//   ・変更の破棄の退避先の名前と、古い退避の整理
//   ・一時退避（スタッシュ）の識別: メッセージの組み立て・一覧の解析・sha から位置の特定
//   ・シーンのマージドライバ: git config に書く文字列と、.gitattributes の行の追加・更新・削除
//   ・git の差分一覧（name-status -z）の解析
//   ・差分窓が使う種別の分類、状態の印（M / A / ? など）の集計、ステータスバーの文言

#include "project/GitParse.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dx12e::gitops
{

// ---- 変更の破棄の退避（<project>/.dx12/discarded/<日時>/<相対パス>）----

constexpr size_t kDiscardKeepSets = 20;   // 退避を残す回数

// "20261213_153045"
std::string DiscardStamp(int year, int month, int day, int hour, int minute, int second);
// ".dx12/discarded/<stamp>/<相対パス>"（プロジェクトからの相対。区切りは '/'）。relPath が安全でなければ空。
std::string DiscardBackupRel(const std::string& stamp, const std::string& relPath);
// <日時> の形のフォルダ名か（"20261213_153045" と、同じ秒の 2 回目の "20261213_153045_2"）
bool IsDiscardStampName(std::string_view name);
// 既存の退避フォルダ名の一覧から、keep 個を超えて古いものを返す（古い順）。<日時> の形でない名前は無視する。
std::vector<std::string> DiscardSetsToPrune(std::vector<std::string> names, size_t keep = kDiscardKeepSets);

// 容量の上限: 1 回の破棄が 1GB を超えるなら確認 / 退避の合計が 5GB を超えたら古い回から消す / コピー後も空きを 512MB 残す
constexpr std::uint64_t kDiscardConfirmBytes = 1ull << 30;
constexpr std::uint64_t kDiscardTotalCapBytes = 5ull << 30;
constexpr std::uint64_t kDiscardFreeMarginBytes = 512ull << 20;
enum class DiscardSizeVerdict { Ok, NeedConfirm };
DiscardSizeVerdict JudgeDiscardSize(std::uint64_t bytes);
// コピーに needBytes が要るとき、空き freeBytes で足りるか（余白 kDiscardFreeMarginBytes を残せること）
bool HasFreeSpaceFor(std::uint64_t needBytes, std::uint64_t freeBytes);
struct DiscardSetSize
{
    std::string   name;    // <日時> の名前
    std::uint64_t bytes = 0;
};
// 合計が capBytes を超えるぶんを、古い回から消す対象として返す。いちばん新しい回は消さない。<日時> の形でない名前は無視する。
std::vector<std::string> DiscardSetsToPruneBySize(std::vector<DiscardSetSize> sets, std::uint64_t capBytes = kDiscardTotalCapBytes);

// ---- リポジトリのルートとプロジェクトのフォルダが違うとき ----
// prefix は `git rev-parse --show-prefix`（プロジェクトのフォルダのリポジトリ内の位置。ルートと同じなら空。末尾は '/'）。
// git が返す（porcelain などの）パスはリポジトリのルートからの相対。プロジェクトからの相対へ直す。外にあれば空。
std::string RepoRelToProjectRel(const std::string& prefix, const std::string& repoRel);
std::string ProjectRelToRepoRel(const std::string& prefix, const std::string& projectRel);
// 作業ツリーの外へ出ない・絶対パスでない・".." を含まない・空でない相対パスか
bool IsSafeRelPath(std::string_view relPath);
// 「1 つのファイル」を指す安全な相対パスか。IsSafeRelPath に加えて、"." / "./" / 末尾が '/' のもの（フォルダ）、
// ワイルドカード（* ? [）、制御文字を拒む。ファイル単位の復元など、広い範囲へ及ぶと困る操作用。
bool IsSafeFilePath(std::string_view relPath);

// ---- 一時退避（スタッシュ）----

struct StashEntry
{
    std::string sha;           // 退避のコミット（これで識別する。stash@{n} は他のセッションが push すると動く）
    std::string ref;           // "stash@{0}"
    std::string message;       // %gs そのまま（"On main: uno: main 2026-12-13 15:30:45"）
    std::string userMessage;   // "On <branch>: " / "WIP on <branch>: " を除いた部分
    long long   time = 0;      // 作成時刻（Unix 秒）
    bool        uno = false;   // userMessage が "uno: " で始まる＝このエンジンが作った
};

// "uno: <ブランチ> <日付> <時刻>"。ブランチが空（detached）のときは "(detached)"。
// worktree が空でなければ末尾に " [wt:<名前>]" を付ける（別のワークツリーの退避だと分かるように）。
std::string StashMessage(const std::string& branch, const std::string& stamp, const std::string& worktree = {});
// userMessage（"uno: <ブランチ> <日時> [wt:x]"）から作ったブランチ名。uno の退避でなければ・detached なら空。
std::string StashBranchOf(std::string_view userMessage);
std::string StashWorktreeOf(std::string_view userMessage);
// stash の %gs（"On main: foo" / "WIP on main: abc1234 subject"）から利用者のメッセージ部分を取り出す。
std::string StashUserMessage(std::string_view gs);
// `git stash list -z --format=%H%x00%gd%x00%gs%x00%ct` の出力を解析する（4 トークンで 1 件）。端数は捨てる。
std::vector<StashEntry> ParseStashList(std::string_view z);
// sha（完全一致。先頭の一致でもよいが 7 桁以上）で探す。見つからなければ -1。戻り値は一覧の位置（stash@{n} の n と同じ並び）。
int FindStashIndex(const std::vector<StashEntry>& list, std::string_view sha);
// userMessage が完全一致する最新（一覧の先頭側）の退避。無ければ -1。push 直後に自分の退避の sha を知るのに使う。
int FindStashByMessage(const std::vector<StashEntry>& list, std::string_view userMessage);

// ---- シーンのマージドライバ ----

constexpr const char* kSceneMergeDriverName = "unoscene";

// merge.unoscene.driver に書く文字列: "<exe>" --git-merge-scene %O %A %B %P
// exe の区切りは '/' にそろえる（git はこれを sh で解釈するので '\' は使えない）。空・" や $ や ` を含むときは空文字列を返す。
std::string BuildMergeDriverCommand(const std::string& exePath);
// config の現在値が目的の値と違うか（前後の空白は無視）
bool MergeDriverNeedsUpdate(std::string_view current, std::string_view wanted);
// 現在値（"<exe>" --git-merge-scene ...）から exe のパスを取り出す。形が違えば空。
std::string MergeDriverExePath(std::string_view command);
// 属性ファイルに置く行。prefix は rev-parse --show-prefix（プロジェクトがリポジトリのサブフォルダのとき、パターンの前に付ける）。
std::vector<std::string> SceneMergeAttributeLines(const std::string& prefix = {});
// existing に足りない行を足す。同じパターンの行に merge= が無ければ merge=unoscene を足す。
// すでに別の merge=（merge=lfs など）がある行は変えない（foreign に "<パターン> <属性>" を入れる）。
// 改行は行ごとに元のまま保ち、足す行は最後の改行に合わせる。同じパターンが複数あるときは最後の行（git で勝つ行）を見る。
// skipMask の n ビット目が立っていると、SceneMergeAttributeLines の n 番目の行は扱わない（別の設定が効いているパターンを避ける）。
std::string ApplySceneMergeAttributes(std::string_view existing, const std::string& prefix = {}, std::vector<std::string>* foreign = nullptr,
                                      unsigned skipMask = 0);
// merge=unoscene の行を取り除く（無効化の用）。ほかの属性も持つ行は merge=unoscene の部分だけ外す。
std::string RemoveSceneMergeAttributes(std::string_view existing);
// 目的の行がすべてそろっているか（同じパターンは最後の行が勝つ。実際の判定は git check-attr を使うこと。これはテキストだけの近似）
bool HasSceneMergeAttributes(std::string_view existing, const std::string& prefix = {});

// ---- git の差分一覧 ----

struct NameStatus
{
    char        status = 'M';   // A M D R C T U
    std::string path;           // 新しい側のパス
    std::string oldPath;        // R / C のとき
    int         score = 0;      // R / C の類似度
};
// `git diff --name-status -z`（-M 付き）/ `git diff-tree --name-status -z` の出力を解析する。
std::vector<NameStatus> ParseNameStatusZ(std::string_view z);

// ---- 差分窓の種別 ----

enum class DiffKind { Text, Image, Scene, Other };
// 拡張子とパスで分類する（シーン = assets/scenes/ の下の .json・.parts の中のセル・.prefab）。
DiffKind ClassifyDiffPath(std::string_view relPath);
bool IsImagePath(std::string_view relPath);

// ---- 状態の印 ----

// 'M' 変更 / 'A' 追加（ステージ済みの新規）/ '?' 未追跡 / 'D' 削除 / 'R' リネーム / 'U' 競合
char MarkFor(const gitparse::GitStatusEntry& e);
// 優先度（大きいほど目立たせる）。フォルダの印は子の最大。
int MarkRank(char mark);

struct MarkMap
{
    std::unordered_map<std::string, char> files;   // リポジトリ相対パス（'/'）→ 印
    std::unordered_map<std::string, char> dirs;    // フォルダ（末尾の '/' なし）→ 子の最大の印
};
MarkMap BuildMarks(const std::vector<gitparse::GitStatusEntry>& entries);

// ---- ステータスバー ----

struct BranchBadge
{
    std::string name;      // ブランチ名。detached は "(HEAD " + 短い oid + ")"、コミット前は "(未コミット)"
    int         changes = 0;
    int         ahead = 0;     // 0 以下は出さない
    int         behind = 0;
};
BranchBadge MakeBranchBadge(const gitparse::GitStatusSnapshot& s);
// "main  ●3  ↑1 ↓2"（0 の項目は出さない）
std::string BadgeText(const BranchBadge& b);

} // namespace dx12e::gitops
