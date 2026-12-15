#pragma once

// 旧 ecs/Components.h の 1268-1284 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// リバーブ域（部屋・廊下・洞窟・屋外…の響き）。リスナーが中に入ると、そのプリセットの響きへ
// 補間で切り替わる（境界の外側 fadeDistance の幅で 1 → 0。時間方向にも 0.35 秒でならす）。
// 形は Transform のローカル空間（回転・スケール込み）の箱か球。重なったら priority の高い方が
// 内側として勝つ（洞窟 0 の中の小部屋 1 など）。ゾーンの外は Lua の audio:setReverb の既定。
// preset: none / generic / closet / room / smallroom / largeroom / bathroom / stoneroom /
//         hallway / stonecorridor / hall / cave / sewer / hangar / forest / city / outdoor / underwater
struct AudioReverbZone
{
    std::string preset       = "room";
    i32         shape        = 0;                     // 0 = 箱（halfExtents）/ 1 = 球（radius）
    DirectX::XMFLOAT3 halfExtents{4.0f, 2.5f, 4.0f};  // ローカル単位（スケール込み）
    f32         radius       = 5.0f;
    f32         fadeDistance = 2.0f;                  // 境界の外側この幅で響きが 0 へ
    f32         wet          = 0.5f;                  // 響きの量 0..1
    i32         priority     = 0;                     // 重なったら大きい方が内側
    bool        enabled      = true;
};

} // namespace dx12e
