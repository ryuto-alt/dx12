// UI テストのレーン A（AV）の本体。宣言は gui/UiTestHarnessShared.h の lane-A:decl、
// 登録は gui/UiTestHarness.cpp の kTests の lane-A ブロック。
#include "gui/UiTestHarnessShared.h"

#include "core/Application.h"
#include "core/AppAccess.h"
#include "editor/EditorContext.h"
#include "editor/viewport/GridFrame.h"
#include "editor/ScenePick.h"
#include "editor/viewport/EditorIconsCollect.h"
#include "ecs/Components.h"
#include "renderer/Camera.h"

#include <functional>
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

// W2-A6: ビューポートのアイコンのピッキング。全種類 × DPI 1.0 / 1.5 / 2.0 で、光輪の縁の 1px 内側のクリックで選べ、3px 外側では選べない。
// 見た目（光輪の半径 13 論理 px × DPI）とピッキング（+ 余裕 2px）は ScenePick.h の 1 組の定数から出る。ホバーの縁もこの半径で出ることも確かめる。
void T_ViewportIconPick(ImGuiTestContext* ctx)
{
    using namespace DirectX;
    EditorContext* ed = Editor();
    IM_CHECK(ed != nullptr);
    if (!ed) return;
    static_assert(editoricons::kHaloRadiusLogical == kIconHaloRadiusLogical, "見た目とピッキングの光輪の半径は同じ定数");

    entt::registry reg;
    struct Kind { const char* name; std::function<void(entt::entity)> add; };
    const std::vector<Kind> kinds = {
        {"ポイントライト", [&](entt::entity e) { reg.emplace<PointLight>(e); }},
        {"スポットライト", [&](entt::entity e) { reg.emplace<SpotLight>(e); }},
        {"平行光源",       [&](entt::entity e) { reg.emplace<DirectionalLight>(e); }},
        {"カメラ",         [&](entt::entity e) { reg.emplace<CameraComponent>(e); }},
        {"音源",           [&](entt::entity e) { reg.emplace<AudioSource>(e); }},
        {"パーティクル",   [&](entt::entity e) { reg.emplace<ParticleEmitter>(e); }},
        {"トリガー",       [&](entt::entity e) { reg.emplace<Trigger>(e); }},
        {"デカール",       [&](entt::entity e) { reg.emplace<DecalComponent>(e); }},
        {"反射プローブ",   [&](entt::entity e) { reg.emplace<ReflectionProbe>(e); }},
    };
    std::vector<entt::entity> ents;
    for (size_t i = 0; i < kinds.size(); ++i)
    {
        const entt::entity e = reg.create();
        Transform tf;
        tf.position = {(static_cast<float>(i) - 4.0f) * 1.4f, 0.0f, 0.0f};
        reg.emplace<Transform>(e, tf);
        kinds[i].add(e);
        ents.push_back(e);
    }
    // 描いた位置と当たりの位置のずれやすい 2 種: オフセット付きのトリガー・デカール（箱の上面ではなく原点が当たり）
    reg.get<Trigger>(ents[6]).offset = {0.0f, 2.0f, 0.5f};
    reg.get<Transform>(ents[7]).scale = {2.0f, 3.0f, 2.0f};

    Camera cam;
    cam.SetPerspective(XMConvertToRadians(60.0f), 1280.0f / 720.0f, 0.1f, 100.0f);
    cam.LookAt({0.0f, 0.0f, -8.0f}, {0.0f, 0.0f, 0.0f});
    const float vpX = 0.0f, vpY = 0.0f, vpW = 1280.0f, vpH = 720.0f;
    const XMMATRIX vp = cam.GetViewProjMatrix();

    for (float dpi : {1.0f, 1.5f, 2.0f})
    {
        LogStep(ctx, "倍率 %.1f", dpi);
        const float R = editoricons::kHaloRadiusLogical * dpi;       // 光輪の縁（物理 px）
        ScenePickOptions opt;
        opt.iconPixelRadius = IconPickRadiusPx(dpi);
        // 位置 → 画面
        std::vector<ImVec2> sp;
        for (entt::entity e : ents)
        {
            const XMFLOAT3 p = reg.get<Transform>(e).position;
            const XMVECTOR c = XMVector4Transform(XMVectorSet(p.x, p.y, p.z, 1.0f), vp);
            const float w = XMVectorGetW(c);
            sp.push_back(ImVec2(vpX + (XMVectorGetX(c) / w * 0.5f + 0.5f) * vpW, vpY + (0.5f - XMVectorGetY(c) / w * 0.5f) * vpH));
        }
        for (size_t i = 0; i < ents.size(); ++i)
        {
            const auto pick = [&](float dx) {
                const auto hits = RaycastScene(reg, nullptr, cam, vpX, vpY, vpW, vpH, sp[i].x + dx, sp[i].y, opt);
                return !hits.empty() && hits.front().entity == ents[i] && hits.front().isIcon;
            };
            if (!pick(R - 1.0f)) IM_ERRORF("%s DPI %.1f: 光輪の縁の 1px 内側で選べない", kinds[i].name, static_cast<double>(dpi));
            if (!pick(0.0f)) IM_ERRORF("%s DPI %.1f: 中心で選べない", kinds[i].name, static_cast<double>(dpi));
            if (pick(R + 3.0f)) IM_ERRORF("%s DPI %.1f: 光輪の縁の 3px 外側で選べてしまう", kinds[i].name, static_cast<double>(dpi));
        }

        // 見た目側: 集める処理が全種類ぶんのアイコンを出し、縁の 1px 内側でホバーが付き、3px 外側では付かない
        editoricons::CollectView cv;
        XMStoreFloat4x4(&cv.viewProj, vp);
        cv.camPos = {0.0f, 0.0f, -8.0f};
        cv.vpLeft = vpX; cv.vpTop = vpY; cv.vpW = vpW; cv.vpH = vpH; cv.dpi = dpi;
        for (float dx : {R - 1.0f, R + 3.0f})
        {
            cv.hasMouse = true; cv.mouseX = sp[3].x + dx; cv.mouseY = sp[3].y;
            std::vector<editoricons::IconInstance> icons; std::vector<editoricons::LineInstance> lines; editoricons::CollectStats st;
            editoricons::CollectIconsAndLines(reg, *ed, entt::null, cv, icons, lines, st);
            IM_CHECK_EQ(static_cast<int>(icons.size()), static_cast<int>(kinds.size()));
            const bool hovered = st.hovered == ents[3];
            if (dx < R) IM_CHECK(hovered); else IM_CHECK(!hovered);
        }

        // 描いたアイコンの中心 = ScenePick の当たりの位置（Transform 原点）。全エンティティで、集めたアイコンの中心が原点と一致する
        {
            cv.hasMouse = false;
            std::vector<editoricons::IconInstance> icons; std::vector<editoricons::LineInstance> lines; editoricons::CollectStats st;
            editoricons::CollectIconsAndLines(reg, *ed, entt::null, cv, icons, lines, st);
            for (size_t i = 0; i < ents.size(); ++i)
            {
                const XMFLOAT3 p = reg.get<Transform>(ents[i]).position;
                bool found = false;
                for (const auto& ic : icons)
                    if (std::fabs(ic.center[0] - p.x) < 1e-3f && std::fabs(ic.center[1] - p.y) < 1e-3f && std::fabs(ic.center[2] - p.z) < 1e-3f) { found = true; break; }
                if (!found) IM_ERRORF("%s DPI %.1f: 描いたアイコンの中心が当たりの位置（Transform 原点）とずれている", kinds[i].name, static_cast<double>(dpi));
            }
        }
    }
}

} // namespace uitest
} // namespace dx12e
