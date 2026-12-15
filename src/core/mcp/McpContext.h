#pragma once
// ===========================================================================
// McpContext（R4 段 7）: MCP の登録関数（McpRegistrar::RegisterXxx）が共通で使う面への入口。
//   ★値を持たない。Application への参照 1 つだけ。アクセサは「呼ばれた時点の値」を返す
//     （m_scene / m_camera / m_editorCtx はシーンを開き直すと unique_ptr ごと差し替わる。
//      m_engineMode / m_sceneGeneration は刻々と変わる。スナップショットを持つと壊れる）。
//   ★寿命: 軽い値型（コピー可・ポインタ 1 本）。ハンドラのラムダは `[&app, ctx]` のように値でキャプチャしてよい
//     （Application はハンドラ表 Sub<McpJobState>().methods より長く生きる）。参照キャプチャ `[&ctx]` はしない
//     （登録関数のスタック上の ctx は登録後に消える）。
//   ★メインスレッド専用（ハンドラと同じ）。本体は core/mcp/McpContext.cpp（McpRegistrar 経由で Application の private を読む）。
// ===========================================================================
#include "core/Application.h"

namespace dx12e
{
class McpContext
{
public:
    explicit McpContext(Application& app) noexcept : m_app(&app) {}

    Application&            app() const noexcept { return *m_app; }
    Scene*                  scene() const;            // シーンが無ければ nullptr
    EditorContext*          editorCtx() const;        // ゲーム（エディタ無し）では nullptr
    Camera*                 camera() const;
    Application::EngineMode engineMode() const;
    int                     sceneGeneration() const;  // open_scene / new_scene のたびに +1
    McpBridge*              mcpBridge() const;        // ゲームでは nullptr

private:
    Application* m_app;
};
}
