#pragma once

// 旧 ecs/Components.h の 754-774 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// カメラの出力先（レンダーターゲット）。CameraComponent と同じエンティティに付ける別部品。
// name が空でなく enabled なら、このカメラの視点を毎フレーム（everyNFrames ごと）オフスクリーンへ描く。
// メッシュ材質のテクスチャ（albedo / emissive など）に "rt:<name>" を指定すると、その絵が貼られる
// （テレビ・モニター・監視カメラ・鏡）。描画は Play と配布ビルドの両方（エディタの編集中は描かない）。
//   ・シーン JSON: "cameraRenderTarget": {"name":"tv_kitchen","width":512,"height":384,"enabled":true,"everyNFrames":1}
//   ・Lua: e:setRenderTarget("tv_kitchen", 512, 384) / e:setRenderTargetEnabled(false)
// 絵作り: ライト・影（本画面が作った影マップを読む）・スカイ・ワールドスプライト・トーンマップは本画面と同じ。
//   TAA / SSAO / SSR / DXR / ブルーム / フォグ / パーティクルは掛けない（コストと安全のため）。
// 同じ name のカメラが複数あれば先に見つかった 1 台だけが描く。同時に有効にできるのは kMaxCameraRenderTargets 個。
struct CameraRenderTarget
{
    std::string name;                 // "tv_kitchen"（空 = 無効。大文字小文字は区別する）
    u32         width  = 512;         // 8..2048 へ丸める
    u32         height = 384;
    bool        enabled = true;       // false = 描画を止める（最後の絵がそのまま残る）
    u32         everyNFrames = 1;     // 1 = 毎フレーム / N = N フレームに 1 回（古い絵が残る。重いシーンの間引き用）

    // ---- 実行時の状態（保存しない。Lua: e:getRenderTarget() / テストが読む）----
    u64         _renderedCount = 0;   // これまでに描いた回数（enabled=false の間は増えない）
    bool        _ready = false;       // RT が確保できて、材質から読める
};

} // namespace dx12e
