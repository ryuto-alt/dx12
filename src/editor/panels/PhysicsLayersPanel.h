#pragma once
// ===========================================================================
// 物理のレイヤー編集（エンジン設定窓の「物理レイヤー」節）。名前 32 個 + 衝突行列（三角形のチェック表）。
//   ・正本は assets/physics_layers.json（physics/PhysicsLayersIo.h）。変更したらその場で原子的に保存する。
//   ・ImGui だけに依存する（EditorContext には触らない）。寸法は theme::Px、色は Graphite のトークン。
//   ・Inspector のレイヤー選択（LayerCombo）もここ。名前の無いレイヤーは "Layer 7" と出す。
// ===========================================================================
#include <string>

namespace dx12e::editor
{

// 節の中身を描く（見出しは呼び出し側）。変更があれば保存し、戻り値 = このフレームに保存した。
bool DrawPhysicsLayersEditor(const std::string& assetsDir);

// レイヤーのドロップダウン（Inspector 用）。layer は 0..31。変更されたら true。
// 名前のあるレイヤーを先に、続けて名前の無いレイヤーを出す。
bool LayerCombo(const char* label, int* layer);

} // namespace dx12e::editor
