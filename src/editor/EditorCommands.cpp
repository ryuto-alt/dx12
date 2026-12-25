#include "editor/EditorCommands.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/Gimmick.h"
#include "editor/EditorContext.h"
#include "editor/EditorTheme.h"
#include "editor/EditorPrefs.h"   // ui.themeVariant（W1-A14）
#include "editor/EditorIcons.h"
#include "editor/ToolWindows.h"
#include "editor/panels/NodeGraphSandboxPanel.h"   // graph.* コマンドをサンドボックス窓へ渡す（マテリアルグラフ G0）
#include "editor/panels/MaterialGraphPanel.h"       // matgraph.* / graph.* をマテリアルグラフ窓へ渡す（マテリアルグラフ G3）
#include "editor/UiWidgets.h"
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include "editor/HierarchyActions.h"   // 非表示 / ロック / フォルダ（ヒエラルキー。Undo つき）
#include "core/LuaDefsInstaller.h"     // ツール > Lua の型定義を配置
#include "core/AtomicFile.h"           // PathFromUtf8
#include "core/PathResolver.h"
#include "scripting/debugger/LuaDebugger.h"   // debug.* コマンド（D4。止まっている Lua の続行・ステップ）

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>
#include <imgui_internal.h>   // GetTopMostAndVisiblePopupModal
#pragma warning(pop)

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace dx12e::cmd
{

namespace
{

// ---------------- キー名 → ImGuiKey ----------------
ImGuiKey KeyFromName(const std::string& n)
{
    if (n.size() == 1)
    {
        const char c = n[0];
        if (c >= 'A' && c <= 'Z') return static_cast<ImGuiKey>(ImGuiKey_A + (c - 'A'));
        if (c >= '0' && c <= '9') return static_cast<ImGuiKey>(ImGuiKey_0 + (c - '0'));
    }
    if (n.size() >= 2 && n[0] == 'F')
    {
        const int k = std::atoi(n.c_str() + 1);
        if (k >= 1 && k <= 12) return static_cast<ImGuiKey>(ImGuiKey_F1 + (k - 1));
    }
    if (n == "ESC")   return ImGuiKey_Escape;
    if (n == "DEL")   return ImGuiKey_Delete;
    if (n == "ENTER") return ImGuiKey_Enter;
    if (n == "TAB")   return ImGuiKey_Tab;
    if (n == "SPACE") return ImGuiKey_Space;
    if (n == "GRAVE") return ImGuiKey_GraveAccent;
    if (n == "UP")    return ImGuiKey_UpArrow;
    if (n == "DOWN")  return ImGuiKey_DownArrow;
    if (n == "LEFT")  return ImGuiKey_LeftArrow;
    if (n == "RIGHT") return ImGuiKey_RightArrow;
    return ImGuiKey_None;
}

struct BoundChord { bool ctrl = false, shift = false, alt = false; ImGuiKey key = ImGuiKey_None; };
struct Bound { const Def* def = nullptr; BoundChord c[2]; int n = 0; };

const std::vector<Bound>& Bindings()
{
    static const std::vector<Bound> s = []
    {
        std::vector<Bound> v;
        for (const Def& d : kCommands)
        {
            Bound b;
            b.def = &d;
            for (const char* text : {d.chord, d.chord2})
            {
                if (!text || !text[0]) continue;
                const ChordSpec spec = ParseChordSpec(text);
                if (!spec.valid) continue;
                const ImGuiKey k = KeyFromName(spec.key);
                if (k == ImGuiKey_None) continue;
                BoundChord& c = b.c[b.n++];
                c.ctrl = spec.ctrl; c.shift = spec.shift; c.alt = spec.alt; c.key = k;
            }
            if (b.n > 0) v.push_back(b);
        }
        return v;
    }();
    return s;
}

bool ChordPressed(const BoundChord& c)
{
    const ImGuiIO& io = ImGui::GetIO();
    return io.KeyCtrl == c.ctrl && io.KeyShift == c.shift && io.KeyAlt == c.alt
        && ImGui::IsKeyPressed(c.key, /*repeat=*/false);
}

void OpenNewSceneDialog(EditorContext& ctx, bool create, const char* defaultName)
{
    ctx.showNewSceneDialog = true;
    ctx.newSceneDialogIsCreate = create;
    std::memset(ctx.newSceneNameBuf, 0, sizeof(ctx.newSceneNameBuf));
    strncpy_s(ctx.newSceneNameBuf, defaultName, _TRUNCATE);
}

// 現在のシーン名（拡張子なし）。無ければ既定名。
std::string CurrentSceneStem(const EditorContext& ctx, const char* fallback)
{
    if (ctx.currentScenePath.empty()) return fallback;
    const std::string stem = std::filesystem::path(ctx.currentScenePath).stem().string();
    return stem.empty() ? std::string(fallback) : stem;
}

} // namespace

// ---------------- 公開: モーダルの判定 ----------------

bool IsBlockingModalOpen(const EditorContext& ctx)
{
    // 開く要求（次の Begin で OpenPopup される）。窓がまだ無いフレームの取りこぼしを防ぐ。
    if (ctx.paletteOpen || ctx.showNewSceneDialog || ctx.saveAsOverwrite.open || ctx.showUnsavedConfirm)
        return true;
    return ImGui::GetTopMostPopupModal() != nullptr;
}

// ---------------- 公開: 表の引き当て ----------------

const char* IconFor(std::string_view id)
{
    struct P { const char* id; const char* icon; };
    static const P kIcons[] = {
        {"file.new", ICON_FILE_PLUS}, {"file.open", ICON_FOLDER_OPEN}, {"file.save", ICON_SAVE},
        {"file.saveAs", ICON_SAVE}, {"file.newScript", ICON_FILE_CODE}, {"file.newShader", ICON_T_SHADER},
        {"file.closeProject", ICON_POWER},
        {"edit.undo", ICON_UNDO}, {"edit.redo", ICON_REDO}, {"edit.copy", ICON_COPY}, {"edit.paste", ICON_PASTE},
        {"edit.duplicate", ICON_T_LAYERS}, {"edit.delete", ICON_TRASH}, {"edit.rename", ICON_FILE_TEXT},
        {"edit.group", ICON_T_GROUP}, {"edit.ungroup", ICON_FOLDER_OPEN}, {"edit.toggleHidden", ICON_EYE_OFF}, {"edit.isolate", ICON_EYE}, {"edit.showAll", ICON_EYE},
        {"edit.toggleLocked", ICON_LOCK}, {"edit.newFolder", ICON_FOLDER_PLUS}, {"edit.selectNone", ICON_POINTER}, {"edit.focus", ICON_EYE},
        {"view.gizmoMove", ICON_MOVE}, {"view.gizmoRotate", ICON_ROTATE}, {"view.gizmoScale", ICON_SCALE},
        {"view.gizmoSpace", ICON_SPACE_WORLD}, {"view.fill", ICON_T_SUN}, {"view.flyMode", ICON_KEYBOARD},
        {"view.toggle2D", ICON_VIEW_2D}, {"view.resetLayout", ICON_REFRESH}, {"view.closeTools", ICON_CLOSE},
        {"view.fullscreen", ICON_T_MONITOR}, {"view.viewportBar", ICON_AXIS3D}, {"view.outline", ICON_SCAN_EYE},
        {"view.theme.graphite", ICON_T_SUN}, {"view.theme.default", ICON_T_SUN}, {"view.theme.b", ICON_T_SUN}, {"view.theme.c", ICON_T_SUN},
        {"play.toggle", ICON_PLAY}, {"play.stop", ICON_STOP}, {"play.pause", ICON_PAUSE}, {"play.bookmark", ICON_BOOKMARK},
        {"palette.commands", ICON_SEARCH}, {"palette.quickOpen", ICON_SEARCH}, {"help.whatsNew", ICON_MEGAPHONE}, {"tools.installLuaDefs", ICON_FILE_CODE},
        {"matgraph.new", ICON_FILE_PLUS}, {"matgraph.newPbr", ICON_FILE_PLUS}, {"matgraph.open", ICON_FOLDER_OPEN}, {"matgraph.save", ICON_SAVE},
        {"matgraph.saveAs", ICON_SAVE}, {"matgraph.recompile", ICON_REFRESH}, {"matgraph.nextDiag", ICON_ERROR}, {"matgraph.copyHlsl", ICON_COPY},
        {"matgraph.promote", ICON_T_MATERIAL}, {"matgraph.sample", ICON_T_SPLINE},
    };
    for (const P& p : kIcons)
        if (id == p.id) return p.icon;
    if (id.rfind("window.", 0) == 0)
    {
        const std::string tid(id.substr(7));
        if (const tools::Desc* d = tools::Find(tid.c_str())) return d->icon;
    }
    if (id.rfind("create.", 0) == 0) return ICON_PLUS;
    if (id.rfind("view.bookmark.", 0) == 0) return ICON_BOOKMARK;
    if (id.rfind("workspace.", 0) == 0) return ICON_WINDOWS;
    if (id == "layout.save") return ICON_SAVE;
    if (id.rfind("layout.", 0) == 0) return ICON_WINDOWS;
    return ICON_BLANK;
}

const char* ShortcutText(std::string_view id)
{
    // 表示文字列は毎回組み立てるので id ごとに静的にキャッシュする（メニューは毎フレーム呼ぶ）。
    static std::vector<std::pair<const Def*, std::string>> cache;
    const Def* d = FindCommand(id);
    if (!d || ((!d->chord || !d->chord[0]) && (!d->chord2 || !d->chord2[0]))) return nullptr;
    for (auto& p : cache)
        if (p.first == d) return p.second.c_str();
    cache.emplace_back(d, ChordLabel(*d));
    return cache.back().second.c_str();
}

bool IsChecked(const EditorContext& ctx, std::string_view id)
{
    if (id == "view.fill")    return ctx.viewportFill > 0.0f;
    if (id == "view.flyMode") return ctx.flyMode;
    if (id == "view.toggle2D") return ctx.view2D;
    if (id == "view.viewportBar") return ctx.vpPrefs.barVisible;
    if (id.rfind("workspace.", 0) == 0) return ctx.currentWorkspace == id.substr(10);
    if (id == "layout.bottomMaximize") return ctx.bottomDockMaximized;
    if (id == "view.outline") return ctx.vpPrefs.outline;
    if (id == "view.theme.graphite") return theme::CurrentVariant() == theme::Variant::Graphite;
    if (id == "view.theme.default") return theme::CurrentVariant() == theme::Variant::Default;
    if (id == "view.theme.b") return theme::CurrentVariant() == theme::Variant::B;
    if (id == "view.theme.c") return theme::CurrentVariant() == theme::Variant::C;
    return false;
}

bool IsEnabled(const EditorContext& ctx, std::string_view id)
{
    // ノードグラフ（サンドボックス窓 / マテリアルグラフ窓）のコマンドは窓が開いているときだけ
    if (id.rfind("graph.", 0) == 0) return ctx.showNodeGraphSandbox || ctx.showMaterialGraph;
    if (id.rfind("matgraph.", 0) == 0)
        // 窓が閉じていても「新規 / 開く / 見本」は使える（窓を開いて実行する）。それ以外は窓が開いているときだけ
        return ctx.showMaterialGraph || id == "matgraph.new" || id == "matgraph.newPbr" || id == "matgraph.open" || id == "matgraph.sample";
    if (id.rfind("window.", 0) == 0 || id.rfind("create.", 0) == 0)
        return id.rfind("create.", 0) == 0 ? !ctx.isPlaying : true;

    const Def* d = FindCommand(id);
    if (!d) return false;
    if (d->scope == Scope::Editor && ctx.isPlaying) return false;

    if (id == "edit.undo")      return ctx.undoSystem.CanUndo();
    if (id == "edit.redo")      return ctx.undoSystem.CanRedo();
    if (id == "edit.paste")     return !ctx.clipboard.empty();
    if (id == "edit.copy" || id == "edit.duplicate" || id == "edit.delete" || id == "edit.rename"
        || id == "edit.group" || id == "edit.ungroup" || id == "edit.focus" || id == "edit.toggleHidden" || id == "edit.isolate"
        || id == "edit.toggleLocked")
        return ctx.HasSelection();
    if (id == "view.gizmoMove" || id == "view.gizmoRotate" || id == "view.gizmoScale" || id == "view.gizmoSpace")
        return !ctx.flyMode && !ctx.view2D;   // 2D / フライ中は W/E/R/T をカメラ移動に使う
    if (id == "play.stop" || id == "play.pause" || id == "play.bookmark") return ctx.isPlaying;
    if (id == "play.step") return ctx.isPlaying && ctx.paused;   // コマ送りは一時停止中だけ
    if (id.rfind("debug.", 0) == 0) return luadbg::Debugger::Instance().IsStopped();   // D4: Lua が止まっている間だけ
    return true;
}

// ---------------- 公開: 実行 ----------------

bool Execute(EditorContext& ctx, const Env& env, std::string_view id)
{
    // ウィンドウの開閉
    if (id.rfind("window.", 0) == 0)
    {
        const std::string tid(id.substr(7));
        if (const tools::Desc* d = tools::Find(tid.c_str()))
        {
            ctx.*(d->flag) = !(ctx.*(d->flag));
            return true;
        }
        return false;
    }
    // エンティティ作成
    if (id.rfind("create.", 0) == 0)
    {
        for (const CreateItem& it : kCreateItems)
            if (id == it.id) { SpawnItem(ctx, it); return true; }
        return false;
    }

    if (!FindCommand(id)) return false;
    if (!IsEnabled(ctx, id)) return false;
    // マテリアルグラフ窓にフォーカスがあるとき、Ctrl+N / Ctrl+O / Ctrl+S / Ctrl+Shift+S はシーンではなくグラフへ（キーはシーンと同じ。取り違えない）
    if (ctx.showMaterialGraph && ctx.materialGraphKeyFocus)
    {
        if (id == "file.new")    return MaterialGraphPanel::ExecuteCommand(ctx, "matgraph.new");
        if (id == "file.open")   return MaterialGraphPanel::ExecuteCommand(ctx, "matgraph.open");
        if (id == "file.save")   return MaterialGraphPanel::ExecuteCommand(ctx, "matgraph.save");
        if (id == "file.saveAs") return MaterialGraphPanel::ExecuteCommand(ctx, "matgraph.saveAs");
    }
    if (id.rfind("matgraph.", 0) == 0)   // マテリアルグラフ窓が次のフレームで実行する
    {
        if (!ctx.showMaterialGraph) ctx.showMaterialGraph = true;   // 閉じていれば開く（IsEnabled が通るのは 新規 / 開く / 見本 だけ）
        return MaterialGraphPanel::ExecuteCommand(ctx, std::string(id).c_str());
    }
    if (id.rfind("graph.", 0) == 0)   // ノードグラフ: フォーカスのある窓（無ければ開いている方）が次のフレームで実行する
    {
        const bool toMat = ctx.showMaterialGraph && (ctx.materialGraphKeyFocus || !ctx.showNodeGraphSandbox || !ctx.nodeGraphKeyFocus);
        if (toMat) return MaterialGraphPanel::ExecuteCommand(ctx, std::string(id).c_str());
        return NodeGraphSandboxPanel::ExecuteCommand(ctx, std::string(id).c_str());
    }

    // ---- ファイル ----
    if (id == "file.new")        { OpenNewSceneDialog(ctx, true, "NewScene"); return true; }
    if (id == "file.open")       { ctx.pendingOpenSceneDialog = true; return true; }
    if (id == "file.save")       { ctx.pendingSaveScene = true; return true; }
    if (id == "file.saveAs")
    {
        // アプリ内の名前入力ダイアログ（assets/scenes/<名前>.json）。OS のダイアログは仮想入力中に出せず、
        // Ctrl+S（保存先未設定）と同じ入口にそろえる。
        OpenNewSceneDialog(ctx, false, CurrentSceneStem(ctx, "Untitled").c_str());
        return true;
    }
    if (id == "file.newScript")
    {
        ctx.showNewScriptDialog = true;
        std::memset(ctx.newScriptNameBuf, 0, sizeof(ctx.newScriptNameBuf));
        strncpy_s(ctx.newScriptNameBuf, "NewScript", _TRUNCATE);
        return true;
    }
    if (id == "file.newShader")
    {
        ctx.showNewShaderDialog = true;
        std::memset(ctx.newShaderNameBuf, 0, sizeof(ctx.newShaderNameBuf));
        strncpy_s(ctx.newShaderNameBuf, "NewShader", _TRUNCATE);
        return true;
    }
    if (id == "file.closeProject") { ctx.pendingCloseProject = true; return true; }

    // ---- 編集 ----
    if (id == "edit.undo")   { ctx.pendingUndo = true; return true; }
    if (id == "edit.redo")   { ctx.pendingRedo = true; return true; }
    if (id == "edit.copy")
    {
        if (!env.scene) return false;
        ctx.clipboard.clear();
        for (auto e : SceneSerializer::TopmostRoots(*env.scene, ctx.selectedEntities))
        {
            std::string snap = SceneSerializer::SnapshotSubtree(*env.scene, e, env.assetsDir);
            if (!snap.empty()) ctx.clipboard.push_back(std::move(snap));
        }
        if (!ctx.clipboard.empty()) ctx.Notify(ui::ToastKind::Info, "コピーしました");
        return true;
    }
    if (id == "edit.paste")  { ctx.pendingPastes = ctx.clipboard; return true; }
    if (id == "edit.duplicate")
    {
        for (auto e : ctx.selectedEntities) ctx.pendingDuplications.push_back(e);
        return true;
    }
    if (id == "edit.delete")
    {
        for (auto e : ctx.selectedEntities) ctx.pendingDeletions.push_back(e);
        ctx.ClearSelection();
        return true;
    }
    if (id == "edit.rename")
    {
        // アセットブラウザにフォーカスがあるときの F2 はアセットの名前変更（パネルが自分で処理する）。エンティティは動かさない。
        if (ctx.focusedPanel == EditorContext::Panel::AssetBrowser) return true;
        ctx.requestRenameEntity = ctx.selectedEntity;   // ヒエラルキーがインライン編集を開く
        return true;
    }
    if (id == "edit.group")  { ctx.pendingGroupSelection = true; return true; }
    if (id == "edit.selectNone")
    {
        // 優先順: キーボードフライ中 → 解除 / Play 中 → 一時停止中だけ停止（ゲームが Esc を使うので
        // 通常の Play 中は素通し）/ Editor → 選択解除。
        if (ctx.flyMode)   { ctx.flyMode = false; return true; }
        if (ctx.isPlaying) { if (ctx.paused) ctx.pendingPlayRequest = 2; return true; }
        ctx.ClearSelection();
        return true;
    }
    if (id == "edit.focus")  { ctx.pendingFocusSelection = true; return true; }
    if (id == "edit.ungroup")
    {
        if (!env.scene) return false;
        auto& reg = env.scene->GetRegistry();
        std::vector<entt::entity> folders;
        for (entt::entity e : ctx.selectedEntities)
            if (reg.valid(e) && eflags::Self<EditorFolder>(reg, e)) folders.push_back(e);
        if (folders.empty()) { ctx.Notify(ui::ToastKind::Info, "フォルダを選んでください"); return true; }
        const std::vector<entt::entity> moved = hier::UngroupFolders(reg, ctx, folders);
        ctx.ClearSelection();
        for (entt::entity e : moved) ctx.AddToSelection(e);
        return true;
    }
    // ---- ヒエラルキー: 表示 / ロック / フォルダ（エディタ専用）----
    if (id == "edit.toggleHidden" || id == "edit.isolate" || id == "edit.showAll" || id == "edit.toggleLocked" || id == "edit.newFolder")
    {
        if (!env.scene) return false;
        auto& reg = env.scene->GetRegistry();
        const entt::entity prim = ctx.selectedEntity;
        if (id == "edit.showAll")
            hier::ToggleFlag<EditorHidden>(reg, ctx, hier::PlanClearAll<EditorHidden>(reg), false, "Visibility");
        else if (id == "edit.newFolder")
        {
            const entt::entity f = hier::CreateFolder(reg, ctx, ctx.selectedEntities);
            if (f != entt::null) { ctx.Select(f); ctx.requestRenameEntity = f; }
        }
        else if (prim != entt::null && reg.valid(prim))
        {
            if (id == "edit.toggleHidden")
                hier::ToggleFlag<EditorHidden>(reg, ctx, ctx.selectedEntities, !eflags::Self<EditorHidden>(reg, prim), "Visibility");
            else if (id == "edit.toggleLocked")
                hier::ToggleFlag<EditorLocked>(reg, ctx, ctx.selectedEntities, !eflags::Self<EditorLocked>(reg, prim), "Lock");
            else
            {
                hier::Index idx; idx.Build(reg);
                hier::ApplyIsolate<EditorHidden>(reg, ctx, idx, prim, "Isolate");
            }
        }
        return true;
    }

    // ---- 表示 ----
    if (id == "view.gizmoMove")   { ctx.gizmoMode = GizmoMode::Translate; return true; }
    if (id == "view.gizmoRotate") { ctx.gizmoMode = GizmoMode::Rotate;    return true; }
    if (id == "view.gizmoScale")  { ctx.gizmoMode = GizmoMode::Scale;     return true; }
    if (id == "view.gizmoSpace")  { ctx.gizmoLocalSpace = !ctx.gizmoLocalSpace; return true; }
    if (id == "view.fill")        { ctx.viewportFill = (ctx.viewportFill > 0.0f) ? 0.0f : 0.35f; return true; }
    if (id == "view.flyMode")     { ctx.flyMode = !ctx.flyMode; return true; }
    if (id == "view.toggle2D")    { ctx.view2D = !ctx.view2D; return true; }
    if (id == "view.viewportBar") { ctx.vpPrefs.barVisible = !ctx.vpPrefs.barVisible; return true; }
    if (id == "view.outline")     { ctx.vpPrefs.outline = !ctx.vpPrefs.outline; return true; }
    // カメラブックマーク（実処理はビューポートの帯 ViewportToolbar::Update が次フレームの頭で消化する）
    if (id.rfind("view.bookmark.jump.", 0) == 0) { ctx.pendingBookmarkJump = id.back() - '0'; return true; }
    if (id.rfind("view.bookmark.set.", 0) == 0)  { ctx.pendingBookmarkSet  = id.back() - '0'; return true; }
    if (id == "view.resetLayout") { ctx.resetLayout = true; return true; }
    // ワークスペース / レイアウト（実処理は WorkspaceManager がフレーム境界で消化する）
    if (id.rfind("workspace.", 0) == 0) { ctx.pendingWorkspace = std::string(id.substr(10)); return true; }
    if (id == "layout.save")           { ctx.layoutSaveWindowRequest = true; return true; }
    if (id == "layout.slots")          { ctx.layoutSlotsWindowRequest = true; return true; }
    if (id == "layout.bottomMaximize") { ctx.bottomDockMaximizeToggle = true; return true; }
    if (id == "view.closeTools")  { tools::CloseAll(ctx); return true; }
    if (id == "view.fullscreen")  { ctx.pendingToggleFullscreen = true; return true; }
    // テーマの切替。ユーザーが選んだ値だけを EditorPrefs（ui.themeVariant）へ保存する（次の起動で使う。--theme-variant の指定は保存しない）。
    if (id == "view.theme.graphite" || id == "view.theme.default" || id == "view.theme.b" || id == "view.theme.c")
    {
        const theme::Variant v = id == "view.theme.graphite" ? theme::Variant::Graphite
                               : id == "view.theme.default"  ? theme::Variant::Default
                               : id == "view.theme.b"        ? theme::Variant::B : theme::Variant::C;
        theme::RequestVariant(v);
        prefs::SetString(theme::kThemePrefKey, theme::VariantPrefName(v));
        return true;
    }

    // ---- 再生 ----
    if (id == "play.toggle") { ctx.pendingPlayRequest = ctx.isPlaying ? 2 : 1; return true; }
    if (id == "play.stop")   { ctx.pendingPlayRequest = 2; return true; }
    if (id == "play.pause")  { ctx.paused = !ctx.paused; return true; }
    if (id == "play.step")   { if (ctx.paused) ctx.playStepRequest = true; return true; }
    // ---- Lua デバッガ（D4）----
    if (id == "debug.continue") { return luadbg::Debugger::Instance().Continue(); }
    if (id == "debug.stepOver") { return luadbg::Debugger::Instance().StepOver(); }
    if (id == "debug.stepIn")   { return luadbg::Debugger::Instance().StepIn(); }
    if (id == "debug.stepOut")  { return luadbg::Debugger::Instance().StepOut(); }
    if (id == "play.bookmark") { if (ctx.isPlaying) ctx.playlogNoteRequest = true; return true; }   // メモ入力ポップアップ（panels/PlayLogPanel.cpp）

    // ---- パレット ----
    if (id == "palette.commands")  { ctx.paletteRequest = 1; return true; }
    if (id == "palette.quickOpen") { ctx.paletteRequest = 2; return true; }

    // ---- ツール ----
    // 開いているプロジェクト（PathResolver::BaseDir）へ Lua の型定義を置く。既存の .luarc.json は触らない。
    if (id == "tools.installLuaDefs")
    {
        const std::filesystem::path root(PathResolver::Utf8ToWide(PathResolver::BaseDir()));
        const auto r = luadefs::InstallLuaDefs(root, luadefs::FindEngineLuaDefsDir());
        if (!r.ok)
            ctx.Notify(ui::ToastKind::Error, "Lua の型定義を置けませんでした: " + r.error);
        else if (!r.error.empty())
            ctx.Notify(ui::ToastKind::Warn, "Lua の型定義を置きました（一部失敗）: " + r.error);
        else
            ctx.Notify(ui::ToastKind::Success, r.wroteLuarc ? "Lua の型定義と .luarc.json を置きました"
                                                            : "Lua の型定義を更新しました（既存の .luarc.json はそのまま）");
        return true;
    }

    // ---- ヘルプ ----
    if (id == "help.whatsNew")    { ctx.whatsNewRequest = true; return true; }   // 実処理は Application::RenderWhatsNewPopup が消化する

    return false;
}

// ---------------- 公開: ショートカット ----------------

void ProcessShortcuts(EditorContext& ctx, const Env& env)
{
    // 直前のフレームでポップアップ（右クリックメニュー / コンボ / ツールチップ以外）が開いていたか。
    // ImGui は Esc でポップアップを閉じるが、閉じたのは NewFrame 時点なので、その同じ Esc を
    // こちらが「選択解除」としても拾ってしまう。1 フレーム遅れて見て、閉じたばかりの Esc は無視する。
    static bool s_popupWasOpen = false;
    const bool popupOpenNow = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    const bool popupJustClosed = s_popupWasOpen && !popupOpenNow;
    s_popupWasOpen = popupOpenNow;

    if (!ctx.appForeground) return;
    if (IsBlockingModalOpen(ctx)) return;   // パレット（自分でキーを処理する）・確認モーダル中は効かせない

    const ImGuiIO& io = ImGui::GetIO();
    for (const Bound& b : Bindings())
    {
        const Def& d = *b.def;
        if (d.mode == KeyMode::Panel || d.mode == KeyMode::External) continue;
        // ノードグラフ窓がキーボードを使っている間は、シーン向けの Typing 系（Ctrl+Z / W E R T / F / Esc …）を止める（窓が同じ表のキーを自前で処理する）
        if (ctx.nodeGraphKeyFocus && d.mode == KeyMode::Typing) continue;
        // UI アニメ窓などが自前の Undo/Redo でキーを使っている間は、シーンの Undo/Redo を一緒に動かさない
        if (SuppressedByToolUndoFocus(d.id, ctx.toolUndoKeyFocusFrame, ImGui::GetFrameCount())) continue;
        if (d.scope == Scope::Editor && ctx.isPlaying) continue;
        // ★Typing のコマンドは「文字を打っている最中」と「マウスを掴んでいる最中」だけ止める。
        //   io.WantCaptureKeyboard で止めてはいけない: NavEnableKeyboard が有効な ImGui では、どこかの窓に
        //   フォーカスがある（NavWindow がある）だけで WantCaptureKeyboard が常に true になる。
        //   つまりパネルを 1 回クリックしただけで W/E/R・Ctrl+Z・Esc・F2 が全部死ぬ（旧実装の実態）。
        //   WantTextInput（文字入力欄が有効）と IsAnyItemActive（スライダーのドラッグ中など）で十分。
        if (d.mode == KeyMode::Typing && (io.WantTextInput || ImGui::IsAnyItemActive() || ctx.mouseCaptured)) continue;
        // 右ドラッグ中のフライで誤発火させない。ただし Play / 停止（Scope::Always）はゲームがマウスを
        // 掴んでいる間こそ効かなければならない（掴まれると UI の停止ボタンは押せない）。
        if (d.mode == KeyMode::Global && d.scope == Scope::Editor && ctx.mouseCaptured) continue;
        if (popupJustClosed && std::strcmp(d.id, "edit.selectNone") == 0) continue;

        for (int i = 0; i < b.n; ++i)
        {
            if (!ChordPressed(b.c[i])) continue;
            // 実行できない状態（Play 中の Undo 等）は無視。同じキーを別のコマンドが持つことはない
            // （tests/editor_ux_test.cpp が重複を落とす）ので、押せたらここで 1 コマンドだけ実行して抜ける。
            Execute(ctx, env, d.id);
            return;
        }
    }
}

// ---------------- 公開: メニュー ----------------

bool MenuItem(EditorContext& ctx, const Env& env, const char* id)
{
    const Def* d = FindCommand(id);
    if (!d) return false;
    const bool enabled = IsEnabled(ctx, id);
    const bool checked = IsChecked(ctx, id);
    if (ui::MenuItem(IconFor(id), d->label, ShortcutText(id), checked, enabled))
    {
        Execute(ctx, env, id);
        return true;
    }
    return false;
}

// ---------------- 公開: エンティティ作成 ----------------

DirectX::XMFLOAT3 SpawnPosition(const EditorContext& ctx, float defaultY)
{
    if (!ctx.camValid) return {0.0f, defaultY, 0.0f};
    const DirectX::XMFLOAT3 c = ctx.camPos, f = ctx.camFwd;
    // 下を向いているなら床（Y=0）との交点。遠すぎる交点（ほぼ水平）は採らない。
    if (f.y < -0.05f)
    {
        const float t = -c.y / f.y;
        if (t > 0.5f && t <= 60.0f)
            return {c.x + f.x * t, defaultY, c.z + f.z * t};
    }
    // それ以外はカメラの正面 8m。
    constexpr float kDist = 8.0f;
    return {c.x + f.x * kDist, c.y + f.y * kDist, c.z + f.z * kDist};
}

void SpawnItem(EditorContext& ctx, const CreateItem& item)
{
    if (!item.marker || !item.marker[0])
    {
        // 専用の作成窓を開くもの（地形 / スカルプト）
        if (std::strcmp(item.openTool, "terrain") == 0) ctx.showTerrainEditor = true;
        else if (std::strcmp(item.openTool, "sculpt") == 0) ctx.showSculptEditor = true;
        return;
    }
    PendingSpawnRequest req;
    req.modelPath = item.marker;
    req.position = IsUiMarker(item.marker) ? DirectX::XMFLOAT3{0.0f, 0.0f, 0.0f}
                                           : SpawnPosition(ctx, item.defaultY);
    ctx.pendingSpawns.push_back(std::move(req));
}

// エンジン同梱の .uvfx（炎・斬撃・爆発など）を名前で選んで置く。アセットブラウザはプロジェクトの assets しか出さないので、ここが入口になる。
//   一覧はサブメニューを開いたときに読む（ファイルを足せば出る）。置くのは pendingVfxPlace（.uvfx のダブルクリックと同じ道。Undo 1 件）。
static void DrawVfxPresetMenu(EditorContext& ctx)
{
    static std::vector<std::string> s_names;
    static bool s_wasOpen = false;
    ImGui::Separator();
    const bool open = ImGui::BeginMenu("VFX（炎・斬撃・爆発など）");
    if (open)
    {
        static const char* const kDir = "engine/vfx2/presets/";
        if (!s_wasOpen)
        {
            s_names.clear();
            std::error_code ec;
            for (std::filesystem::directory_iterator it(atomicfile::PathFromUtf8(PathResolver::EngineAssetsDir() + kDir), ec), end; !ec && it != end; it.increment(ec))
                if (it->path().extension() == ".uvfx") s_names.push_back(it->path().stem().string());
            std::sort(s_names.begin(), s_names.end());
        }
        for (const std::string& n : s_names)
            if (ImGui::MenuItem(n.c_str())) ctx.pendingVfxPlace = kDir + n + ".uvfx";
        if (s_names.empty()) ImGui::TextDisabled("（見つかりません）");
        ImGui::EndMenu();
    }
    s_wasOpen = open;
}

void DrawCreateMenu(EditorContext& ctx)
{
    const char* prevGroup = nullptr;
    const char* openSub = nullptr;   // 今開いているサブメニュー（Gimmick / UI）
    bool subOpen = false;
    auto closeSub = [&]() { if (openSub && subOpen) ImGui::EndMenu(); openSub = nullptr; subOpen = false; };

    for (const CreateItem& it : kCreateItems)
    {
        const bool isSub = std::strcmp(it.group, "Gimmick") == 0 || std::strcmp(it.group, "UI") == 0;
        if (!prevGroup || std::strcmp(prevGroup, it.group) != 0)
        {
            closeSub();
            // グループの切れ目に区切り線（先頭グループの前には出さない）
            if (prevGroup && !isSub) ImGui::Separator();
            else if (prevGroup && isSub) ImGui::Separator();
            if (isSub)
            {
                openSub = it.group;
                const char* title = std::strcmp(it.group, "Gimmick") == 0 ? "Gimmick（ステージ部品）"
                                                                          : "UI（ゲーム内UI）";
                subOpen = ImGui::BeginMenu(title);
            }
            prevGroup = it.group;
        }
        if (isSub && !subOpen) continue;   // 閉じているサブメニューの中身は描かない
        if (ImGui::MenuItem(it.label))
            SpawnItem(ctx, it);
    }
    closeSub();
    DrawVfxPresetMenu(ctx);
}

} // namespace dx12e::cmd
