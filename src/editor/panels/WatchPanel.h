#pragma once

#include <entt/entt.hpp>
#include <string>

// ===== ウォッチ（D5-3）=====
// Play 中にエンティティの部品の値や Lua スクリプトの self の値を並べて見る窓（ツール > ウォッチ）。
//   ・追加は Inspector の右クリック「ウォッチに追加」（Transform の値 / Lua のプロパティ）か、窓の「追加」。
//   ・数値は直近 10 秒の小さなグラフ。値が範囲外になった瞬間に一時停止する設定（任意。範囲に入っている間は再発しない）。
//   ・エンティティが消えても落ちない（「（消えた）」と出す。Play をやり直したら名前で探し直す）。
// 純ロジックは WatchLogic.h（tests/watch_logic_test.cpp）。

namespace dx12e
{

class EditorContext;
class ScriptEngine;

// 毎フレーム 1 回（EditorLayer が呼ぶ）。窓が閉じていても、追加済みの値の採取と範囲判定は続ける。
void RenderWatchPanel(entt::registry& reg, ScriptEngine* scriptEngine, EditorContext& ctx);

// 部品のフィールドを追加する。path = "Transform.position.y" / "PointLight.intensity" のような "部品.フィールド[.x|y|z|w]"。
// 追加できたら true（部品を持っていない・未対応の型なら false で理由を err へ）。窓は自動で開く。
bool WatchAddComponentField(entt::registry& reg, EditorContext& ctx, entt::entity e, const std::string& path, std::string* err = nullptr);

// Lua スクリプトの self.<prop>（数値 / bool）を追加する。
bool WatchAddScriptProp(entt::registry& reg, EditorContext& ctx, entt::entity e, const std::string& prop);

// Inspector の行の右クリック「ウォッチに追加」の受け口を張る（pg::Watch().add。Inspector の節から毎フレーム呼んでよい）。
// 道筋が "self." で始まれば Lua の self、それ以外は部品のフィールド。対象は ctx.selectedEntity。
void WatchInstallInspectorHook(entt::registry& reg, EditorContext& ctx);

// テスト用: 追加済みの数。
int WatchItemCountForTest();
void WatchClearForTest();

} // namespace dx12e
