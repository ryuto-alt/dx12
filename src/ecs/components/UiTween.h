#pragma once

// 旧 ecs/Components.h の 1130-1184 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// Lua scene:tweenUi() の 1 本ぶんの実行状態（ランタイム専用・非シリアライズ・エディタ非表示）
struct UiTween
{
    f32  t = 0.0f;              // 経過秒（delay 含む）
    f32  duration = 0.3f;
    f32  delay    = 0.0f;
    int  easing   = 2;          // UIAnimator::showEasing と同じ列挙
    bool started  = false;      // delay 明けに from 値を捕捉済みか

    bool hasMove = false;       // UIRect offset への相対移動（キャンバス px）
    DirectX::XMFLOAT2 moveDelta{0.0f, 0.0f};
    DirectX::XMFLOAT2 baseOffMin{0.0f, 0.0f};
    DirectX::XMFLOAT2 baseOffMax{0.0f, 0.0f};

    bool hasScaleX = false;     // 視覚スケール（レイアウトは変えない）。X/Y 別
                                // （scale= は両方、scaleX=/scaleY= は片方だけを動かす）
    f32  scaleXFrom = 1.0f, scaleXTo = 1.0f;
    bool hasScaleY = false;
    f32  scaleYFrom = 1.0f, scaleYTo = 1.0f;
    bool hasAlpha = false;      // 視覚アルファ乗数
    f32  alphaFrom = 1.0f, alphaTo = 1.0f;
    bool hasRotate = false;     // 視覚回転（度、絶対目標値。UIRect.rotation へ加算合成）
    f32  rotFrom = 0.0f, rotTo = 0.0f;
    bool hasColor = false;      // 視覚カラー乗数（RGB。1 超えも許可=白フラッシュ用。α は alpha= で）
    DirectX::XMFLOAT3 colFrom{1.0f, 1.0f, 1.0f}, colTo{1.0f, 1.0f, 1.0f};
    bool hasShake = false;      // 振動（減衰付き）。amplitude=px、freq=Hz。duration で 0 に減衰
    f32  shakeAmp  = 8.0f;
    f32  shakeFreq = 24.0f;
    bool hasFill = false;       // UIImage.fillAmount を絶対目標値へ(ゲージのなめらか増減。
                                // from は開始時の現在値を捕捉=ゴーストバー遅延削れが作れる)
    f32  fillFrom = 1.0f, fillTo = 1.0f;
    bool hasCount = false;      // UIText へ数字ロール(カウントアップ演出)。from 省略時は
                                // 開始時のテキストを数値解釈(失敗=0)=連続加算が自然に繋がる
    bool   countFromSet = false;
    double countFrom = 0.0, countTo = 0.0;
    std::string countFmt;       // printf 書式(既定 "%d"。"%05d"=ゼロ埋め、"%.1f"=小数)
    // 完了コールバック(SE 同期・演出チェーン用)。tween 完了フレームの更新後に 1 回呼ばれる
    std::function<void()> onComplete;
};
struct UITweenState
{
    std::vector<UiTween> tweens;
    f32 visScaleX = 1.0f;       // tween 完了後も持続する視覚スケール / アルファ / 回転 / カラー
    f32 visScaleY = 1.0f;
    f32 visAlpha = 1.0f;
    f32 visRot   = 0.0f;
    DirectX::XMFLOAT3 visColor{1.0f, 1.0f, 1.0f};
    // 今フレームの評価結果（UISystem の更新が書き、描画が読む）
    f32 _curScaleX = 1.0f;
    f32 _curScaleY = 1.0f;
    f32 _curAlpha = 1.0f;
    f32 _curRot   = 0.0f;
    DirectX::XMFLOAT3 _curColor{1.0f, 1.0f, 1.0f};
    DirectX::XMFLOAT2 _curOffset{0.0f, 0.0f};   // shake の今フレームぶん（減衰済み）
};

} // namespace dx12e
