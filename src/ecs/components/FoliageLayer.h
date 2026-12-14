#pragma once

// 旧 ecs/Components.h の 1296-1356 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// 植生（F1）。1 コンポーネント = N 個（最大 数百万）のインスタンス。エンティティにしない（10 万個をエンティティで持つと
// 描画リスト・ヒエラルキー・シーン JSON・物理が破綻する）。GPU カリング + ExecuteIndirect で描く（renderer/foliage/）。
//   ・インスタンスの実体は .dxfoliage（32B/個のバイナリ。シーン JSON には直書きしない）。instancePath が空 = 未保存（メモリ上のみ）。
//   ・種別（variant 0..3）ごとに LOD0..3 のモデルを持つ。書き方は「;」区切り: "tree_lod0.glb;tree_lod1.glb;tree_lod2.glb"（assets 相対）。
//   ・座標はこのエンティティのローカル空間（Transform でワールドへ。回転 / スケールも効く）。
//   ・風はシーンの SceneWind（Scene::GetWind）+ ここの windBend / windFlutter。頂点色の規約は shaders/foliage/FoliageWind.hlsli。
//   ・影は近距離の LOD だけ（castShadow / shadowDistance / shadowMaxLod）。遠距離は影を落とさない。
// ★このコンポーネントを 1 つも持たないシーンは、描画も確保も 1 バイトも変わらない（既定 OFF と同じ契約）。
namespace foliage { struct FoliageInstanceSet; }   // renderer/foliage/FoliageTypes.h（実体。コピーオンライトで共有する）
struct FoliageLayer
{
    // ---- インスタンス ----
    std::string instancePath;                 // assets 相対の .dxfoliage。空 = 未保存
    // ---- モデル（種別ごとの LOD チェーン。「;」区切り、LOD0 が最も詳細）----
    std::string variant0;
    std::string variant1;
    std::string variant2;
    std::string variant3;
    // ---- 距離（m）----
    f32  lodDist0     = 25.0f;                // LOD0 → LOD1 の切替距離
    f32  lodDist1     = 60.0f;                // LOD1 → LOD2
    f32  lodDist2     = 120.0f;               // LOD2 → LOD3
    f32  cullDistance = 250.0f;               // これより遠くは描かない
    f32  thinStart    = 0.6f;                 // cullDistance のこの割合から密度を落とし始める（0..1）
    f32  lodFade      = 0.10f;                // 切替距離 ±この割合の帯でスクリーンドアのクロスフェード（0 でオフ）
    // ---- 影 ----
    bool castShadow     = true;
    f32  shadowDistance = 60.0f;              // 影を落とす最大距離（カメラから）
    i32  shadowMaxLod   = 1;                  // この LOD まで影を落とす（遠い LOD は落とさない）
    // ---- 見た目 ----
    DirectX::XMFLOAT3 tint{1.0f, 1.0f, 1.0f}; // レイヤー全体の色（インスタンスごとの色ばらつきに掛かる）
    f32  aoStrength   = 1.0f;                 // 頂点色 A（焼き込み AO）の効き 0..1
    // ---- 風 ----
    bool windEnabled  = true;
    f32  windBend     = 1.0f;                 // 幹の曲げの強さ（1 = 標準）
    f32  windFlutter  = 0.0f;                 // 葉のはばたきの振幅 m（頂点色 R の重みで効く。0 でオフ）
    f32  windBendExp  = 2.0f;                 // 高さに対する曲がり方の指数（大きいほど先端だけ曲がる）
    // ---- カリング ----
    bool hzbCulling   = true;                 // 前フレームの HZB による遮蔽カリング（Hi-Z が使える時だけ）
    u32  maxVisible   = 131072;               // list（LOD ごと）の容量。超えた分は描かれない（統計に overflow が出る）
    bool enabled      = true;

    // ---- ランタイム専有（非シリアライズ・meta 未登録）----
    // インスタンスの実体。コピーオンライト: 編集は新しい FoliageInstanceSet を作って差し替える
    // （エンティティ複製で同じ実体を共有していても、片方の編集がもう片方へ漏れない。undo は古いポインタへ戻すだけ）。
    std::shared_ptr<foliage::FoliageInstanceSet> _set;
    bool _loadTried  = false;                 // instancePath の読込を試したか（毎フレームの再読込を防ぐ）
    bool _needsSave  = false;                 // .dxfoliage を書き出す必要がある（シーン保存 / MCP が消化）
    const void* _diskSet = nullptr;           // ディスク（.dxfoliage）と一致している実体のポインタ。_set と違えば書き出しが要る（Undo / Redo が古い実体へ戻したとき）

    // 永続フィールド + 実体のポインタが同じなら true（Inspector の Undo が「変わっていない」を正しく判定するため。std::string を含むので memcmp は使えない）
    bool operator==(const FoliageLayer& o) const
    {
        return instancePath == o.instancePath && variant0 == o.variant0 && variant1 == o.variant1 && variant2 == o.variant2 && variant3 == o.variant3
            && lodDist0 == o.lodDist0 && lodDist1 == o.lodDist1 && lodDist2 == o.lodDist2 && cullDistance == o.cullDistance
            && thinStart == o.thinStart && lodFade == o.lodFade && castShadow == o.castShadow && shadowDistance == o.shadowDistance
            && shadowMaxLod == o.shadowMaxLod && tint.x == o.tint.x && tint.y == o.tint.y && tint.z == o.tint.z && aoStrength == o.aoStrength
            && windEnabled == o.windEnabled && windBend == o.windBend && windFlutter == o.windFlutter && windBendExp == o.windBendExp
            && hzbCulling == o.hzbCulling && maxVisible == o.maxVisible && enabled == o.enabled && _set.get() == o._set.get();
    }
};

} // namespace dx12e
