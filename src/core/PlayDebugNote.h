#pragma once
// D5（Play 中の道具）が「プレイ記録」へ出来事を残す唯一の口。
// D1 の playlog::Recorder().Note(kind, msg, data) へつなぐ（定義は ApplicationPlaylog.cpp。記録中でなければ何もしない）。
// kind は "timescale" / "step" など。
#include <string>

namespace dx12e
{
void NotePlayDebug(const char* kind, const std::string& msg);
} // namespace dx12e
