// UI テストのレーン A の本体。宣言は gui/UiTestHarnessShared.h の lane-A:decl、
// 登録は gui/UiTestHarness.cpp の kTests の lane-A ブロックに足す。
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include "gui/UiTestHarnessShared.h"

#include "core/Application.h"
#include "core/AppAccess.h"
#include "editor/viewport/IconsFrame.h"   // W2-A6: アイコンの数は EditorIconsFeature が報告する（AppAccess::EditorIconsLastStats）
#include "core/DpiScale.h"
#include "core/PathResolver.h"
#include "core/SceneBackup.h"
#include "core/SafeRemove.h"
#include "core/Logger.h"
#include "core/VirtualGuard.h"
#include "editor/panels/ConsolePanel.h"
#include "project/ProjectManager.h"
#include "input/VirtualInput.h"
#include "editor/AssetBrowserLogic.h"
#include "editor/BottomDock.h"
#include "editor/EditorIcons.h"
#include "editor/EditorTheme.h"
#include "editor/panels/AssetBrowserPanel.h"
#include "editor/EditorCommands.h"
#include "editor/WorkspaceLogic.h"
#include "editor/nodegraph/GraphTextQuant.h"
#include "editor/panels/MaterialGraphPanel.h"
#include "editor/EditorContext.h"
#include "editor/ToolWindows.h"
#include "editor/EditorIconRenderer.h"
#include "editor/ViewportLogic.h"
#include "editor/UndoSystem.h"
#include "editor/undo/ScriptPropertyUndo.h"   // W2-A3
#include "editor/QualityPresetUi.h"
#include "renderer/QualityPreset.h"
#include "editor/InspectorLogic.h"
#include "editor/InspectorSectionRegistry.h"
#include "editor/UiMotion.h"
#include "gui/UiClock.h"
#include "editor/UiV2Editor.h"
#include "editor/UiWidgets.h"
#include "editor/UiWidgetsGg.h"
#include "editor/EditorChrome.h"
#include "editor/ThemeGraphite.gen.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/Colliders.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/Lights.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/Transform.h"
#include <entt/entt.hpp>
#include "scene/Scene.h"
#include "renderer/vfx/VfxRuntime.h"
#include "scene/SceneSerializer.h"
#include "scene/SceneSettingsHash.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_te_engine.h>
#include <imgui_te_context.h>
#pragma warning(pop)

#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>

namespace dx12e
{
namespace uitest
{

namespace
{
std::string ReadFileBytes(const std::filesystem::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}
} // namespace

// W05-02: 人の編集（仮想入力で Box を作る）のあと MCP の自動保存が走っても、シーン本体は書かれない。
//   SceneBackup に理由つきの世代が 1 件でき、MCP の editor_state に出す旗（autosaveBlockedByHumanEdits）が立つ。
void T_AutosaveHumanEditNotWritten(ImGuiTestContext* ctx)
{
    namespace fs = std::filesystem;
    EditorContext* ed = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr && app->GetScene() != nullptr);

    // 検査用のシーンを用意して「保存済み」にする（本体のバイト列を控える）
    const fs::path scenePath = fs::path(PathResolver::AssetsDir()) / "scenes" / "_autosave_probe.json";
    const fs::path root      = fs::path(PathResolver::BaseDir());
    const std::string prevPath = ed->currentScenePath;
    IM_CHECK(SceneSerializer::Save(*app->GetScene(), scenePath.string(), PathResolver::AssetsDir()));
    ed->currentScenePath = scenePath.string();
    ed->MarkSceneSaved(SceneSettingsFingerprint(*app->GetScene()));
    ed->autosaveBlockedByHumanEdits = false;
    ed->humanSettingsDirty = false;
    const std::string before = ReadFileBytes(scenePath);
    const auto mtimeBefore = fs::last_write_time(scenePath);
    const size_t gensBefore = scenebackup::List(root, scenePath, false).size();

    // どこで検査が失敗して抜けても、検査用の状態（旗・保存先・退避・検査用のシーン）を戻す
    struct Cleanup
    {
        EditorContext* ed; Application* app; fs::path root, scenePath; std::string prevPath; size_t gensBefore;
        ~Cleanup()
        {
            ed->aiSessionEver = false;
            ed->mcpSaveCountdown = -1.0f;
            auto gens = scenebackup::List(root, scenePath, false);
            while (gens.size() > gensBefore) { scenebackup::Remove(root, gens.front().id); gens.erase(gens.begin()); }
            ed->currentScenePath = prevPath;
            if (app->GetScene()) ed->MarkSceneSaved(SceneSettingsFingerprint(*app->GetScene()));
            std::error_code ec;
            fs::remove(scenePath, ec);
        }
    } cleanup{ed, app, root, scenePath, prevPath, gensBefore};

    LogStep(ctx, "仮想入力（人の操作）で Box を作る");
    AddEntity(ctx, "Box");
    IM_CHECK(ed->IsSceneHumanDirty());

    LogStep(ctx, "MCP の自動保存を武装して 3 秒進める");
    ed->aiSessionEver = true;
    ed->mcpSaveCountdown = 0.5f;   // MCP の書き込みの後と同じ状態
    ctx->SleepNoSkip(3.0f, 0.1f);

    IM_CHECK(ReadFileBytes(scenePath) == before);              // 本体のハッシュ（内容）が不変
    IM_CHECK(fs::last_write_time(scenePath) == mtimeBefore);   // mtime も不変
    IM_CHECK_EQ(scenebackup::List(root, scenePath, true).size(), gensBefore + 1);   // 退避が 1 件
    const auto gens = scenebackup::List(root, scenePath, true);
    IM_CHECK(!gens.empty() && gens.front().reason.rfind("protect-human-edits", 0) == 0);
    IM_CHECK(ed->autosaveBlockedByHumanEdits);   // MCP の結果の autosave.blockedByHumanEdits の元

    // 後始末: Box は Undo で戻す（退避・保存先・検査用のシーンは Cleanup が戻す）
    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(6);
}

// DF-W05-R2-02: 人の編集が続いて自動保存が退避を繰り返しても、退避は 1 枠に畳まれ、世代数の上限で
//   AI の最初の保存の前の原本（強制で取った世代）を押し出さない。最短間隔はテスト用の口で飛ばす。
void T_AutosaveProtectRollingSlot(ImGuiTestContext* ctx)
{
    namespace fs = std::filesystem;
    EditorContext* ed = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr && app->GetScene() != nullptr);

    const fs::path scenePath = fs::path(PathResolver::AssetsDir()) / "scenes" / "_autosave_roll_probe.json";
    const fs::path root      = fs::path(PathResolver::BaseDir());
    const std::string prevPath = ed->currentScenePath;
    const scenebackup::Policy prevPolicy = scenebackup::GlobalPolicy();
    IM_CHECK(SceneSerializer::Save(*app->GetScene(), scenePath.string(), PathResolver::AssetsDir()));
    ed->currentScenePath = scenePath.string();
    ed->MarkSceneSaved(SceneSettingsFingerprint(*app->GetScene()));
    ed->autosaveBlockedByHumanEdits = false;
    ed->humanSettingsDirty = false;
    scenebackup::GlobalPolicy().enabled = true;
    scenebackup::GlobalPolicy().generations = 2;
    scenebackup::GlobalPolicy().minIntervalSec = 60;

    const std::vector<std::string> idsBefore = [&] {
        std::vector<std::string> v;
        for (const auto& g : scenebackup::List(root, scenePath, false)) v.push_back(g.id);
        return v;
    }();
    struct Cleanup
    {
        EditorContext* ed; Application* app; fs::path root, scenePath; std::string prevPath; scenebackup::Policy prevPolicy; std::vector<std::string> idsBefore;
        ~Cleanup()
        {
            ed->aiSessionEver = false;
            ed->mcpSaveCountdown = -1.0f;
            for (const auto& g : scenebackup::List(root, scenePath, false))
                if (std::find(idsBefore.begin(), idsBefore.end(), g.id) == idsBefore.end()) scenebackup::Remove(root, g.id);
            scenebackup::GlobalPolicy() = prevPolicy;
            ed->currentScenePath = prevPath;
            if (app->GetScene()) ed->MarkSceneSaved(SceneSettingsFingerprint(*app->GetScene()));
            std::error_code ec;
            fs::remove(scenePath, ec);
        }
    } cleanup{ed, app, root, scenePath, prevPath, prevPolicy, idsBefore};

    // AI の最初の保存の前の原本（強制の世代）
    std::string why;
    const std::string original = scenebackup::Snapshot(root, scenePath, /*force=*/true, &why);
    IM_CHECK(!original.empty());

    ed->aiSessionEver = true;
    for (int cycle = 0; cycle < 2; ++cycle)
    {
        LogStep(ctx, "退避の最短間隔の起点を消してから、人の編集 -> 自動保存");
        AppAccess::ResetAutoProtectThrottleForTest();
        AddEntity(ctx, "Box");
        IM_CHECK(ed->IsSceneHumanDirty());
        ed->mcpSaveCountdown = 0.5f;
        ctx->SleepNoSkip(3.0f, 0.1f);
    }

    const auto gens = scenebackup::List(root, scenePath, true);
    bool hasOriginal = false;
    int autoCount = 0;
    for (const auto& g : gens)
    {
        if (g.id == original) hasOriginal = true;
        if (g.reason == "protect-human-edits:Autosave") ++autoCount;
    }
    IM_CHECK(hasOriginal);          // 原本は押し出されない
    IM_CHECK_EQ(autoCount, 1);      // 自動保存の退避は 1 枠
    IM_CHECK_EQ(gens.size(), size_t(2));

    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(6);
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(6);
}

// DF-W05-R3-01: 強制の退避（OpenScene）が重複排除で自動保存の世代へ合流したあと、次の自動保存がその世代を消さない
//   （破棄された編集の唯一の写し）。人の編集 -> 自動保存 -> OpenScene の退避 -> 人の編集 -> 自動保存。
void T_AutosaveProtectKeepsForcedMerge(ImGuiTestContext* ctx)
{
    namespace fs = std::filesystem;
    EditorContext* ed = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr && app->GetScene() != nullptr);

    const fs::path scenePath = fs::path(PathResolver::AssetsDir()) / "scenes" / "_autosave_merge_probe.json";
    const fs::path root      = fs::path(PathResolver::BaseDir());
    const std::string prevPath = ed->currentScenePath;
    const scenebackup::Policy prevPolicy = scenebackup::GlobalPolicy();
    IM_CHECK(SceneSerializer::Save(*app->GetScene(), scenePath.string(), PathResolver::AssetsDir()));
    ed->currentScenePath = scenePath.string();
    ed->MarkSceneSaved(SceneSettingsFingerprint(*app->GetScene()));
    ed->autosaveBlockedByHumanEdits = false;
    ed->humanSettingsDirty = false;
    scenebackup::GlobalPolicy().enabled = true;
    scenebackup::GlobalPolicy().generations = 8;
    scenebackup::GlobalPolicy().minIntervalSec = 60;

    std::vector<std::string> idsBefore;
    for (const auto& g : scenebackup::List(root, scenePath, false)) idsBefore.push_back(g.id);
    struct Cleanup
    {
        EditorContext* ed; Application* app; fs::path root, scenePath; std::string prevPath; scenebackup::Policy prevPolicy; std::vector<std::string> idsBefore;
        ~Cleanup()
        {
            ed->aiSessionEver = false;
            ed->mcpSaveCountdown = -1.0f;
            for (const auto& g : scenebackup::List(root, scenePath, false))
                if (std::find(idsBefore.begin(), idsBefore.end(), g.id) == idsBefore.end()) scenebackup::Remove(root, g.id);
            scenebackup::GlobalPolicy() = prevPolicy;
            ed->currentScenePath = prevPath;
            if (app->GetScene()) ed->MarkSceneSaved(SceneSettingsFingerprint(*app->GetScene()));
            std::error_code ec;
            fs::remove(scenePath, ec);
        }
    } cleanup{ed, app, root, scenePath, prevPath, prevPolicy, idsBefore};

    ed->aiSessionEver = true;
    AppAccess::ResetAutoProtectThrottleForTest();
    AddEntity(ctx, "Box");
    IM_CHECK(ed->IsSceneHumanDirty());
    ed->mcpSaveCountdown = 0.5f;
    ctx->SleepNoSkip(3.0f, 0.1f);

    std::string firstId;
    for (const auto& g : scenebackup::List(root, scenePath, true))
        if (g.reason == "protect-human-edits:Autosave") firstId = g.id;
    IM_CHECK(!firstId.empty());

    // OpenScene の強制の退避（同じ内容なので firstId へ合流する）
    IM_CHECK(AppAccess::ProtectBeforeSceneReplace(*app, EditorContext::DiscardReason::OpenScene));

    AppAccess::ResetAutoProtectThrottleForTest();
    AddEntity(ctx, "Sphere");
    ed->mcpSaveCountdown = 0.5f;
    ctx->SleepNoSkip(3.0f, 0.1f);

    bool stillThere = false;
    for (const auto& g : scenebackup::List(root, scenePath, true))
        if (g.id == firstId) stillThere = true;
    IM_CHECK(stillThere);   // 破棄された編集の写しを自動保存が消さない

    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(6);
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(6);
}

// MOD-ED-01 / MOD-ED-14: マテリアルグラフを DPI 1.0 / 1.5 / 2.0 で開き、ホイールでズームを 40 回往復する。
//   フォントのサイズは 9 段に量子化され、ImGui のテクスチャ用 SRV は DescriptorHeap の遅延返却つき確保で賄う。
//   ImGui の assert（テストエンジンが失敗に変える）が 0、往復のあとも UI（ツールバー・ヒエラルキー）が残ること。
//   アトラスの枚数は多サイズのグリフを焼いて 2 枚以上へ育てたうえで、描画が崩れない（UI が消えない）ことを見る。
void T_MatgraphZoomStress(ImGuiTestContext* ctx)
{
    EditorContext* ed  = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr);
    const bool  bg = app->IsBackground();
    const float origOverride = dpi::Override();

    // QuantizeText の純関数検査: 段ちょうどで恒等・縮小のみ（r <= 1）・zoom 0.1..4.0 で焼くサイズの種類が段数に収まる。
    {
        using ng::QuantizeText;
        for (float s : ng::kTextZoomSteps)
        {
            const ng::QuantText q = QuantizeText(std::floor(13.0f * s + 0.5f), s);
            IM_CHECK(q.r == 1.0f);   // 段ちょうどは頂点にも触らない
        }
        for (float dpiScale : {1.0f, 1.5f, 2.0f})
            for (float units : {9.0f, 11.0f, 13.0f, 16.0f})
            {
                std::set<int> distinct;
                for (float z = 0.1f; z <= 4.0001f; z += 0.01f)
                {
                    const float px = std::floor(units * z * dpiScale + 0.5f);
                    if (px < 5.0f) continue;
                    const ng::QuantText q = QuantizeText(px, z);
                    IM_CHECK(q.qpx >= px - 0.5f || z < 0.5f);   // 下限 0.5 より小さい zoom だけは拡大側へ丸めない
                    IM_CHECK(q.r <= 1.0f + 1e-4f || z < 0.5f);
                    distinct.insert(static_cast<int>(q.qpx));
                }
                IM_CHECK(static_cast<int>(distinct.size()) <= ng::kTextZoomStepCount * 3);   // px の丸め誤差（±0.5 を step/zoom 倍）で段ごとに高々 3 種。量子化が無ければ 100 種前後
            }
    }

    ed->showMaterialGraph = true;
    ctx->Yield(10);
    MaterialGraphPanel::DebugCall(*ed, "{\"op\":\"new\",\"template\":\"sample\"}");
    ctx->Yield(10);

    // 基準: アトラスの現在のテクスチャ（UniqueID）と SRV ヒープの空き数。
    const int atlasId0 = ImGui::GetIO().Fonts->TexData ? ImGui::GetIO().Fonts->TexData->UniqueID : -1;
    const u32 srvFree0 = app->GetDiagRenderHealth().srvHeapFree;
    bool atlasGrew = false;

    static const float kScales[] = {1.0f, 1.5f, 2.0f, 1.0f};
    for (float sc : kScales)
    {
        app->SetUiScaleOverride(sc);
        for (int f = 0; f < 90; ++f)
        {
            ctx->Yield(1);
            const bool sizeOk = !bg || (std::fabs(static_cast<float>(app->GetClientWidthPx()) - 1920.0f * sc) < 1.5f
                                        && std::fabs(static_cast<float>(app->GetClientHeightPx()) - 1080.0f * sc) < 1.5f);
            if (std::fabs(app->GetUiScale() - sc) < 0.001f && sizeOk && f >= 4) break;
        }
        ctx->Yield(10);

        // 多サイズのグリフを焼いて、アトラスを育てる（ラテン＋かな。日本語は u8 エスケープ）
        {
            ImFont* font = ImGui::GetFont();
            for (float px = 24.0f; px <= 120.0f; px += 8.0f)
            {
                font->CalcTextSizeA(px, FLT_MAX, 0.0f, "Material Graph ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz 0123456789");
                font->CalcTextSizeA(px, FLT_MAX, 0.0f, "\xE3\x83\x9E" "\xE3\x83\x86" "\xE3\x83\xAA" "\xE3\x82\xA2" "\xE3\x83\xAB" "\xE3\x82\xB0" "\xE3\x83\xA9" "\xE3\x83\x95" "\xE3\x80\x80" "\xE3\x81\x82" "\xE3\x81\x84" "\xE3\x81\x86" "\xE3\x81\x88" "\xE3\x81\x8A");
            }
            ctx->Yield(3);
        }

        ImGuiWindow* gw = ImGui::FindWindowByName("###MaterialGraph");
        IM_CHECK(gw != nullptr);
        const ImVec2 c(gw->Pos.x + gw->Size.x * 0.5f, gw->Pos.y + gw->Size.y * 0.5f);
        const int baked0 = ImGui::GetIO().Fonts->Builder ? ImGui::GetIO().Fonts->Builder->BakedPool.Size : -1;
        ctx->MouseMoveToPos(c);
        for (int i = 0; i < 40; ++i)
        {
            ctx->MouseWheelY((i % 20) < 10 ? 2.0f : -2.0f);   // 10 回拡大 → 10 回縮小 を 2 往復
            ctx->Yield(2);
        }
        ctx->Yield(6);
        {
            // 焼いた（ImFontBaked）数。行高さ測定も量子化されているので、ホイール往復での増分は段数×フォント数で頭打ちになる。
            ImFontAtlas* atlas = ImGui::GetIO().Fonts;
            const int baked1 = atlas->Builder ? atlas->Builder->BakedPool.Size : -1;
            ctx->LogInfo("dpi %.2f: baked=%d (sweep +%d)", sc, baked1, baked1 - baked0);
            IM_CHECK(baked0 < 0 || baked1 - baked0 <= ng::kTextZoomStepCount * 3 * 3);
        }
        const int atlasId = ImGui::GetIO().Fonts->TexData ? ImGui::GetIO().Fonts->TexData->UniqueID : -1;
        if (atlasId != atlasId0) atlasGrew = true;
        ctx->LogInfo("dpi %.2f: atlas textures=%d uniqueId=%d (base %d)", sc, ImGui::GetPlatformIO().Textures.Size, atlasId, atlasId0);
        IM_CHECK(ImGui::FindWindowByName("###MaterialGraph") != nullptr);
        ImGuiWindow* tb = ImGui::FindWindowByName("##Toolbar");
        ImGuiWindow* hw = ImGui::FindWindowByName("ヒエラルキー");
        IM_CHECK(tb != nullptr && tb->Active && tb->Size.x > 50.0f);   // UI が全部消えていない
        IM_CHECK(tb->DrawList != nullptr && tb->DrawList->VtxBuffer.Size > 0);   // クロームが実際に描かれている
        IM_CHECK(hw != nullptr && hw->Active && hw->Size.x > 50.0f);
    }

    app->SetUiScaleOverride(origOverride);
    ctx->Yield(20);
    // 開いたグラフとズームを残さない（sample を作り直してビューを初期化する。閉じる op は無い）
    MaterialGraphPanel::DebugCall(*ed, "{\"op\":\"new\",\"template\":\"sample\"}");
    ctx->Yield(6);
    ed->showMaterialGraph = false;
    ctx->Yield(6);

    // アトラスが育ち（旧テクスチャの破棄と新規確保が走り）、SRV が漏れていないこと。
    // 返却は NumFramesInFlight フレーム遅れるので、数フレーム回してから数える。
    ctx->Yield(30);
    const u32 srvFree1 = app->GetDiagRenderHealth().srvHeapFree;
    ctx->LogInfo("srv free: %u -> %u, atlas grew=%d", srvFree0, srvFree1, atlasGrew ? 1 : 0);
    IM_CHECK(atlasGrew);
    // 許容 +2: 新しいアトラスのテクスチャ 1 枚と、旧テクスチャの遅延返却がまだ残る分（NumFramesInFlight 遅れ）。
    IM_CHECK(srvFree1 + 2 >= srvFree0);
}

