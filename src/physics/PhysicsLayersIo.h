#pragma once

// assets/physics_layers.json の読み書き（レイヤー名 + 衝突しない組）。形式:
//   { "version": 1,
//     "layers": ["Default","Player","Enemy","Projectile","Trigger","IgnoreRaycast","", ...],   // 先頭から順に 0..31（足りない分は空の名前）
//     "noCollide": [[1,1],[3,3]] }                                                              // 衝突しない組（a <= b）。既定は空 = 全部衝突
// ファイルが無ければ既定のまま。壊れたキーは既定のまま残し、警告を errors へ積む。

#include <string>
#include <vector>

#include "physics/PhysicsLayers.h"

namespace dx12e::physlayers
{

// text を読んで out へ反映する。致命的に壊れている（JSON として読めない）ときだけ false（out は不変）。
bool ParseLayersJson(const std::string& text, LayerTable& out, std::vector<std::string>* warnings = nullptr);

// 既定のままなら "" ではなく既定の内容を返す（呼び出し側が IsDefault を見て書くかどうか決める）。
std::string SerializeLayersJson(const LayerTable& t);

// <assetsDir>/physics_layers.json を読む。ファイルが無ければ既定へ戻して true。
bool LoadLayersFile(const std::string& assetsDir, LayerTable& out, std::string* error = nullptr);
// 原子的に書く。既定のままでファイルも無ければ何も書かない（既存プロジェクトにファイルを増やさない）。
bool SaveLayersFile(const std::string& assetsDir, const LayerTable& t, std::string* error = nullptr);

} // namespace dx12e::physlayers
