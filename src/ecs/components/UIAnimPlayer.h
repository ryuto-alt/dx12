#pragma once

// 旧 ecs/Components.h の 1186-1213 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// タイムラインで作った UI アニメクリップ（.uianim）の再生器。
// UIAnimator が「決め打ちのプリセット」なのに対し、こっちは AnimationEditorPanel で
// キーを打って作る任意アニメ。1 エンティティに付けると、そのサブツリー全体を
// トラックの target（名前パス）で指して動かせる = パネル1個に対して再生器1個で済む。
//
// UIAnimator / UiTween との合成規約:
//   - offset/anchor/rotation/色/fill など「コンポーネント値そのもの」を持つトラックは**直接書き込む**。
//     エディタのプレビュー（RenderPreview）でもスクラブが効くのはこのため。
//   - scale / groupAlpha だけは視覚合成なので _cur* に出し、UIAnimator/UiTween と掛け算で合流する。
struct UIAnimPlayer
{
    std::string clipPath;          // assets 相対（例 "uianim/menu_open.uianim"）。空 = 何もしない
    bool  playOnStart = true;      // Play 開始時に自動再生
    bool  loop        = false;     // クリップ側の loop を上書きしたい時に true（false ならクリップ設定に従う）
    f32   speed       = 1.0f;      // 再生速度倍率（負値で逆再生、0 で一時停止）
    std::string finishEvent;       // 再生完了時に EventBus へ発火（空 = 発火しない）

    // ランタイム専有（非シリアライズ・meta 未登録）
    f32  _time     = 0.0f;         // クリップ内の再生位置（秒）
    f32  _prevTime = 0.0f;         // 前フレームの位置（イベント発火の区間判定用）
    bool _playing  = false;
    bool _finished = false;        // 単発クリップが終端に達したか（finishEvent の二重発火防止）
    bool _loaded   = false;        // clipPath のロードを試したか（毎フレームの再ロードを防ぐ）
    // 今フレームの視覚合成結果（クリップ評価が書き、描画が読む）
    f32  _curScaleX = 1.0f;
    f32  _curScaleY = 1.0f;
    f32  _curAlpha  = 1.0f;
};

} // namespace dx12e
