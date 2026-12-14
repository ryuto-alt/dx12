#pragma once
// ===========================================================================
// シーンの風（SceneWind）。植生 F1 が読む「シーン全体の風」の設定。シーン JSON の "wind" に保存する（既定と同じなら書かない）。
// ---------------------------------------------------------------------------
// 風は FoliageLayer の頂点アニメ（幹の曲げ / 葉のはばたき）だけに効く。FoliageLayer を使わないシーンでは何も読まれない＝完全に無影響。
// 時間は「ゲームクロックの総時間 + phaseOffset」。決定論キャプチャ（screenshot_final）では総時間が固定値になるので、
// 風を動かした絵を撮りたいときは phaseOffset を変えて撮る（同じ設定なら起動ごとにビット一致する）。
// ===========================================================================
#include <cmath>

#include "core/Types.h"
#include "renderer/foliage/FoliageMath.h"
#include "renderer/foliage/SceneWindSettings.h"

namespace dx12e::foliage
{

// SceneWind → GPU へ渡すフレーム共通の風（FoliageMath.h の WindFrame）。time / prevTime は総時間（phaseOffset は中で足す）。
inline WindFrame MakeWindFrame(const SceneWind& w, f32 time, f32 prevTime)
{
    WindFrame f;
    const f32 rad = w.directionDeg * (kPi / 180.0f);
    f.dirX = std::cos(rad);
    f.dirZ = std::sin(rad);
    f.speed = w.enabled ? std::max(w.speed, 0.0f) : 0.0f;
    f.gustStrength = std::clamp(w.gustStrength, 0.0f, 1.0f);
    f.gustFreq = w.gustFrequency;
    f.turbulence = std::clamp(w.turbulence, 0.0f, 1.0f);
    f.time = time + w.phaseOffset;
    f.prevTime = prevTime + w.phaseOffset;
    return f;
}

} // namespace dx12e::foliage
