#pragma once

// 競合の予報（段階 4-D）: fetch 済みの origin/<既定ブランチ> と、手元の変更（未コミット + 未 push）を比べ、
// 相手も同じファイルを変えていたら「競合しそう」と知らせる。サーバーへは何も書かない。
//
// ・判定は、git merge-tree --write-tree が使えて手元に未コミットの変更が無いときはそれを使い、
//   そうでなければ変更ファイルの重なりを見て、重なったファイルを 1 本ずつ 3-way で調べる。
// ・シーン（JSON）は SceneMerge で、本当に同じエンティティの同じ項目が両方で違う値になっているかまで見る。
// ・純関数（OverlapFiles / JudgeScene / ParseMergeTreeConflicts / SummaryText）は tests/conflict_forecast_test.cpp。
// ・Run は git を起動する（ワーカーから呼ぶ。メインスレッド不可）。MCP からも呼べる。

#include "project/SceneMerge.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace dx12e::conflictforecast
{

enum class Level
{
    SameFile,   // 同じファイルを両方で変えているが、自動で合わせられそう
    Conflict,   // 競合しそう
};

struct FileForecast
{
    std::string path;
    Level       level = Level::SameFile;
    std::string detail;     // 画面に出す短い説明（シーンなら「Player の position」など）
};

struct Forecast
{
    bool        available = false;
    std::string reason;          // 使えないときの理由
    std::string remoteRef;       // 例 "origin/main"
    std::string baseCommit;      // 分岐点
    bool        usedMergeTree = false;
    std::int64_t fetchedAt = 0;        // 最後にフェッチした時刻（UNIX 秒。FETCH_HEAD の更新時刻。分からなければ 0）
    std::vector<FileForecast> files;   // 重なったファイルだけ

    int ConflictCount() const;
    int SameFileCount() const;
};

// local と remote の重なり（大文字小文字・区切りの違いは無視）。local 側の表記で、重複なし・並び順は local の順。
std::vector<std::string> OverlapFiles(const std::vector<std::string>& local, const std::vector<std::string>& remote);

struct SceneVerdict
{
    bool                     conflict = false;
    std::vector<std::string> details;   // "Player の transform.position" の形（最大 5 件）
    int                      conflictCount = 0;
};

// 3 つのシーン JSON を SceneMerge で調べる。base が空のオブジェクトなら、両方が追加した扱い。
SceneVerdict JudgeScene(const scenemerge::json& base, const scenemerge::json& ours, const scenemerge::json& theirs);

// `git merge-tree --write-tree --name-only` の出力から、競合したファイル名を取り出す。
// 1 行目は tree の ID、続く行が競合ファイル、空行で終わる（その先は情報メッセージ）。
std::vector<std::string> ParseMergeTreeConflicts(const std::string& output);

// 画面・MCP 用の 1 行の要約。例: 「競合しそうなファイルが 2 件あります」「同じファイルを相手も変更中（自動で合わせられそう）: 1 件」
std::string SummaryText(const Forecast& f);

// 作業ツリーのファイルを「git が保存する形」（.gitattributes の改行変換・LFS の clean フィルタを通した後）の内容にして out へ返す。
// ファイルが無い・読めない・git が失敗したら false。blob をオブジェクトデータベースへ 1 つ書く（hash-object -w）。
bool NormalizedWorkTreeText(const std::string& workDir, const std::string& path, std::string& out, const std::atomic<bool>* cancel = nullptr);

// 最後にフェッチした時刻（UNIX 秒）。FETCH_HEAD の更新時刻、無ければ追跡ブランチの ref の更新時刻。分からなければ 0。
std::int64_t FetchedAt(const std::string& workDir, const std::string& remoteRef);

// 予報を作る。
Forecast Run(const std::string& workDir, const std::atomic<bool>* cancel = nullptr);

} // namespace dx12e::conflictforecast
