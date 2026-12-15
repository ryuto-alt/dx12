#pragma once

#include "renderer/PostProcessSettings.h"

#include <algorithm>
#include <cmath>

namespace dx12e
{
// 「編集用の照らし込み」(EditorContext::viewportFill) が ON のとき、エディタのシーンビューの
// 描画用コピーにだけ掛ける変換（暗くする / 汚す方向のポストを外し、露出を上げる）。
// ★シーンの設定そのものには書かない。呼び出し側は描画用コピーを渡すこと。
// ★Play 中・配布ランタイム・ゲームビューでは呼ばない（呼ぶ側の条件で守る）。
// fill <= 0 なら何もしない（絵は 1 ビットも変わらない）。
inline void ApplyEditorFillToPost(PostProcessSettings& s, float fill)
{
    if (!(fill > 0.0f)) return;

    // 周辺減光・グレイン・色収差・走査線は暗くする / 汚すだけなので外す。
    s.vignetteOn  = false;
    s.grainOn     = false;
    s.chromaticOn = false;
    s.scanlineOn  = false;

    // 彩度・コントラストは「下げる」方向だけ止める（上げる方向はシーンの意図のまま）。
    if (s.saturationOn) s.saturation = (std::max)(s.saturation, 1.0f);
    if (s.contrastOn)   s.contrast   = (std::min)(s.contrast, 1.0f);
    if (s.brightnessOn) s.brightness = (std::max)(s.brightness, 0.0f);

    // 露出: (1 + fill) 倍。モード別に実際に効くフィールドを選ぶ。
    const float gain = 1.0f + fill;
    if (s.exposureMode == 1 || s.exposureMode == 2 || s.exposureMode == 3)
    {
        // 手動 EV100 / 自動(物理): 露出補正[EV] に足す（手動・自動の両方に効く）
        s.evComp += std::log2(gain);
    }
    else
    {
        // 従来モード: exposure の乗算（自動露出 ON でも適応後の値に掛かる）
        s.exposure   = (s.exposureOn ? s.exposure : 1.0f) * gain;
        s.exposureOn = true;
    }
}
}
