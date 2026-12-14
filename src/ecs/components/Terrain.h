#pragma once

// 旧 ecs/Components.h の 554-635 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// --- ハイトフィールド地形（山を作る道具。Unity Terrain / UE Landscape と同じ方式）---
//
// 描画は「普通の Mesh を持つ普通のエンティティ」として行う（MeshRenderer に CPU 生成の
// メッシュを載せる）。これで描画リスト構築・カリング・影・ピッキング・マテリアル割当が
// 全部そのまま乗る。コリジョンは Jolt の HeightFieldShape（PhysicsSystem::RegisterBody が
// この部品を見て作る）＝同じ高さ配列を見るので、彫れば当たり判定も自動で追従する。
//
// 高さ配列そのものはシーン JSON に入れない（解像度 256 で 6 万要素＝JSON が破綻する）。
// assets/terrain/<name>.hf にバイナリで置き、ここはパスだけを持つ（読み込みは vfs 経由）。
inline constexpr const char* kTerrainMeshMarker = "__terrain__";

struct Terrain
{
    u32  resolution = 128;       // 1 辺のサンプル数。HeightField::NormalizeResolution で 4 の倍数へ丸まる
    f32  worldSize  = 200.0f;    // 1 辺のワールド長(m)。セル幅 = worldSize/(resolution-1)
    f32  maxHeight  = 200.0f;    // ブラシの高さクランプ上限（±この値）
    std::string heightmapPath;   // assets 相対（例 "terrain/Terrain.hf"）。空 = 未保存（平坦で復元）
    f32  uvScale    = 24.0f;     // 地形全体で UV が何回繰り返すか（タイリングテクスチャ用）
    DirectX::XMFLOAT4 color{0.42f, 0.50f, 0.32f, 1.0f};  // 頂点色（マテリアル未割当時の見た目）

    // ---- テクスチャスプラット（4 レイヤー）----
    // ★layerSetPath が空なら従来経路（Forward.hlsl + .dxmat / 頂点色）へ落ちる＝完全後方互換。
    //   空でないときだけ地形専用 PSO（Terrain.hlsl）が選ばれる。
    std::string layerSetPath;      // assets 相対 ".terrainlayers"。空 = スプラットを使わない
    std::string splatPath;         // assets 相対 ".splat"。空 = 未保存
    f32  heightBlendDepth   = 0.2f;   // Mishkinis の depth（小さいほど境界がシャープ）
    f32  triplanarSharpness = 4.0f;   // トライプラナー重みの指数
    // bit0=triplanar bit1=POM bit2=macro bit3=distTiling。既定: トライプラナー/マクロ/距離タイリング ON
    u32  terrainMatFlags    = 0x0Du;
    f32  macroScale         = 90.0f;  // マクロバリエーションの周期(m)
    f32  macroStrength      = 0.45f;
    f32  distTilingStart    = 40.0f;  // ここから遠距離タイリングへブレンドし始める(m)
    f32  distTilingFarScale = 7.0f;   // 遠距離側は 1/この値のタイリング（粗くする）
    f32  normalStrength     = 1.0f;
    f32  pomHeightScale     = 0.05f;  // POM の高さ(m)。★配線は完成している
                                      //   （ApplicationRender.cpp:445 → Terrain.hlsl:67,409）。
                                      //   「効かない」のではなく POM 自体が既定 OFF なだけ
    f32  pomFadeStart       = 8.0f;
    f32  pomFadeEnd         = 25.0f;
    u32  pomMaxSteps        = 24;
    u32  splatResolution    = 512;    // .splat の 1 辺（2 のべき乗へ丸まる）

    // ---- ランタイム専有（非シリアライズ・meta 未登録）----
    // 高さ配列の実体。描画メッシュ生成・コリジョン・ブラシが同じインスタンスを見る。
    std::shared_ptr<HeightField> _hf;
    // スプラット重みの実体（4 レイヤー RGBA8）。描画とペイントが同じインスタンスを見る。
    std::shared_ptr<TerrainSplatMap> _splat;
    bool _splatNeedsSave = false;  // .splat を書き出す必要がある（TerrainPanel が消化）
    bool _meshDirty     = false;   // 高さが変わった → メッシュを作り直す
    bool _colliderDirty = false;   // 高さが変わった → 物理形状を作り直す（Play 中の追従用）
    // 高さが変わった → .hf を書き出す必要がある。高さ配列はシーン JSON に入らないので、
    // これを消化しないと Play→Stop のシーン再構築で「保存済みの .hf」まで彫った内容が
    // 巻き戻ってしまう（TerrainPanel がストローク終了時に消化して自動保存する）。
    bool _needsSave     = false;
    // 直近の変更で汚れたグリッド矩形（メッシュ部分更新用。x1 < x0 なら無効＝全面扱いしない）
    i32 _dirtyX0 = 0, _dirtyZ0 = 0, _dirtyX1 = -1, _dirtyZ1 = -1;

    void MarkDirty(i32 x0, i32 z0, i32 x1, i32 z1)
    {
        if (x1 < x0 || z1 < z0) return;
        if (_dirtyX1 < _dirtyX0 || _dirtyZ1 < _dirtyZ0)
        {
            _dirtyX0 = x0; _dirtyZ0 = z0; _dirtyX1 = x1; _dirtyZ1 = z1;
        }
        else
        {
            if (x0 < _dirtyX0) _dirtyX0 = x0;
            if (z0 < _dirtyZ0) _dirtyZ0 = z0;
            if (x1 > _dirtyX1) _dirtyX1 = x1;
            if (z1 > _dirtyZ1) _dirtyZ1 = z1;
        }
        _meshDirty     = true;
        _colliderDirty = true;
        _needsSave     = true;
    }

    void ClearDirtyRect() { _dirtyX0 = 0; _dirtyZ0 = 0; _dirtyX1 = -1; _dirtyZ1 = -1; }

    // 見た目だけ（頂点色 / UV タイリング）の変更。高さは動いていないので、
    // .hf の保存も物理形状の作り直しも要らない（矩形無効 = 全面再構築）。
    void MarkVisualDirty() { ClearDirtyRect(); _meshDirty = true; }
};

} // namespace dx12e