// W1-A10 / BUG-02 / BUG-42: アニメ・シーケンサーの暫定の案内、.dxseq / .uvfx の種別、.dxseq の再生要求。
//   (1) 下部タブ「timeline」: 登録タイトルに「ダミー」が無く、描かれた案内の文面が ws::kTimelineGuidance（今後のバージョンと .dxseq のダブルクリックを案内）。
//   (2) .dxseq = 「シーケンス」+ ICON_T_SEQUENCE + アニメ系の色 / .uvfx = 「VFX」+ ICON_T_PARTICLE + 光り物の色。
//   (3) アセットブラウザの本物のダブルクリック → .dxseq は assets 相対パスで再生が始まる / .uvfx は pendingVfxPlace が立つ（消すのは BD4）。
void T_WsAnimationPlaceholder(ImGuiTestContext* ctx)
{
    EditorContext* ed  = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr);
    namespace fs = std::filesystem;
    const std::string prevWs = ed->currentWorkspace;

    // 後始末（IM_CHECK で途中終了しても必ず走る）: 再生を止める・文書を閉じる・一時ファイルとフォルダを消す。
    struct Cleanup
    {
        Application* app; EditorContext* ed; fs::path seqRoot, workDir; bool madeSeqRoot; std::string docRel; std::string prevWs;
        ~Cleanup()
        {
            AppAccess::SequenceEditorStopForTest(*app);
            if (ed->assetBrowser) ed->assetBrowser->NavigateTo(seqRoot.parent_path());   // 消すフォルダの中に居残らない
            if (!prevWs.empty() && ed->currentWorkspace != prevWs)
            {
                const cmd::Env env{app->GetScene(), PathResolver::AssetsDir()};
                cmd::Execute(*ed, env, "workspace." + prevWs);
            }
            if (!docRel.empty()) AppAccess::SequenceCloseDocForTest(*app, docRel);
            ed->pendingSequencePlay.clear();
            ed->pendingVfxPlace.clear();
            std::error_code ec;
            saferm::RemoveAll(workDir, ec, seqRoot);                      // このテストが作った一時フォルダだけ
            if (madeSeqRoot && fs::is_empty(seqRoot, ec)) fs::remove(seqRoot, ec);
        }
    };

    // (2) 種別の部品（描画に使う表と同じものを引く）
    {
        IM_CHECK(abl::ClassifyExtension(".dxseq") == abl::Kind::Sequence);
        IM_CHECK(abl::ClassifyExtension(".DXSEQ") == abl::Kind::Sequence);
        IM_CHECK(abl::ClassifyExtension(".uvfx") == abl::Kind::Vfx);
        IM_CHECK(std::string(abl::KindLabel(abl::Kind::Sequence)) == "シーケンス");
        IM_CHECK(std::string(abl::KindLabel(abl::Kind::Vfx)) == "VFX");
        IM_CHECK(std::string(AssetBrowserPanel::KindIcon(abl::Kind::Sequence)) == ICON_T_SEQUENCE);
        IM_CHECK(std::string(ICON_T_SEQUENCE) != std::string(ICON_T_LAYERS));   // FU-E-12: Post Process と同じ絵にしない
        IM_CHECK(std::string(AssetBrowserPanel::KindIcon(abl::Kind::Vfx)) == ICON_T_PARTICLE);
        IM_CHECK(std::string(AssetBrowserPanel::KindIcon(abl::Kind::Sequence)) != ICON_FILE);
        IM_CHECK(AssetBrowserPanel::KindTintU32(abl::Kind::Sequence) == ImGui::ColorConvertFloat4ToU32(dx12e::theme::TypeUi));
        IM_CHECK(AssetBrowserPanel::KindTintU32(abl::Kind::Vfx) == ImGui::ColorConvertFloat4ToU32(dx12e::theme::TypeFolder));
    }

    // (1) ワークスペース「アニメ・シーケンサー」→ 下部タブが開き、描かれた案内が定数と同じ文面
    {
        const std::string g = ws::kTimelineGuidance;
        IM_CHECK(g.find("ダミー") == std::string::npos);
        IM_CHECK(g.find("今後のバージョン") != std::string::npos);
        IM_CHECK(g.find(".dxseq") != std::string::npos);
        IM_CHECK(g.find("ダブルクリック") != std::string::npos);

        const cmd::Env env{app->GetScene(), PathResolver::AssetsDir()};
        cmd::Execute(*ed, env, "workspace.animation");
        ctx->Yield(12);
        IM_CHECK(ed->currentWorkspace == "animation");
        IM_CHECK(bottomdock::IsOpen("timeline"));

        const bottomdock::Tab* tab = bottomdock::Find("timeline");
        IM_CHECK(tab != nullptr);
        IM_CHECK(tab->title.find("ダミー") == std::string::npos);   // タブに出る名前（bottom_dock_slot は終わりに本物を戻す）
        const std::string winName = bottomdock::WindowName(*tab);
        const ImGuiID win = FocusWindow(ctx, winName.c_str());
        IM_CHECK(win != 0);
        ctx->SetRef(win);
        const ImGuiTestItemInfo info = ctx->ItemInfo("##timelineGuidance", ImGuiTestOpFlags_NoError);
        IM_CHECK(info.ID != 0);
        const float want = ImGui::CalcTextSize(ws::kTimelineGuidance).x;   // 描かれた文字の矩形 = 定数の文面の幅
        ctx->LogInfo("案内の幅 %.1f（期待 %.1f）", info.RectFull.GetWidth(), want);
        IM_CHECK_LT(std::fabs(info.RectFull.GetWidth() - want), 2.0f);
    }

    // (3) アセットブラウザの本物のダブルクリック
    AssetBrowserPanel* ab = ed->assetBrowser;
    IM_CHECK(ab != nullptr);
    IM_CHECK(app->GetEngineMode() == Application::EngineMode::Editor);
    const fs::path seqRoot = fs::path(PathResolver::AssetsDir()) / "sequences";
    std::error_code ec;
    Cleanup cl{app, ed, seqRoot, seqRoot / "__a10_ui_dir", !fs::exists(seqRoot, ec), {}, prevWs};
    fs::create_directories(cl.workDir, ec);
    const fs::path seqFile = cl.workDir / "__a10_ui_test.dxseq";
    const fs::path vfxFile = cl.workDir / "__a10_ui_test.uvfx";
    {
        std::ofstream o(seqFile, std::ios::binary);
        o << "{\"format\":\"dxseq\",\"version\":1,\"id\":\"q_a10test\",\"name\":\"__a10_ui_test\",\"ticksPerSecond\":6000,"
             "\"frameRate\":30,\"range\":[0,60000],\"meta\":{},\"cuts\":[],\"markers\":[],\"bindings\":[]}";
    }
    const std::string seqRel = "sequences/__a10_ui_dir/__a10_ui_test.dxseq";
    const std::string vfxRel = "sequences/__a10_ui_dir/__a10_ui_test.uvfx";
    cl.docRel = seqRel;

    // 一覧をこのフォルダへ（「上へ」が 0 番、ファイルが 1 番）
    const ImGuiID assets = FocusWindow(ctx, kWinAssets);
    IM_CHECK(assets != 0);
    ab->NavigateTo(cl.workDir);
    auto waitOne = [&]() {
        for (int i = 0; i < 600; ++i)
        {
            ctx->Yield(1);
            if (ab->CurrentDir() == cl.workDir && !ab->IsScanning() && ab->EntryCount() == 1) { ctx->Yield(3); return true; }
        }
        return false;
    };
    auto itemsWindow = [&]() -> ImGuiID {
        for (ImGuiWindow* w : ctx->UiContext->Windows)
            if (w->WasActive && std::strstr(w->Name, "##Items") != nullptr && std::strstr(w->Name, "アセットブラウザ") != nullptr) return w->ID;
        return 0;
    };
    auto doubleClickFirst = [&]() -> bool {
        const ImGuiID items = itemsWindow();
        if (items == 0) return false;
        ctx->SetRef(items);
        const char* path = ctx->ItemExists("**/$$1/##cell") ? "**/$$1/##cell" : (ctx->ItemExists("**/$$1/##row") ? "**/$$1/##row" : nullptr);
        if (!path) return false;
        ctx->ItemDoubleClick(path);
        return true;
    };

    IM_CHECK(waitOne());
    IM_CHECK(doubleClickFirst());
    std::string playing;
    for (int i = 0; i < 60 && playing.empty(); ++i) { ctx->Yield(1); playing = AppAccess::SequenceEditorPlayingDoc(*app); }
    const std::string loadedRel = AppAccess::SequenceDocRelForTest(*app, seqRel);
    ctx->LogInfo("playing='%s' doc rel='%s' pending='%s'", playing.c_str(), loadedRel.c_str(), ed->pendingSequencePlay.c_str());
    IM_CHECK(ed->pendingSequencePlay.empty());      // Application が消費した
    IM_CHECK(loadedRel == seqRel);                  // パネルが組んだ assets 相対パスがそのまま読み込まれた
    IM_CHECK(!playing.empty());                     // 再生が始まった
    AppAccess::SequenceEditorStopForTest(*app);
    IM_CHECK(AppAccess::SequenceEditorPlayingDoc(*app).empty());

    // .uvfx のダブルクリック: 置く要求が立つ（消費は BD4。A は消さない）
    fs::remove(seqFile, ec);
    {
        std::ofstream o(vfxFile, std::ios::binary);
        o << "{}";
    }
    ab->NavigateTo(cl.workDir);
    ctx->Yield(2);
    IM_CHECK(waitOne());
    ed->pendingVfxPlace.clear();
    IM_CHECK(doubleClickFirst());
    // BD4 が先に統合済みなら、要求は同フレームで消費されて空になる。未統合なら立ったまま。どちらでも可（立っているなら値を検査）。
    ctx->Yield(1);
    ctx->LogInfo("pendingVfxPlace='%s'", ed->pendingVfxPlace.c_str());
    IM_CHECK(ed->pendingVfxPlace.empty() || ed->pendingVfxPlace == vfxRel);
    IM_CHECK(ed->pendingSequencePlay.empty());
}

// W1-A15（BUG-21 の暫定策）: パーティクルエディタの「適用」は、レイヤー 0 に中身があると確認を出す。
//   キャンセルでレイヤーが不変・Undo も積まれない / 「置き換え」で適用され、Ctrl+Z 相当の Undo で元の値に戻る。
//   MCP のセッション（aiSessionEver）かつ仮想入力中はモーダルを出さず、そのまま適用される（AI は押せないため）。
//   実入力で aiSessionEver=true でも確認が出ることは単体テスト（ShouldConfirmReplace）で固定している。
void T_VfxApplyConfirm(ImGuiTestContext* ctx)
{
    EditorContext* ed  = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr && app->GetScene() != nullptr);
    if (!ed || !app || !app->GetScene()) return;
    auto& reg = app->GetScene()->GetRegistry();

    struct Cleanup
    {
        EditorContext* ed; entt::registry* reg; entt::entity e; bool prevShow; bool prevAi;
        ~Cleanup()
        {
            ed->aiSessionEver = prevAi;
            ed->showVfxEditor = prevShow;
            if (reg->valid(e)) { ed->ClearSelection(); reg->destroy(e); }
        }
    } cleanup{ed, &reg, entt::null, ed->showVfxEditor, ed->aiSessionEver};

    LogStep(ctx, "中身のあるレイヤー 0 を持つ放出器を作って選ぶ");
    const entt::entity e = reg.create();
    cleanup.e = e;
    reg.emplace<NameTag>(e, NameTag{"UiTestVfxApply"});
    reg.emplace<Transform>(e);
    ParticleEmitter em;
    em.layers.emplace_back();
    em.layers[0].name = "Torch"; em.layers[0].rate = 11.0f; em.layers[0].kind = 3;
    reg.emplace<ParticleEmitter>(e, em);
    const ParticleEmitter original = reg.get<ParticleEmitter>(e);
    ed->aiSessionEver = false;
    ed->Select(e);
    // 最後の「MCP では出ない」手順は仮想入力が前提。そうでない実行では理由を明示して止める
    IM_CHECK(vinput::Enabled());
    if (!vinput::Enabled()) return;

    const ImGuiID win = OpenToolWindow(ctx, &EditorContext::showVfxEditor, kWinVfx);
    IM_CHECK(win != 0);
    if (win == 0) return;
    ctx->Yield(4);

    const size_t undoBefore = ed->undoSystem.UndoDepth();

    LogStep(ctx, "「選択エンティティへ適用」で確認が出る（まだ適用されない）");
    IM_CHECK(ClickPath(ctx, ChildWindowId(ctx, kWinVfxMain), "選択エンティティへ適用"));
    ctx->Yield(6);
    ImGuiID confirm = FocusWindow(ctx, "//レイヤー 0 を置き換えます###VfxReplaceLayer0Popup");
    IM_CHECK(confirm != 0);
    IM_CHECK(reg.get<ParticleEmitter>(e) == original);

    LogStep(ctx, "キャンセルでレイヤーが不変・Undo も積まれない");
    if (confirm != 0) { ctx->SetRef(confirm); ctx->ItemClick("キャンセル"); }
    ctx->Yield(6);
    IM_CHECK(reg.get<ParticleEmitter>(e) == original);
    IM_CHECK(ed->undoSystem.UndoDepth() == undoBefore);
    IM_CHECK(FocusWindow(ctx, "//レイヤー 0 を置き換えます###VfxReplaceLayer0Popup") == 0);

    LogStep(ctx, "もう一度押して「置き換え」で適用され、Undo で元に戻る");
    IM_CHECK(ClickPath(ctx, ChildWindowId(ctx, kWinVfxMain), "選択エンティティへ適用"));
    ctx->Yield(6);
    confirm = FocusWindow(ctx, "//レイヤー 0 を置き換えます###VfxReplaceLayer0Popup");
    IM_CHECK(confirm != 0);
    if (confirm != 0) { ctx->SetRef(confirm); ctx->ItemClick("置き換え"); }
    ctx->Yield(6);
    IM_CHECK(reg.get<ParticleEmitter>(e) != original);
    IM_CHECK(ed->undoSystem.UndoDepth() == undoBefore + 1);
    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);                         // Ctrl+Z の経路
    ctx->Yield(6);
    IM_CHECK(reg.get<ParticleEmitter>(e) == original);

    LogStep(ctx, "MCP のセッションではモーダルを出さずにそのまま適用される");
    ed->aiSessionEver = true;
    IM_CHECK(ClickPath(ctx, ChildWindowId(ctx, kWinVfxMain), "選択エンティティへ適用"));
    ctx->Yield(6);
    IM_CHECK(FocusWindow(ctx, "//レイヤー 0 を置き換えます###VfxReplaceLayer0Popup") == 0);
    IM_CHECK(reg.get<ParticleEmitter>(e) != original);
    ed->undoSystem.Undo();
    IM_CHECK(reg.get<ParticleEmitter>(e) == original);
}


// ===========================================================================
// W1-A16: DG05 の取りこぼし（エディタの操作性）。仮想入力（--background）で動く。
// ===========================================================================
namespace
{
ImGuiWindow* NavRoot()
{
    ImGuiContext* g = ImGui::GetCurrentContext();
    return (g && g->NavWindow) ? g->NavWindow->RootWindow : nullptr;
}
bool NavIs(const char* name)
{
    ImGuiWindow* w = NavRoot();
    return w && std::strcmp(w->Name, name) == 0;
}

// 後始末（シーンの保存先と「保存済み」の印を元へ戻す）
struct SceneStateGuard
{
    EditorContext* ed; Application* app; std::string prevPath;
    ~SceneStateGuard()
    {
        ed->currentScenePath = prevPath;
        if (!prevPath.empty()) ProjectManager::SaveLastOpenedScene(prevPath);
        ed->saveAsOverwrite.open = false;
        ed->saveAsOverwrite.path.clear();
        ed->showNewSceneDialog = false;
        if (app->GetScene()) ed->MarkSceneSaved(SceneSettingsFingerprint(*app->GetScene()));
    }
};
} // namespace

