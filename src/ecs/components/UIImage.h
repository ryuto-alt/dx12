#pragma once

// 旧 ecs/Components.h の 881-938 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// UI画像(または単色矩形)
struct UIImage
{
    std::string texturePath;                    // assets相対。空=単色塗り矩形
    DirectX::XMFLOAT4 color{1.0f, 1.0f, 1.0f, 1.0f};
    DirectX::XMFLOAT2 uvMin{0.0f, 0.0f};        // アトラス切り出し
    DirectX::XMFLOAT2 uvMax{1.0f, 1.0f};        // uv範囲が[0,1]を超えるとタイル繰り返し(内部でクワッド分割描画)
    DirectX::XMFLOAT4 sliceBorder{0.0f, 0.0f, 0.0f, 0.0f}; // 9-slice境界px(左,上,右,下)。全0で無効
    float cornerRadius = 0.0f;                  // 単色矩形時のみ有効
    bool raycastBlock = true;                   // 手前に描かれた自分がクリックを遮る(UnityのraycastTarget相当)
    float fillAmount = 1.0f;                    // 表示割合0..1(HPバー/ゲージ用。1=全表示、0=非表示)
    int fillDir = 0;                            // fillが増える方向 0=左から 1=右から 2=下から 3=上から
                                                // 4=放射・時計回り 5=放射・反時計回り(クールダウン円)
    float fillOrigin = 0.0f;                    // 放射fill(fillDir>=4)の開始角(度。0=真上、時計回り正)
    // 形状。0以外は cornerRadius/9-slice を無視。テクスチャは矩形と同じ UV をポリゴンで
    // 切り抜いて貼る(=どんな画像も形にマスクされる。丸アイコン等)。リングだけ単色専用
    int shape = 0;                              // 0=矩形 1=楕円 2=リング(枠円) 3=ダイヤ 4=六角形 5=三角形(上向き)
    float ringThickness = 8.0f;                 // shape=2 の帯の太さ(キャンバスpx)
    // UVスクロール(uv/秒)。タイル繰り返し(uvMax>1)と併用で流れるストライプ/警告帯/
    // コンベアなどのパターンアニメになる。9-slice と shape!=0 では無効
    DirectX::XMFLOAT2 uvScroll{0.0f, 0.0f};
    // --- 連番アニメ(スプライトシート)。animFrames>0 で有効。テクスチャを animCols x N の
    // グリッドとみなして frame = floor(t*animFps) のセルを uvMin/uvMax の代わりに使う
    // (ユーザー指定の uvMin/uvMax と uvScroll は無視される)。Sprite2D と同じ UV 計算
    // (renderer/SpriteAnim.h の純関数)。エディタ中もプレビュー再生する。
    // 9-slice / shape!=0 では無効(UV を矩形前提で扱うため)。Lua `scene:setUiAnim`
    int   animFrames = 0;      // 総フレーム数(0=アニメなし)
    float animFps    = 8.0f;   // 再生速度(フレーム/秒)
    int   animCols   = 0;      // シートの列数(0=animFramesと同じ=横1行ストリップ)
    int   animRow    = 0;      // シート内の開始行(複数アニメを行で並べたシート用)
    int   animRows   = 0;      // シートの総行数(0=自動: animRow + ceil(animFrames/animCols))
    int   animMode   = 0;      // 0=ループ 1=単発(最終フレームで停止) 2=往復(ピンポン)
    // 単発/往復で「いつ再生を始めたか」を持つランタイム値(秒。非シリアライズ)。
    // Lua `scene:setUiAnim` / `scene:restartUiAnim` で 0 に戻すと頭から再生される
    float _animT = 0.0f;
    // グラデーション: color から gradientColor2 へ線形補間(頂点シェード=テクスチャ/9-slice/角丸
    // 全対応・回転追従)。gradientColor2 のアルファは無視される(AA フリンジ保護のため)
    int gradientDir = 0;                        // 0=なし 1=横(左→右) 2=縦(上→下) 3=斜め(左上→右下) 4=放射(中心→外)
    DirectX::XMFLOAT4 gradientColor2{1.0f, 1.0f, 1.0f, 1.0f};
    // グロススイープ: gradientDir の方向に gradientColor2 の光帯が周期的に流れる(ガチャボタンの
    // 光沢流し)。周回数/秒。0=静的グラデ(通常の線形補間)。gradientDir=0/4 なら無効
    float gradientScrollSpeed = 0.0f;
    // 縁取り(枠線)。0=無効。角丸に追従する
    float outlineWidth = 0.0f;                  // キャンバスpx
    DirectX::XMFLOAT4 outlineColor{0.0f, 0.0f, 0.0f, 1.0f};
    // 枠線スタイル(shape=0 の矩形専用。他形状は実線)。1/2 は cornerRadius を無視
    int outlineStyle = 0;                       // 0=実線 1=破線 2=コーナーブラケット(四隅の鉤括弧。SF HUD 定番)
    float outlineDash = 12.0f;                  // 破線=1区切りの長さ / ブラケット=腕の長さ(キャンバスpx)
    // 分割ゲージ: fill 軸と直交する区切り線を(segments-1)本重ね描きして「n分割チャンク」に
    // 見せる(スタミナ/弾数ゲージ)。0=無効。矩形+線形fill(fillDir 0-3)専用
    int segments = 0;
    float segmentGap = 3.0f;                    // 区切り線の太さ(キャンバスpx)
    DirectX::XMFLOAT4 segmentColor{0.0f, 0.0f, 0.0f, 0.7f};
    // ドロップシャドウ(矩形近似=テクスチャのアルファ形状は反映しない)。α=0 で無効
    DirectX::XMFLOAT4 shadowColor{0.0f, 0.0f, 0.0f, 0.0f};
    DirectX::XMFLOAT2 shadowOffset{2.0f, 2.0f}; // キャンバスpx
    float shadowSoftness = 4.0f;                // ぼかし広がり(キャンバスpx)。0=シャープ
};

} // namespace dx12e
