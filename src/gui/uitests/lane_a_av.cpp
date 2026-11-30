// UI テストのレーン A（AV）の本体。宣言は gui/UiTestHarnessShared.h の lane-A:decl、
// 登録は gui/UiTestHarness.cpp の kTests の lane-A ブロック。
#include "gui/UiTestHarnessShared.h"

#include "core/Application.h"
#include "core/AppAccess.h"
#include "editor/EditorContext.h"
#include "editor/viewport/GridFrame.h"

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

} // namespace uitest
} // namespace dx12e
