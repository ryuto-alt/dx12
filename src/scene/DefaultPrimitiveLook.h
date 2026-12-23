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
    f32 roughness;
};

inline constexpr PrimitiveLook kDefaultPrimitiveLook{0.5f, 0.5f};    // 箱・球・板（F0 は材質の既定の 0.04）
inline constexpr PrimitiveLook kNewSceneGroundLook{0.3f, 0.9f};      // 新規シーンの床。反射率は大気の地表（groundAlbedo 0.3）と同じ = 地平線の下とつながる
inline constexpr f32           kNewSceneGroundSize = 200.0f;         // 新規シーンの床の一辺[m]

inline void ApplyPrimitiveLook(MeshRenderer& mr, const PrimitiveLook& look = kDefaultPrimitiveLook)
{
    if (mr.instanced) return;   // 発光弾（Pfx*）の共有メッシュは色を別の経路で持つ
    mr.colorTint         = {look.albedo, look.albedo, look.albedo, 1.0f};
    mr.hasColorTint      = true;
    mr.instanceColor     = mr.colorTint;
    mr.overrideRoughness = look.roughness;
}

// 既定の灰色のまま色テクスチャか材質アセットを貼ったら、灰色を外す（貼った絵が半分の明るさにならないように）。
// 自分で色を決めた物（既定と違う色）はそのまま。
inline void ReleaseDefaultPrimitiveTint(MeshRenderer& mr)
{
    const auto isGray = [&](f32 v) { return mr.colorTint.x == v && mr.colorTint.y == v && mr.colorTint.z == v; };
    if (!mr.hasColorTint || !(isGray(kDefaultPrimitiveLook.albedo) || isGray(kNewSceneGroundLook.albedo))) return;
    bool textured = false;
    for (const auto& s : mr.overrideAlbedoTexture) textured = textured || !s.empty();
    for (const auto& s : mr.materialAsset)         textured = textured || !s.empty();
    if (!textured) return;
    mr.colorTint     = {1.0f, 1.0f, 1.0f, 1.0f};
    mr.hasColorTint  = false;
    mr.instanceColor = mr.colorTint;
}

} // namespace dx12e
