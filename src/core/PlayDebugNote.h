#pragma once
// D5（Play 中の道具）が「プレイ記録」へ出来事を残す唯一の口。
// D1（feature/dbg-recorder）の PlayRecorder::Note(kind, msg, data) が統合されたら、ここ 1 か所をつなぐ。
// それまでは何もしない（D5 単体で動く）。kind は "timescale" / "step" / "pause" など。
#include <string>

namespace dx12e
{
inline void NotePlayDebug(const char* /*kind*/, const std::string& /*msg*/)
{
    // TODO(統合): app.m_playRecorder->Note(kind, msg, {});
}
} // namespace dx12e
