// ===========================================================================
// Play 中の変更を残す（E1）と Application の配線。純ロジックは editor/PlayKeepCore.h、
// レジストリへの出入りは editor/PlayKeepWorld.{h,cpp}。Application.h は変えず、private へは AppAccess の play-keep ブロックから入る。
//
//   Play 開始   記録を空にし、UndoSystem の観測口を張る（人の編集コマンドが積まれる瞬間に項目を拾う）。
//   Stop 直前   生きているシーンから候補（Stop 直前の値）を集める。Play 中に消えたものは理由つきで skip。
//   Stop 直後   復元後のシーン（= Play 前の値）を before に入れ、同じ値のものは落とす。設定に従って
//               毎回聞く（モーダル。パネルが出す）/ 常に残す / 常に捨てる。
//   残す        1 回の Undo にまとめて編集シーンへ書く。
// MCP からの Stop（play_changes で後から決める）はモーダルを出さず、候補を残したままにする。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/AppAccess.h"
#include "core/sub/McpIoState.h"
#include "editor/EditorPrefs.h"
#include "editor/PlayKeepCore.h"
#include "editor/PlayKeepWorld.h"

namespace dx12e
{
namespace
{
using json = nlohmann::json;

void ObserveThunk(void* ctx, IUndoCommand& cmd)
{
    AppAccess::PlayKeepObserve(*static_cast<Application*>(ctx), cmd);
}
} // namespace

void AppAccess::PlayKeepObserve(Application& app, IUndoCommand& cmd)
{
    if (!app.m_editorCtx || app.m_engineMode != Application::EngineMode::Playing) return;
    playkeep::ObserveCommand(cmd, app.m_editorCtx->playKeep.recorder);
}

void AppAccess::PlayKeepOnPlayStart(Application& app)
{
    if (!app.m_editorCtx) return;
    auto& pk = app.m_editorCtx->playKeep;
    pk.recorder.Clear();
    pk.pending.clear();
    pk.modalOpen = false;
    app.m_editorCtx->undoSystem.SetPushObserver(&ObserveThunk, &app);
}

void AppAccess::PlayKeepBeforeRestore(Application& app)
{
    if (!app.m_editorCtx || !app.m_scene) return;
    auto& pk = app.m_editorCtx->playKeep;
    pk.pending.clear();
    pk.modalOpen = false;
    if (app.m_engineMode != Application::EngineMode::Playing || pk.recorder.Empty()) return;
    playkeep::RegistryWorld live(app.m_scene->GetRegistry());
    pk.pending = playkeep::Collect(pk.recorder, live);
    pk.recorder.Clear();
}

void AppAccess::PlayKeepAfterRestore(Application& app)
{
    if (!app.m_editorCtx || !app.m_scene) return;
    auto& pk = app.m_editorCtx->playKeep;
    pk.lastStopCount = 0;
    pk.lastKeptCount = 0;
    if (pk.pending.empty()) return;

    playkeep::RegistryWorld edit(app.m_scene->GetRegistry());
    playkeep::FillBefore(pk.pending, edit);
    pk.lastStopCount = pk.pending.size();
    if (pk.pending.empty()) return;

    const bool fromMcp = app.Sub<McpIoState>().modeReply.client != 0;
    const playkeep::Policy policy = playkeep::PolicyFromInt(prefs::GetInt("play.keepPolicy", 0));
    if (policy == playkeep::Policy::Keep)
    {
        PlayKeepApplyPending(app);
    }
    else if (policy == playkeep::Policy::Discard)
    {
        pk.lastNote = "Play 中の変更を捨てました";
        pk.pending.clear();
    }
    else if (!fromMcp && !app.m_isGameMode)
    {
        pk.modalOpen = true;   // パネルが「Play 中の変更を残しますか」を出す
    }
    // else: MCP の Stop は候補を残したまま返す（play_changes で list / apply / discard）
}

size_t AppAccess::PlayKeepApplyPending(Application& app)
{
    if (!app.m_editorCtx || !app.m_scene) return 0;
    auto& pk = app.m_editorCtx->playKeep;
    const size_t n = playkeep::ApplyAndPush(app.m_scene->GetRegistry(), pk.pending, &app.m_editorCtx->undoSystem);
    pk.lastKeptCount = n;
    pk.lastNote = std::to_string(n) + " 件の Play 中の変更を残しました（1 回の Undo で戻せます）";
    pk.pending.clear();
    pk.modalOpen = false;
    if (n > 0) app.m_editorCtx->Notify(ui::ToastKind::Info, pk.lastNote);
    return n;
}

void AppAccess::PlayKeepDiscardPending(Application& app)
{
    if (!app.m_editorCtx) return;
    auto& pk = app.m_editorCtx->playKeep;
    pk.pending.clear();
    pk.modalOpen = false;
    pk.lastNote = "Play 中の変更を捨てました";
}

json AppAccess::PlayKeepStopSummary(Application& app)
{
    json j = { { "changes", 0 }, { "pending", 0 }, { "kept", 0 } };
    if (!app.m_editorCtx) return j;
    const auto& pk = app.m_editorCtx->playKeep;
    j["changes"] = pk.lastStopCount;
    j["pending"] = playkeep::CountApplicable(pk.pending);
    j["kept"] = pk.lastKeptCount;
    if (!pk.pending.empty()) j["hint"] = "play_changes で list / apply / discard（次の Play で破棄されます）";
    return j;
}

} // namespace dx12e
