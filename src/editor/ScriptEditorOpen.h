#pragma once
// エラーの file:line を外部エディタで開く（docs/LUA_POWERUP_PLAN.md E-10 / D-9）。
// コマンドの組み立ては ScriptEditorLaunch.h（純関数）。ここは設定（prefs）・エディタの探索・実際の起動。
//
// 設定（prefs。エンジン設定窓 > スクリプトエディタ）: script.editor / script.editorCmd。意味は ScriptEditorLaunch.h を参照。
// 安全: 開けるのはプロジェクト内（assets フォルダ / プロジェクトのルート）の既存ファイルだけ。起動は仮想入力モード・UI テスト中は
// 実行せず（ShellExecuteGuarded と同じ判定）、組み立てたコマンドだけをログに出す。

#include <string>

#include "editor/ScriptEditorLaunch.h"

namespace dx12e::scripteditor
{

struct OpenResult
{
    bool        launched = false;   // 実際に起動した
    bool        built    = false;   // コマンドを組み立てられた（仮想入力モードで止めた場合も true）
    std::string command;            // 組み立てたコマンド（ログ・確認用）
    std::string path;               // 開いた（開こうとした）ファイルの絶対パス
    std::string reason;             // 失敗・不起動の理由（人が読む）
};

// file = エラー文から取った位置（"components/Door.lua" など。assets 相対 / プロジェクト相対 / プロジェクト内の絶対パス）。
// line = 1 始まり。assetsDir / projectRoot は末尾の区切りの有無を問わない。
OpenResult OpenAt(const std::string& file, int line, const std::string& assetsDir, const std::string& projectRoot);

// 設定とエディタの探索結果から、起動せずにコマンドだけ組み立てる（テスト・確認用）。
Launch BuildFromPrefs(const std::string& absFile, int line);

// PATH と既定のインストール先から VS Code / Rider / Notepad++ を探す（結果は呼び出しごとに探し直さずキャッシュ）。
const Found& DetectEditors();

// 設定の読み書き（エンジン設定窓が使う）
Kind        GetKind();
void        SetKind(Kind k);
std::string GetCustomCommand();
void        SetCustomCommand(const std::string& cmd);

} // namespace dx12e::scripteditor
