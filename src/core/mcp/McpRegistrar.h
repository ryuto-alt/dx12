#pragma once
// ===========================================================================
// McpRegistrar（R4 段 7）: MCP method グループの登録関数の置き場（Application の friend）。
//   宣言は core/mcp/McpRegisterList.inc の MCP_REGISTER(Name) から展開する。定義は各 core/mcp/ApplicationMcpName.cpp。
//   include するのは MCP の TU だけ（Application.h からは include しない。friend 宣言だけが Application.h にある）。
//   ハンドラは `[&app, ctx]` で値キャプチャし、Application の private は `app.m_foo` / `app.Foo()` で読む。
// ===========================================================================
#include "core/mcp/McpContext.h"

namespace dx12e
{
struct McpRegistrar
{
#define MCP_REGISTER(Name) static void Register##Name(Application& app, McpContext& ctx);
#define MCP_REGISTER_MEMBER(Name)
#include "core/mcp/McpRegisterList.inc"
#undef MCP_REGISTER
#undef MCP_REGISTER_MEMBER

    // McpContext のアクセサ本体（McpContext.cpp が使う。Application の private を読む）
    static Scene*                  SceneOf(Application& a);
    static EditorContext*          EditorCtxOf(Application& a);
    static Camera*                 CameraOf(Application& a);
    static Application::EngineMode EngineModeOf(const Application& a);
    static int                     SceneGenerationOf(const Application& a);
    static McpBridge*              BridgeOf(Application& a);
};
}

// 登録関数の中のハンドラ（旧 DX12E_MCP_HANDLER。`[this]` の代わりに app は参照、ctx は値でキャプチャする）。
// 使うには登録関数の引数名が `app` / `ctx` であること。
#define MCP_REG_HANDLER                                                      \
    [&app, ctx]([[maybe_unused]] const nlohmann::json& params,               \
           [[maybe_unused]] nlohmann::json&       resp,                      \
           [[maybe_unused]] const std::string&    method,                    \
           [[maybe_unused]] McpDeferred&          deferred,                  \
           [[maybe_unused]] bool&                 isDeferred,                \
           [[maybe_unused]] bool                  busyPlaying) -> void
