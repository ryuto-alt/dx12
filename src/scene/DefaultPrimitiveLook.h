#pragma once
// ===========================================================================
// 新しく作る箱・球・板の既定の材質（作成メニュー / MCP create_entity / 新規シーンの床と箱）。
//   Mesh の頂点色は白（反射率 1.0）で、現実に無い明るさ。自動露出が床の白に合わせて空と影を沈めるので、
//   作る経路だけで中間の灰色を付ける。
//   ★Scene::Spawn* の既定は変えない（シーンの読み込みが同じ関数で作り直すので、既存シーンの絵が変わる）。
//   ★値は MeshRenderer の従来の欄（colorTint / overrideRoughness）に書くだけ。保存の形式は変わらない。
// ===========================================================================
#include "core/Types.h"
#include "ecs/components/MeshRenderer.h"

namespace dx12e
{

struct PrimitiveLook
{
    f32 albedo;      // 反射率（リニア）
    f32 roughness;   // 0 未満 = 上書きしない（材質の値。材質の無いプリミティブは 0.5）
};

inline constexpr PrimitiveLook kDefaultPrimitiveLook{0.5f, -1.0f};   // 箱・球・板（粗さ 0.5 と F0 0.04 は描画側の既定のまま）
inline constexpr PrimitiveLook kNewSceneGroundLook{0.3f, 0.9f};      // 新規シーンの床。反射率は大気の地表（groundAlbedo 0.3）と同じ = 地平線の下とつながる
inline constexpr f32           kNewSceneGroundSize = 200.0f;         // 新規シーンの床の一辺[m]

inline void ApplyPrimitiveLook(MeshRenderer& mr, const PrimitiveLook& look = kDefaultPrimitiveLook)
{
    if (mr.instanced) return;   // 発光弾（Pfx*）の共有メッシュは色を別の経路で持つ
    mr.colorTint         = {look.albedo, look.albedo, look.albedo, 1.0f};
    mr.hasColorTint      = true;
    mr.instanceColor     = mr.colorTint;
    if (look.roughness >= 0.0f) mr.overrideRoughness = look.roughness;
}

// 新しい物に付けた既定の見た目を、材質やテクスチャを割り当てたときに外す（割り当ての直後に呼ぶ）。
//   灰色: 色テクスチャか .dxmat を貼ったら外す（貼った絵が半分の明るさにならないように）。自分で決めた色は残す。
//   床の粗さ: .dxmat か metalRoughness テクスチャを貼ったら外す（上書きは材質の値より優先され、テクスチャには係数として掛かる）。
//             色を自分で決めた後でも外す。既定と違う粗さは、自分で決めた値なので残す。
inline void ReleaseDefaultPrimitiveTint(MeshRenderer& mr)
{
    const auto any = [](const auto& slots) { for (const auto& s : slots) if (!s.empty()) return true; return false; };
    const bool material = any(mr.materialAsset);

    if ((material || any(mr.overrideMetalRoughnessTexture)) && mr.overrideRoughness == kNewSceneGroundLook.roughness)
        mr.overrideRoughness = -1.0f;

    const auto isGray = [&](f32 v) { return mr.colorTint.x == v && mr.colorTint.y == v && mr.colorTint.z == v; };
    if ((material || any(mr.overrideAlbedoTexture)) && mr.hasColorTint
        && (isGray(kDefaultPrimitiveLook.albedo) || isGray(kNewSceneGroundLook.albedo)))
    {
        mr.colorTint     = {1.0f, 1.0f, 1.0f, 1.0f};
        mr.hasColorTint  = false;
        mr.instanceColor = mr.colorTint;
    }
}

} // namespace dx12e
