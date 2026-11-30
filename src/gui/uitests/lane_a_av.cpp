// UI テストのレーン A（AV）の本体。宣言は gui/UiTestHarnessShared.h の lane-A:decl、
// 登録は gui/UiTestHarness.cpp の kTests の lane-A ブロック。
#include "gui/UiTestHarnessShared.h"

#include "core/Application.h"
#include "core/AppAccess.h"
#include "editor/EditorContext.h"
#include "editor/viewport/GridFrame.h"
#include "editor/panels/UndoHistoryPanel.h"
#include "ecs/Components.h"
#include "scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_te_context.h>
#include <imgui_te_engine.h>
#pragma warning(pop)

namespace dx12e
{
namespace uitest
{

// W2-A5: 床グリッドの後段（EditorOverlay）が、エディタでは描き、設定 OFF・Play 中・旧の経路では描かない/担当しない。
// 線の画素数（TAA ON / OFF の差 5% 以内・BUG-44）は tests/editor_grid/grid_overlay.mjs が実機の撮影で測る。
void T_GridOverlay(ImGuiTestContext* ctx)
{
    EditorContext* ed  = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr);
    if (!ed || !app) return;

    editorgrid::GridFrameInputs f;
    const bool origEnabled = ed->vpPrefs.grid.enabled;
    const bool origLegacy  = AppAccess::EditorGridLegacy();
    AppAccess::EditorGridSetLegacy(false);
    ed->vpPrefs.grid.enabled = true;
    ctx->Yield(4);

    LogStep(ctx, "エディタ・設定 ON: 後段のグリッドを描く");
    IM_CHECK(AppAccess::EditorGridOverlayActive(*app));
    if (!AppAccess::EditorGridFrame(f))
    {
        IM_ERRORF("Frame=false legacy=%d mode=%d vpEnabled=%d", (int)AppAccess::EditorGridLegacy(), (int)app->GetEngineMode(), (int)ed->vpPrefs.grid.enabled);
        return;
    }
    IM_CHECK(f.draw);

    LogStep(ctx, "設定 OFF: 担当のまま描かない");
    ed->vpPrefs.grid.enabled = false;
    IM_CHECK(AppAccess::EditorGridFrame(f));
    IM_CHECK(!f.draw);
    ed->vpPrefs.grid.enabled = true;

    LogStep(ctx, "Play 中: 描かない");
    app->RequestMode(Application::EngineMode::Playing);
    for (int i = 0; i < 300 && app->GetEngineMode() != Application::EngineMode::Playing; ++i) ctx->Yield();
    ctx->Yield(6);
    IM_CHECK(AppAccess::EditorGridFrame(f));
    IM_CHECK(!f.draw);
    app->RequestMode(Application::EngineMode::Editor);
    for (int i = 0; i < 300 && app->GetEngineMode() != Application::EngineMode::Editor; ++i) ctx->Yield();
    ctx->Yield(6);

    LogStep(ctx, "旧の経路（A/B）: 後段は担当しない");
    AppAccess::EditorGridSetLegacy(true);
    IM_CHECK(!AppAccess::EditorGridOverlayActive(*app));
    IM_CHECK(!AppAccess::EditorGridFrame(f));

    AppAccess::EditorGridSetLegacy(origLegacy);
    ed->vpPrefs.grid.enabled = origEnabled;
    ctx->Yield(4);
}

// W2-A4 / EC-05: Undo 履歴の窓。物体を 6 回動かす → 窓で 2 番目をダブルクリック → Transform が 2 回目の値 →
// 最新をダブルクリックで元（6 回目の値）へ戻る。AI の項目（内訳つき）と検索も見る。
// JumpTo はフレーム境界で実行される（窓は要求を置くだけ）ので、結果は数フレーム待って読む。
void T_UndoHistoryJump(ImGuiTestContext* ctx)
{
    EditorContext* ed  = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr);
    if (!ed || !app) return;
    Scene* scene = app->GetScene();
    IM_CHECK(scene != nullptr);
    if (!scene) return;
    auto& reg = scene->GetRegistry();

    LogStep(ctx, "物体を作って履歴を空にし、6 回動かす（x = 1..6）");
    std::vector<entt::entity> known;
    for (auto e : reg.view<NameTag>()) known.push_back(e);
    AddEntity(ctx, "Box");
    entt::entity box = entt::null;
    for (auto e : reg.view<NameTag>())
        if (std::find(known.begin(), known.end(), e) == known.end()) box = e;
    IM_CHECK(box != entt::null && reg.all_of<Transform>(box));
    if (box == entt::null || !reg.all_of<Transform>(box)) return;
    ed->ClearSelection();
    ed->undoSystem.Clear();
    ResetUndoHistoryPanelForTest();
    auto move = [&](float x) {
        const Transform before = reg.get<Transform>(box);
        Transform after = before;
        after.position.x = x;
        reg.get<Transform>(box) = after;
        ed->undoSystem.PushCommand(std::make_unique<TransformCommand>(&reg, box, before, after));
    };
    for (int i = 1; i <= 6; ++i) move(static_cast<float>(i));
    IM_CHECK(ed->undoSystem.UndoDepth() == 6);

