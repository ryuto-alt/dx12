#pragma once
// EditorGridFeature（W2-A5 / RM-W2B1）: ビューポートの床グリッドを、ポスト後のバックバッファへ重ねる IRenderFeature。
//   Stage::EditorOverlay の帯 kEditorOverlay_A（グリッドは 300）。登録は renderer/FeatureList.inc の lane-A:av。
//   描くかどうかと色・間隔は AppAccess::EditorGridFrame（Application の状態）から毎フレーム読む。
//   描画の本体は EditorGridDraw（Application に依存しない）。
#include <memory>

namespace dx12e
{
struct IRenderFeature;
std::unique_ptr<IRenderFeature> MakeEditorGridFeature();
} // namespace dx12e
