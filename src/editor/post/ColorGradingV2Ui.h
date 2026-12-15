#pragma once
// ===========================================================================
// ColorGradingV2Ui（W3-B0 / B4）: ポストの窓の「グレーディング V2」の節（Global / Shadows / Midtones / Highlights と色温度）。
//   B0 では空の実装（何も描かない）。中身は B4。ApplicationPostWindows.cpp の露出モードの下から呼ぶ（RB-6）。
// ===========================================================================
#include "renderer/PostProcessSettings.h"

namespace dx12e::ui
{
void DrawColorGradingV2(PostProcessSettings& pp);
} // namespace dx12e::ui