// (a) R1-08 / R3-02: ブロッキングなモーダル（上書き確認）が開いている間、ビューポートのクリックによる選択変更・
//     Ctrl+Z・Ctrl+S はシーンに効かない。閉じれば効く（同じ操作で対照）。
void T_ModalBlocksSceneActions(ImGuiTestContext* ctx)
{
    namespace fs = std::filesystem;
    EditorContext* ed = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr && app->GetScene() != nullptr);
    if (!ed || !app || !app->GetScene()) return;

    const fs::path probe = fs::path(PathResolver::AssetsDir()) / "scenes" / "_a16_modal_probe.json";
    std::error_code ec;
    fs::remove(probe, ec);
    SceneStateGuard guard{ed, app, ed->currentScenePath};
    ed->currentScenePath = probe.string();   // Ctrl+S が保存先の確認ではなく本当に保存へ行く状態にする
    ed->aiSessionEver = false;

    LogStep(ctx, "Box を作る（未保存の人の編集）");
    AddEntity(ctx, "Box");
    IM_CHECK(ed->IsSceneDirty());
    const entt::entity sel = ed->selectedEntity;
    IM_CHECK(sel != entt::null && app->GetScene()->GetRegistry().valid(sel));
    const size_t depth = ed->undoSystem.UndoDepth();
    IM_CHECK(ed->viewportW > 100.0f && ed->viewportH > 100.0f);
    // ビューポートの左下（モーダルは画面中央・ビュー操作の帯は上端なので、UI は何も重ならない）。シーンによってはここに Ground などが
    // 写っているので、対照は「選択が外れる」ではなく「Box だけの選択が変わる」で見る（空所なら外れ、物があればそれに移る）。
    const ImVec2 spot(ed->viewportX + ed->viewportW * 0.08f, ed->viewportY + ed->viewportH * 0.85f);

    const auto onlyBoxSelected = [&] { return ed->HasSelection() && ed->selectedEntity == sel && ed->selectedEntities.size() == 1; };
    IM_CHECK(onlyBoxSelected());

    LogStep(ctx, "対照: モーダルが無ければ、Box の外のクリックで選択が変わる");
    ctx->MouseMoveToPos(spot);
    ctx->MouseClick(0);
    ctx->Yield(4);
    IM_CHECK(!onlyBoxSelected());
    ed->Select(sel);
    ctx->Yield(2);
    IM_CHECK(onlyBoxSelected());

    LogStep(ctx, "上書き確認のモーダルを開く");
    ed->saveAsOverwrite.path = (fs::path(PathResolver::AssetsDir()) / "scenes" / "_a16_modal_target.json").string();
    ed->saveAsOverwrite.open = true;
    ctx->Yield(4);
    const ImGuiID modal = FocusWindow(ctx, "//名前を付けて保存###SaveAsOverwritePopup");
    IM_CHECK(modal != 0);

    LogStep(ctx, "同じ所のクリックで選択が変わらない");
    ctx->MouseMoveToPos(spot);
    ctx->MouseClick(0);
    ctx->Yield(4);
    IM_CHECK(onlyBoxSelected());

    LogStep(ctx, "Ctrl+Z で Box が消えない（Undo されない）");
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(6);
    IM_CHECK(ed->undoSystem.UndoDepth() == depth);
    IM_CHECK(app->GetScene()->GetRegistry().valid(sel));
    ctx->KeyPress(ImGuiKey_Y | ImGuiMod_Ctrl);
    ctx->Yield(4);
    IM_CHECK(ed->undoSystem.RedoDepth() == 0);

    LogStep(ctx, "Ctrl+S でファイルが書かれず、未保存のまま");
    ctx->KeyPress(ImGuiKey_S | ImGuiMod_Ctrl);
    ctx->Yield(6);
    IM_CHECK(!fs::exists(probe, ec));
    IM_CHECK(ed->IsSceneDirty());

    LogStep(ctx, "キャンセルで閉じると、同じ Ctrl+Z が効く");
    ctx->SetRef(modal);
    ctx->ItemClick("キャンセル");
    ctx->Yield(6);
    IM_CHECK(FocusWindow(ctx, "//名前を付けて保存###SaveAsOverwritePopup") == 0);
    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(6);
    IM_CHECK(ed->undoSystem.UndoDepth() == depth - 1);
    fs::remove(probe, ec);
}

// (b) R2-03: MCP が作った無題のシーン（.dx12/untitled/ へ仮の保存先が付いている）で人が Ctrl+S → 名前を聞く。
void T_SaveUntitledAsksName(ImGuiTestContext* ctx)
{
    namespace fs = std::filesystem;
    EditorContext* ed = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr && app->GetScene() != nullptr);
    if (!ed || !app || !app->GetScene()) return;

    SceneStateGuard guard{ed, app, ed->currentScenePath};
    std::error_code ec;
    const fs::path untitled = fs::path(AppAccess::UntitledDir()) / "_mcp_untitled_a16probe.json";
    fs::remove(untitled, ec);

    LogStep(ctx, "仮の保存先（.dx12/untitled/）が付いたシーンで Ctrl+S");
    ed->currentScenePath = untitled.string();
    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_S | ImGuiMod_Ctrl);
    ctx->Yield(8);
    const ImGuiID dlg = FocusWindow(ctx, "//名前を付けて保存###NewScenePopup");
    IM_CHECK(dlg != 0);                      // 名前を聞く
    IM_CHECK(!fs::exists(untitled, ec));     // 隠しフォルダへは書かれない
    if (dlg != 0) { ctx->SetRef(dlg); ctx->ItemClick("キャンセル"); }
    ctx->Yield(6);
    IM_CHECK(FocusWindow(ctx, "//名前を付けて保存###NewScenePopup") == 0);

    LogStep(ctx, "対照: scenes/ の普通のシーンは名前を聞かずに保存される");
    const fs::path normal = fs::path(PathResolver::AssetsDir()) / "scenes" / "_a16_normal_probe.json";
    fs::remove(normal, ec);
    ed->currentScenePath = normal.string();
    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_S | ImGuiMod_Ctrl);
    ctx->Yield(8);
    IM_CHECK(fs::exists(normal, ec));
    IM_CHECK(FocusWindow(ctx, "//名前を付けて保存###NewScenePopup") == 0);
    fs::remove(normal, ec);
}

// (b)/(f) 未保存の確認の「保存して続行」も、保存先が MCP の仮の保存先なら隠しフォルダへ書かず、操作を取り消して名前を聞く。
void T_UnsavedConfirmSaveUntitledAsksName(ImGuiTestContext* ctx)
{
    namespace fs = std::filesystem;
    EditorContext* ed = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr && app->GetScene() != nullptr);
    if (!ed || !app || !app->GetScene()) return;

    const fs::path target   = fs::path(PathResolver::AssetsDir()) / "scenes" / "_a16_untitledconfirm_target.json";
    const fs::path untitled = fs::path(AppAccess::UntitledDir()) / "_mcp_untitled_a16confirm.json";
    std::error_code ec;
    fs::remove(target, ec);
    fs::remove(untitled, ec);
    const bool origAi = ed->aiSessionEver;
    SceneStateGuard guard{ed, app, ed->currentScenePath};
    ed->currentScenePath = untitled.string();
    ed->aiSessionEver = true;

    AddEntity(ctx, "Box");
    IM_CHECK(ed->IsSceneHumanDirty());
    const size_t entitiesBefore = app->GetScene()->GetRegistry().storage<entt::entity>().size();

    LogStep(ctx, "Ctrl+N の「作成」→ 未保存の確認 →「保存して続行」");
    ed->newSceneDialogIsCreate = true;
    std::memset(ed->newSceneNameBuf, 0, sizeof(ed->newSceneNameBuf));
    strncpy_s(ed->newSceneNameBuf, "_a16_untitledconfirm_target", _TRUNCATE);
    ed->showNewSceneDialog = true;
    ctx->Yield(4);
    const ImGuiID dlg = FocusWindow(ctx, "//新規シーン###NewScenePopup");
    IM_CHECK(dlg != 0);
    if (dlg != 0) { ctx->SetRef(dlg); ctx->ItemClick("作成"); }
    ctx->Yield(10);
    const ImGuiID confirm = FocusWindow(ctx, "//##UnsavedConfirm");
    IM_CHECK(confirm != 0);
    if (confirm != 0) { ctx->SetRef(confirm); ctx->ItemClick("保存して続行"); }
    ctx->Yield(12);

    IM_CHECK(!fs::exists(untitled, ec));      // 隠しフォルダへは書かれない
    IM_CHECK(!fs::exists(target, ec));        // 新しいシーンへも入れ替わっていない
    IM_CHECK(app->GetScene()->GetRegistry().storage<entt::entity>().size() == entitiesBefore);
    const ImGuiID saveAs = FocusWindow(ctx, "//名前を付けて保存###NewScenePopup");
    IM_CHECK(saveAs != 0);                    // 名前を聞く
    if (saveAs != 0) { ctx->SetRef(saveAs); ctx->ItemClick("キャンセル"); }
    ctx->Yield(6);

    ed->aiSessionEver = origAi;
    fs::remove(target, ec);
    fs::remove(untitled, ec);
}

// (c) R1-04: 「エラーで前面」は 1 回のバーストにつき 1 回。エラーが出続けてもフォーカスを奪い続けず、モーダルが開いている間は奪わない。
void T_ConsoleErrorFocusOnce(ImGuiTestContext* ctx)
{
    EditorContext* ed = Editor();
    IM_CHECK(ed != nullptr);
    if (!ed) return;
    IM_CHECK(FocusWindow(ctx, kWinConsole) != 0);   // コンソールが出ている前提（無いなら検査にならない）
    IM_CHECK(FocusWindow(ctx, kWinHierarchy) != 0);
    ctx->SleepNoSkip(2.5f, 0.1f);                    // 直前のエラーから間を空けて、新しいバーストにする

    LogStep(ctx, "最初のエラーでコンソールが前面に来る");
    Logger::Error("A16 テスト用のエラー 0（意図したもの）");
    ctx->Yield(4);
    IM_CHECK(NavIs("コンソール"));

    LogStep(ctx, "エラーが出続けても、ヒエラルキーへ戻したフォーカスを奪い返さない");
    IM_CHECK(FocusWindow(ctx, kWinHierarchy) != 0);
    IM_CHECK(NavIs("ヒエラルキー"));
    for (int i = 1; i <= 40; ++i)
    {
        Logger::Error("A16 テスト用のエラー {}（意図したもの）", i);
        ctx->Yield(1);
        IM_CHECK(NavIs("ヒエラルキー"));
    }

    LogStep(ctx, "モーダルが開いている間は、間を空けた新しいバーストでも奪わない");
    ctx->SleepNoSkip(2.5f, 0.1f);
    ed->saveAsOverwrite.path = "_a16_dummy.json";
    ed->saveAsOverwrite.open = true;
    ctx->Yield(4);
    const ImGuiID modal = FocusWindow(ctx, "//名前を付けて保存###SaveAsOverwritePopup");
    IM_CHECK(modal != 0);
    Logger::Error("A16 テスト用のエラー（モーダル中・意図したもの）");
    ctx->Yield(6);
    IM_CHECK(!NavIs("コンソール"));
    IM_CHECK(ImGui::GetTopMostPopupModal() != nullptr);
    ctx->SetRef(modal);
    ctx->ItemClick("キャンセル");
    ctx->Yield(6);
    ed->saveAsOverwrite.path.clear();
}

// (d) R1-05: F2 のあと、拡張子まで打っても二重にならない（box4.txt → box4.txt、box4.txt.txt にならない）。
void T_RenameTypedExtNotDoubled(ImGuiTestContext* ctx)
{
    namespace fs = std::filesystem;
    EditorContext* ed = Editor();
    IM_CHECK(ed != nullptr && ed->assetBrowser != nullptr);
    if (!ed || !ed->assetBrowser) return;
    AssetBrowserPanel* ab = ed->assetBrowser;
    const fs::path assets = fs::path(PathResolver::AssetsDir()).lexically_normal();
    const fs::path work = assets / "__a16_rename_ext_test";
    const uint32_t origMask = ab->KindMask();
    std::error_code ec;
    saferm::RemoveAll(work, ec, assets);
    fs::create_directories(work);
    { std::ofstream(work / "x.txt", std::ios::binary) << "a"; }
    { std::ofstream(work / "y.txt", std::ios::binary) << "b"; }

    auto itemsWindow = [&]() -> ImGuiID
    {
        ImGuiID id = ChildWindowId(ctx, "//アセットブラウザ/##FileGrid/##Items");
        if (id != 0) return id;
        for (ImGuiWindow* w : ctx->UiContext->Windows)
            if (w->WasActive && std::strstr(w->Name, "##Items") && std::strstr(w->Name, "アセットブラウザ")) return w->ID;
        return 0;
    };
    auto waitExists = [&](const fs::path& p, bool want)
    {
        for (int i = 0; i < 240; ++i)
        {
            std::error_code e2;
            if (fs::exists(p, e2) == want) { ctx->Yield(3); return true; }
            ctx->Yield(1);
        }
        return false;
    };
    auto beginF2 = [&](const fs::path& target)
    {
        FocusWindow(ctx, kWinAssets);
        ab->SelectOnly(target);
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_F2);
        ImGuiID items = 0;
        for (int i = 0; i < 30 && !(items = itemsWindow(), ItemExistsIn(ctx, items, "**/##Rename")); ++i) ctx->Yield(1);
        ctx->Yield(8);   // 入力欄の準備（3 フレーム）と初期選択の掛け直し（5 フレーム）を越える
        return ItemExistsIn(ctx, items, "**/##Rename");
    };

    LogStep(ctx, "使い捨てフォルダへ移動");
    ab->SetListView(false);
    ab->NavigateTo(work);
    for (int i = 0; i < 600 && (ab->IsScanning() || ab->EntryCount() != 2); ++i) ctx->Yield(1);
    IM_CHECK(ab->EntryCount() == 2);

    LogStep(ctx, "x.txt: F2 → 拡張子まで打つ（box4.txt）→ Enter → box4.txt（box4.txt.txt にならない）");
    IM_CHECK(beginF2(work / "x.txt"));
    ctx->KeyChars("box4.txt");
    ctx->KeyPress(ImGuiKey_Enter);
    IM_CHECK(waitExists(work / "box4.txt", true));
    IM_CHECK(!fs::exists(work / "box4.txt.txt", ec));
    IM_CHECK(!fs::exists(work / "x.txt", ec));

    LogStep(ctx, "y.txt: 大文字の拡張子（Box5.TXT）でも二重にならない");
    IM_CHECK(beginF2(work / "y.txt"));
    ctx->KeyChars("Box5.TXT");
    ctx->KeyPress(ImGuiKey_Enter);
    for (int i = 0; i < 240 && fs::exists(work / "y.txt", ec); ++i) ctx->Yield(1);
    ctx->Yield(4);
    int found = 0;
    for (const auto& de : fs::directory_iterator(work, ec))
    {
        std::string n = de.path().filename().string();
        for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (n == "box5.txt") ++found;
        IM_CHECK(n != "box5.txt.txt");
    }
    IM_CHECK(found == 1);

    LogStep(ctx, "後始末");
    ab->SetKindMask(origMask);
    ab->NavigateTo(assets);
    ctx->Yield(10);
    saferm::RemoveAll(work, ec, assets);
}

// (e) R1-09: 人の編集をすべて Undo で戻すと、保存した状態に戻ったことになり「未保存」が解ける（Redo で再び未保存）。
void T_UndoToSavedStateClearsDirty(ImGuiTestContext* ctx)
{
    namespace fs = std::filesystem;
    EditorContext* ed = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr && app->GetScene() != nullptr);
    if (!ed || !app || !app->GetScene()) return;

    const fs::path probe = fs::path(PathResolver::AssetsDir()) / "scenes" / "_a16_savepoint_probe.json";
    std::error_code ec;
    fs::remove(probe, ec);
    SceneStateGuard guard{ed, app, ed->currentScenePath};
    ed->currentScenePath = probe.string();

    LogStep(ctx, "Ctrl+S で保存して「保存済み」にする");
    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_S | ImGuiMod_Ctrl);
    ctx->Yield(8);
    IM_CHECK(fs::exists(probe, ec));
    IM_CHECK(!ed->IsSceneDirty() && !ed->IsSceneHumanDirty());

    LogStep(ctx, "Box を 2 つ作る → 未保存");
    AddEntity(ctx, "Box");
    AddEntity(ctx, "Box");
    IM_CHECK(ed->IsSceneDirty() && ed->IsSceneHumanDirty());

    LogStep(ctx, "1 つ戻してもまだ未保存、全部戻すと保存した状態 = 未保存でなくなる");
    // FU-E-16: 深さが保存時と違う Undo では内容の指紋（シーン全体の直列化）を走らせず、保存時と同じ深さへ戻った Undo だけ走らせる。
    u64 runs0 = 0, skip0 = 0, runs1 = 0, skip1 = 0, runs2 = 0, skip2 = 0;
    double lastMs = 0.0, maxMs = 0.0;
    AppAccess::SavePointHashStats(runs0, skip0, lastMs, maxMs);
    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(6);
    IM_CHECK(ed->IsSceneDirty() && ed->IsSceneHumanDirty());
    AppAccess::SavePointHashStats(runs1, skip1, lastMs, maxMs);
    IM_CHECK_EQ(runs1, runs0);          // 深さが違う: 直列化を走らせない
    IM_CHECK_EQ(skip1, skip0 + 1);
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(6);
    IM_CHECK(!ed->IsSceneDirty());
    AppAccess::SavePointHashStats(runs2, skip2, lastMs, maxMs);
    IM_CHECK_EQ(runs2, runs1 + 1);      // 保存時と同じ深さ: 1 回だけ走らせて一致を確かめた
    IM_CHECK_EQ(skip2, skip1);
    IM_CHECK(lastMs >= 0.0 && maxMs >= lastMs);
    LogStep(ctx, "保存点の指紋: 1 回 %.2f ms（最大 %.2f ms）、省いた回数 %llu", lastMs, maxMs, static_cast<unsigned long long>(skip2));
    IM_CHECK(!ed->IsSceneHumanDirty());   // 自動保存を止める条件が外れる
    IM_CHECK(!ed->autosaveBlockedByHumanEdits);

    LogStep(ctx, "Redo でまた未保存、もう一度 Undo で解ける");
    ctx->KeyPress(ImGuiKey_Y | ImGuiMod_Ctrl);
    ctx->Yield(6);
    IM_CHECK(ed->IsSceneDirty());
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(6);
    IM_CHECK(!ed->IsSceneDirty());

    LogStep(ctx, "設定が保存時と違う状態（Undo を積まない変更）が混ざると解けない");
    AddEntity(ctx, "Box");
    app->GetScene()->GetPostSettings().evComp += 0.5f;   // Undo できない設定の変更（保存時と違う状態）
    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(6);
    IM_CHECK(ed->IsSceneDirty());
    app->GetScene()->GetPostSettings().evComp -= 0.5f;
    fs::remove(probe, ec);
}

