#pragma once

// 旧 ecs/Components.h の 825-840 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// --- ゲーム内UI（retained-mode、Unity uGUI / Godot Control 相当）---
// UICanvas をルートに、その子孫エンティティへ UIRect（レイアウト）＋ UIImage/UIText/UIButton
// （見た目/挙動）を付けて構成する。親子関係は Transform::parent（既存の階層機構）を使う。
// データのみ。レイアウト解決/描画/入力は UISystem が Play 中に駆動する。

// UIキャンバス: UIツリーのルート。これが付いたエンティティの子孫がUI要素になる
struct UICanvas
{
    float refWidth  = 1920.0f;   // 基準解像度
    float refHeight = 1080.0f;
    int   scaleMode = 0;         // 0=ScaleToFit(等比縮放・中央寄せレターボックス) 1=ConstantPixel(左上原点実ピクセル)
                                 // 2=StretchToFill(縦横を個別倍率で引き伸ばし・余白なし。装飾量は小さい方の倍率)
                                 // 2=StretchToFill(縦横個別倍率でビューポート全体に敷き詰め・余白なし)
    int   sortOrder = 0;         // キャンバス間の描画順(小→大)
    bool  visible   = true;
};

} // namespace dx12e
