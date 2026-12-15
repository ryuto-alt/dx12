#pragma once
// MCP ハンドラの型（Application::McpDefine と McpMethodEntry が共有する。R4 段 2 で Application.h から切り出した）。
#include "core/mcp/McpDeferred.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <string>

namespace dx12e
{
// ハンドラの引数名は旧 else-if チェーンのローカル変数と同じ
// （params / resp / method / deferred / isDeferred / busyPlaying）。MCP_REG_HANDLER（McpRegistrar.h）が定型を包む。
using McpHandler = std::function<void(const nlohmann::json& params,
                                      nlohmann::json&       resp,
                                      const std::string&    method,
                                      McpDeferred&          deferred,
                                      bool&                 isDeferred,
                                      bool                  busyPlaying)>;
}
