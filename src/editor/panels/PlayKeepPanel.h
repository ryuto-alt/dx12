#pragma once

// ===== 「Play 中の変更を残しますか」モーダル（E1。編集の純ロジックは editor/PlayKeepCore.h）=====
// Stop のあと、Application が ctx.playKeep.modalOpen を立てる。一覧（エンティティ・部品・項目・編集前→Play 中の値・チェック）と
// 「残す」「捨てる」。残したものは 1 回の Undo で戻せる。Play 中に消えたもの・元のシーンに無いものは理由つきで灰色にして飛ばす。

namespace dx12e
{
class EditorContext;
class Scene;

// 毎フレーム 1 回（EditorLayer が呼ぶ）。modalOpen が立っていなければ何もしない。
void RenderPlayKeepModal(EditorContext& ctx, Scene* scene);

} // namespace dx12e
