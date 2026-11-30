#pragma once

// GG の語彙の部品のうち、重ヘッダ UiWidgets.h（直接の include が 48 件）の形を変えずに足すもの（W2-A9）。
// 使うファイルだけが include する。本体は UiWidgetsGg.cpp。

#include "editor/UiWidgets.h"

namespace dx12e::ui
{

// 範囲と書式つきの DragFloat3。旧テーマは素の ImGui::DragFloat3(id, v, speed, mn, mx, fmt) と同じ。mn == mx のとき範囲なし。
bool DragFloat3(const char* id, float v[3], float speed, float mn, float mx, const char* fmt,
                const char* unit = nullptr, uint8_t mixedMask = 0);

// ---- §4.17 / §5.3 モーダル窓の共通の入口 ----
// ImGui::BeginPopupModal の直接の呼び出しを src/editor・src/core の A の所有から無くすための唯一の入口（tests/inspector_raw_widgets_test が固定）。
// ConfirmModal も中でこれを使う。形が違う窓（名前入力・一覧・エディタ）は本文を呼び出し側に残したままこれで開く。
//   旧テーマ: 素の ImGui::BeginPopupModal と同じ（位置・幅・暗幕・フェードを足さない = 旧 UI のビット一致）。
//   Graphite: 上から modalTop・幅 modalMinW..modalMaxW・角・borderStrong、paletteIn でフェードイン、
//             暗幕は BeginOverlayScrim（scrimIn で最大・閉じて paletteOut で 0）。BeginModal の中だけ ImGui 自身の暗幕を透明にする。
// kind = Palette は位置・幅・見た目を呼び出し側（コマンドパレット）に任せ、暗幕（scrimPalette）だけを足す。
// 返り値が true のときだけ、本文のあとに EndModal() を呼ぶ（BeginPopupModal と同じ）。閉じた後のフェードは次フレーム以降も内部で描く。
enum class ModalKind : uint8_t { Dialog, Palette };
bool BeginModal(const char* id, ImGuiWindowFlags flags = 0, ModalKind kind = ModalKind::Dialog);
inline void EndModal() { ImGui::EndPopup(); }
// いま描いている暗幕の濃さの係数（0..1。1 = トークンの最大。UI テスト ui_confirm_modal_scrim が読む）。
float ModalScrimFactor();
// 毎フレーム 1 回（EditorLayer::Render が呼ぶ）。モーダルが閉じた後の暗幕を paletteOut で 0 まで落とす。
void ModalScrimTick();

// 暗幕の上に再生枠を描き直すための矩形（GG §2 09「暗くしない。暗幕より上に描く」）。EditorLayer が毎フレーム渡す。valid=false で描かない。
void SetPlayFrameForScrim(bool valid, ImVec2 mn, ImVec2 mx, bool paused);

// ---- 確認ダイアログの語彙の部品（ConfirmModal に収まらない形の窓用: 本文が動的・ボタンが 3 つ以上など）----
// どれも旧テーマでは何もしない（旧ダイアログのビット一致）。本文とボタンは呼び出し側に残す。
void ConfirmHeader(const char* title, bool destructive);   // 窓の先頭で。Graphite: 太字の題（破壊的は △）+ 主尺
void ConfirmFooterHint();                                  // 区切り線のあと、ボタンの前で。Graphite: 「Esc キャンセル · Tab 移動」
void ConfirmSafeFocus();                                   // 取り消しボタンの直後で。Graphite: 取り消しに初期フォーカス（破壊的な確認用）

}  // namespace dx12e::ui