// (e) R1-09: 保存を押さなくても、シーンを開いた直後・新規シーンを作った直後を基準に、全部 Undo で戻せば未保存が解ける。
void T_UndoToBaselineWithoutSave(ImGuiTestContext* ctx)
{
    namespace fs = std::filesystem;
    EditorContext* ed = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr && app->GetScene() != nullptr);
    if (!ed || !app || !app->GetScene()) return;

    const std::string snapshot = app->SaveSceneSnapshot();
    IM_CHECK(!snapshot.empty());
    if (snapshot.empty()) return;
    SceneStateGuard guard{ed, app, ed->currentScenePath};

    auto waitIdle = [&](bool& flag) { for (int i = 0; i < 300 && flag; ++i) ctx->Yield(1); ctx->Yield(30); };

    LogStep(ctx, "シーンを開く（保存はしない）→ Box を作る → Ctrl+Z で未保存が解ける");
    ed->pendingLoadSkipConfirm = true;
    ed->pendingLoadPath = snapshot;
    ctx->Yield(2);
    for (int i = 0; i < 300 && !ed->pendingLoadPath.empty(); ++i) ctx->Yield(1);
    ctx->Yield(40);
    IM_CHECK(!ed->IsSceneDirty());
    AddEntity(ctx, "Box");
    IM_CHECK(ed->IsSceneDirty() && ed->IsSceneHumanDirty());
    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(8);
    IM_CHECK(!ed->IsSceneDirty());
    IM_CHECK(!ed->IsSceneHumanDirty());

    LogStep(ctx, "新規シーンを作る（保存はしない）→ Box を作る → Ctrl+Z で未保存が解ける");
    ed->pendingNewSceneSkipConfirm = true;
    ed->pendingNewScene = true;
    waitIdle(ed->pendingNewScene);
    AddEntity(ctx, "Box");
    IM_CHECK(ed->IsSceneHumanDirty());
    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(8);
    IM_CHECK(!ed->IsSceneDirty());
    IM_CHECK(!ed->IsSceneHumanDirty());

    LogStep(ctx, "後始末（元のシーンへ戻す）");
    ed->pendingLoadSkipConfirm = true;
    ed->pendingLoadPath = snapshot;
    for (int i = 0; i < 300 && !ed->pendingLoadPath.empty(); ++i) ctx->Yield(1);
    ctx->Yield(40);
    std::error_code ec;
    fs::remove(snapshot, ec);
}

// (f) R1-11: 仮想入力でも、未保存の人の編集があるとき Ctrl+N の「作成」で未保存の確認が出る（MCP のセッション中でも）。
void T_NewSceneConfirmUnderVirtualInput(ImGuiTestContext* ctx)
{
    namespace fs = std::filesystem;
    EditorContext* ed = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr && app->GetScene() != nullptr);
    if (!ed || !app || !app->GetScene()) return;
    IM_CHECK(vinput::Enabled());   // このテストは仮想入力下でしか意味が無い

    const fs::path scenes = fs::path(PathResolver::AssetsDir()) / "scenes";
    const fs::path target = scenes / "_a16_newscene_target.json";
    std::error_code ec;
    fs::remove(target, ec);
    const bool origAi = ed->aiSessionEver;
    const std::string snapshot = app->SaveSceneSnapshot();
    SceneStateGuard guard{ed, app, ed->currentScenePath};
    ed->currentScenePath = (scenes / "_a16_newscene_old.json").string();
    ed->aiSessionEver = true;   // MCP が繋がったセッション（以前はここで確認が出ず、黙って退避していた）

    LogStep(ctx, "人の編集（Box）を作る");
    AddEntity(ctx, "Box");
    IM_CHECK(ed->IsSceneHumanDirty());
    const size_t entitiesBefore = app->GetScene()->GetRegistry().storage<entt::entity>().size();

    LogStep(ctx, "Ctrl+N の名前入力で「作成」→ 未保存の確認が出て、まだシーンは入れ替わらない");
    ed->newSceneDialogIsCreate = true;
    std::memset(ed->newSceneNameBuf, 0, sizeof(ed->newSceneNameBuf));
    strncpy_s(ed->newSceneNameBuf, "_a16_newscene_target", _TRUNCATE);
    ed->showNewSceneDialog = true;
    ctx->Yield(4);
    const ImGuiID dlg = FocusWindow(ctx, "//新規シーン###NewScenePopup");
    IM_CHECK(dlg != 0);
    if (dlg != 0) { ctx->SetRef(dlg); ctx->ItemClick("作成"); }
    ctx->Yield(10);
    IM_CHECK(ed->showUnsavedConfirm);
    const ImGuiID confirm = FocusWindow(ctx, "//##UnsavedConfirm");
    IM_CHECK(confirm != 0);
    IM_CHECK(app->GetScene()->GetRegistry().storage<entt::entity>().size() == entitiesBefore);
    IM_CHECK(!fs::exists(target, ec));

    LogStep(ctx, "キャンセルで何も変わらない");
    if (confirm != 0) { ctx->SetRef(confirm); ctx->ItemClick("キャンセル"); }
    for (int i = 0; i < 120 && (ed->showUnsavedConfirm || ed->pendingNewScene); ++i) ctx->Yield(1);
    ctx->Yield(6);
    IM_CHECK(!ed->showUnsavedConfirm && !ed->pendingNewScene);
    IM_CHECK(app->GetScene()->GetRegistry().storage<entt::entity>().size() == entitiesBefore);
    IM_CHECK(ed->IsSceneHumanDirty());
    IM_CHECK(!fs::exists(target, ec));

    LogStep(ctx, "後始末");
    ed->aiSessionEver = origAi;
    if (!snapshot.empty()) { fs::remove(snapshot, ec); }
    fs::remove(target, ec);
}

// (e)/(b) R1-09: 名前を付けて保存（MarkSceneClean を通らない保存）のあとに、保存より前の状態へ Undo で戻しても未保存が解けない。
//  開く → Box → 名前を付けて保存（Box を含むファイルを書く）→ Ctrl+Z で Box が消える = ディスクと違う = 未保存のまま。
void T_UndoAfterSaveAsStaysDirty(ImGuiTestContext* ctx)
{
    namespace fs = std::filesystem;
    EditorContext* ed = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr && app->GetScene() != nullptr);
    if (!ed || !app || !app->GetScene()) return;

    const std::string snapshot = app->SaveSceneSnapshot();
    IM_CHECK(!snapshot.empty());
    if (snapshot.empty()) return;
    SceneStateGuard guard{ed, app, ed->currentScenePath};
    std::error_code ec;
    const fs::path untitled = fs::path(AppAccess::UntitledDir()) / "_mcp_untitled_a16saveas.json";
    const fs::path target   = fs::path(PathResolver::AssetsDir()) / "scenes" / "_a16_saveas_target.json";
    fs::remove(target, ec);

    auto openSnapshot = [&]()
    {
        ed->pendingLoadSkipConfirm = true;
        ed->pendingLoadPath = snapshot;
        ctx->Yield(2);
        for (int i = 0; i < 300 && !ed->pendingLoadPath.empty(); ++i) ctx->Yield(1);
        ctx->Yield(40);   // 保存済みの内容の指紋が取られるまで
    };
    auto saveAsNamed = [&](const char* key)
    {
        ctx->SetRef(kWinHierarchy);
        ctx->KeyPress(key[0] == 'S' ? (ImGuiKey_S | ImGuiMod_Ctrl | ImGuiMod_Shift) : (ImGuiKey_S | ImGuiMod_Ctrl));
        ctx->Yield(8);
        const ImGuiID dlg = FocusWindow(ctx, "//名前を付けて保存###NewScenePopup");
        IM_CHECK(dlg != 0);
        if (dlg == 0) return;
        ctx->SetRef(dlg);
        ctx->ItemInputValue("##SceneName", "_a16_saveas_target");
        ctx->Yield(4);   // 入力欄は Enter で確定する（EnterReturnsTrue）ので、閉じていなければ保存を押す
        if (FocusWindow(ctx, "//名前を付けて保存###NewScenePopup") != 0) { ctx->SetRef(dlg); ctx->ItemClick("保存"); }
        ctx->Yield(8);
        const ImGuiID ow = FocusWindow(ctx, "//名前を付けて保存###SaveAsOverwritePopup");
        if (ow != 0) { ctx->SetRef(ow); ctx->ItemClick("上書き"); ctx->Yield(8); }
    };

    LogStep(ctx, "開く → Box → Ctrl+Shift+S で名前を付けて保存 → Ctrl+Z しても未保存のまま");
    openSnapshot();
    IM_CHECK(!ed->IsSceneDirty());
    AddEntity(ctx, "Box");
    IM_CHECK(ed->IsSceneDirty());
    saveAsNamed("S");
    IM_CHECK(fs::exists(target, ec));
    IM_CHECK(!ed->IsSceneDirty());
    ctx->Yield(10);
    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(8);
    IM_CHECK(ed->IsSceneDirty());
    IM_CHECK(ed->IsSceneHumanDirty());

    LogStep(ctx, "無題（MCP の仮の保存先）→ Box → Ctrl+S で命名して保存 → Ctrl+Z しても未保存のまま");
    fs::remove(target, ec);
    openSnapshot();
    ed->currentScenePath = untitled.string();
    AddEntity(ctx, "Box");
    saveAsNamed("s");
    IM_CHECK(fs::exists(target, ec));
    IM_CHECK(!fs::exists(untitled, ec));
    ctx->Yield(10);
    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(8);
    IM_CHECK(ed->IsSceneDirty());

    LogStep(ctx, "後始末");
    openSnapshot();
    fs::remove(snapshot, ec);
    fs::remove(target, ec);
}

// (g) R1-10: グローバル game.lua の場所は、開いているプロジェクトのルート（BaseDir）の下で解決される。
void T_GameLuaUnderProjectRoot(ImGuiTestContext* ctx)
{
    (void)ctx;
    const std::string base = PathResolver::BaseDir();
    const std::string path = PathResolver::GameLuaPath();
    IM_CHECK(!base.empty());
    IM_CHECK(path.size() > base.size());
    IM_CHECK(path.compare(0, base.size(), base) == 0);   // <project>/scripts/game.lua か <project>/assets/game.lua
    IM_CHECK(path.find("/scripts/game.lua") != std::string::npos || path.find("/assets/game.lua") != std::string::npos);

    // 起動から今までのログで、実際に探した game.lua の場所（「グローバル game.lua はありません（任意）: <path>」）が
    // すべてプロジェクトルートの下にあり、警告（レベル 3 以上）になっていない。
    std::vector<LogEntry> entries;
    Logger::ReadBuffered(0, entries);
    const std::string marker = "グローバル game.lua はありません（任意）: ";
    int outside = 0, warns = 0;
    for (const LogEntry& e : entries)
    {
        const size_t p = e.text.find(marker);
        if (p == std::string::npos) continue;
        if (e.level >= 3) ++warns;
        std::string searched = e.text.substr(p + marker.size());
        std::replace(searched.begin(), searched.end(), '\\', '/');
        if (searched.compare(0, base.size(), base) != 0) ++outside;
    }
    IM_CHECK_EQ(outside, 0);
    IM_CHECK_EQ(warns, 0);

    // 強化（FU-E-16）: 場所は BaseDir 直下の 2 候補のどちらかに正確に一致し、'..' や二重の区切りを含まない。
    // 探しに行った場所（ログ）も、同じ 2 候補のどちらかである（BaseDir の外や別の相対でない）。
    const std::string rel = path.substr(base.size());
    IM_CHECK(rel == "scripts/game.lua" || rel == "assets/game.lua");
    IM_CHECK(path.find("..") == std::string::npos);
    IM_CHECK(path.find("//") == std::string::npos || path.find("//") == 0 || path.find("://") != std::string::npos);
    IM_CHECK(path.find(static_cast<char>(92)) == std::string::npos);   // バックスラッシュ
    int notCandidate = 0, seen = 0;
    for (const LogEntry& e : entries)
    {
        const size_t p = e.text.find(marker);
        if (p == std::string::npos) continue;
        ++seen;
        std::string searched = e.text.substr(p + marker.size());
        std::replace(searched.begin(), searched.end(), static_cast<char>(92), '/');
        if (searched.size() <= base.size()) { ++notCandidate; continue; }
        const std::string r = searched.substr(base.size());
        if (r != "scripts/game.lua" && r != "assets/game.lua") ++notCandidate;
    }
    IM_CHECK_EQ(notCandidate, 0);
    // 「未読み込み」の案内（ランチャー中）は警告にしない。ログに出ていれば情報レベル（2 以下）。
    const std::string launcherMarker = "グローバル game.lua は未読み込み";
    int launcherWarn = 0;
    for (const LogEntry& e : entries)
        if (e.text.find(launcherMarker) != std::string::npos && e.level >= 3) ++launcherWarn;
    IM_CHECK_EQ(launcherWarn, 0);
    (void)seen;
}

// FU-E-1: Application::Update が毎フレーム 1 回 AppAccess::VfxTick を呼ぶ。
// Tick 駆動のフラグを下ろして数フレーム進め、立ち直る（= 毎フレームの呼び出しがある）ことで確かめる。
void T_VfxTickEachFrame(ImGuiTestContext* ctx)
{
    vfx::Runtime& rt = vfx::Runtime::Get();
    rt.SetTickDriven(false);
    ctx->Yield(3);
    IM_CHECK(rt.HasHost());
    IM_CHECK(rt.TickDriven());
}

// FU-E-2: shadingRevision の反映は Run ループ（UpdateLightingUnits の隣）が行う。分割画面でなくても 2 に切り替わり、1 に戻せる。
void T_ShadingRevisionAppliedInRunLoop(ImGuiTestContext* ctx)
{
    Application* app = App();
    IM_CHECK(app && app->GetScene());
    auto& sh = app->GetScene()->GetShadingSettings();
    const u8 prev = sh.shadingRevision;
    int applied = 0, a = 0, b = 0, c = 0, w = 0, f = 0, v = 0;   // FU-E-25: 水 / 植生 / 仮想ジオメトリの本数（ここでは見ない）
    sh.shadingRevision = 2;
    ctx->Yield(3);
    AppAccess::QueryShadingPsos(*app, applied, a, b, c, w, f, v);
    IM_CHECK_EQ(applied, 2);
    sh.shadingRevision = 1;
    ctx->Yield(3);
    AppAccess::QueryShadingPsos(*app, applied, a, b, c, w, f, v);
    IM_CHECK_EQ(applied, 1);
    sh.shadingRevision = prev;
    ctx->Yield(3);
}

// FU-E-11: Graphite のビューポート帯（##ViewportBar）の移動 / 回転 / 拡縮は、アクティブ下線を 1 本だけ描く（ホスト描画）。
//   下線 = アクセント色の NeedleBar（高さ AccentPx）。選択中のボタンの下辺に、左右 4px 内側で整数 px に丸めて出る。
//   ボタン側の下線は ToolUnderlineHosted で止まり、描画の後はフラグが戻る。ほかのテーマ（既定）では帯のホスト描画は出ない。
void T_ViewportToolUnderlineHosted(ImGuiTestContext* ctx)
{
    EditorContext* ed = Editor();
    IM_CHECK(ed != nullptr);
    namespace th = dx12e::theme;
    const th::Variant prevVariant = th::CurrentVariant();
    const GizmoMode   prevMode    = ed->gizmoMode;
    const auto        prevPrefs   = ed->vpPrefs;
    ed->vpPrefs.barVisible = true;

    // 帯の描画リストから、アクセント色の塗りの頂点を拾い、ボタンの下辺付近（[btnMaxY - AccentPx - 1, btnMaxY + 1]）に絞る。
    struct Span { float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f; int verts = 0; };
    auto scan = [&](float rowMaxY, float xMin, float xMax, ImU32 col) -> Span
    {
        Span sp;
        ImGuiWindow* bar = ImGui::FindWindowByName("##ViewportBar");
        if (!bar || !bar->WasActive) return sp;
        const ImDrawList* dl = bar->DrawList;
        for (int i = 0; i < dl->VtxBuffer.Size; ++i)
        {
            const ImDrawVert& v = dl->VtxBuffer[i];
            if (v.col != col) continue;
            if (v.pos.y < rowMaxY - th::AccentPx() - 1.0f || v.pos.y > rowMaxY + 1.0f) continue;
            if (v.pos.x < xMin || v.pos.x > xMax) continue;
            sp.x0 = (std::min)(sp.x0, v.pos.x); sp.x1 = (std::max)(sp.x1, v.pos.x);
            sp.y0 = (std::min)(sp.y0, v.pos.y); sp.y1 = (std::max)(sp.y1, v.pos.y);
            ++sp.verts;
        }
        return sp;
    };

    struct Tool { const char* id; GizmoMode mode; };
    const Tool tools[] = { { "vpMove", GizmoMode::Translate }, { "vpRotate", GizmoMode::Rotate }, { "vpScale", GizmoMode::Scale } };

    for (int pass = 0; pass < 2; ++pass)
    {
        const bool graphite = (pass == 0);
        th::SetVariant(graphite ? th::Variant::Graphite : th::Variant::Default);
        ctx->Yield(6);
        ctx->SetRef("//##ViewportBar");
        const ImGuiTestItemInfo first = ctx->ItemInfo("vpMove/##ib", ImGuiTestOpFlags_NoError);
        const ImGuiTestItemInfo last  = ctx->ItemInfo("vpScale/##ib", ImGuiTestOpFlags_NoError);
        IM_CHECK(first.ID != 0 && last.ID != 0);
        const float xMin = first.RectFull.Min.x - 2.0f, xMax = last.RectFull.Max.x + 2.0f;
        const ImU32 accent = ImGui::GetColorU32(th::Accent);

        for (const Tool& t : tools)
        {
            ed->gizmoMode = t.mode;
            ctx->Yield(6);
            const ImGuiTestItemInfo it = ctx->ItemInfo((std::string(t.id) + "/##ib").c_str(), ImGuiTestOpFlags_NoError);
            IM_CHECK(it.ID != 0);
            IM_CHECK(!ui::anim::ToolUnderlineHosted());   // フレームの終わりでホストのフラグは戻っている
            const Span sp = scan(it.RectFull.Max.y, xMin, xMax, accent);
            if (graphite)
            {
                IM_CHECK(sp.verts > 0);
                // 左右は 4px 内側（整数 px）。1 本だけ = 選択中ボタンの幅の外に出ない
                const float wantX0 = std::floor(it.RectFull.Min.x + ui::Px(4.0f) + 0.5f);
                const float wantX1 = std::floor(it.RectFull.Max.x - ui::Px(4.0f) + 0.5f);
                IM_CHECK(std::fabs(sp.x0 - wantX0) < 0.51f);
                IM_CHECK(std::fabs(sp.x1 - wantX1) < 0.51f);
                IM_CHECK(std::fabs(sp.y1 - std::floor(it.RectFull.Max.y + 0.5f)) < 0.51f);
                IM_CHECK(std::fabs((sp.y1 - sp.y0) - th::AccentPx()) < 0.51f);
            }
            else
                IM_CHECK_EQ(sp.verts, 0);   // 既定テーマでは 1 本のホスト下線は出ない（ネオンの下線は別の色・形）
        }
    }

    th::SetVariant(prevVariant);
    ed->gizmoMode = prevMode;
    ed->vpPrefs   = prevPrefs;
    ctx->Yield(4);
}


