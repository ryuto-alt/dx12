#pragma once

// 旧 ecs/Components.h の 637-670 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// --- 任意メッシュの頂点スカルプト（洞窟・アーチ・岩みたいな異形を作る道具）---
//
// ハイトフィールド地形はオーバーハングが作れないので、そこはこっちが担当する。
// 地形とまったく同じ構図: 描画は「普通の Mesh を持つ普通のエンティティ」（MeshRenderer に
// CPU 生成メッシュを載せる）＝描画リスト構築・カリング・影・ピッキング・マテリアル割当が
// そのまま乗る。コリジョンは Jolt の MeshShape（PhysicsSystem::RegisterBody がこの部品を
// 見て作る）で、ストローク終了時に作り直す＝彫った形に当たり判定が追従する。
//
// 頂点配列そのものはシーン JSON に入れない（数万頂点で JSON が破綻する）。
// assets/sculpt/<name>.smsh にバイナリで置き、ここはパスだけを持つ（読み込みは vfs 経由）。
class SculptMeshData;   // terrain/SculptMesh.h（頂点配列 + 溶接/隣接 + ブラシの実体）
inline constexpr const char* kSculptMeshMarker = "__sculpt__";

struct SculptMesh
{
    std::string meshPath;        // assets 相対（例 "sculpt/Rock.smsh"）。空 = 未保存（素体で復元）
    f32  uvScale   = 1.0f;       // UV の倍率（.dxmat のタイリング用）
    bool collision = true;       // 彫った形の MeshShape コライダーを作るか
    DirectX::XMFLOAT4 color{0.72f, 0.70f, 0.66f, 1.0f};  // 頂点色（マテリアル未割当時の見た目）

    // ---- ランタイム専有（非シリアライズ・meta 未登録）----
    // 頂点配列の実体。描画メッシュ生成・コリジョン・ブラシが同じインスタンスを見る。
    std::shared_ptr<SculptMeshData> _data;
    bool _meshDirty     = false;   // 頂点が変わった → GPU の頂点バッファを送り直す
    bool _colliderDirty = false;   // 頂点が変わった → 物理形状を作り直す（ストローク終了時のみ）
    // 頂点配列はシーン JSON に入らないため、これを消化しないと Play→Stop のシーン再構築で
    // 彫った内容が「保存済みの .smsh」まで巻き戻ってしまう（SculptPanel が自動保存する）。
    bool _needsSave     = false;

    // 彫った（＝形が変わった）。コライダーの作り直しと .smsh 保存も要る。
    void MarkDirty()       { _meshDirty = true; _colliderDirty = true; _needsSave = true; }
    // 見た目だけ（頂点色 / UV）の変更。形は変わっていないので物理も保存も要らない。
    void MarkVisualDirty() { _meshDirty = true; }
};

} // namespace dx12e
