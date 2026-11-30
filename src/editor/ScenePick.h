#pragma once

// シーンビューの精密ピッキング（レイキャスト）。SceneViewPanel のメンバに一切依存しない
// 自由関数なので、エディタの左クリック選択・マテリアル D&D・右クリックメニューだけでなく
// MCP 側からも同じ結果を得られる。
//
// 2 段構え:
//   1) ブロードフェーズ … Application の描画リスト(DrawItem)を借りて レイ vs バウンディング球。
//      ワールド行列も球も構築済みなので ComputeWorldMatrix の呼び直しがゼロになる（本命の高速化）。
//   2) ナローフェーズ  … 候補を近い順に、サブメッシュ単位で
//      「ワールド行列(+meshNodeTransforms)の逆行列でレイをローカルへ → メッシュAABB → 三角形」。
//
// 戻り値は距離(t)の昇順。単一選択は先頭を使い、重なりの循環選択は 2 番目以降へ進む。

#include <functional>
#include <vector>
#include <entt/entt.hpp>
#include <DirectXMath.h>
#include "core/Types.h"
#include "renderer/DrawItem.h"

namespace dx12e
{

class Camera;

struct ScenePickHit
{
    entt::entity      entity       = entt::null;
    u32               submeshIndex = 0;       // MeshRenderer::meshes[] のインデックス
    f32               distance     = 0.0f;    // レイ原点(near平面)からのワールド距離
    DirectX::XMFLOAT3 worldPos{0.0f, 0.0f, 0.0f};
    DirectX::XMFLOAT3 worldNormal{0.0f, 1.0f, 0.0f};
    // MeshRenderer を持たない Light/Camera/Empty のアイコンヒット
    // （三角形ではなくスクリーン上のピクセル半径で判定したもの）。
    bool              isIcon       = false;
    // インスタンス群（InstanceGroup）のどのインスタンスに当たったか。kNoInstance = 普通のエンティティ。
    // entity は群のエンティティ。world はそのインスタンスのワールド行列で判定済み。
    u32               instanceIndex = kNoInstance;
};

// アイコンの光輪の半径（論理 px）と当たりの余裕（物理 px）。ビューポートのアイコンの見た目（光輪・ホバーの縁・選択の輪。
// shaders/editor/IconSdf.hlsl / editor/viewport/EditorIconsDraw.h の kHaloRadiusLogical と同じ値）とピッキングの両方が
// この 1 組から出る（W2-A6）。当たりの半径 = 光輪の半径 × DPI ＋ 余裕。
inline constexpr f32 kIconHaloRadiusLogical = 13.0f;
inline constexpr f32 kIconPickMarginPx      = 2.0f;
inline constexpr f32 IconPickRadiusPx(f32 dpiScale) { return kIconHaloRadiusLogical * dpiScale + kIconPickMarginPx; }

struct ScenePickOptions
{
    // false にすると MeshRenderer 持ちだけを対象にする（マテリアル D&D / テクスチャメニュー用。
    // アイコンやワールドスプライトを拾わない）。
    bool includeNonMesh  = true;
    // 三角形単位の精密判定。false ならメッシュ AABB 止まり（軽い代わりに従来どおり大雑把）。
    bool trianglePrecise = true;
    // アイコン(Light/Camera/Empty)のスクリーン当たり半径(物理 px)。アイコンは一定スクリーンサイズの
    // ビルボードなので、当たりもスクリーン基準にするのが正しい。既定は DPI 1.0 の値。DPI を掛けた値は
    // IconPickRadiusPx(theme::Scale()) を直接入れる（ui::Px を通さない。余裕の 2px は倍率に比例させない）。
    f32  iconPixelRadius = IconPickRadiusPx(1.0f);
    // ナローフェーズに掛けるブロードフェーズ候補の上限（病的なシーンでの最悪時間の歯止め）。
    u32  maxCandidates   = 64;
};

// スクリーン座標 → ワールドレイ。クリップ空間の near/far をアンプロジェクトするので
// 透視でも正射でも正しい（正射をカメラ位置基準で作ると平行レイにならず破綻する）。
// outDir は正規化済み。
void ScreenRay(const Camera& camera,
               f32 vpX, f32 vpY, f32 vpW, f32 vpH,
               f32 screenX, f32 screenY,
               DirectX::XMFLOAT3& outOrigin, DirectX::XMFLOAT3& outDir);

// screenX/screenY からレイを飛ばし、ヒットを距離昇順で返す（ヒット無しなら空）。
// drawItems が null / 空なら entt を直接走査するフォールバックに落ちる（描画リストがまだ
// 構築されていない初回フレームやヘッドレス経路向け。結果は同じ、速度だけが違う）。
std::vector<ScenePickHit> RaycastScene(entt::registry& reg,
                                       const std::vector<DrawItem>* drawItems,
                                       const Camera& camera,
                                       f32 vpX, f32 vpY, f32 vpW, f32 vpH,
                                       f32 screenX, f32 screenY,
                                       const ScenePickOptions& opt = ScenePickOptions{});

// ワールド空間のレイ版。上と【同じブロード/ナローフェーズ】を通るので結果の意味は完全に一致する
// （MCP の dx12_raycast_precise / dx12_snap_to_ground の接地計算がこれを使う）。
// カメラを取らないぶんアイコンとビルボードは対象外＝opt.includeNonMesh は無視される。
// direction は正規化されていなくてよい（内部で正規化するので distance は実距離）。
// maxDistance <= 0 で無制限。戻り値は距離(t)の昇順。
std::vector<ScenePickHit> RaycastSceneRay(entt::registry& reg,
                                          const std::vector<DrawItem>* drawItems,
                                          const DirectX::XMFLOAT3& origin,
                                          const DirectX::XMFLOAT3& direction,
                                          f32 maxDistance = 0.0f,
                                          const ScenePickOptions& opt = ScenePickOptions{});


// GPU 駆動のインスタンス群（4-3）: DrawItem へ展開していない群のインスタンスをブロードフェーズへ足すフック。
// fn(entity, world, 球の中心, 半径, インスタンス番号) を群の全インスタンスぶん呼ぶ関数を登録する（nullptr で解除）。
// ★全ピッキング経路（エディタのクリック / ホバー / MCP の pick・raycast_precise）が RaycastSceneMeshes を通るので、ここ 1 箇所で全部に効く。
using PickInstanceVisitor = std::function<void(entt::entity, const DirectX::XMFLOAT4X4&, const DirectX::XMFLOAT3&, f32, u32)>;
using PickExtraSource = std::function<void(const PickInstanceVisitor&)>;
void SetPickExtraSource(PickExtraSource src);

} // namespace dx12e
