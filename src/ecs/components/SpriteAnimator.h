#pragma once

// 旧 ecs/Components.h の 1215-1233 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// スプライトシート（.spranim）の連番アニメ再生器。同じエンティティの Sprite2D または
// UIImage の uvMin/uvMax を毎フレーム書き換える（両方あれば両方に書く）。
// Sprite2D::animFrames / UIImage::animFrames の「等分割・連続フレーム」より表現力が高い
// （任意セル順・可変フレーム長・名前付きシーケンス切替）。両方設定した場合はこちらが勝つ。
struct SpriteAnimator
{
    std::string sheetPath;         // assets 相対（例 "spriteanim/player.spranim"）。空 = 何もしない
    std::string currentSeq;        // 再生中のシーケンス名（空 = シートの先頭）
    bool  playOnStart = true;
    f32   speed       = 1.0f;
    bool  applyTexture = true;     // シートの texture を Sprite2D/UIImage の texturePath へも反映するか

    // ランタイム専有（非シリアライズ・meta 未登録）
    f32  _time     = 0.0f;
    bool _playing  = false;
    bool _finished = false;        // 単発シーケンスの完了（finishEvent の二重発火防止）
    bool _loaded   = false;
    i32  _curFrame = -1;           // 今フレームのセル番号（エディタ表示用。-1 = 未評価）
};

} // namespace dx12e
