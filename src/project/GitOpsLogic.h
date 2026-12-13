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
// 作業ツリーの外へ出ない・絶対パスでない・".." を含まない・空でない相対パスか
bool IsSafeRelPath(std::string_view relPath);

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
std::string StashMessage(const std::string& branch, const std::string& stamp);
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
// .gitattributes に置く行（設計書 2-E の対象）
const std::vector<std::string>& SceneMergeAttributeLines();
// existing に足りない行を足し、同じパターンで merge= が違う行は merge=unoscene に直す。既存のほかの行は一字も変えない。
std::string ApplySceneMergeAttributes(std::string_view existing);
// merge=unoscene の行を取り除く（無効化の用）。ほかの属性も持つ行は merge=unoscene の部分だけ外す。
std::string RemoveSceneMergeAttributes(std::string_view existing);
// 目的の行がすべてそろっているか
bool HasSceneMergeAttributes(std::string_view existing);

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
