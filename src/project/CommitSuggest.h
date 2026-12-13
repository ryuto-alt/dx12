#pragma once

// コミットメッセージの提案（段階 4-C）。有料の API は使わず、変更ファイルの種類と SceneDiff の要約から規則で文を作る。
// 例: 「シーン main: Player を追加、Light の強さを変更」
//
// ・Compose / ClassifyPath / SummarizeScene は純関数（プロセスも GPU も使わない）。単体テストは tests/commit_suggest_test.cpp。
// ・Suggest は git を起動する（ワーカーから呼ぶ。メインスレッド不可）。MCP からも呼べる。

#include "project/SceneDiff.h"

#include <atomic>
#include <string>
#include <vector>

namespace dx12e::commitsuggest
{

enum class FileKind { Scene, Script, Asset, Settings, Other };

// パスから種類を決める。.json で "scenes" フォルダの中（または .parts の中）→ Scene、.lua → Script、
// 画像・モデル・音・プレハブ・マテリアルなど → Asset、プロジェクト設定・.gitattributes など → Settings。
FileKind ClassifyPath(const std::string& path);

// シーンのファイルのパスから、提案に出すシーン名（拡張子なし。分割保存のセルファイルは親の名前）
std::string SceneNameOf(const std::string& path);

struct FileChangeIn
{
    std::string path;     // リポジトリ相対
    char        status = 'M';   // 'A' 追加/未追跡 'M' 変更 'D' 削除 'R' 名前の変更
};

struct EntityEdit
{
    std::string              name;
    std::vector<std::string> fields;       // 表示用の項目名（重複なし）
    bool                     structural = false;   // コンポーネントの増減・親の変更など、項目名で言い切れない変更
};

struct SceneSummary
{
    std::string              sceneName;
    std::vector<std::string> added;
    std::vector<std::string> removed;
    std::vector<EntityEdit>  modified;
    bool                     settingsChanged = false;
    bool                     orderOnly = false;     // 並び順だけが変わった
};

// SceneDiff の結果を要約にする
SceneSummary SummarizeScene(const std::string& sceneName, const scenediff::DiffResult& diff);

// 項目名の日本語（intensity → 強さ など）。知らない名前はそのまま返す。
std::string FieldLabel(const std::string& component, const std::string& field);

struct Input
{
    std::vector<FileChangeIn> files;
    std::vector<SceneSummary> scenes;   // 中身まで読めたシーン（無いシーンはファイル名だけで文にする）
};

// 提案の文を作る。変更が無ければ空。
std::string Compose(const Input& in);

// 作業ツリーの変更を調べて提案を作る（git を起動する）。変更が無い・取得できないときは空。
std::string Suggest(const std::string& workDir, const std::atomic<bool>* cancel = nullptr);

} // namespace dx12e::commitsuggest
