#pragma once

// インスペクターの節の登録口（W2-A1。PP §1.1 の「レジストリを表にして、表に行を足すだけで増える」形）。
//
// ■ 何のためか
//   InspectorPanel.cpp は 5900 行あり、新しい節（A3 の GUID 表示、B のレンダー設定、C の GI など）を各レーンが
//   同じファイルへ書き足すと衝突する。節ごとに別の .cpp へ本体を置き、ここの表（InspectorSectionList.inc）に 1 行足すだけで
//   「既存の節の後」に流れるようにする。既存の節（Transform … Material、LuaScript）も W2-A8a でこの表へ移した（名前と並びは移す前のまま）。
// ■ 規則
//   ・静的初期化子の自己登録は使わない（リンカが TU を落とす / 順序が不定。PP §1.1）。表は .inc の X マクロから作る。
//   ・.inc は レーンのブロック（lane-A / B / C / D の begin と end）を持つ。自分のブロックの中にだけ足す。
//   ・この重ヘッダは entt の前方宣言だけを include する。Scene / InspectorPanel / EditorContext は前方宣言のみ
//     （節の本体の .cpp が必要なヘッダを自分で include する）。

#include <span>

#include <entt/entity/fwd.hpp>

#include "core/Types.h"

namespace dx12e
{

class EditorContext;
class InspectorPanel;
class Scene;

// 節の描画に渡すもの。参照は 1 フレームの間だけ有効。
struct InspectorSectionCtx
{
    entt::registry& reg;
    EditorContext&  ctx;
    Scene*          scene;   // null のことがある（シーン無し）
    InspectorPanel& panel;
};

struct InspectorSectionDesc
{
    const char* id;            // prefs "insp.order" と UI テストが引く名前。既存の節は今の名前のまま
    i32         defaultOrder;  // 既存の節は今の並びの番号（10 刻み）、新しい節は 1000 以降
    bool (*applies)(const entt::registry&, const EditorContext&);   // nullptr = 常に出す
    void (*draw)(InspectorSectionCtx&);
};

// defaultOrder の区分。
//   ・kInspectorOrderableBelow 未満 = 見出しの右クリック「上へ / 下へ」で並べ替えられる節（prefs "insp.order"）。既存の 42 節（10 刻み）。
//   ・kInspectorOrderableBelow 以上 = 並べ替えの対象外。並べ替えの節の後に defaultOrder の順で続けて描く。LuaScript = 900、各レーンの新しい節 = 1000 以降。
inline constexpr i32 kInspectorOrderableBelow = 900;

// InspectorSectionList.inc の X マクロから作った表（defaultOrder の昇順、同順位は .inc の並び）。
std::span<const InspectorSectionDesc> InspectorSections();

} // namespace dx12e
