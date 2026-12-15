#pragma once

// 旧 ecs/Components.h の 1038-1070 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// UIスクロールビュー: 自分の UIRect がビューポート(クリップ枠)。子ツリーはこの矩形で
// クリップされ、scrollX/scrollY(キャンバス空間 px)ぶんずれて描かれる。コンテンツの大きさは
// 子の解決済み矩形の合併から毎フレーム自動計測され、スクロールは 0..(コンテンツ−ビュー) に
// クランプされる。操作はホバー中のマウスホイール(縦。Shift なし横は horizontal のみの時)と、
// ドラッグ/フリック(慣性)スクロール(dragScroll。Play 中のみ): ビューポート内で押して
// スクリーン 6px を超えて動いたらドラッグ確定=指に張り付いてスクロールし、離すと直近速度が
// flickDecay の指数減衰で流れる。確定した瞬間に進行中のボタン/トグル押下・スライダードラッグは
// キャンセルされる(リスト内ボタンをドラッグしてもクリック誤発火しない。タッチUIの定番挙動)。
// はみ出た子はクリックも効かない(レイキャスト矩形もクリップ)。
struct UIScrollView
{
    bool  vertical   = true;    // 縦スクロールを許可
    bool  horizontal = false;   // 横スクロールを許可
    float scrollX = 0.0f;       // 現在のスクロール量(キャンバス空間 px。0=先頭)
    float scrollY = 0.0f;
    float wheelSpeed = 48.0f;   // ホイール1ノッチのスクロール量(px)
    bool  showBar = true;       // スクロールバー(位置インジケータ)を描く
    DirectX::XMFLOAT4 barColor{1.0f, 1.0f, 1.0f, 0.35f};
    bool  dragScroll = true;    // ドラッグ/フリックスクロールを許可
    float flickDecay = 4.0f;    // フリック慣性の指数減衰率(/秒)。0=慣性なし(離した瞬間停止)

    // ランタイム専有（非シリアライズ）: 前フレームで計測したコンテンツサイズ(キャンバス px)
    float _contentW = 0.0f;
    float _contentH = 0.0f;
    // ランタイム専有（非シリアライズ）: ドラッグ/フリックの進行状態
    bool  _dragging  = false;   // ドラッグ候補〜確定中(mouseDown 継続中。ビュー外へ出ても追従)
    bool  _dragMoved = false;   // しきい値(スクリーン6px)超過済み=ドラッグ確定
    float _prevMX = 0.0f;       // 前フレームのマウス位置(スクリーンpx。確定までは押下開始点)
    float _prevMY = 0.0f;
    float _velX = 0.0f;         // フリック慣性速度(キャンバスpx/秒。ドラッグ中は平滑追跡)
    float _velY = 0.0f;
    float _scale = 1.0f;        // キャンバス→スクリーン倍率(トラバース時に保存。px換算用)
};

} // namespace dx12e
