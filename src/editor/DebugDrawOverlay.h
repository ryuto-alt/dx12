#pragma once

// ============================================================================
// D5: Lua の debug.text / debug.text2d をシーンビューへ重ねる（線は PhysicsDebugRenderer 側）。
// ImGui の背景ドローリストへ描くだけ（描画パイプラインには触らない＝スクショの絵は変わらない）。
// Play 中（一時停止中を含む）で、表示が ON のときだけ出る。
// ============================================================================

namespace dx12e
{
class Camera;
class EditorContext;

void DebugDrawOverlayFrame(EditorContext& ctx, Camera* camera);

} // namespace dx12e
