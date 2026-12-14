#pragma once

// 旧 ecs/Components.h の 133-176 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"
#include <entt/entt.hpp>

namespace dx12e
{

// エンティティ名で結ばれた参照を追従させる（リネーム時に呼ぶ）。
//
// シーンには「名前でエンティティを指す」参照が 3 種類ある:
//   - LuaScript の公開プロパティ（type="entity"）
//   - Trigger::filter（反応する対象。空は "Player" の暗黙指定なので触らない）
//   - TriggerAction::target（アクションの対象）
// これらはリネームすると**黙って切れる**（解決は実行時の名前一致なので、
// エラーも出ずに「なぜか動かない」だけになる）。
//
// ★暫定対処。本来は guid で結ぶべきで、EntityGuid の導入はその第一歩。
//   ここは「guid 化が全参照へ行き渡るまで、少なくともリネームでは壊れない」を担保する。
//   .uianim のトラック target（アセット側の名前パス）はシーン外なので対象外。
void RewriteEntityNameRefs(entt::registry& reg, const std::string& oldName,
                           const std::string& newName);

// 16 桁 hex 文字列 ⇔ guid。JSON では**数値ではなく文字列**で持つ
// （u64 を JSON 数値で書くと JS/TS 側が double へ丸めて下位ビットを失う）。
// 壊れた文字列は 0（＝未設定）を返す。呼び出し側で例外を捕まえなくてよい。
uint64_t    ParseEntityGuidHex(const std::string& s);
std::string FormatEntityGuidHex(uint64_t v);

// guid からエンティティを引く（0 / 見つからない → entt::null）。線形走査。
// 名前引き（NameTag の文字列比較）と同じ計算量だが、リネームでも同名でも揺れない。
entt::entity FindEntityByGuid(const entt::registry& reg, uint64_t guid);

// 参照の解決口。**guid が正、名前はフォールバック**。
// guid が 0（旧データ）か、guid が指す先が既に消えている場合だけ名前で引く。
entt::entity ResolveEntityRef(const entt::registry& reg, uint64_t guid, const std::string& name);

// 名前参照を guid へ昇格させる（メモリ上だけ。ファイルは触らない）。対象は
// Trigger の filter/target と、LuaScript の type="entity" プロパティ。
// シーン読み込みの最後と保存の直前に呼ぶ。これで旧シーンも「開いて保存」で自動移行し、
// そのセッションで作った参照も 1 往復待たずに guid が付く。
// 名前が解決できないもの（＝参照切れ）は guid 0 のまま残すので、診断は従来どおり拾える。
void PromoteEntityRefsToGuid(entt::registry& reg);

// サブツリー展開（複製 / 貼り付け / プレハブの新規配置）で「別のエンティティ」を作るとき、
// **サブツリー内部を指していた guid** を 0 へ落とす。落とさないと参照が
// 「切れる」のではなく「複製元の方を正しく指し続ける」＝より悪い失敗になる。
// 0 にしておけば名前フォールバックへ落ち、連番リネーム後の名前付け替えが効く。
// srcGuids は展開元 JSON に入っていた guid の集合。
void ClearInternalEntityRefGuids(entt::registry& reg,
                                 const std::vector<entt::entity>& created,
                                 const std::unordered_set<uint64_t>& srcGuids);

} // namespace dx12e
