#pragma once
// EditorIconsFeature（W2-A6 / RM-W2B2）: ビューポートのアイコン（SDF）と補助線（幅つき AA）を、ポスト後のバックバッファへ重ねる IRenderFeature。
//   Stage::EditorOverlay の帯 kEditorOverlay_A（グリッド 300、アイコン 310、補助線 320）。1 つの機能が補助線 → アイコンの順に描くので、帯は 310 を使う。
//   登録は renderer/FeatureList.inc の lane-A:av。Name() = "EditorIcons"（ApplicationRender.cpp の RQ-C4 が名前で見つけ、旧の EditorIconRenderer の直接の呼び出しを止める）。
//   描くかどうか・元のレジストリは AppAccess::EditorIconsFrame（Application の状態）から毎フレーム読む。描画の本体は EditorIconsDraw。
#include <memory>

namespace dx12e
{
struct IRenderFeature;
std::unique_ptr<IRenderFeature> MakeEditorIconsFeature();
} // namespace dx12e
