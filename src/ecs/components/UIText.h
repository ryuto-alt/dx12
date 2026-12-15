#pragma once

// 旧 ecs/Components.h の 940-982 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// UIテキスト
struct UIText
{
    std::string text = "テキスト";
    float fontSize = 24.0f;
    DirectX::XMFLOAT4 color{1.0f, 1.0f, 1.0f, 1.0f};
    int alignH = 1;      // 0=左 1=中央 2=右
    int alignV = 1;      // 0=上 1=中央 2=下
    bool wrap = false;   // 矩形幅で折り返し
    // 縁取り(8方位の重ね描き)。0=無効。ゲームUIの可読性の要
    float outlineWidth = 0.0f;                  // キャンバスpx
    DirectX::XMFLOAT4 outlineColor{0.0f, 0.0f, 0.0f, 1.0f};
    // 影(1オフセットの先描き)。α=0 で無効
    DirectX::XMFLOAT4 shadowColor{0.0f, 0.0f, 0.0f, 0.0f};
    DirectX::XMFLOAT2 shadowOffset{1.0f, 1.0f}; // キャンバスpx
    // カスタムフォント(assets相対 .ttf/.otf。空=既定のYu Gothic)。ゲームの「らしさ」の要。
    // 動的フォントアトラスで任意サイズにシャープ。ロード失敗は警告+既定フォントへフォールバック
    std::string fontPath;
    // タイプライター表示(文字/秒)。0=無効(即全表示)。Play 中のみ1文字ずつ現れる(UTF-8 の
    // コードポイント単位=日本語も1文字ずつ)。setUiText で文字列を変えると先頭から再生し直す。
    // 整列は全文のサイズで固定(表示が進んでも文字がずれない)
    float typewriterSpeed = 0.0f;
    // 字間(キャンバスpx。負=詰める)。0以外は1文字ずつ描く per-glyph モードになる
    // (wrap とは非両立=wrap 優先で無効化。改行 \n は対応)
    float letterSpacing = 0.0f;
    // 文字アニメ(per-glyph モード)。ゆらぎ系のにぎやかしテキスト(Godot RichTextLabel の
    // [wave][shake][rainbow] 相当)。wrap=true では無効
    int charAnim = 0;                           // 0=なし 1=ウェーブ(上下うねり) 2=ジッター(ガタガタ震え) 3=レインボー(色相回転)
    float charAnimAmount = 4.0f;                // ウェーブ/ジッターの振幅(キャンバスpx)
    float charAnimSpeed = 2.0f;                 // 周波数(Hz)。レインボーは色相周回/秒×0.25
    // テキストグラデーション(本体のみ。縁取り/影には掛からない)。α は無視
    int gradientDir = 0;                        // 0=なし 1=横(左→右) 2=縦(上→下)。金色タイトル等
    DirectX::XMFLOAT4 gradientColor2{1.0f, 1.0f, 1.0f, 1.0f};
    // リッチテキスト(インラインタグ。明示オプトイン)。true でテキスト内の
    // [c=RRGGBB]..[/c](色スパン) / [wave][shake][rainbow]..[/同](スパン単位の文字アニメ。
    // 振幅/速度は charAnimAmount/Speed を流用)を解釈する。入れ子なし・閉じ忘れは文末まで・
    // 不正/未知のタグはそのまま表示。per-glyph 描画を強制(wrap=true では無効=wrap 優先)。
    // 整列・タイプライターの文字数はタグ除去後で数える。gradientDir は rich では無効
    bool rich = false;

    // ランタイム専有（非シリアライズ）: タイプライターの経過秒
    float _twT = 0.0f;
};

} // namespace dx12e