// W1-A8 (RM-C3ui): ビューポート帯の品質ドロップダウン。Epic を選ぶ → Undo 1 回で元に戻る。DXR が無い PC では縮退の表示が出る。
void T_ViewportQualityPreset(ImGuiTestContext* ctx)
{
    EditorContext* ed = Editor();
    IM_CHECK(ed != nullptr);
    const QualityPresetUiHook& qh = QualityPresetUi();
    IM_CHECK(qh.Available());
    if (!qh.Available()) return;
    const auto prevPrefs = ed->vpPrefs;
    ed->vpPrefs.barVisible = true;
    ctx->Yield(4);

    constexpr int kLow = static_cast<int>(QualityPresetId::Low), kEpic = static_cast<int>(QualityPresetId::Epic);
    const int prev = qh.get();
    const size_t depth0 = ed->undoSystem.UndoDepth();
    bool startedFromPrev = false;
    if (prev != kLow)
    {
        IM_CHECK(qh.set(kLow));           // 出発点を Low にそろえる（最後に Undo で prev へ戻す）
        startedFromPrev = true;
    }
    ctx->Yield(4);
    IM_CHECK_EQ(qh.get(), kLow);
    const size_t depth1 = ed->undoSystem.UndoDepth();

    LogStep(ctx, "帯の「品質」を開く → Epic を選ぶ");
    // UI v2（既定）では、品質のボタンは上の帯ではなく、シーンの上に浮かぶ左上の塊にある
    const char* const kBar = ui::v2e::On() ? "//##ViewportFloatTL" : "//##ViewportBar";
    ctx->SetRef(kBar);
    IM_CHECK(ctx->ItemInfo("vpQuality/##ldb", ImGuiTestOpFlags_NoError).ID != 0);
    ctx->ItemClick("vpQuality/##ldb");
    ctx->Yield(3);
    ctx->SetRef("//$FOCUSED");
    ctx->ItemClick("Epic##qp3");
    ctx->Yield(4);
    IM_CHECK_EQ(qh.get(), kEpic);
    IM_CHECK_EQ(ed->undoSystem.UndoDepth(), depth1 + 1);   // Undo は 1 回分だけ

    LogStep(ctx, "Epic の縮退の表示（DXR が無い PC だけ）");
    {
        const std::vector<std::string> deg = qh.degrades ? qh.degrades() : std::vector<std::string>{};
        for (const std::string& d : deg) IM_CHECK(!d.empty());
        ctx->LogInfo("縮退 %d 行", static_cast<int>(deg.size()));
        ctx->SetRef(kBar);
        ctx->ItemClick("vpQuality/##ldb");
        ctx->Yield(3);
        ctx->SetRef("//$FOCUSED");
        // 選択中の行をもう一度選んでも Undo は積まれない
        ctx->ItemClick("Epic##qp3");
        ctx->Yield(4);
        IM_CHECK_EQ(ed->undoSystem.UndoDepth(), depth1 + 1);
    }

    LogStep(ctx, "自動を選ぶ → 段と理由が出る → Undo 1 回で Epic へ戻る");
    if (qh.setAuto && qh.autoInfo)
    {
        IM_CHECK(!qh.autoInfo().on);
        ctx->SetRef(kBar);
        ctx->ItemClick("vpQuality/##ldb");
        ctx->Yield(3);
        ctx->SetRef("//$FOCUSED");
        ctx->ItemClick("自動##qpauto");
        ctx->Yield(4);
        const QualityAutoUi a = qh.autoInfo();
        IM_CHECK(a.on && !a.tier.empty() && !a.reason.empty());
        ctx->LogInfo("自動 = %s: %s", a.tier.c_str(), a.reason.c_str());
        IM_CHECK_EQ(ed->undoSystem.UndoDepth(), depth1 + 2);
        ed->undoSystem.Undo();
        ctx->Yield(4);
        IM_CHECK(!qh.autoInfo().on);
        IM_CHECK_EQ(qh.get(), kEpic);
    }

    LogStep(ctx, "Undo 1 回で Low に戻る");
    ed->undoSystem.Undo();
    ctx->Yield(4);
    IM_CHECK_EQ(qh.get(), kLow);
    IM_CHECK_EQ(ed->undoSystem.UndoDepth(), depth1);

    if (startedFromPrev)
    {
        ed->undoSystem.Undo();            // 出発点の Low も戻して、元の品質へ
        ctx->Yield(4);
        IM_CHECK_EQ(qh.get(), prev);
    }
    IM_CHECK_EQ(ed->undoSystem.UndoDepth(), depth0);
    ed->vpPrefs = prevPrefs;
    ctx->Yield(4);
}


// W1-A13 (BUG-30 / BUG-31 / BUG-35): コンソールの例文が動く / 情報が既定で見える / 自動スクロール / 背景モードのインポートの案内。
void T_ConsoleDefaults(ImGuiTestContext* ctx)
{
    const ImGuiID win = FocusWindow(ctx, kWinConsole);
    IM_CHECK(win != 0);
    if (win == 0) return;

    auto listWindow = [&]() -> ImGuiWindow* {
        for (ImGuiWindow* w : ctx->UiContext->Windows)
            if (w->WasActive && std::strstr(w->Name, "##consolelist") != nullptr) return w;
        return nullptr;
    };

    LogStep(ctx, "例文を実行してもエラーにならない（エンティティが無くても）");
    {
        std::vector<LogEntry> tmp;
        const uint64_t cursor = Logger::ReadBuffered(0, tmp);
        ctx->SetRef(win);
        ctx->ItemInputValue("##luainput", kConsoleLuaExample);
        ctx->Yield(8);
        std::vector<LogEntry> got;
        Logger::ReadBuffered(cursor, got);
        bool ranOk = false, luaError = false;
        std::string errText;
        for (const LogEntry& e : got)
        {
            if (e.level >= 4) { luaError = true; errText = e.text; }
            // 入力のエコー（"> ..."）にも文字列が入るので、結果の行（"エンティティ数: <数字>"）だけを見る
            if (e.text.rfind("> ", 0) == 0) continue;
            const size_t p = e.text.find("エンティティ数: ");
            if (p != std::string::npos && p + std::strlen("エンティティ数: ") < e.text.size() &&
                std::isdigit(static_cast<unsigned char>(e.text[p + std::strlen("エンティティ数: ")])))
                ranOk = true;
        }
        if (luaError) IM_ERRORF("例文がエラーになりました: %s", errText.c_str());
        IM_CHECK(!luaError);
        IM_CHECK(ranOk);
    }

    LogStep(ctx, "情報のログが既定で一覧に出て、末尾に自動で追従する");
    {
        ctx->SetRef(win);
        ctx->ItemClick("クリア");
        ctx->Yield(4);
        for (int i = 0; i < 120; ++i) Logger::Info("A13 情報ログ {}", i);
        ctx->Yield(6);
        ImGuiWindow* lw = listWindow();
        IM_CHECK(lw != nullptr);
        if (lw)
        {
            IM_CHECK(lw->ScrollMax.y > 0.0f);   // 情報が表示されている（既定 OFF だと行が無く 0 のまま）
            if (lw->Scroll.y < lw->ScrollMax.y - 2.0f) IM_ERRORF("scroll=%.1f max=%.1f", lw->Scroll.y, lw->ScrollMax.y);
            IM_CHECK(lw->Scroll.y >= lw->ScrollMax.y - 2.0f);
            for (int i = 120; i < 160; ++i) { Logger::Info("A13 情報ログ {}", i); ctx->Yield(1); }
            ctx->Yield(4);
            lw = listWindow();
            IM_CHECK(lw != nullptr);
            if (lw) IM_CHECK(lw->Scroll.y >= lw->ScrollMax.y - 2.0f);

            LogStep(ctx, "上へスクロールして読み戻している間は、新着が来ても位置が変わらない");
            if (lw)
            {
                ctx->SetRef(win);
                ctx->ScrollToY(ImGuiTestRef(lw->ID), 0.0f);
                ctx->Yield(3);
                lw = listWindow();
                IM_CHECK(lw != nullptr);
                if (lw)
                {
                    const float before = lw->Scroll.y;
                    IM_CHECK(before < lw->ScrollMax.y - 10.0f);
                    for (int i = 160; i < 200; ++i) { Logger::Info("A13 情報ログ {}", i); ctx->Yield(1); }
                    ctx->Yield(4);
                    lw = listWindow();
                    IM_CHECK(lw != nullptr);
                    if (lw)
                    {
                        if (std::fabs(lw->Scroll.y - before) > 1.0f) IM_ERRORF("scroll %.1f -> %.1f", before, lw->Scroll.y);
                        IM_CHECK(std::fabs(lw->Scroll.y - before) <= 1.0f);
                    }
                }
            }
        }
    }

    LogStep(ctx, "debug（MCP の接続・切断の 1 件ごと等）は既定の一覧に出ない");
    {
        ctx->SetRef(win);
        ctx->ItemClick("クリア");
        ctx->Yield(4);
        for (int i = 0; i < 200; ++i) Logger::Debug("MCP bridge: client #{} connected ({} connected)", i, 1);
        ctx->Yield(6);
        ImGuiWindow* lw = listWindow();
        IM_CHECK(lw != nullptr);
        if (lw) IM_CHECK(lw->ScrollMax.y <= 0.0f);   // 一覧は空のまま
    }

    LogStep(ctx, "背景モード（ダイアログを出せない）でインポートを押すと案内が出る");
    IM_CHECK(dx12e::guard::Blocked("A13 test probe"));   // UI テスト中は必ず仮想入力扱い（出ないなら環境がおかしい）
    {
        const ImGuiID assets = FocusWindow(ctx, kWinAssets);
        IM_CHECK(assets != 0);
        ui::ToastClearAll();
        ctx->Yield(2);
        ctx->SetRef(assets);
        ctx->ItemClick("**/" ICON_UPLOAD " インポート");
        ctx->Yield(4);
        IM_CHECK(ui::ToastLiveCount() >= 1);
        bool found = false;
        for (const ui::ToastRecord& r : ui::ToastHistory(8))
            if (r.live && r.text.find("import_asset") != std::string::npos) found = true;
        IM_CHECK(found);
    }
}

// W1-A7 (GG-4): 計器のクロム。Graphite だけ、タイトルバー下端の主尺とフォーカス・キャリパー、22px のステータスバー、16px のロゴが出る。
//   黄の予算（kGgSpec.budget: 線の数・画素比・面）は描画リストの三角形から数える（数値は tokens から生成した値を読む）。
//   旧テーマ（既定）では主尺もキャリパーも出ず、ステータスバーは 28px のまま。
namespace
{
struct YellowStats { int components = 0; int fills = 0; float ratio = 0.0f; int wideInTitleBar = 0; float capX0 = 0.0f, capX1 = 0.0f; std::string dump; };

// 描画リストの各三角形を、所属する ImDrawCmd の ClipRect で切って列挙する（スキッサーで全て消える三角形は飛ばす）。
// vis = 外接矩形を ClipRect で切った可視部分、visFrac = 可視部分の面積 / 外接矩形の面積（軸平行図形なので面積比で近似できる）。
template <typename F>
void ForEachVisibleTri(const ImDrawList* dl, F&& f)
{
    for (const ImDrawCmd& cmd : dl->CmdBuffer)
    {
        for (unsigned int k = 0; k + 2 < cmd.ElemCount; k += 3)
        {
            const int i = static_cast<int>(cmd.IdxOffset + k);
            if (i + 2 >= dl->IdxBuffer.Size) break;
            const ImDrawVert& a = dl->VtxBuffer[dl->IdxBuffer[i]];
            const ImDrawVert& b = dl->VtxBuffer[dl->IdxBuffer[i + 1]];
            const ImDrawVert& c = dl->VtxBuffer[dl->IdxBuffer[i + 2]];
            const float bx0 = (std::min)({ a.pos.x, b.pos.x, c.pos.x }), by0 = (std::min)({ a.pos.y, b.pos.y, c.pos.y });
            const float bx1 = (std::max)({ a.pos.x, b.pos.x, c.pos.x }), by1 = (std::max)({ a.pos.y, b.pos.y, c.pos.y });
            const float vx0 = (std::max)(bx0, cmd.ClipRect.x), vy0 = (std::max)(by0, cmd.ClipRect.y);
            const float vx1 = (std::min)(bx1, cmd.ClipRect.z), vy1 = (std::min)(by1, cmd.ClipRect.w);
            if (vx1 <= vx0 || vy1 <= vy0) continue;   // 面積 0 に切られる = 画面に出ない
            const float full = (bx1 - bx0) * (by1 - by0);
            const float frac = full > 0.0f ? ((vx1 - vx0) * (vy1 - vy0)) / full : 1.0f;
            f(a, b, c, ImVec4(vx0, vy0, vx1, vy1), frac);
        }
    }
}

YellowStats AuditYellow(float titleBarMaxY)
{
    namespace th = dx12e::theme;
    ImGuiContext& g = *ImGui::GetCurrentContext();
    const ImVec4 ys[4] = { th::Accent, th::AccentHover, th::AccentPressed, th::NeedleDim };
    ImU32 rgb[4];
    for (int i = 0; i < 4; ++i) rgb[i] = ImGui::ColorConvertFloat4ToU32(ImVec4(ys[i].x, ys[i].y, ys[i].z, 1.0f)) & 0x00FFFFFFu;
    struct Box { float x0, y0, x1, y1, fillArea; };
    std::vector<Box> boxes;
    float area = 0.0f;
    auto scanList = [&](const ImDrawList* dl)
    {
        if (!dl) return;
        ForEachVisibleTri(dl, [&](const ImDrawVert& a, const ImDrawVert& b, const ImDrawVert& c, const ImVec4& vis, float visFrac)
        {
            if (a.col != b.col || b.col != c.col || (a.col >> 24) == 0) return;
            // 文字・アイコンのグリフ（フォントのアトラスを引く三角形）は塗りではない。白画素の UV の三角形だけを数える
            const ImVec2 wu = ImGui::GetCurrentContext()->DrawListSharedData.TexUvWhitePixel;
            if (a.uv.x != wu.x || a.uv.y != wu.y || b.uv.x != wu.x || b.uv.y != wu.y || c.uv.x != wu.x || c.uv.y != wu.y) return;
            const ImU32 key = a.col & 0x00FFFFFFu;
            if (key != rgb[0] && key != rgb[1] && key != rgb[2] && key != rgb[3]) return;
            // 箱は ClipRect で切った可視部分だけ（スキッサーで全部消える図形は数えない）
            Box bx{ vis.x, vis.y, vis.z, vis.w, 0.0f };
            const float tri = std::fabs((b.pos.x - a.pos.x) * (c.pos.y - a.pos.y) - (c.pos.x - a.pos.x) * (b.pos.y - a.pos.y)) * 0.5f * visFrac;
            bx.fillArea = tri;
            area += tri;
            boxes.push_back(bx);
        });
    };
    for (ImGuiWindow* w : g.Windows)
        if (w->WasActive && !w->Hidden && w->Viewport == ImGui::GetMainViewport()) scanList(w->DrawList);
    // 触れ合う箱を 1 つの連結成分にまとめる（1px の隙間までつなぐ）
    bool merged = true;
    while (merged)
    {
        merged = false;
        for (size_t i = 0; i < boxes.size() && !merged; ++i)
            for (size_t j = i + 1; j < boxes.size() && !merged; ++j)
            {
                const Box p = boxes[i], q = boxes[j];
                if (p.x0 <= q.x1 + 1.0f && q.x0 <= p.x1 + 1.0f && p.y0 <= q.y1 + 1.0f && q.y0 <= p.y1 + 1.0f)
                {
                    boxes[i] = Box{ (std::min)(p.x0, q.x0), (std::min)(p.y0, q.y0), (std::max)(p.x1, q.x1), (std::max)(p.y1, q.y1), p.fillArea + q.fillArea };
                    boxes.erase(boxes.begin() + static_cast<std::ptrdiff_t>(j));
                    merged = true;
                }
            }
    }
    YellowStats st;
    st.components = static_cast<int>(boxes.size());
    const float sc = th::Scale();
    const float minSide = std::floor(4.0f * sc + 0.5f);   // 4x4 の面の窓は DPI に合わせて round(4 x scale)
    for (const Box& b : boxes)
    {
        const float w = b.x1 - b.x0, h = b.y1 - b.y0;
        // 塗り = 短辺と面積が窓以上で、外接矩形がほぼ塗りつぶされているもの（線 + 顎の外接矩形は塗りではない）
        if (w * h >= 16.0f * sc * sc && (std::min)(w, h) >= minSide && b.fillArea >= 0.85f * w * h) ++st.fills;
        { char tmp[96]; std::snprintf(tmp, sizeof(tmp), "[%.0f,%.0f %.0fx%.0f]", b.x0, b.y0, w, h); st.dump += tmp; }
        if (w >= 100.0f * sc && b.y1 <= titleBarMaxY + 1.0f) { ++st.wideInTitleBar; st.capX0 = b.x0; st.capX1 = b.x1; }
    }
    const ImVec2 ds = ImGui::GetMainViewport()->Size;
    st.ratio = ds.x * ds.y > 0.0f ? area / (ds.x * ds.y) : 0.0f;
    return st;
}

// 可視（ClipRect 内）の三角形の頂点だけを数える。yMin/yMax を渡すと、可視部分がその帯に収まるものだけを数える。
int CountVertsWithColor(const ImDrawList* dl, ImU32 col, float yMin = -1e30f, float yMax = 1e30f)
{
    int n = 0;
    if (!dl) return 0;
    ForEachVisibleTri(dl, [&](const ImDrawVert& a, const ImDrawVert& b, const ImDrawVert& c, const ImVec4& vis, float)
    {
        if (vis.y < yMin - 0.5f || vis.w > yMax + 0.5f) return;
        n += (a.col == col) + (b.col == col) + (c.col == col);
    });
    return n;
}
} // namespace

