// McpContext の本体（R4 段 7）。Application の private を McpRegistrar（friend）経由で読む。
#include "core/mcp/McpRegistrar.h"
#include "core/ApplicationInternal.h"
#include "core/sub/McpIoState.h"

namespace dx12e
{
Scene*                  McpRegistrar::SceneOf(Application& a)               { return a.m_scene.get(); }
EditorContext*          McpRegistrar::EditorCtxOf(Application& a)           { return a.m_editorCtx.get(); }
Camera*                 McpRegistrar::CameraOf(Application& a)              { return a.m_camera.get(); }
Application::EngineMode McpRegistrar::EngineModeOf(const Application& a)    { return a.m_engineMode; }
int                     McpRegistrar::SceneGenerationOf(const Application& a) { return a.m_sceneGeneration; }
McpBridge*              McpRegistrar::BridgeOf(Application& a)              { return a.Sub<McpIoState>().bridge.get(); }

Scene*                  McpContext::scene() const           { return McpRegistrar::SceneOf(*m_app); }
EditorContext*          McpContext::editorCtx() const       { return McpRegistrar::EditorCtxOf(*m_app); }
Camera*                 McpContext::camera() const          { return McpRegistrar::CameraOf(*m_app); }
Application::EngineMode McpContext::engineMode() const      { return McpRegistrar::EngineModeOf(*m_app); }
int                     McpContext::sceneGeneration() const { return McpRegistrar::SceneGenerationOf(*m_app); }
McpBridge*              McpContext::mcpBridge() const       { return McpRegistrar::BridgeOf(*m_app); }
}
