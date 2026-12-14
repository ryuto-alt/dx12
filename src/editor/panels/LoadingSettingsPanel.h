#pragma once
// ===========================================================================
// プロジェクト設定の「ロード画面」欄（設計書 §5.2）。assets/loading.json（正本）を編集する小さな UI。
//   ・ImGui だけに依存する（EditorContext には触らない）。呼び出し側（プロジェクト設定窓）が `Draw` を 1 行で呼ぶ。
//   ・読み書きは panel が持つ: Load() が assets/loading.json を読み、Draw() が編集し、変更があれば Save() で原子的に書く。
//   ・プレビューは MCP の loading_screen_preview と同じ RenderPreviewFrames を使える（Draw はボタンを出すだけ。画像の表示は呼び出し側）。
// ===========================================================================
#include <string>

#include "core/loading/LoadingConfig.h"

namespace dx12e::editor
{

class LoadingSettingsPanel
{
public:
    // assets/loading.json を読む（無ければ既定）。assetsDir = プロジェクトの assets の絶対パス
    void Load(const std::string& assetsDir);
    // ImGui の 1 ブロックを描く（CollapsingHeader「ロード画面」）。変更があれば自動で検証して保存する。戻り値 = このフレームに保存した
    bool Draw();
    // 検証して assets/loading.json へ書く（原子的）。失敗は LastMessage に出る
    bool Save();
    const loading::LoadingConfig& Config() const { return m_cfg; }
    const std::string& LastMessage() const { return m_msg; }
    bool PreviewRequested() { const bool r = m_previewRequested; m_previewRequested = false; return r; }

private:
    std::string m_assetsDir;
    loading::LoadingConfig m_cfg;
    std::string m_msg;
    bool m_loaded = false;
    bool m_previewRequested = false;
};

} // namespace dx12e::editor
