#pragma once
// Lua のスクリプト別・コールバック別の処理時間の表（コンソールの「Lua 時間」タブ。E-08 A）。
// 中身は scripting/ScriptProfile.h の Top()。MCP の dx12_perf_stats の luaTop と同じ数字。

namespace dx12e
{

// 現在の ImGui ウィンドウの中に、height（物理 px。0 以下なら残り全部）の高さで表を描く。
void RenderLuaProfileTable(float height);

} // namespace dx12e
