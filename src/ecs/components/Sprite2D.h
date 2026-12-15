#pragma once

// 旧 ecs/Components.h の 776-823 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// 2Dスプライト(能力カタログ Phase4)。texturePath のテクスチャを、worldSpace=true なら
// アクティブカメラ連動のワールド座標で(2D/2.5D)、false なら画面HUDとして描く。
// layer は描画順(小さいほど奥)。uvMin/uvMax でアトラス切り出し、color は乗算色。
// データのみ。描画は SpriteRenderer が Sprite2D を走査して供給する。
struct Sprite2D
{
    std::string       texturePath;          // assets 相対パス
    int               layer    = 0;         // 描画順(昇順)
    DirectX::XMFLOAT2 size{1.0f, 1.0f};     // 世界/画面サイズ
    DirectX::XMFLOAT2 uvMin{0.0f, 0.0f};    // アトラス切り出し
    DirectX::XMFLOAT2 uvMax{1.0f, 1.0f};
    DirectX::XMFLOAT4 color{1.0f, 1.0f, 1.0f, 1.0f}; // 乗算色(a=不透明度)
    bool              worldSpace = true;    // true=カメラ連動ワールド / false=HUD
    bool              billboard  = false;   // worldSpace時: true=常にカメラ正対(3D内マーカー等)

    // カスタムシェーダー割当(project assets/shaders/-相対、空=既定Sprite.hlsl)。worldSpaceのみ対応。
    // 実行時コンパイル/ホットリロードはMeshRendererと同じShaderManager経由(Application::EnsureCustomSpritePso)。
    // 頂点/ルートシグネチャ契約はメッシュ用シェーダーと異なる(docs/AUTHORING.md参照)。
    std::string shaderPath;
    // shaderPath設定時のみ意味を持つ。false=不透明(BlendEnable=FALSE)、true=SrcAlpha/InvSrcAlphaブレンド。
    bool shaderAlphaBlend = false;
    // カスタムシェーダーへ渡す汎用の進捗/強度値(0..1等、意味はシェーダー依存)。Lua `scene:setSpriteEffect`で
    // 実行時に書き換え可能(頂点ごとに補間されるので同一バッチ内でもスプライト単位に異なる値を渡せる)。
    float effectValue = 0.0f;
    // カスタムシェーダーへ渡す汎用パラメーター4つ(意味はシェーダー依存)。effectValue と同じく
    // 頂点属性(TEXCOORD2)として補間される = バッチを壊さず毎フレーム安価。HLSL側は VSIn/PSIn に
    // `float4 params : TEXCOORD2;` を足して読む(docs/AUTHORING.md 参照)。Lua `scene:setSpriteParams`。
    DirectX::XMFLOAT4 shaderParams{0.0f, 0.0f, 0.0f, 0.0f};

    // --- フリップブックアニメ（スプライトシート）。animFrames>0 で有効になり、テクスチャを
    // animCols x N グリッドとみなして frame = floor(t*animFps) % animFrames のセルを自動で
    // uvMin/uvMax に設定する(ユーザー指定の uvMin/uvMax は無視)。Editor 中もプレビュー再生。
    // UV 計算は renderer/SpriteAnim.h の純関数(単体テスト対象)。Lua `scene:setSpriteAnim`。
    int   animFrames = 0;      // 総フレーム数(0=アニメなし)
    float animFps    = 8.0f;   // 再生速度(フレーム/秒)
    int   animCols   = 0;      // シートの列数(0=animFramesと同じ=横1行ストリップ)
    int   animRow    = 0;      // シート内の開始行(複数アニメを行で並べたシート用)
    int   animRows   = 0;      // シートの総行数(0=自動: animRow + ceil(animFrames/animCols))
    int   animMode   = 0;      // 0=ループ 1=単発(最終フレームで停止) 2=往復(ピンポン)
    // 再生位置(秒。非シリアライズ)。Application::Update が毎フレーム dt を足す。
    // Lua `scene:setSpriteAnim` / `scene:restartSpriteAnim` で 0 に戻すと頭から再生される
    float _animT = 0.0f;

    // --- UVスクロール(単位/秒)。時間経過で uvMin/uvMax の両方へ加算(溶岩表面・滝・背景ループ用)。
    // animFrames>0 のときはフリップブック優先で無視。Lua `scene:setSpriteScroll`。
    float scrollU = 0.0f;
    float scrollV = 0.0f;
};

} // namespace dx12e