void T_GraphiteChrome(ImGuiTestContext* ctx)
{
    EditorContext* ed = Editor();
    IM_CHECK(ed != nullptr);
    namespace th = dx12e::theme;
    const th::Variant prev = th::CurrentVariant();

    for (int pass = 0; pass < 2; ++pass)
    {
        const bool graphite = (pass == 0);
        th::SetVariant(graphite ? th::Variant::Graphite : th::Variant::Default);
        ctx->Yield(8);
        const ImGuiID hier = FocusWindow(ctx, kWinHierarchy);
        IM_CHECK(hier != 0);
        ctx->Yield(8);

        ImGuiWindow* tb = ImGui::FindWindowByName("##Toolbar");
        ImGuiWindow* sb = ImGui::FindWindowByName("##StatusBar");
        IM_CHECK(tb != nullptr && tb->WasActive && sb != nullptr && sb->WasActive);
        if (!tb || !sb) break;
        const th::Spec& sp = th::CurrentSpec();
        const float titleBottom = tb->MenuBarRect().Max.y;
        const ImRect logo = EditorChrome::LogoRectScreen();

        if (graphite)
        {
            IM_CHECK(sp.gg != nullptr);
            if (!sp.gg) break;
            const th::gg::GgSpec& gg = *sp.gg;
            // 寸法
            ctx->LogInfo("statusbar h=%.2f want=%.2f scale=%.2f", sb->Size.y, ui::Px(static_cast<float>(gg.layout.statusBarH)), th::Scale());
            IM_CHECK(std::fabs(sb->Size.y - ui::Px(static_cast<float>(gg.layout.statusBarH))) < 0.51f);
            IM_CHECK(std::fabs(logo.GetWidth() - ui::Px(16.0f)) < 0.51f && std::fabs(logo.GetHeight() - ui::Px(16.0f)) < 0.51f);
            IM_CHECK(logo.Min.y >= tb->Pos.y && logo.Max.y <= titleBottom + 0.5f);
            // 主尺: タイトルバーの描画リストに主目盛りの色の頂点がある
            const ImU32 major = ImGui::GetColorU32(gg.chrome.tickMajor);
            const ImU32 minor = ImGui::GetColorU32(gg.chrome.tickMinor);
            // 可視（ClipRect 内）の目盛りだけを数え、かつタイトルバー下端の帯（主目盛りの高さ）に収まっていること
            const float rulerTop = titleBottom - ui::Px(static_cast<float>(gg.deco.scaleMajorH)) - 1.0f;
            IM_CHECK(CountVertsWithColor(tb->DrawList, major, rulerTop, titleBottom) >= 3 * 10);
            IM_CHECK(CountVertsWithColor(tb->DrawList, minor, rulerTop, titleBottom) >= 3 * 20);
            IM_CHECK(CountVertsWithColor(tb->DrawList, major) == CountVertsWithColor(tb->DrawList, major, rulerTop, titleBottom));
            // 黄の予算（編集中）
            const YellowStats st = AuditYellow(titleBottom);
            ctx->LogInfo("yellow: components=%d fills=%d ratio=%.4f caliper=[%.1f,%.1f] fillBoxes=%s", st.components, st.fills, st.ratio, st.capX0, st.capX1, st.dump.c_str());
            IM_CHECK(st.wideInTitleBar == 1);   // フォーカス・キャリパー（線 + 顎で 1 つの成分）
            IM_CHECK(st.components >= 1 && st.components <= gg.budget.editLinesMax);
            IM_CHECK(st.fills <= gg.budget.editFillsMax);
            IM_CHECK(st.ratio <= gg.budget.editPixelRatioMax * 0.01f);
            // キャリパーはフォーカス中パネル（ヒエラルキー）の全幅
            ImGuiWindow* hw = ImGui::FindWindowByName(kWinHierarchyName);
            IM_CHECK(hw != nullptr);
            if (hw && hw->DockNode)
            {
                IM_CHECK(std::fabs(st.capX0 - std::floor(hw->DockNode->Pos.x + 0.5f)) < 1.01f);
                IM_CHECK(std::fabs(st.capX1 - std::floor(hw->DockNode->Pos.x + hw->DockNode->Size.x + 0.5f)) < 1.01f);
            }
            // 別のパネルへフォーカスを移すとキャリパーの範囲も移る
            const ImGuiID con = FocusWindow(ctx, kWinConsole);
            if (con != 0)
            {
                ctx->Yield(8);
                const YellowStats st2 = AuditYellow(ImGui::FindWindowByName("##Toolbar")->MenuBarRect().Max.y);
                IM_CHECK(st2.wideInTitleBar == 1);
                IM_CHECK(std::fabs(st2.capX0 - st.capX0) > 1.0f || std::fabs(st2.capX1 - st.capX1) > 1.0f);
            }
        }
        else
        {
            const th::Spec& gsp = th::SpecOf(th::Variant::Graphite);
            IM_CHECK(gsp.gg != nullptr);
            if (gsp.gg)
            {
                const ImU32 major = ImGui::GetColorU32(gsp.gg->chrome.tickMajor);
                IM_CHECK_EQ(CountVertsWithColor(tb->DrawList, major), 0);       // 主尺は出ない
            }
            // ステータスバーは従来のまま（論理 28。ImGui の WindowMinSize で実寸はそれ以上になりうる）。Graphite の 22 にはならない
            IM_CHECK(sb->Size.y >= ui::Px(28.0f) - 0.51f);
            const YellowStats st = AuditYellow(titleBottom);
            IM_CHECK_EQ(st.wideInTitleBar, 0);                                   // キャリパーは出ない
        }
    }

    th::SetVariant(prev);
    ctx->Yield(6);
}


// ============================================================================
// v3.0.1 エディタ UI の修正の回帰テスト（再生枠 / 未保存フラグ / ワークスペースのドック / Play のフィット）
// ============================================================================
namespace
{
bool V301WaitMode(ImGuiTestContext* ctx, Application* app, Application::EngineMode m)
{
    for (int i = 0; i < 300 && app->GetEngineMode() != m; ++i) ctx->Yield();
    ctx->Yield(10);
    return app->GetEngineMode() == m;
}
void V301SetScale(ImGuiTestContext* ctx, Application* app, float sc)
{
    app->SetUiScaleOverride(sc);
    for (int f = 0; f < 90; ++f)
    {
        ctx->Yield(1);
        const bool sizeOk = !app->IsBackground() || (std::fabs(static_cast<float>(app->GetClientWidthPx()) - 1920.0f * sc) < 1.5f
                                                     && std::fabs(static_cast<float>(app->GetClientHeightPx()) - 1080.0f * sc) < 1.5f);
        if (std::fabs(app->GetUiScale() - sc) < 0.001f && sizeOk && f >= 4) break;
    }
    ctx->Yield(10);
}
void V301GoWorkspace(ImGuiTestContext* ctx, EditorContext* ed, const char* id)
{
    ed->pendingWorkspace = id;
    ctx->Yield(30);
}
} // namespace

// 再生枠と Play のフィット: Play 中は背景描画リストに黄の閉じ枠（play.frame）が出て、編集中は出ない。
// 3D の矩形は Editor ⇄ Play で揺れず（枠はガターの中）、既定「フィット」のままなので左右に黒帯が出ない（16:9 固定にならない）。
void T_PlayFrameGutterFill(ImGuiTestContext* ctx)
{
    namespace th = dx12e::theme;
    EditorContext* ed  = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr);
    if (!ed || !app) return;
    const th::Spec& sp = th::CurrentSpec();
    if (!sp.gg) LogStep(ctx, "Graphite でないテーマ: 再生枠の色の検査は省く");

    V301GoWorkspace(ctx, ed, "level");
    const ImU32 frameCol = sp.gg ? ImGui::GetColorU32(sp.gg->chrome.playFrame) : 0u;
    ImDrawList* bg = ImGui::GetBackgroundDrawList(ImGui::GetMainViewport());
    const int editFrameVerts = sp.gg ? CountVertsWithColor(bg, frameCol) : 0;
    const float ex = ed->viewportX, ey = ed->viewportY, ew = ed->viewportW, eh = ed->viewportH;
    LogStep(ctx, "編集中の 3D 矩形 %.0f,%.0f %.0fx%.0f / 黄の頂点 %d", ex, ey, ew, eh, editFrameVerts);
    IM_CHECK_EQ(editFrameVerts, 0);
    IM_CHECK(ed->vpPrefs.aspectIndex == vp::kAspectDefault);

    app->RequestMode(Application::EngineMode::Playing);
    IM_CHECK(V301WaitMode(ctx, app, Application::EngineMode::Playing));
    ctx->Yield(6);
    if (sp.gg)
    {
        bg = ImGui::GetBackgroundDrawList(ImGui::GetMainViewport());
        const int playVerts = CountVertsWithColor(bg, frameCol);
        LogStep(ctx, "Play 中の黄の頂点 %d", playVerts);
        IM_CHECK_GE(playVerts, 4 * 4);   // 4 辺ぶんの矩形（各 4 頂点）
    }
    LogStep(ctx, "Play 中の 3D 矩形 %.0f,%.0f %.0fx%.0f", ed->viewportX, ed->viewportY, ed->viewportW, ed->viewportH);
    IM_CHECK_LT(std::fabs(ed->viewportX - ex), 1.0f);
    IM_CHECK_LT(std::fabs(ed->viewportY - ey), 1.0f);
    IM_CHECK_LT(std::fabs(ed->viewportW - ew), 1.0f);
    IM_CHECK_LT(std::fabs(ed->viewportH - eh), 1.0f);
    // v3.8.2: Play 中も 16:9 を保つ（余りは帯）
    IM_CHECK_LT(std::fabs(ed->viewportW / ed->viewportH - 16.0f / 9.0f), 0.02f);

    app->RequestMode(Application::EngineMode::Editor);
    IM_CHECK(V301WaitMode(ctx, app, Application::EngineMode::Editor));
    if (sp.gg)
    {
        bg = ImGui::GetBackgroundDrawList(ImGui::GetMainViewport());
        IM_CHECK_EQ(CountVertsWithColor(bg, frameCol), 0);   // Stop で枠は消える
    }
}

// ワークスペースの切替・Play・Stop だけでは、保存したシーンの指紋は変わらない（タイトルの * が付かない）。
void T_PlayWorkspaceKeepClean(ImGuiTestContext* ctx)
{
    namespace fs = std::filesystem;
    EditorContext* ed  = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr && app->GetScene() != nullptr);
    if (!ed || !app || !app->GetScene()) return;

    const fs::path probe = fs::path(PathResolver::AssetsDir()) / "scenes" / "_v301_clean_probe.json";
    std::error_code ec;
    fs::remove(probe, ec);
    SceneStateGuard guard{ed, app, ed->currentScenePath};
    ed->currentScenePath = probe.string();

    LogStep(ctx, "Ctrl+S で保存して「保存済み」にする");
    ctx->SetRef(kWinHierarchy);
    ctx->KeyPress(ImGuiKey_S | ImGuiMod_Ctrl);
    ctx->Yield(8);
    IM_CHECK(fs::exists(probe, ec));
    IM_CHECK(!ed->IsSceneDirty());

    auto report = [&](const char* what, const char* id) {
        if (ed->IsSceneDirty())
            IM_ERRORF("%s (ws=%s editSeq=%llu saved=%llu settings=%llu savedSettings=%llu)", what, id,
                      static_cast<unsigned long long>(ed->undoSystem.EditSeq()), static_cast<unsigned long long>(ed->sceneSavedSeq),
                      static_cast<unsigned long long>(ed->settingsHash), static_cast<unsigned long long>(ed->savedSettingsHash));
    };

    for (const char* id : {"material", "lighting", "vfx", "ui", "animation", "level"})
    {
        LogStep(ctx, "ワークスペース %s へ切り替え", id);
        V301GoWorkspace(ctx, ed, id);
        IM_CHECK(ed->currentWorkspace == id);
        report("ワークスペースを切り替えただけで未保存になった", id);
    }

    for (const char* id : {"level", "lighting", "material"})
    {
        V301GoWorkspace(ctx, ed, id);
        LogStep(ctx, "ワークスペース %s で Play → Stop", id);
        app->RequestMode(Application::EngineMode::Playing);
        IM_CHECK(V301WaitMode(ctx, app, Application::EngineMode::Playing));
        ctx->Yield(20);
        report("Play に入っただけで未保存になった", id);
        app->RequestMode(Application::EngineMode::Editor);
        IM_CHECK(V301WaitMode(ctx, app, Application::EngineMode::Editor));
        ctx->Yield(20);
        report("Stop で戻ったら未保存になった", id);
    }
    V301GoWorkspace(ctx, ed, "level");
    fs::remove(probe, ec);
}

// ライティング / マテリアルのワークスペースは、開いた窓をすべてドックへ置く（浮かせない）。
// 窓は 3D の矩形と重ならず、DPI 1.0 / 1.5 のどちらでも、ヒエラルキー・インスペクター・アセットブラウザが互いに重ならない。
void T_WorkspacesDockPanels(ImGuiTestContext* ctx)
{
    EditorContext* ed  = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr);
    if (!ed || !app) return;
    const float origOverride = dpi::Override();

    auto overlap = [](const ImRect& a, const ImRect& b) {
        const float ix = std::min(a.Max.x, b.Max.x) - std::max(a.Min.x, b.Min.x);
        const float iy = std::min(a.Max.y, b.Max.y) - std::max(a.Min.y, b.Min.y);
        return (ix > 1.0f && iy > 1.0f) ? ix * iy : 0.0f;
    };
    auto rectOf = [](const ImGuiWindow* w) { return ImRect(w->Pos, ImVec2(w->Pos.x + w->Size.x, w->Pos.y + w->Size.y)); };

    for (float sc : {1.0f, 1.5f})
    {
        LogStep(ctx, "倍率 %.2f", sc);
        V301SetScale(ctx, app, sc);
        for (const char* id : {"lighting", "material"})
        {
            LogStep(ctx, "ワークスペース %s（倍率 %.2f）", id, sc);
            V301GoWorkspace(ctx, ed, "level");
            V301GoWorkspace(ctx, ed, id);
            ctx->Yield(20);

            int toolsOpen = 0, docked = 0;
            const ImRect vpRect(ImVec2(ed->viewportX, ed->viewportY), ImVec2(ed->viewportX + ed->viewportW, ed->viewportY + ed->viewportH));
            for (const tools::Desc& d : tools::kAll)
            {
                if (!(ed->*(d.flag)) || !d.imguiName || !d.imguiName[0]) continue;
                if (std::strcmp(d.id, "diagnostics") == 0) continue;
                ++toolsOpen;
                ImGuiWindow* w = ImGui::FindWindowByName(d.imguiName);
                IM_CHECK(w != nullptr);
                if (!w) continue;
                if (w->DockNode == nullptr && !w->DockIsActive)
                {
                    IM_ERRORF("ワークスペース %s: 浮いている窓が残っている: %s", id, w->Name);
                    continue;
                }
                ++docked;
                if (std::strcmp(d.id, id) == 0 && !w->DockTabIsVisible)   // そのワークスペースの主役のタブが前面（インスペクターのままにしない）
                    IM_ERRORF("ワークスペース %s: 主役のタブ '%s' が前面でない", id, w->Name);
                if (w->WasActive && overlap(rectOf(w), vpRect) > 0.0f)
                    IM_ERRORF("ワークスペース %s: 窓 '%s' が 3D の矩形に重なる", id, w->Name);
            }
            IM_CHECK_GT(toolsOpen, 0);
            IM_CHECK_EQ(docked, toolsOpen);

            ImGuiWindow* panels[3] = {ImGui::FindWindowByName(kWinHierarchyName), ImGui::FindWindowByName("インスペクター"), ImGui::FindWindowByName("アセットブラウザ")};
            for (int a = 0; a < 3; ++a)
            {
                IM_CHECK(panels[a] != nullptr && panels[a]->WasActive);
                if (!panels[a]) continue;
                IM_CHECK_GT(panels[a]->Size.x, ui::Px(120.0f));
                for (int b = a + 1; b < 3; ++b)
                    if (panels[b] && overlap(rectOf(panels[a]), rectOf(panels[b])) > 0.0f)
                        IM_ERRORF("ワークスペース %s: '%s' と '%s' が重なる", id, panels[a]->Name, panels[b]->Name);
            }
        }
        V301GoWorkspace(ctx, ed, "level");
    }

    app->SetUiScaleOverride(origOverride);
    ctx->Yield(20);
}


// 再生中（一時停止）のシーンビュー: 描画に使っているカメラ自身の視錐台の枠は描かない。
// 編集中に選んだカメラの枠は従来どおり出る。一時停止して飛び回り、視点がそのカメラから離れたら枠はまた出る。
void T_PlayOwnCameraFrustumHidden(ImGuiTestContext* ctx)
{
    EditorContext* ed  = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr && app->GetScene() != nullptr && app->GetEditorIconRenderer() != nullptr);
    if (!ed || !app || !app->GetScene() || !app->GetEditorIconRenderer()) return;
    auto& reg = app->GetScene()->GetRegistry();

    entt::entity cam = entt::null;
    for (auto e : reg.view<CameraComponent, Transform>())
        if (reg.get<CameraComponent>(e).isActive) { cam = e; break; }
    if (cam == entt::null)
    {
        cam = reg.create();
        reg.emplace<NameTag>(cam, NameTag{"UiTestFrustumCam"});
        reg.emplace<Transform>(cam);
        CameraComponent cc; cc.isActive = true;
        reg.emplace<CameraComponent>(cam, cc);
    }
    V301GoWorkspace(ctx, ed, "level");
    ed->Select(cam);
    ctx->Yield(8);
    LogStep(ctx, "編集中: 選んだカメラのアイコンと枠は出る（従来どおり）");
    IM_CHECK_EQ(AppAccess::EditorIconsLastStats().cameraIcons, 1);
    IM_CHECK_EQ(AppAccess::EditorIconsLastStats().frustums, 1);

    app->RequestMode(Application::EngineMode::Playing);
    IM_CHECK(V301WaitMode(ctx, app, Application::EngineMode::Playing));
    ctx->Yield(6);
    ed->paused = true;   // F1 と同じ
    ctx->Yield(12);
    LogStep(ctx, "一時停止直後（視点はそのカメラのまま）: アイコンも枠も出ない");
    IM_CHECK_EQ(AppAccess::EditorIconsLastStats().cameraIcons, 0);
    IM_CHECK_EQ(AppAccess::EditorIconsLastStats().frustums, 0);

    AppAccess::NudgeViewCameraForTest(*app, 3.0f);
    ctx->Yield(6);
    LogStep(ctx, "飛び回って視点が離れた: アイコンも枠も出る");
    IM_CHECK_EQ(AppAccess::EditorIconsLastStats().cameraIcons, 1);
    IM_CHECK_EQ(AppAccess::EditorIconsLastStats().frustums, 1);

    app->RequestMode(Application::EngineMode::Editor);
    IM_CHECK(V301WaitMode(ctx, app, Application::EngineMode::Editor));
    ctx->Yield(6);
    IM_CHECK_EQ(AppAccess::EditorIconsLastStats().frustums, 1);
}

