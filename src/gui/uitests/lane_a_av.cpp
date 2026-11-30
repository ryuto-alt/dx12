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
#include "editor/ScenePick.h"
#include "editor/viewport/EditorIconsCollect.h"
#include "editor/viewport/SelectionMarks.h"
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

    LogStep(ctx, "100 行の描画: 空の履歴との差が 0.05ms（cpuScopeMs.editorUi への上乗せ）以内");
    {
        auto minRenderUs = [&]() {
            double best = 1e9;
            for (int i = 0; i < 40; ++i)
            {
                ctx->Yield(1);
                best = (std::min)(best, UndoHistoryPanelLastRenderUsForTest());
            }
            return best;
        };
        ed->undoSystem.Clear();
        ctx->Yield(4);
        const double emptyUs = minRenderUs();
        for (int i = 0; i < 100; ++i)
        {
            auto ai = std::make_unique<AiUndoEntry>("AI: bulk_" + std::to_string(i));   // 名前を変えて 100 行にする（同名はまとめられる）
            const Transform t = reg.get<Transform>(box);
            ai->Add(std::make_unique<TransformCommand>(&reg, box, t, t));
            ed->undoSystem.PushUncaptured(std::move(ai));
        }
        ctx->Yield(4);
        IM_CHECK(UndoHistoryPanelRowCountForTest() == 101);   // 初期状態 + 100 行
        const double fullUs = minRenderUs();
        ctx->LogInfo("undo_history 100 行の描画: 空 %.1f us / 100 行 %.1f us / 差 %.1f us（上限 50 us）", emptyUs, fullUs, fullUs - emptyUs);
        IM_CHECK(fullUs - emptyUs <= 50.0);
        ed->undoSystem.Clear();
        ctx->Yield(4);
    }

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

