#pragma once

// 旧 ecs/Components.h の 1246-1266 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// 3D 空間オーディオ音源。Transform のワールド位置がエミッタになる。
struct AudioSource
{
    std::string clipPath;             // assets 相対（例 "audio/sfx/foot.wav"）
    f32  volume      = 1.0f;
    bool loop        = false;
    bool spatial     = true;          // false なら 2D SE
    bool playOnStart = true;          // Play 開始時に自動再生
    f32  minDistance = 1.0f;
    f32  maxDistance = 30.0f;
    // 送り先のバス名（空 = "sfx"）。既定は master/music/sfx/ambience/voice/ui。
    // 環境音は "ambience" にしておくと、スナップショットやオプションの音量で別に絞れる。
    std::string bus;
    // 優先度 0..255（大きいほど大事）。ボイス上限に達したら低い方から奪われる／仮想化される。
    // 既定 128。プレイヤーの足音・敵の接近音など「絶対に消えてほしくない音」は上げる。
    i32  priority = 128;

    // ランタイム専有（非シリアライズ）
    i32  runtimeSlot     = -1;
    bool startedThisPlay = false;
};

} // namespace dx12e
