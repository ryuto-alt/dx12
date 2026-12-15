#pragma once

// 旧 renderer/foliage/SceneWind.h の 17-34 行を逐語で移したもの(docs/REFACTOR_MAP.md)。元のヘッダはこれを include する。
#include "core/Types.h"

namespace dx12e::foliage
{

struct SceneWind
{
    bool enabled = true;           // false = 風なし（speed 0 と同じ）
    f32  directionDeg = 45.0f;     // 風が吹いていく向き。XZ 平面で 0° = +X、90° = +Z
    f32  speed = 3.0f;             // 基準の風速 m/s（0 で無風）
    f32  gustStrength = 0.5f;      // 突風の強さ 0..1（場所と時間で風速が ±この割合ゆらぐ）
    f32  gustFrequency = 0.35f;    // 突風が流れる速さ（大きいほど短い周期）
    f32  turbulence = 0.25f;       // 乱れ（高周波の揺らぎ）0..1
    f32  phaseOffset = 0.0f;       // 時間のオフセット（秒）。決定論キャプチャで風の位相を選ぶのに使う

    bool operator==(const SceneWind& o) const
    {
        return enabled == o.enabled && directionDeg == o.directionDeg && speed == o.speed
            && gustStrength == o.gustStrength && gustFrequency == o.gustFrequency
            && turbulence == o.turbulence && phaseOffset == o.phaseOffset;
    }
    bool operator!=(const SceneWind& o) const { return !(*this == o); }
};

} // namespace dx12e::foliage
