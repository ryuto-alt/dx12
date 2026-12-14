#pragma once
// デバッガが付いているときだけ OutputDebugString へ出す（設計書 §4.5）。
// OutputDebugStringA は、デバッガが無くても毎回カーネルへ入り（DBWIN の共有メモリと名前付きイベントを触る）、
// 1 回数十 µs かかることがある。読み込みや毎フレームの経路で呼ぶ診断出力はこれを通す。
#include <Windows.h>

namespace dx12e
{
inline void DebugOutA(const char* text)
{
    if (IsDebuggerPresent()) OutputDebugStringA(text);
}
} // namespace dx12e
