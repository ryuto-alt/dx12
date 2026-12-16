#pragma once
// ===== UI v2 R3: 設定窓（エンジン設定・プロジェクト設定）=====
// 見本: identity/ui-v2/aplus/settings-engine.png / settings-project.png。
//   左: カテゴリのナビ（settings.* の大アイコン・件数・変更数）/ 上: 検索 / 中: 項目の行（ラベル・説明・コントロール・変更済みの印・既定に戻す）/
//   右: 変更した設定の一覧 / 下: 全部を既定に戻す・閉じる。
// 項目と動作は従来のエンジン設定（InspectorPanel::RenderEngineSettings）と同じ。並べ方と見た目だけを変える。
// ui.v2 が OFF のときは呼ばれない（従来の窓のまま）。

#include "core/Types.h"

namespace dx12e
{
class EditorContext;
class Camera;
class AudioSystem;
class PhysicsDebugRenderer;

namespace settingsv2
{

// 従来の RenderEngineSettings が受け取っていた参照。窓の中の項目が読み書きする。
struct Binds
{
    Camera* camera = nullptr;
    AudioSystem* audio = nullptr;
    PhysicsDebugRenderer* physics = nullptr;
    bool* physicsDebugDraw = nullptr;
    bool* useVsync = nullptr;
    i32* shadowQualityIndex = nullptr;
    u32* shadowMapSize = nullptr;
    bool* shadowMapDirty = nullptr;
    f32* cascadeSplitLambda = nullptr;
    f32* cascadeBlendBand = nullptr;
    bool* showCascadeDebug = nullptr;
};

// 窓を 1 枚描く（ctx.showEngineSettings が立っている間、毎フレーム）。窓名は従来と同じ "エンジン設定###エンジン設定"。
void Draw(EditorContext& ctx, const Binds& b);

// 設定窓を直近のフレームで描いたか。ビューポートの浮きパーツ（毎フレーム最前面へ出る）が、設定窓の上に被らないための判定。
bool Showing();

// 純ロジック（テスト用）: 検索語 q が label / desc / group のどれかに含まれるか（ASCII は大文字小文字を無視、空の q は常に true）。
bool Matches(const char* q, const char* label, const char* desc, const char* group);

} // namespace settingsv2
} // namespace dx12e
