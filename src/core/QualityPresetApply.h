#pragma once
// ===========================================================================
// 品質プリセットの設定 / 取得（W1-C7 で本体）。
//   Application の private に触れる処理は AppAccess（lane-C ブロック）経由。ここは自由関数の窓口。
//   値（予算・VFX・アップスケーラ）は renderer/QualityPreset.h（生成表 QualityPresetTable.inc）、
//   構成の選択は renderer/QualityPresetPlan.h、Scene への書き込みは core/QualityPresetScene.h。
// ===========================================================================
#include "renderer/QualityAuto.h"
#include "renderer/QualityPresetPlan.h"

#include <string>

namespace dx12e
{
class Application;

// プリセットを設定する（計画をシーンの設定へ書き、VFX の倍率を切り替える）。
// recordUndo=true なら Undo の 1 回分に積む（Editor モードのとき。MCP の呼び出し中なら「AI: set_quality_preset」の 1 エントリ）。
// 範囲外の id は false を返し、何も変えない。
bool SetQualityPreset(Application& app, QualityPresetId id, bool recordUndo);

// 「自動」を選ぶ: この PC の GPU から段を決め、段の土台のプリセットを当て、段の調整を実行時に掛ける（Undo は 1 回分）。
// 別のプリセットを選ぶと自動は解ける。選択は settings.json の "quality_auto"（既存の "quality_preset" の値と意味は変えない）。
bool SetQualityAuto(Application& app, bool recordUndo);
bool IsQualityAuto(const Application& app);
// この PC で「自動」が選ぶ段と理由（自動を選んでいなくても計算できる）。段の中身は GetQualityAutoTiers()[tier]。
QualityAutoDecision CurrentQualityAuto(const Application& app);

// 現在のプリセット（自動のときは段の土台）。
QualityPresetId GetQualityPreset(const Application& app);

// 今の caps（DXR / DLSS）で選んだプリセットの計画を作る（MCP の結果・UI の縮退表示用）。
QualityPlan CurrentQualityPlan(const Application& app);

// 選んだ後にシーンの設定を手で変えていないか。
bool QualityMatchesScene(const Application& app);

// ---- W1-C8: 新規シーンのルックのプロファイル（"epic" | "classic"。実体は scene/SceneLookProfile.h）----
// 名前が有効か（MCP new_scene {profile} の検査用）。
bool IsNewSceneProfileName(const std::string& name);
// 次の新規シーンのプロファイルを予約する（MCP new_scene {profile}。1 回で消費され、以後は既定の epic へ戻る）。
void SetNextNewSceneProfile(const std::string& name);
// 次の新規シーンが Epic か（消費しない）。床の大きさと既定の材質を選ぶのに使う（classic は従来の床と箱のまま）。
bool NextNewSceneIsEpic();
// 新規シーンの直後（空シーンの組み立てと gi::ApplyNew の後）に呼ぶ。予約されたプロファイル（無ければ epic）を Scene へ当て、
// 時間履歴を捨てる（settings.json の品質プリセット id・render_scale は変えない）。当てたプロファイル名を返す。Undo は積まない（新規シーンは履歴ごと空）。
//   giNewApplied: gi::ApplyNew が通ったか。
std::string ApplyNewSceneProfile(Application& app, bool giNewApplied);

} // namespace dx12e