// W2-A7: 選択マーク（GG §5.4）の段。箱を選び、画面上の大きさを L / M / S / XS に合わせて、描くと決めた数を読む（selmarks::LastStats）。
//   L: トンボ 4・寸法線 1・札 1 / M: トンボ 4・札 1 / S: トンボ 4 だけ / XS: 輪郭だけ。±8 のヒステリシス。
//   5 個の複数選択: 「×5」の札 1 枚・寸法線なし。設定 OFF で 0。ゲームビュー（Play）で 0。
// 画素（黄の線 9 本以下・画素比 1.5% 以下・黄の面 0）は編集中の画面の黄の検査（G7）が撮影で測る。
void T_SelectionMarksTiers(ImGuiTestContext* ctx)
{
    using namespace DirectX;
    EditorContext* ed  = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr && app->GetScene() != nullptr);
    if (!ed || !app || !app->GetScene()) return;
    auto& reg = app->GetScene()->GetRegistry();
    const bool origMarks = ed->vpPrefs.selectionMarks;
    const size_t namesBefore = reg.storage<NameTag>().size();
    const size_t undoBefore = ed->undoSystem.UndoDepth();
    ed->vpPrefs.selectionMarks = true;
    ed->ClearSelection();
    ctx->Yield(2);

    auto spawn = [&]() -> entt::entity {
        PendingSpawnRequest r;
        r.modelPath = "__primitive_box__";
        ed->pendingSpawns.push_back(r);
        ctx->Yield(8);
        return ed->selectedEntity;
    };
    const entt::entity e0 = spawn();
    IM_CHECK(e0 != entt::null && reg.valid(e0) && reg.all_of<Transform>(e0));
    if (e0 == entt::null || !reg.valid(e0)) { ed->vpPrefs.selectionMarks = origMarks; return; }

    // 箱を視線の先に置き、外接矩形の短辺（論理 px）が target になるまで大きさを寄せる（透視なので 3 回ほど回す）。
    float scale = 1.0f;
    const auto place = [&](entt::entity e, float s, XMFLOAT3 off) {
        Transform& t = reg.get<Transform>(e);
        t.position = {ed->camPos.x + ed->camFwd.x * 12.0f + off.x, ed->camPos.y + ed->camFwd.y * 12.0f + off.y, ed->camPos.z + ed->camFwd.z * 12.0f + off.z};
        t.scale = {s, s, s};
    };
    const auto sizeTo = [&](float target, const std::function<void(float)>& apply) -> bool {
        for (int i = 0; i < 6; ++i)
        {
            apply(scale);
            ctx->Yield(3);
            const float cur = selmarks::LastStats().shortSideLogical;
            if (cur <= 1.0f) { scale *= 0.5f; continue; }
            if (std::fabs(cur - target) <= target * 0.02f) return true;
            scale *= target / cur;
        }
        return false;
    };
    const auto one = [&](float s) { place(e0, s, {0, 0, 0}); };

    struct Row { const char* name; float target; selmarks::Tier tier; int tombo, dim, label; };
    // 順に L → L のまま（98 は ヒステリシスで保つ）→ M → M のまま（98 < 104）→ L（110）→ M → S → XS
    const Row rows[] = {
        {"L（160）",           160.0f, selmarks::Tier::L,  4, 1, 1},
        {"L のまま（98 >= 88）", 98.0f,  selmarks::Tier::L,  4, 1, 1},
        {"M（70）",            70.0f,  selmarks::Tier::M,  4, 0, 1},
        {"M のまま（98 < 104）", 98.0f,  selmarks::Tier::M,  4, 0, 1},
        {"L（110 >= 104）",    110.0f, selmarks::Tier::L,  4, 1, 1},
        {"M（70）",            70.0f,  selmarks::Tier::M,  4, 0, 1},
        {"S（32）",            32.0f,  selmarks::Tier::S,  4, 0, 0},
        {"XS（8）",            8.0f,   selmarks::Tier::XS, 0, 0, 0},
    };
    for (const Row& r : rows)
    {
        LogStep(ctx, "段 %s", r.name);
        if (!sizeTo(r.target, one)) IM_ERRORF("%s: 画面上の大きさを %.0f に合わせられない（現在 %.1f）", r.name, static_cast<double>(r.target), static_cast<double>(selmarks::LastStats().shortSideLogical));
        const selmarks::Stats st = selmarks::LastStats();
        if (st.tier != r.tier) IM_ERRORF("%s: 段 %d（期待 %d）短辺 %.1f", r.name, static_cast<int>(st.tier), static_cast<int>(r.tier), static_cast<double>(st.shortSideLogical));
        if (st.tombo != r.tombo) IM_ERRORF("%s: トンボ %d 本（期待 %d）", r.name, st.tombo, r.tombo);
        if (st.dimLines != r.dim) IM_ERRORF("%s: 寸法線 %d 本（期待 %d）", r.name, st.dimLines, r.dim);
        if (st.dimLabels != r.label) IM_ERRORF("%s: 寸法の札 %d 枚（期待 %d）", r.name, st.dimLabels, r.label);
        IM_CHECK_EQ(st.countLabels, 0);
        IM_CHECK_EQ(st.nameLabels, 0);
        if (r.dim == 1) IM_CHECK_GT(st.dimLengthMeters, 0.0f);
    }

    LogStep(ctx, "設定 OFF（set_viewport_prefs {selectionMarks:false} と同じ）: 全部 0");
    scale = 1.0f;
    IM_CHECK(sizeTo(160.0f, one));
    IM_CHECK_EQ(selmarks::LastStats().tombo, 4);
    ed->vpPrefs.selectionMarks = false;
    ctx->Yield(3);
    {
        const selmarks::Stats st = selmarks::LastStats();
        IM_CHECK_EQ(st.tombo, 0); IM_CHECK_EQ(st.dimLines, 0); IM_CHECK_EQ(st.dimLabels, 0); IM_CHECK_EQ(st.countLabels, 0);
    }
    ed->vpPrefs.selectionMarks = true;

    LogStep(ctx, "複数選択（N = 5）: 「×5」の札が 1 枚・寸法線なし・トンボは 1 組");
    entt::entity group[5] = {e0};
    for (int i = 1; i < 5; ++i) group[i] = spawn();
    const XMFLOAT3 offs[5] = {{0, 0, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}};   // 倍率 s のとき s 倍の間隔（箱の大きさに比例）
    const auto groupApply = [&](float s) {
        for (int i = 0; i < 5; ++i) place(group[i], s, {offs[i].x * s * 1.5f, 0.0f, offs[i].z * s * 1.5f});
    };
    ed->Select(group[0]);
    for (int i = 1; i < 5; ++i) ed->AddToSelection(group[i]);
    scale = 1.0f;
    IM_CHECK(sizeTo(130.0f, groupApply));
    {
        const selmarks::Stats st = selmarks::LastStats();
        IM_CHECK_EQ(st.selected, 5);
        IM_CHECK_EQ(st.countLabels, 1);
        IM_CHECK_EQ(st.nameLabels, 1);
        IM_CHECK_EQ(st.dimLines, 0);
        IM_CHECK_EQ(st.dimLabels, 0);
        IM_CHECK_EQ(st.tombo, 4);
    }
    ed->vpPrefs.selectionMarks = true;

    LogStep(ctx, "ゲームビュー（Play）: 0 本");
    ed->Select(e0);
    scale = 1.0f;
    IM_CHECK(sizeTo(160.0f, one));
    IM_CHECK_EQ(selmarks::LastStats().tombo, 4);
    app->RequestMode(Application::EngineMode::Playing);
    for (int i = 0; i < 300 && app->GetEngineMode() != Application::EngineMode::Playing; ++i) ctx->Yield();
    ctx->Yield(8);
    {
        const selmarks::Stats st = selmarks::LastStats();
        IM_CHECK_EQ(st.tombo, 0); IM_CHECK_EQ(st.dimLines, 0); IM_CHECK_EQ(st.dimLabels, 0); IM_CHECK_EQ(st.countLabels, 0); IM_CHECK_EQ(st.nameLabels, 0);
    }
    app->RequestMode(Application::EngineMode::Editor);
    for (int i = 0; i < 300 && app->GetEngineMode() != Application::EngineMode::Editor; ++i) ctx->Yield();
    ctx->Yield(6);

    // 後始末: 作った箱を Undo で戻す（Play の前に積んだ分は Stop の復元の後も残る）
    ed->vpPrefs.selectionMarks = origMarks;
    auto& regNow = app->GetScene()->GetRegistry();   // Stop の復元でレジストリが作り直されていても引き直す
    for (int i = 0; i < 12 && ed->undoSystem.UndoDepth() > undoBefore; ++i)   // このテストが積んだ分だけ戻す（他のテストの履歴は触らない）
    {
        ed->undoSystem.Undo();
        ctx->Yield(4);
    }
    ctx->Yield(2);
    IM_CHECK_EQ(static_cast<int>(regNow.storage<NameTag>().size()), static_cast<int>(namesBefore));
}

} // namespace uitest
} // namespace dx12e
