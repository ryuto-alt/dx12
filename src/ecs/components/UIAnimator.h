#pragma once

// 旧 ecs/Components.h の 1088-1128 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// UI アニメーション（UIRect 持ちエンティティに付ける。Play / ゲームモード中のみ再生）。
// 出現アニメ（Play 開始時と Lua scene:showUi() で再生）・ホバー/押下スケール（要 UIButton）・
// ループアニメの 3 系統。視覚効果（平行移動/拡縮/アルファ）は自分と子孫にまとめて掛かる。
// イージング(showEasing): 0=リニア 1=イーズイン 2=イーズアウト 3=イン/アウト 4=バック(勢い)
//                         5=バウンス 6=弾性 7=エクスポ(鋭く減速) 8=インバック(溜めて発進)
//                         9=イン/アウトバック 10=クイント(強い減速) 11=サイン(ゆったり)
struct UIAnimator
{
    // 出現アニメ
    int  showAnim     = 1;      // 0=なし 1=フェード 2=ポップ(拡大) 3=左から 4=右から 5=上から 6=下から 7=スピン(回転入場)
                                // 8=バウンド落下 9=フリップ(縦つぶれから開く) 10=シェイク入場 11=横フリップ(扉/カード)
                                // 8=バウンド落下(上から弾んで着地) 9=フリップ(縦つぶれから開く) 10=シェイク入場
                                // 11=横フリップ(横つぶれから開く=扉/カード)
    f32  showDuration = 0.35f;  // 秒
    f32  showDelay    = 0.0f;   // 秒（複数要素を順番に出すのに使う）
    int  showEasing   = 2;      // 既定 = イーズアウト
    f32  slideOffset  = 80.0f;  // スライド距離（キャンバス px）

    // ホバー / 押下スケール（同一エンティティに UIButton がある時のみ効く）
    f32  hoverScale = 1.05f;
    f32  pressScale = 0.95f;
    f32  hoverSpeed = 14.0f;    // 追従速度（大きいほどキビキビ）

    // ループアニメ（常時）
    int  loopAnim   = 0;        // 0=なし 1=浮遊(上下) 2=パルス(拡縮) 3=点滅(アルファ) 4=スピン(連続回転) 5=スウィング(揺れ)
    f32  loopSpeed  = 1.0f;     // 周波数（Hz）。スピンは回転数/秒
    f32  loopAmount = 8.0f;     // 浮遊=px / パルス・点滅=割合（0.05 = ±5%）/ スウィング=±度

    // ランタイム専有（非シリアライズ・meta 未登録）
    f32  _t      = 0.0f;        // show/hide の経過秒
    int  _mode   = 0;           // 0=未開始 1=show中 2=表示済み 3=hide中 4=非表示
    f32  _hoverS = 1.0f;        // ホバースケールの平滑値
    f32  _loopT  = 0.0f;        // ループ位相（秒）
    // 今フレームの合成結果（UISystem の更新が書き、描画が読む）。スケールは X/Y 別
    // （フリップ=縦つぶれ等の非等方アニメ用。等方アニメは両方へ同値が入る）
    f32  _curScaleX = 1.0f;
    f32  _curScaleY = 1.0f;
    f32  _curAlpha = 1.0f;
    f32  _curRot   = 0.0f;      // 追加回転（度）。UIRect.rotation へ加算合成される
    DirectX::XMFLOAT2 _curOffset{0.0f, 0.0f};
};

} // namespace dx12e
