#pragma once

// 旧 ecs/Components.h の 1072-1086 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// UIレイアウトコンテナ: 直下の子(UIRect 持ち)へ「セル矩形」を順番に配り、子はそのセルを
// 親矩形としてアンカー解決する(セル内で anchorMin=Max=中央+サイズ指定でも、0-1 ストレッチ
// でも、子の書式はそのまま効く)。手動 offset 計算なしでリスト/ツールバー/グリッドが組める。
// セルは自分の解決済み矩形の内側(padding 控除)に padding 起点で敷き詰める。
// メニュー項目列・インベントリグリッド・スキルバー等の定番骨格用。UIScrollView と併用可
// (コンテンツ側ノードに付ける)。
struct UILayout
{
    int   mode  = 0;         // 0=縦積み(VBox) 1=横並び(HBox) 2=グリッド(左上から行優先)
    float cellW = 200.0f;    // セル幅(キャンバスpx)。VBox では 0=親の内側いっぱい
    float cellH = 60.0f;     // セル高(キャンバスpx)。HBox では 0=親の内側いっぱい
    float spacing = 8.0f;    // セル間の間隔(px)
    DirectX::XMFLOAT4 padding{0.0f, 0.0f, 0.0f, 0.0f};   // 内側余白(左,上,右,下 px)
    int   gridCols = 4;      // mode=2 の列数(1以上)
};

} // namespace dx12e