// マテリアルのワークスペース（右の狭い列にドックされたマテリアルエディタ）: プレビューは列の幅と高さに収まる正方形で、
// 上のボタン行（新規 / 画像から作成… / マテリアルグラフ…）は右端で切れない。DPI 1.0 / 1.5 / 2.0。
void T_MaterialEditorNoClip(ImGuiTestContext* ctx)
{
    EditorContext* ed  = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr);
    if (!ed || !app) return;
    const float origOverride = dpi::Override();

    for (float sc : {1.0f, 1.5f, 2.0f})
    {
        LogStep(ctx, "倍率 %.2f", sc);
        V301SetScale(ctx, app, sc);
        V301GoWorkspace(ctx, ed, "level");
        V301GoWorkspace(ctx, ed, "material");
        ctx->Yield(30);

        const tools::Desc* d = tools::Find("material");
        IM_CHECK(d != nullptr);
        if (!d) break;
        ImGuiWindow* w = ImGui::FindWindowByName(d->imguiName);
        IM_CHECK(w != nullptr && w->WasActive);
        if (!w || !w->WasActive) break;
        ImGui::SetScrollY(w, 0.0f);   // 前のテストが窓をスクロールしたままでも、先頭から見る
        ctx->Yield(6);
        const ImRect inner = w->InnerRect;
        LogStep(ctx, "マテリアルエディタの窓 幅 %.0f 高さ %.0f（画面 %.0f）", w->Size.x, w->Size.y, ImGui::GetMainViewport()->Size.x);
        IM_CHECK_LT(w->Size.x, ImGui::GetMainViewport()->Size.x * 0.45f);   // 狭い右の列にいる

        auto within = [&](const char* what, const char* leaf, bool square) {
            const std::string path = std::string(kWinMaterial) + "/" + leaf;
            const ImGuiTestItemInfo it = ctx->ItemInfo(path.c_str(), ImGuiTestOpFlags_NoError);
            if (it.ID == 0) { IM_ERRORF("倍率 %.2f: '%s' が見つからない", sc, what); return; }
            const ImRect r = it.RectFull;
            if (r.Min.x < inner.Min.x - 1.0f || r.Max.x > inner.Max.x + 1.0f)
                IM_ERRORF("倍率 %.2f: '%s' が窓の幅に収まらない（%.0f..%.0f / 窓 %.0f..%.0f）", sc, what, r.Min.x, r.Max.x, inner.Min.x, inner.Max.x);
            if (r.Min.y < inner.Min.y - 1.0f || r.Max.y > inner.Max.y + 1.0f)
                IM_ERRORF("倍率 %.2f: '%s' が窓の高さに収まらない（%.0f..%.0f / 窓 %.0f..%.0f）", sc, what, r.Min.y, r.Max.y, inner.Min.y, inner.Max.y);
            if (square && std::fabs(r.GetWidth() - r.GetHeight()) > 1.5f)
                IM_ERRORF("倍率 %.2f: '%s' が正方形でない（%.0f x %.0f）", sc, what, r.GetWidth(), r.GetHeight());
            IM_CHECK_GT(r.GetWidth(), ui::Px(40.0f));   // 潰れていない
        };
        within("プレビュー", "##previewOrbit", true);
        within("新規", "新規 New", false);
        within("画像から作成", "画像から作成... Import Image", false);
        within("マテリアルグラフ", "マテリアルグラフ... Node Graph", false);
    }

    V301GoWorkspace(ctx, ed, "level");
    app->SetUiScaleOverride(origOverride);
    ctx->Yield(20);
}
// W2-A3 / BUG-05 / BUG-32: 20 件の操作（Spawn / 位置 / 色 / 親子付け / Group / Lua のプロパティ / Delete）を積み、Play → Stop →
// Ctrl+Z を 20 回で全部戻る。選択とヒエラルキーの開閉は Stop の前と同じ。コマンドは Undo の履歴へ直に積む（決定的）。
void T_UndoPlayStopFull(ImGuiTestContext* ctx)
{
    EditorContext* ed  = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr);
    if (!ed || !app) return;
    Scene* scene = app->GetScene();
    IM_CHECK(scene != nullptr);
    if (!scene) return;

    const std::string snapshot = app->SaveSceneSnapshot();   // 終わったら元のシーンへ戻す
    const std::string origPath = ed->currentScenePath;
    auto& reg = scene->GetRegistry();

    auto countNames = [&]() { size_t n = 0; for (auto e : reg.view<NameTag>()) { (void)e; ++n; } return n; };
    auto newBox = [&](std::vector<entt::entity>& known) -> entt::entity {
        AddEntity(ctx, "Box");
        entt::entity found = entt::null;
        for (auto e : reg.view<NameTag>())
            if (std::find(known.begin(), known.end(), e) == known.end()) found = e;
        if (found != entt::null) known.push_back(found);
        return found;
    };
    auto guidOf = [&](entt::entity e) -> uint64_t {
        const auto* g = reg.try_get<EntityGuid>(e);
        return g ? g->value : 0;
    };

    auto byGuid = [&](uint64_t g) {
        for (auto e : reg.view<NameTag>()) if (guidOf(e) == g) return e;
        return entt::entity{entt::null};
    };

    LogStep(ctx, "Play に要るカメラを足す");
    {
        const entt::entity cam = reg.create();
        reg.emplace<NameTag>(cam, NameTag{"UiTestPlayCam"});
        reg.emplace<Transform>(cam);
        CameraComponent cc; cc.isActive = true;
        reg.emplace<CameraComponent>(cam, cc);
    }
    const size_t namesBefore = countNames();
    const size_t depth0 = ed->undoSystem.UndoDepth();
    std::vector<entt::entity> known;
    for (auto e : reg.view<NameTag>()) known.push_back(e);

    do {   // 続けられないときは break で後始末へ
    LogStep(ctx, "20 件の操作を積む（1〜3: Box を 3 つ作る）");
    const entt::entity e1 = newBox(known), e2 = newBox(known), e3 = newBox(known), e4 = newBox(known);
    IM_CHECK(e1 != entt::null && e2 != entt::null && e3 != entt::null);
    if (e1 == entt::null || e2 == entt::null || e3 == entt::null) break;
    if (!reg.all_of<MeshRenderer, Transform>(e1) || !reg.all_of<MeshRenderer, Transform>(e2)) break;

    auto move = [&](entt::entity e, float dx) {
        const Transform b = reg.get<Transform>(e);
        reg.get<Transform>(e).position.x += dx;
        ed->undoSystem.PushCommand(std::make_unique<TransformCommand>(&reg, e, b, reg.get<Transform>(e)));
    };
    auto recolor = [&](entt::entity e, float metallic) {
        PbrOverrides b = PbrOverrides::From(reg.get<MeshRenderer>(e));
        PbrOverrides a = b; a.metallic = metallic;
        a.ApplyTo(reg.get<MeshRenderer>(e));
        ed->undoSystem.PushCommand(std::make_unique<PBRCommand>(&reg, e, b, a));
    };
    const float e1x0 = reg.get<Transform>(e1).position.x;
    const float e2x0 = reg.get<Transform>(e2).position.x;
    const float e1Metal0 = PbrOverrides::From(reg.get<MeshRenderer>(e1)).metallic;
    const float e2Metal0 = PbrOverrides::From(reg.get<MeshRenderer>(e2)).metallic;
    move(e1, 2.0f); move(e2, 3.0f); move(e3, 4.0f);          // 4〜6: 位置
    recolor(e1, 0.5f); recolor(e2, 0.25f);                   // 7〜8: 色
    for (entt::entity c : {e2, e3})                          // 9〜10: 親子付け（e1 の子にする）
    {
        const Transform b = reg.get<Transform>(c);
        reg.get<Transform>(c).parent = e1;
        ed->undoSystem.PushCommand(std::make_unique<TransformCommand>(&reg, c, b, reg.get<Transform>(c)));
    }
    {                                                        // 11: Group（e2, e3 を空の親へ）
        const entt::entity g = reg.create();
        reg.emplace<NameTag>(g, NameTag{"UiTestGroup"});
        reg.emplace<Transform>(g);
        std::vector<std::pair<entt::entity, entt::entity>> kids{ {e2, e1}, {e3, e1} };
        reg.get<Transform>(e2).parent = g;
        reg.get<Transform>(e3).parent = g;
        ed->undoSystem.PushCommand(std::make_unique<GroupCommand>(&reg, "Group", g, entt::null, kids));
    }
    {                                                        // 12: Lua のプロパティ
        LuaScript ls; ls.enabled = false;
        ls.scriptPath = "scripts/__uitest_a3_full.lua";   // 空だと Stop の復元でコンポーネントごと消える（保存されない）。ファイルは無くてよい（無効）
        ScriptProp sp; sp.name = "speed"; sp.type = ScriptPropType::Float; sp.num = 1.0;
        ls.props = { sp };
        reg.emplace<LuaScript>(e1, std::move(ls));
        ScriptProp after = sp; after.num = 7.0;
        ScriptPropertyChange ch;
        IM_CHECK(MakeScriptPropertyChange(reg, e1, "speed", sp, after, ch));
        reg.get<LuaScript>(e1).props[0] = after;
        ed->undoSystem.PushCommand(std::make_unique<ScriptPropertyUndo>(&reg, ch));
    }
    const uint64_t g1 = guidOf(e1), g2 = guidOf(e2);
    IM_CHECK(g1 != 0 && g2 != 0);
    {                                                        // 13: e3 を削除（人の操作と同じ経路: 選択 → 削除コマンド → 遅延削除）
        ed->Select(e3);
        const size_t before = ed->undoSystem.UndoDepth();
        cmd::Env env; env.scene = scene; env.assetsDir = PathResolver::AssetsDir();
        IM_CHECK(cmd::Execute(*ed, env, "edit.delete"));
        for (int i = 0; i < 30 && ed->undoSystem.UndoDepth() == before; ++i) ctx->Yield();
        IM_CHECK(ed->undoSystem.UndoDepth() == before + 1);
        IM_CHECK(!reg.valid(e3));
    }
    IM_CHECK(e4 != entt::null);                              // 14: 4 つ目の Box（作成は最初にまとめた。作成の窓操作と他の操作の順を分ける）
    const std::string prefabRel = "prefabs/__uitest_a3full.prefab";   // 15: プレハブの展開
    {
        const std::string assets = PathResolver::AssetsDir();
        const entt::entity src = reg.create();
        reg.emplace<NameTag>(src, NameTag{"UiTestA3PrefabSrc"});
        reg.emplace<Transform>(src, Transform{});
        std::error_code pec;
        std::filesystem::create_directories(std::filesystem::path(assets + prefabRel).parent_path(), pec);
        const bool saved = SceneSerializer::SavePrefab(*scene, src, assets + prefabRel, assets);
        reg.destroy(src);
        IM_CHECK(saved);
        const size_t before = ed->undoSystem.UndoDepth();
        PendingSpawnRequest pr; pr.modelPath = prefabRel;
        ed->pendingSpawns.push_back(pr);
        for (int i = 0; i < 30 && ed->undoSystem.UndoDepth() == before; ++i) ctx->Yield();
        IM_CHECK(ed->undoSystem.UndoDepth() == before + 1);
        std::filesystem::remove(assets + prefabRel, pec);
    }
    for (int i = 0; i < 5; ++i) move(e1, 1.0f);              // 16〜20: 位置
    const size_t depth = ed->undoSystem.UndoDepth();
    IM_CHECK(depth == depth0 + 20);
    const float e1xEnd = reg.get<Transform>(e1).position.x;

    LogStep(ctx, "選択とヒエラルキーの開閉を決める");
    ed->Select(e4);
    const uint64_t selGuid = guidOf(e4), openGuid = guidOf(e1);
    IM_CHECK(selGuid != 0 && openGuid != 0);
    AppAccess::HierarchySetOpenForTest(*app, e1, true);
    ctx->Yield(4);
    IM_CHECK_EQ(AppAccess::HierarchyIsOpenForTest(*app, openGuid), 1);

    LogStep(ctx, "Play → Stop");
    app->RequestMode(Application::EngineMode::Playing);
    for (int i = 0; i < 240 && app->GetEngineMode() != Application::EngineMode::Playing; ++i) ctx->Yield();
    IM_CHECK(app->GetEngineMode() == Application::EngineMode::Playing);
    ctx->Yield(10);
    app->RequestMode(Application::EngineMode::Editor);
    for (int i = 0; i < 240 && app->GetEngineMode() != Application::EngineMode::Editor; ++i) ctx->Yield();
    IM_CHECK(app->GetEngineMode() == Application::EngineMode::Editor);
    ctx->Yield(10);

    LogStep(ctx, "履歴の深さ・選択・開閉が Stop の前と同じ（BUG-05 / BUG-32）");
    IM_CHECK(ed->undoSystem.UndoDepth() == depth);
    IM_CHECK(ed->selectedEntity != entt::null && reg.valid(ed->selectedEntity) && guidOf(ed->selectedEntity) == selGuid);
    IM_CHECK_EQ(AppAccess::HierarchyIsOpenForTest(*app, openGuid), 1);

    LogStep(ctx, "Ctrl+Z を 20 回");
    ctx->SetRef("//$FOCUSED");
    for (int i = 0; i < 20; ++i)
    {
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        ctx->Yield(6);
        if (i == 4)   // 位置の 5 件が戻った
        {
            const entt::entity cur = byGuid(openGuid);
            IM_CHECK(cur != entt::null);
            if (cur != entt::null) IM_CHECK_LT(std::fabs(reg.get<Transform>(cur).position.x - (e1xEnd - 5.0f)), 1e-4f);
        }
        if (i == 7)   // 位置 5・プレハブ・削除・Lua のプロパティの 8 件が戻った
        {
            const entt::entity c1 = byGuid(g1);
            const auto* ls = c1 != entt::null ? reg.try_get<LuaScript>(c1) : nullptr;
            IM_CHECK(ls != nullptr && !ls->props.empty());
            if (ls && !ls->props.empty()) IM_CHECK_LT(std::fabs(ls->props[0].num - 1.0), 1e-9);
        }
        if (i == 15)   // 16 件が戻った（残りは作成の 4 件）: 位置・色・親子付け・Group が作った直後と同じ。Stop で id が変わっても guid で当たる
        {
            const entt::entity c1 = byGuid(g1), c2 = byGuid(g2);
            IM_CHECK(c1 != entt::null && c2 != entt::null);
            if (c1 != entt::null && c2 != entt::null)
            {
                IM_CHECK_LT(std::fabs(reg.get<Transform>(c1).position.x - e1x0), 1e-4f);
                IM_CHECK_LT(std::fabs(reg.get<Transform>(c2).position.x - e2x0), 1e-4f);
                IM_CHECK_LT(std::fabs(PbrOverrides::From(reg.get<MeshRenderer>(c1)).metallic - e1Metal0), 1e-4f);
                IM_CHECK_LT(std::fabs(PbrOverrides::From(reg.get<MeshRenderer>(c2)).metallic - e2Metal0), 1e-4f);
                IM_CHECK(reg.get<Transform>(c2).parent == entt::null);
            }
        }
    }
    IM_CHECK(ed->undoSystem.UndoDepth() == depth0);
    IM_CHECK(countNames() == namesBefore);
    } while (false);

    LogStep(ctx, "後始末（元のシーンへ戻す）");
    if (!snapshot.empty())
    {
        app->RequestSceneRestore(snapshot);
        for (int i = 0; i < 240 && !ed->pendingLoadPath.empty(); ++i) ctx->Yield();
        ctx->Yield(60);
        std::error_code ec;
        std::filesystem::remove(snapshot, ec);
    }
    ed->currentScenePath = origPath;
}

// BUG-32(a): 選択 → 削除（Del / メニューと同じ edit.delete: 選択を外して遅延削除へ積む）→ Ctrl+Z で選択が戻る
void T_UndoDeleteRestoresSelection(ImGuiTestContext* ctx)
{
    EditorContext* ed  = Editor();
    Application*   app = App();
    IM_CHECK(ed != nullptr && app != nullptr);
    if (!ed || !app) return;
    Scene* scene = app->GetScene();
    IM_CHECK(scene != nullptr);
    if (!scene) return;
    auto& reg = scene->GetRegistry();

    std::vector<entt::entity> known;
    for (auto e : reg.view<NameTag>()) known.push_back(e);
    auto newBox = [&]() -> entt::entity {
        AddEntity(ctx, "Box");
        entt::entity found = entt::null;
        for (auto e : reg.view<NameTag>())
            if (std::find(known.begin(), known.end(), e) == known.end()) found = e;
        if (found != entt::null) known.push_back(found);
        return found;
    };
    auto guidOf = [&](entt::entity e) -> uint64_t {
        const auto* g = reg.try_get<EntityGuid>(e);
        return g ? g->value : 0;
    };

    const entt::entity a = newBox(), b = newBox();
    IM_CHECK(a != entt::null && b != entt::null);
    if (a == entt::null || b == entt::null) return;
    const entt::entity bystander = newBox();   // 選ばないもの（削除に巻き込まれない）
    IM_CHECK(bystander != entt::null);

    LogStep(ctx, "a, b を選んで Del");
    // 前のテストの名前変更・入力欄が残っていると Del は文字入力として扱われる（keyOk が false）。先に取り除く。
    {   // 前のテストが別のワークスペースのままだと、ヒエラルキーが描かれていない（Del が届かない）。最初のプリセットへ戻す
        const cmd::Env wsEnv{scene, PathResolver::AssetsDir()};
        const std::string home = ws::Presets()[0].id;
        if (ed->currentWorkspace != home) { cmd::Execute(*ed, wsEnv, "workspace." + home); ctx->Yield(12); }
        ImGuiWindow* hw = ImGui::FindWindowByName(kWinHierarchyName);
        ctx->LogInfo("ワークスペース=%s ヒエラルキー: active=%d hidden=%d", ed->currentWorkspace.c_str(),
                     hw && hw->WasActive ? 1 : 0, hw && hw->Hidden ? 1 : 0);
    }
    ctx->WindowFocus(kWinHierarchy);
    ImGui::ClearActiveID();
    ctx->KeyPress(ImGuiKey_Escape);
    ctx->Yield(3);
    ed->ClearSelection();
    ed->Select(a);
    ed->AddToSelection(b);   // 主選択は b
    const uint64_t ga = guidOf(a), gb = guidOf(b);
    ctx->Yield(2);
    const size_t depth0 = ed->undoSystem.UndoDepth();
    // 本物の経路: ヒエラルキーにフォーカスして Del キー（パネルが選択を外して pendingDeletions へ積む。これが BUG-32(a) の原因だった）
    ctx->WindowFocus(kWinHierarchy);
    ctx->Yield(2);
    ctx->KeyPress(ImGuiKey_Delete);
    for (int i = 0; i < 30 && ed->undoSystem.UndoDepth() == depth0; ++i) ctx->Yield();
    {
        ImGuiWindow* nav = ImGui::GetCurrentContext() ? ImGui::GetCurrentContext()->NavWindow : nullptr;
        ImGuiContext* g = ImGui::GetCurrentContext();
        ctx->LogInfo("Del の後: 深さ %d→%d 選択 %d 件 フォーカス窓=%s WantTextInput=%d ActiveId=%u ほかの窓の前面=%s Modal=%d",
                     static_cast<int>(depth0), static_cast<int>(ed->undoSystem.UndoDepth()),
                     static_cast<int>(ed->selectedEntities.size()), nav ? nav->Name : "(なし)",
                     ImGui::GetIO().WantTextInput ? 1 : 0, g ? g->ActiveId : 0u,
                     g && g->NavWindow && g->NavWindow->RootWindow ? g->NavWindow->RootWindow->Name : "(なし)",
                     cmd::IsBlockingModalOpen(*ed) ? 1 : 0);
    }
    IM_CHECK(ed->selectedEntities.empty());   // 削除の経路は先に選択を外す
    IM_CHECK(ed->undoSystem.UndoDepth() == depth0 + 1);
    IM_CHECK(!reg.valid(a) && !reg.valid(b));
    IM_CHECK(ed->selectedEntities.empty());

    LogStep(ctx, "Ctrl+Z で選択が戻る");
    ctx->SetRef("//$FOCUSED");
    ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
    ctx->Yield(6);
    IM_CHECK(ed->undoSystem.UndoDepth() == depth0);
    IM_CHECK(ed->selectedEntities.size() == 2);
    IM_CHECK(ed->selectedEntity != entt::null && reg.valid(ed->selectedEntity) && guidOf(ed->selectedEntity) == gb);
    bool hasA = false;
    for (auto e : ed->selectedEntities) if (reg.valid(e) && guidOf(e) == ga) hasA = true;
    IM_CHECK(hasA);

    LogStep(ctx, "後始末");
    for (auto e : {bystander}) if (reg.valid(e)) ed->pendingDeletions.push_back(e);
    for (auto e : ed->selectedEntities) if (reg.valid(e)) ed->pendingDeletions.push_back(e);
    ed->ClearSelection();
    ctx->Yield(8);
}

