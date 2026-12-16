#pragma once

// ===== 参照元の窓 と 未使用アセットの窓（E2。判定は editor/AssetUsageLogic.h。クックの依存解析と同じ式）=====
//   参照元の窓      … アセットブラウザ右クリック「参照元を表示」。参照しているファイル（シーン・プレハブ・マテリアルなど）と、
//                     シーンならエンティティ名。行を押すとそのシーンを開いてエンティティを選ぶ（未保存の確認は既存の流れ）。
//   未使用アセットの窓 … ツール > 未使用アセット。どこからも参照されていないものを種類別・大きい順に。選んで「ごみ箱へ」。

#include <string>

namespace dx12e
{

class EditorContext;
class Scene;

// アセットブラウザから呼ぶ。rel は assets からの相対。
void OpenAssetRefs(EditorContext& ctx, const std::string& rel);

// 毎フレーム 1 回（EditorLayer が呼ぶ）。窓が閉じていても、参照元の行を押した後のシーン読み込み待ち → エンティティ選択は進める。
void RenderAssetUsagePanels(EditorContext& ctx, Scene* scene);

} // namespace dx12e