    const char* kWinRef = "//Undo 履歴###UndoHistory";
    const ImGuiID win = OpenToolWindow(ctx, &EditorContext::showUndoHistory, kWinRef);
    IM_CHECK(win != 0);
    if (win == 0) return;
    ctx->Yield(4);
    const ImGuiID list = ChildWindowId(ctx, "//Undo 履歴###UndoHistory/##undoList");
    IM_CHECK(list != 0);
    if (list == 0) return;
    ctx->SetRef(list);

    LogStep(ctx, "同名 6 件は「Transform ×6」の 1 行（初期状態 + まとめた行 = 2 行）。開くと 1 件ずつ");
    IM_CHECK(UndoHistoryPanelRowCountForTest() == 2);
    IM_CHECK(ItemExistsIn(ctx, list, "g0/##r"));
    ctx->ItemClick("g0/##c");
    ctx->Yield(3);
    IM_CHECK(UndoHistoryPanelRowCountForTest() == 8);   // 初期状態 + 開いた行 + 6 件

    auto waitDepth = [&](size_t want) {
        for (int i = 0; i < 90 && ed->undoSystem.UndoDepth() != want; ++i) ctx->Yield(1);
        ctx->Yield(2);
        return ed->undoSystem.UndoDepth() == want;
    };

    LogStep(ctx, "2 番目（通し番号 1）をダブルクリック → x = 2");
    ctx->ItemDoubleClick("e1/##r");
    IM_CHECK(waitDepth(2));
    IM_CHECK(ed->undoSystem.RedoDepth() == 4);
    IM_CHECK(std::fabs(reg.get<Transform>(box).position.x - 2.0f) < 1e-4f);

    LogStep(ctx, "redo 側の最新（まとめた行 = 最後の 1 件）をダブルクリック → x = 6 に戻る");
    ctx->SetRef(list);
    ctx->ItemDoubleClick("g2/##r");
    IM_CHECK(waitDepth(6));
    IM_CHECK(ed->undoSystem.RedoDepth() == 0);
    IM_CHECK(std::fabs(reg.get<Transform>(box).position.x - 6.0f) < 1e-4f);

    LogStep(ctx, "「初期状態」のダブルクリックで全部戻る（x は動かす前の値）");
    ctx->SetRef(list);
    ctx->ItemDoubleClick("origin/##r");
    IM_CHECK(waitDepth(0));
    IM_CHECK(ed->undoSystem.RedoDepth() == 6);
    IM_CHECK(std::fabs(reg.get<Transform>(box).position.x - 6.0f) > 0.5f);

    LogStep(ctx, "履歴を空にしても窓は落ちない（Play の開始・停止で Clear される経路）。空の表示");
    ed->undoSystem.Clear();
    ctx->Yield(4);
    IM_CHECK(UndoHistoryPanelRowCountForTest() == 1);   // 初期状態の行だけ
    ed->undoSystem.Clear();
    ctx->Yield(2);

    LogStep(ctx, "AI の項目: 内訳 3 件。開くと中身（Transform ×3）が出る。検索で絞る");
    {
        auto ai = std::make_unique<AiUndoEntry>("AI: set_many");
        for (int i = 0; i < 3; ++i)
        {
            const Transform t = reg.get<Transform>(box);
            ai->Add(std::make_unique<TransformCommand>(&reg, box, t, t));
        }
        ed->undoSystem.PushUncaptured(std::move(ai));
    }
    ed->undoSystem.PushCommand(std::make_unique<TransformCommand>(&reg, box, reg.get<Transform>(box), reg.get<Transform>(box)));
    ctx->Yield(4);
    ctx->SetRef(list);
    IM_CHECK(UndoHistoryPanelRowCountForTest() == 3);   // 初期状態 + AI + 人の Transform
    IM_CHECK(ItemExistsIn(ctx, list, "e0/##c"));         // AI の項目は開ける
    IM_CHECK(!ItemExistsIn(ctx, list, "e1/##c"));        // 単独のコマンドは開けない
    ctx->ItemClick("e0/##c");
    ctx->Yield(3);
    IM_CHECK(UndoHistoryPanelRowCountForTest() == 4);   // + 中身の 1 行（Transform ×3）
    ctx->SetRef(win);
    ctx->ItemInputValue("**/##undoSearch", "AI");
    ctx->Yield(3);
    IM_CHECK(UndoHistoryPanelRowCountForTest() == 2);   // AI の項目 + その中身
    ctx->ItemInputValue("**/##undoSearch", "");
    ctx->Yield(3);

    LogStep(ctx, "窓を開いたまま Play → Stop（履歴が整理される）→ 履歴を空にしても落ちない");
    app->RequestMode(Application::EngineMode::Playing);
    for (int i = 0; i < 300 && app->GetEngineMode() != Application::EngineMode::Playing; ++i) ctx->Yield();
    ctx->Yield(6);
    app->RequestMode(Application::EngineMode::Editor);
    for (int i = 0; i < 300 && app->GetEngineMode() != Application::EngineMode::Editor; ++i) ctx->Yield();
    ctx->Yield(6);
    ed->undoSystem.Clear();
    ctx->Yield(4);
    IM_CHECK(UndoHistoryPanelRowCountForTest() == 1);   // 初期状態の行だけ

    LogStep(ctx, "後片付け");
    ed->undoSystem.Clear();
    ResetUndoHistoryPanelForTest();
    CloseToolWindow(ctx, &EditorContext::showUndoHistory);
}

} // namespace uitest
} // namespace dx12e
