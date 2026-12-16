#pragma once
// ===== UI v2 ギャラリー窓（開発用）=====
// aplus/components.html と同じ並び（ボタンの全状態・入力欄・スライダー・スイッチ・タブ・チップ・カード・リスト行・メニュー・ツールチップ・トースト・
// 面の段・影 e1/e2/e3・計器・アイコン）を、新しい形の層（paint::）とアイコンのアトラスで描く。
// 開くのは ui.v2 が ON のときだけ（起動引数 --ui-v2-gallery）。既定の見た目には何も足さない。

namespace dx12e::ui::v2
{

// ImGui のフレームの中（NewFrame と Render の間）で呼ぶ。*open が false になったら閉じたということ。
void DrawGallery(bool* open);

// 直近のフレームのギャラリーの CPU 時間（図形を積む + ImGui の文字）。ms。
double GalleryCpuMs();

} // namespace dx12e::ui::v2
