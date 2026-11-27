#pragma once

// 画面に出すエンジンの版の文字列。--ui-deterministic（UI ゴールデン）では固定の見本にして、
// リリースで版を上げても UI ゴールデンが無効にならないようにする。実際の版は kEngineVersion（core/Version.h）。

#include "core/Version.h"
#include "gui/UiClock.h"

namespace dx12e::ui
{
/// 画面表示用の版（"3.0.0" 形式。v は付けない）。決定論モードでは "0.0.0-golden"。
inline const char* DisplayEngineVersion()
{
    return clock::Deterministic() ? "0.0.0-golden" : kEngineVersion;
}
/// 状態バーの図番用の版。決定論モードでは "0.0.0"（図番は "UN-0.0.0"）。
inline const char* DisplayDrawingVersion()
{
    return clock::Deterministic() ? "0.0.0" : kEngineVersion;
}
} // namespace dx12e::ui