// W2-A10: 窓名を「表示名###旧ID」にしても、旧 ID（### から後ろ）で 6 窓すべてが引ける。
//   ・imguiName に ### が入っている（保存位置・ドックのキーが ### から後ろで決まる形）
//   ・"###" + 旧 ID の検索が、レジストリの窓名の検索と同じ窓を返す
void T_WindowNamesLegacyIds(ImGuiTestContext* ctx)
{
    EditorContext* ed = Editor();
    IM_CHECK(ed != nullptr);
    struct Row { const char* id; const char* legacy; };
    const Row rows[] = {
        {"postProcess", "Post Process"}, {"skybox", "Skybox / IBL"}, {"ssao", "SSAO"},
        {"ssr", "SSR / SSGI"}, {"fog", "Volumetric Fog"}, {"engineSettings", "エンジン設定"},
    };
    std::vector<std::pair<bool EditorContext::*, bool>> restore;
    for (const Row& r : rows)
    {
        const tools::Desc* d = nullptr;
        for (const tools::Desc& x : tools::kAll) if (std::strcmp(x.id, r.id) == 0) d = &x;
        IM_CHECK(d != nullptr);
        restore.push_back({d->flag, ed->*(d->flag)});
        ed->*(d->flag) = true;
    }
    ctx->Yield(8);
    for (const Row& r : rows)
    {
        const tools::Desc* d = nullptr;
        for (const tools::Desc& x : tools::kAll) if (std::strcmp(x.id, r.id) == 0) d = &x;
        const std::string expect = std::string(r.legacy) + "###" + r.legacy;
        if (std::string(d->imguiName) != expect) IM_ERRORF("%s: 窓名が '%s' ではない（%s）", r.id, expect.c_str(), d->imguiName);
        ImGuiWindow* byName = ImGui::FindWindowByName(d->imguiName);
        ImGuiWindow* byLegacy = ImGui::FindWindowByName((std::string("###") + r.legacy).c_str());
        if (byName == nullptr) IM_ERRORF("%s: 窓が出ていない", r.id);
        if (byLegacy != byName) IM_ERRORF("%s: 旧 ID '%s' で同じ窓が引けない", r.id, r.legacy);
    }
    for (const auto& [flag, was] : restore) ed->*flag = was;
    ctx->Yield(6);
}

// W2-A8b / G8 / RQ-C5（他レーンが節を足す口の雛形）: InspectorSectionList.inc の表（InspectorSections()）が Inspector の描画の元であること。
//   ・出す条件（applies）が真の節は、見出しが実際に出る（既存の節 4 種 + lane-C ブロックの SunDisk を、表の側から数える）
//   ・並べ替えの対象の節は defaultOrder の昇順に並び、対象外（kInspectorOrderableBelow 以上）の節はその後ろに続く
//   他レーンが表へ節を足したときの UI テストは、このテストの「見出しが出る」「並びの後ろに続く」の組み立てを真似る（InspectorPanel.cpp は触らない）。
void T_InspectorRegistrySections(ImGuiTestContext* ctx)
{
    EditorContext* ed = Editor();
    Application* app = App();
    Scene* scene = app ? app->GetScene() : nullptr;
    IM_CHECK(ed != nullptr && scene != nullptr);
    if (!ed || !scene) return;
    auto& reg = scene->GetRegistry();

    LogStep(ctx, "Box を作って、コライダー 2 種と平行光を足して選ぶ");
    std::set<entt::entity> before;
    for (auto [e, n] : reg.view<NameTag>().each()) before.insert(e);
    AddEntity(ctx, "Box");
    entt::entity a = entt::null;
    for (auto [e, n] : reg.view<NameTag>().each())
        if (before.count(e) == 0) a = e;
    IM_CHECK(a != entt::null);
    if (a == entt::null) return;
    reg.emplace<BoxCollider>(a);
    reg.emplace<SphereCollider>(a);
    reg.emplace<DirectionalLight>(a);
    ed->Select(a);
    ctx->Yield(8);

    LogStep(ctx, "表の登録に重複が無く、出す条件が真の節を数える");
    std::set<std::string> ids;
    int applies = 0;
    float prevY = -1.0f;
    int prevOrder = -1;
    float lastOrderableY = -1.0f;
    bool sunDiskSeen = false;
    ctx->SetRef(kWinInspector);
    // 見出しの文字列（IconHeader の表示名）。表の id と表示名が違う節は、見出しが出ることだけを別に確かめる。
    struct Probe { const char* id; const char* label; };
    const Probe probes[] = { {"Transform", "Transform"}, {"MeshRenderer", "MeshRenderer"}, {"BoxCollider", "Box Collider"}, {"SphereCollider", "Sphere Collider"} };
    for (const InspectorSectionDesc& s : InspectorSections())
    {
        IM_CHECK(ids.insert(s.id).second);
        if (s.applies && !s.applies(reg, *ed)) continue;
        ++applies;
    }
    IM_CHECK(applies >= 5);   // 上の 4 + SunDisk

    LogStep(ctx, "出す条件が真の節の見出しが出て、defaultOrder の順に並ぶ");
    for (const Probe& p : probes)
    {
        const InspectorSectionDesc* d = nullptr;
        for (const InspectorSectionDesc& s : InspectorSections()) if (std::strcmp(s.id, p.id) == 0) d = &s;
        IM_CHECK(d != nullptr);
        if (!d) continue;
        IM_CHECK(!d->applies || d->applies(reg, *ed));
        IM_CHECK(ctx->ItemExists(p.label));
        if (!ctx->ItemExists(p.label)) continue;
        const float y = ctx->ItemInfo(p.label).RectFull.Min.y;
        IM_CHECK(d->defaultOrder > prevOrder);
        IM_CHECK(y > prevY);
        prevOrder = d->defaultOrder;
        prevY = y;
        lastOrderableY = y;
    }

    LogStep(ctx, "並べ替え対象外の lane-C の節（SunDisk）は登録口から出て、対象の節の後ろに続く");
    for (const InspectorSectionDesc& s : InspectorSections())
    {
        if (std::strcmp(s.id, "SunDisk") != 0) continue;
        IM_CHECK(s.defaultOrder >= insp::kInspectorOrderableBelow);
        IM_CHECK(s.applies && s.applies(reg, *ed));
        sunDiskSeen = true;
    }
    IM_CHECK(sunDiskSeen);
    IM_CHECK(ctx->ItemExists("SunDisk を付ける（太陽の円盤）"));
    if (ctx->ItemExists("SunDisk を付ける（太陽の円盤）"))
        IM_CHECK(ctx->ItemInfo("SunDisk を付ける（太陽の円盤）").RectFull.Min.y > lastOrderableY);

    ed->pendingDeletions.push_back(a);
    ed->selectedEntities.clear();
    ed->selectedEntity = entt::null;
    ctx->Yield(6);
}

// W2-A9 / GG §5.3: モーダルの暗幕は ui::BeginOverlayScrim が描き、scrimIn（120ms）で最大に、閉じて paletteOut（90ms）で 0 になる。
//   旧テーマは ImGui 自身の暗幕のままで、この部品は何も描かない。
//   動きを使う（ui::anim::SetMotionOverride(0)。時計は --ui-deterministic ならフレーム × 1/60 秒のまま）状態で、
//   トリガから最大 / 0 までの所要時間を ui::clock で測り、トークンの時間と合うことを確かめる（0ms や別のトークンでは赤になる）。
//   コマンドパレット（ModalKind::Palette）と、Dialog 種別の ui::BeginModal（ヘルプ > ショートカット一覧）の両方で測る。
void T_ConfirmModalScrim(ImGuiTestContext* ctx)
{
    EditorContext* ed = Editor();
    IM_CHECK(ed != nullptr);
    if (!ed) return;
    namespace th = dx12e::theme;
    const th::Variant prev = th::CurrentVariant();
    struct MotionGuard { MotionGuard() { ui::anim::SetMotionOverride(0); } ~MotionGuard() { ui::anim::SetMotionOverride(-1); } } motionGuard;

    // 時間のトークン（C++ に数値を書かない）
    const double inMs = ui::anim::dur::kScrimIn.ms, outMs = ui::anim::dur::kPaletteOut.ms;
    IM_CHECK(inMs == 120.0 && outMs == 90.0);
    const double frameMs = 1000.0 * ui::clock::kFixedDt;

    th::SetVariant(th::Variant::Graphite);
    ctx->Yield(8);
    IM_CHECK(ui::ModalScrimFactor() == 0.0f);

    struct Timing { double openMs = -1.0, closeMs = -1.0; bool monoOpen = true, monoClose = true; };
    auto cycle = [&](auto&& open, auto&& close) -> Timing
    {
        Timing t;
        const double t0 = ui::clock::Now();
        open();
        float last = -1.0f;
        int guard = 0;
        while (ui::ModalScrimFactor() < 1.0f && guard++ < 120)
        {
            ctx->Yield();
            const float f = ui::ModalScrimFactor();
            if (f < last - 1e-4f) t.monoOpen = false;
            last = f;
        }
        t.openMs = (ui::clock::Now() - t0) * 1000.0;
        ctx->Yield(2);
        const double t1 = ui::clock::Now();
        close();
        last = 2.0f;
        guard = 0;
        while (ui::ModalScrimFactor() > 0.0f && guard++ < 120)
        {
            ctx->Yield();
            const float f = ui::ModalScrimFactor();
            if (f > last + 1e-4f) t.monoClose = false;
            last = f;
        }
        t.closeMs = (ui::clock::Now() - t1) * 1000.0;
        return t;
    };

    // ---- Palette（Ctrl+K / Esc）----
    auto openPal = [&]() { ctx->KeyPress(ImGuiKey_K | ImGuiMod_Ctrl); };
    auto closePal = [&]() { ctx->KeyPress(ImGuiKey_Escape); };
    LogStep(ctx, "Palette: 1 周ならして（初回は状態を作るだけ）から、開く → 最大・閉じる → 0 の所要時間を測る");
    cycle(openPal, closePal);
    ctx->Yield(4);
    IM_CHECK(!ed->paletteOpen && ui::ModalScrimFactor() == 0.0f);
    const Timing pal = cycle(openPal, closePal);
    ctx->LogInfo("palette: scrim max after %.1f ms (token %.0f), zero after %.1f ms (token %.0f)", pal.openMs, inMs, pal.closeMs, outMs);
    IM_CHECK(pal.monoOpen && pal.monoClose);
    IM_CHECK(pal.openMs >= inMs - frameMs && pal.openMs <= inMs + 8.0 * frameMs);
    IM_CHECK(pal.closeMs >= outMs - frameMs && pal.closeMs <= outMs + 8.0 * frameMs);
    IM_CHECK(!ed->paletteOpen);

    // 開いている間: 暗幕の窓が出ていて、描画リストにトークンの濃さ（scrimPalette）の頂点がある
    ctx->KeyPress(ImGuiKey_K | ImGuiMod_Ctrl);
    ctx->Yield(14);
    IM_CHECK(ed->paletteOpen);
    IM_CHECK(ui::ModalScrimFactor() == 1.0f);
    ImGuiWindow* scrim = ImGui::FindWindowByName("##ScrimPlayFrame");
    IM_CHECK(scrim != nullptr && scrim->Active);
    if (scrim)
    {
        const th::gg::GgSpec& gg = th::gg::kGgSpec;
        const ImU32 want = ImGui::ColorConvertFloat4ToU32(gg.chrome.scrimPalette);
        int hits = 0;
        for (int i = 0; i < scrim->DrawList->VtxBuffer.Size; ++i)
            if (scrim->DrawList->VtxBuffer[i].col == want) ++hits;
        ctx->LogInfo("scrim verts with scrimPalette colour: %d", hits);
        IM_CHECK(hits >= 4);
    }
    ctx->KeyPress(ImGuiKey_Escape);
    ctx->Yield(14);
    IM_CHECK(!ed->paletteOpen && ui::ModalScrimFactor() == 0.0f);
    ImGuiWindow* scrim2 = ImGui::FindWindowByName("##ScrimPlayFrame");
    IM_CHECK(scrim2 == nullptr || !scrim2->WasActive);

    // ---- Dialog 種別（ヘルプ > バージョン情報。ui::BeginModal の Dialog）----
    auto openDlg = [&]() { ctx->SetRef("##Toolbar"); ctx->MenuClick("ヘルプ/バージョン情報"); };
    // 「閉じる」ボタンはテストエンジンの項目表に載らない（Alpha を動かす窓）ので、ポップアップの階層を直接閉じる（押したときと同じ経路）
    auto closeDlg = [&]() { ImGui::ClosePopupToLevel(0, true); ctx->Yield(); };
    LogStep(ctx, "Dialog: 同じ測定（バージョン情報）");
    cycle(openDlg, closeDlg);
    ctx->Yield(4);
    ctx->LogInfo("dialog warm-up: factor=%.3f topModal=%s", ui::ModalScrimFactor(),
                 ImGui::GetTopMostPopupModal() ? ImGui::GetTopMostPopupModal()->Name : "(none)");
    IM_CHECK(ui::ModalScrimFactor() == 0.0f);
    const Timing dlg = cycle(openDlg, closeDlg);
    ctx->LogInfo("dialog: scrim max after %.1f ms, zero after %.1f ms", dlg.openMs, dlg.closeMs);
    IM_CHECK(dlg.monoOpen && dlg.monoClose);
    // 開く側はメニュー操作（MenuClick 自体が 200ms 超かかる）を含むので、下限（0ms 実装を落とす）と大づかみな上限だけ見る。
    // 時間のトークンに対する厳密な検査は、トリガが 1 回のキー押しの Palette（上）と、閉じる側（ClosePopupToLevel の 1 フレーム後から）で行う。
    IM_CHECK(dlg.openMs >= inMs - frameMs && dlg.openMs <= inMs + 600.0);
    IM_CHECK(dlg.closeMs >= outMs - frameMs && dlg.closeMs <= outMs + 8.0 * frameMs);
    IM_CHECK(ImGui::GetTopMostPopupModal() == nullptr);

    LogStep(ctx, "旧テーマ: 暗幕の部品は何も描かない（ImGui 自身の暗幕のまま）");
    th::SetVariant(th::Variant::Default);
    ctx->Yield(8);
    ctx->KeyPress(ImGuiKey_K | ImGuiMod_Ctrl);
    ctx->Yield(10);
    IM_CHECK(ed->paletteOpen);
    IM_CHECK(ui::ModalScrimFactor() == 0.0f);
    ImGuiWindow* scrim3 = ImGui::FindWindowByName("##ScrimPlayFrame");
    IM_CHECK(scrim3 == nullptr || !scrim3->WasActive);
    ctx->KeyPress(ImGuiKey_Escape);
    ctx->Yield(6);
    IM_CHECK(!ed->paletteOpen);

    th::SetVariant(prev);
    ctx->Yield(6);
}

// Esc で 3 つの確認ダイアログ（削除 / 名前変更・移動 / 上書き）が閉じる。実ファイルは動かない（W2-A9 / GG §5.3 フッターの案内どおり）。
void T_ConfirmEscCloses(ImGuiTestContext* ctx)
{
    namespace fs = std::filesystem;
    EditorContext* ed = Editor();
    IM_CHECK(ed != nullptr && ed->assetBrowser != nullptr);
    if (!ed || !ed->assetBrowser) return;
    AssetBrowserPanel* ab = ed->assetBrowser;
    const fs::path work = fs::path(PathResolver::AssetsDir()) / "__a9_esc_test.txt";
    const fs::path dest = fs::path(PathResolver::AssetsDir()) / "__a9_esc_test_moved.txt";
    std::error_code ec;
    {
        std::ofstream o(work, std::ios::binary);
        o << "keep";
    }
    fs::remove(dest, ec);

    LogStep(ctx, "削除の確認を開き、Esc で閉じる（消えていない）");
    ab->TestRequestDelete(work);
    ctx->Yield(6);
    IM_CHECK(FocusWindow(ctx, "//##DeleteAssetConfirm") != 0);
    ctx->KeyPress(ImGuiKey_Escape);
    ctx->Yield(6);
    IM_CHECK(FocusWindow(ctx, "//##DeleteAssetConfirm") == 0);
    IM_CHECK(!ab->TestDeletePending());
    IM_CHECK(fs::exists(work, ec));

    LogStep(ctx, "名前変更の確認を開き、Esc で閉じる（動いていない）");
    ab->TestRequestRelocate(work, dest);
    ctx->Yield(6);
    IM_CHECK(FocusWindow(ctx, "//##RelocateConfirm") != 0);
    ctx->KeyPress(ImGuiKey_Escape);
    ctx->Yield(6);
    IM_CHECK(FocusWindow(ctx, "//##RelocateConfirm") == 0);
    IM_CHECK(!ab->TestRelocatePending());
    IM_CHECK(fs::exists(work, ec) && !fs::exists(dest, ec));

    LogStep(ctx, "上書きの確認を開き、Esc で閉じる（ファイルが書かれない）");
    const fs::path probe = fs::path(PathResolver::AssetsDir()) / "scenes" / "_a9_esc_overwrite.json";
    fs::remove(probe, ec);
    ed->saveAsOverwrite.path = probe.string();
    ed->saveAsOverwrite.open = true;
    ctx->Yield(6);
    IM_CHECK(FocusWindow(ctx, "//名前を付けて保存###SaveAsOverwritePopup") != 0);
    ctx->KeyPress(ImGuiKey_Escape);
    ctx->Yield(6);
    IM_CHECK(FocusWindow(ctx, "//名前を付けて保存###SaveAsOverwritePopup") == 0);
    IM_CHECK(!fs::exists(probe, ec));

    fs::remove(work, ec);
    fs::remove(dest, ec);
}
} // namespace uitest
} // namespace dx12e
