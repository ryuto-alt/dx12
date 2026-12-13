// ===========================================================================
// Application: Git 段階 2 の画面側（変更ツリー・退避・シーンのマージ・差分/履歴/競合の窓・ステータスバーの状態）
// ---------------------------------------------------------------------------
// 操作の本体は project/GitOps.*（ワーカーで実行する・窓のコードを含まない）。ここは「見せる・選ぶ」と、
// RunGitAsync（Play ガード・未保存シーンの保存・実行後のシーン読み直し）への受け渡しだけ。
// メインスレッドでは git を起動しない（状態は GitStatusService のスナップショットだけを読む）。
// ===========================================================================
#include "core/Application.h"
#include "core/ApplicationInternal.h"
#include "core/AtomicFile.h"
#include "core/VirtualGuard.h"
#include "editor/EditorContext.h"
#include "editor/EditorIcons.h"
#include "editor/EditorTheme.h"
#include "editor/UiWidgets.h"
#include "editor/panels/GitPanels.h"
#include "project/GitOps.h"
#include "project/GitOpsLogic.h"
#include "project/GitParse.h"

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <ctime>
#include <map>
#include <thread>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace dx12e
{

namespace th = dx12e::theme;

namespace
{

// 補助ワーカーの結果（退避の一覧・シーンのマージの状態・競合ファイルの数）。
struct AuxJob
{
    std::atomic<bool> done{false};
    std::string root, exe;
    bool        ensure = false;   // シーンのマージ設定を整える（プロジェクトを開いたとき・リポジトリになったとき）
    std::vector<gitops::StashEntry> stashes;
    gitops::SceneMergeState         merge;
    int                             conflictFiles = 0;
    std::string                     ensureError;
};

std::string ExePathUtf8()
{
    wchar_t buf[MAX_PATH * 4] = {};
    const DWORD n = ::GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])));
    if (n == 0 || n >= sizeof(buf) / sizeof(buf[0])) return {};
    return atomicfile::Utf8FromPath(std::filesystem::path(buf));
}

std::string AbsPath(const std::string& root, const std::string& rel)
{
    std::string p = root;
    if (!p.empty() && p.back() != '/' && p.back() != '\\') p += '/';
    p += rel;
    for (char& c : p) if (c == '/') c = '\\';
    return p;
}

void RevealInExplorerGit(const std::string& root, const std::string& rel, bool isDir)
{
    const std::string abs = AbsPath(root, rel);
    const std::string args = isDir ? ("\"" + abs + "\"") : ("/select,\"" + abs + "\"");
    guard::ShellExecuteGuarded(nullptr, "open", "explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

std::string TimeText(long long t)
{
    const std::time_t tt = static_cast<std::time_t>(t);
    std::tm tmv{};
    localtime_s(&tmv, &tt);
    char buf[40];
    std::strftime(buf, sizeof(buf), "%m/%d %H:%M", &tmv);
    return buf;
}

ImVec4 MarkCol(char m) { return gitui::MarkColor(m); }

} // namespace

struct Application::GitUiState
{
    std::vector<gitparse::GitStatusEntry> entries;
    std::string root;                 // どのプロジェクトの状態か
    bool        repo = false;
    bool        prevRepo = false;
    std::uint64_t revision = ~0ull;

    // 補助ワーカー
    std::shared_ptr<AuxJob> aux;
    std::thread             auxThread;
    bool                    auxDirty = true;
    bool                    ensureWanted = true;
    bool                    lastBusy = false;
    std::vector<gitops::StashEntry> stashes;
    gitops::SceneMergeState         merge;
    bool                            mergeKnown = false;
    int                             conflictFiles = 0;
    std::string                     ensureError;

    // 破棄の確認
    std::vector<gitops::DiscardItem> discardItems;
    std::vector<std::string>         discardNames;
    bool                             askDiscard = false;
    // 退避の削除の確認
    std::string                      dropSha, dropLabel;
    bool                             askDrop = false;
    // 変更ツリーの選択
    std::string                      selPath;

    int stagedCount = 0;
};

void Application::GitUiAdopt(const GitSnapshot& s)
{
    if (!m_gitUi) m_gitUi = std::make_shared<GitUiState>();
    GitUiState& u = *m_gitUi;
    u.repo = s.isRepo;
    u.entries = s.isRepo ? s.status.entries : std::vector<gitparse::GitStatusEntry>{};
    u.stagedCount = 0;
    for (const auto& e : u.entries) if (e.staged) ++u.stagedCount;
    if (s.revision != u.revision) { u.revision = s.revision; u.auxDirty = true; }

    if (!m_editorCtx) return;
    EditorContext& ctx = *m_editorCtx;
    if (!s.isRepo)
    {
        ctx.gitBar = EditorContext::GitBar{};
        ctx.gitMarkRoot.clear();
        ctx.gitFileMarks.reset();
        ctx.gitDirMarks.reset();
        return;
    }
    gitops::MarkMap marks = gitops::BuildMarks(s.status.entries);
    ctx.gitFileMarks = std::make_shared<const std::unordered_map<std::string, char>>(std::move(marks.files));
    ctx.gitDirMarks  = std::make_shared<const std::unordered_map<std::string, char>>(std::move(marks.dirs));
    std::string root = m_projectInfo.rootDir;
    for (char& c : root) if (c == '\\') c = '/';
    while (!root.empty() && root.back() == '/') root.pop_back();
    ctx.gitMarkRoot = root;

    const gitops::BranchBadge badge = gitops::MakeBranchBadge(s.status);
    ctx.gitBar.text = gitops::BadgeText(badge);
    ctx.gitBar.level = !s.status.conflicts.empty() ? 2 : (badge.changes > 0 ? 1 : 0);
    std::string tip = "クリックで Git 窓を開きます";
    if (!s.status.conflicts.empty()) tip = "競合があります。" + tip;
    else if (badge.changes > 0) tip = "未コミットの変更 " + std::to_string(badge.changes) + " 件。" + tip;
    ctx.gitBar.tip = tip;
}

void Application::UpdateGitUi()
{
    if (!m_gitUi) m_gitUi = std::make_shared<GitUiState>();
    GitUiState& u = *m_gitUi;
    const std::string& root = m_projectInfo.rootDir;

    if (u.root != root)
    {
        if (u.auxThread.joinable()) u.auxThread.join();
        u.aux.reset();
        u.root = root;
        u.auxDirty = true;
        u.ensureWanted = true;
        u.stashes.clear();
        u.merge = gitops::SceneMergeState{};
        u.mergeKnown = false;
        u.conflictFiles = 0;
        u.entries.clear();
        u.repo = false;
        u.prevRepo = false;
        if (m_editorCtx) { m_editorCtx->gitBar = EditorContext::GitBar{}; m_editorCtx->gitMarkRoot.clear(); m_editorCtx->gitFileMarks.reset(); m_editorCtx->gitDirMarks.reset(); }
    }

    // 補助ワーカーの結果を取り込む
    if (u.aux && u.aux->done.load())
    {
        if (u.auxThread.joinable()) u.auxThread.join();
        u.stashes = u.aux->stashes;
        u.merge = u.aux->merge;
        u.mergeKnown = true;
        u.conflictFiles = u.aux->conflictFiles;
        if (!u.aux->ensureError.empty() && m_editorCtx) m_editorCtx->Notify(ui::ToastKind::Warn, "シーンのマージ設定を書けませんでした: " + u.aux->ensureError);
        if (m_editorCtx && u.conflictFiles > 0 && m_editorCtx->gitBar.level < 2) m_editorCtx->gitBar.level = 2;
        u.aux.reset();
    }

    // 操作が終わった（作業ツリーや退避が変わったかもしれない）
    if (u.lastBusy && !m_gitOpRunning) u.auxDirty = true;
    u.lastBusy = m_gitOpRunning;

    // リポジトリになった（初期化・クローン）→ シーンのマージ設定を整える
    if (u.repo && !u.prevRepo) { u.ensureWanted = true; u.auxDirty = true; }
    u.prevRepo = u.repo;

    if (u.repo && !root.empty() && !u.aux && u.auxDirty && !m_gitOpRunning)
    {
        auto job = std::make_shared<AuxJob>();
        job->root = root;
        job->exe = ExePathUtf8();
        job->ensure = u.ensureWanted && !job->exe.empty();
        u.ensureWanted = false;
        u.auxDirty = false;
        u.aux = job;
        u.auxThread = std::thread([job]()
        {
            try
            {
                if (job->ensure)
                {
                    const GitResult r = gitops::EnsureSceneMerge(job->root, job->exe, false);
                    if (!r.ok()) job->ensureError = r.output;
                }
                job->stashes = gitops::StashList(job->root);
                job->merge = gitops::QuerySceneMerge(job->root, job->exe);
                job->conflictFiles = gitui::CountSceneConflictFiles(job->root);
            }
            catch (...) {}
            job->done.store(true);
        });
    }
}

void Application::ShutdownGitUi()
{
    if (m_gitUi && m_gitUi->auxThread.joinable()) m_gitUi->auxThread.join();
    gitui::ShutdownGitPanels();
}

int Application::GitStagedCount() const
{
    return m_gitUi ? m_gitUi->stagedCount : 0;
}

void Application::CommitStagedOnly(const std::string& root)
{
    const std::string msg = m_gitCommitMsgBuf.data();
    const GitRunOptions opt = GitNetOptions();
    RunGitAsync("コミット（選んだ変更）", [root, msg, opt]{ return gitops::CommitStaged(root, msg, opt); }, false, /*treeChange=*/true);
}

// ---------------------------------------------------------------- 窓

void Application::RenderGitUiWindows()
{
    if (!m_editorCtx) return;
    EditorContext& ctx = *m_editorCtx;
    if (!ctx.showGitDiff && !ctx.showGitHistory && !ctx.showGitConflicts) return;

    gitui::Host host;
    host.root = m_projectInfo.rootDir;
    host.busy = m_gitOpRunning;
    host.currentBranch = m_gitBranchCache;
    host.webUrl = gitparse::ToWebUrl(m_gitRemoteCache);
    host.run = [this](const std::string& label, std::function<GitResult()> task, bool treeChange)
    {
        RunGitAsync(label, std::move(task), false, treeChange);
    };
    host.selectEntity = [this](const std::string& guidHex) -> bool
    {
        if (!m_scene || !m_editorCtx) return false;
        const std::uint64_t g = ParseEntityGuidHex(guidHex);
        if (g == 0) return false;
        const entt::entity e = FindEntityByGuid(m_scene->GetRegistry(), g);
        if (e == entt::null) return false;
        m_editorCtx->Select(e);
        return true;
    };
    gitui::RenderGitDiffPanel(ctx, host);
    gitui::RenderGitHistoryPanel(ctx, host);
    gitui::RenderGitSceneConflictPanel(ctx, host);
}

void Application::PumpGitUiImages(void* cmdList)
{
    if (!m_editorCtx || !m_editorCtx->showGitDiff) return;
    gitui::PumpGitDiffImages(m_graphicsDevice.get(), m_srvHeap.get(), static_cast<ID3D12GraphicsCommandList*>(cmdList));
}

// ---------------------------------------------------------------- 変更ツリー

namespace
{

struct TNode
{
    std::map<std::string, TNode> dirs;
    std::vector<const gitparse::GitStatusEntry*> files;
};

void CollectPaths(const TNode& n, std::vector<const gitparse::GitStatusEntry*>& out)
{
    for (const auto& kv : n.dirs) CollectPaths(kv.second, out);
    for (const auto* f : n.files) out.push_back(f);
}

} // namespace

void Application::RenderGitChangeTree(const std::string& root, bool busy)
{
    if (!m_gitUi) m_gitUi = std::make_shared<GitUiState>();
    GitUiState& u = *m_gitUi;
    EditorContext& ctx = *m_editorCtx;

    if (u.entries.empty()) { ImGui::TextDisabled("変更なし（クリーン）"); return; }

    TNode rootNode;
    for (const auto& e : u.entries)
    {
        TNode* cur = &rootNode;
        size_t start = 0;
        for (;;)
        {
            const size_t slash = e.path.find('/', start);
            if (slash == std::string::npos) { cur->files.push_back(&e); break; }
            cur = &cur->dirs[e.path.substr(start, slash - start)];
            start = slash + 1;
        }
    }

    auto stage = [&](const std::vector<const gitparse::GitStatusEntry*>& es, bool on)
    {
        std::vector<std::string> paths;
        for (const auto* e : es)
        {
            if (e->kind == gitparse::StatusKind::Unmerged) continue;
            if (on) { if (!e->staged || e->y != '.') paths.push_back(e->path); }
            else if (e->staged) { paths.push_back(e->path); if (!e->origPath.empty()) paths.push_back(e->origPath); }
        }
        if (paths.empty()) return;
        RunGitAsync(on ? "ステージ" : "ステージ解除", [root, paths, on]
        {
            return on ? gitops::Stage(root, paths) : gitops::Unstage(root, paths);
        });
    };
    auto askDiscard = [&](const std::vector<const gitparse::GitStatusEntry*>& es)
    {
        u.discardItems.clear();
        u.discardNames.clear();
        for (const auto* e : es)
        {
            if (e->kind == gitparse::StatusKind::Unmerged) continue;
            u.discardItems.push_back(gitops::DiscardItemFromEntry(*e));
            u.discardNames.push_back(e->path);
        }
        u.askDiscard = !u.discardItems.empty();
    };
    auto openDiff = [&](const gitparse::GitStatusEntry& e)
    {
        gitui::DiffRequest r;
        r.path = e.path;
        r.oldPath = e.origPath;
        r.status = e.uiStatus;
        r.leftRev = "HEAD";
        const bool untracked = e.kind == gitparse::StatusKind::Untracked;
        const bool stagedOnly = e.staged && e.y == '.';
        r.rightRev = stagedOnly ? ":" : "";
        if (untracked) r.leftRev = "-";
        r.title = untracked ? "未追跡（新しいファイル）" : (stagedOnly ? "ステージ済み と 最後のコミット" : "作業ツリー と 最後のコミット");
        gitui::OpenDiff(ctx, root, r);
        u.selPath = e.path;
    };

    // 上部の一括操作
    ImGui::BeginDisabled(busy);
    if (ImGui::SmallButton("すべてステージ"))
    {
        std::vector<const gitparse::GitStatusEntry*> all;
        CollectPaths(rootNode, all);
        stage(all, true);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("すべて解除"))
    {
        std::vector<const gitparse::GitStatusEntry*> all;
        CollectPaths(rootNode, all);
        stage(all, false);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("ステージ済み %d / %zu 件", u.stagedCount, u.entries.size());

    int idCounter = 0;
    std::function<void(const TNode&, const std::string&)> draw = [&](const TNode& n, const std::string& prefix)
    {
        for (const auto& kv : n.dirs)
        {
            ImGui::PushID(idCounter++);
            std::vector<const gitparse::GitStatusEntry*> all;
            CollectPaths(kv.second, all);
            size_t staged = 0;
            for (const auto* e : all) if (e->staged) ++staged;
            bool allStaged = staged == all.size();
            ImGui::BeginDisabled(busy);
            if (ui::Checkbox("##dst", &allStaged)) stage(all, allStaged);
            ImGui::EndDisabled();
            ImGui::SameLine(0, ui::Px(4.0f));
            const bool open = ImGui::TreeNodeEx(kv.first.c_str(), ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth);
            if (ImGui::BeginPopupContextItem("##dctx"))
            {
                if (ui::MenuItem(ICON_PLUS, "フォルダ内をすべてステージ", nullptr, false, !busy)) stage(all, true);
                if (ui::MenuItem(ICON_UNDO, "フォルダ内のステージを解除", nullptr, false, !busy)) stage(all, false);
                if (ui::MenuItem(ICON_FOLDER_OPEN, "エクスプローラーで表示")) RevealInExplorerGit(root, prefix + kv.first, true);
                ImGui::Separator();
                if (ui::MenuItem(ICON_TRASH, "フォルダ内の変更を破棄...", nullptr, false, !busy)) askDiscard(all);
                ImGui::EndPopup();
            }
            if (open) { draw(kv.second, prefix + kv.first + "/"); ImGui::TreePop(); }
            ImGui::PopID();
        }
        for (const auto* ep : n.files)
        {
            const gitparse::GitStatusEntry& e = *ep;
            ImGui::PushID(idCounter++);
            const bool unmerged = e.kind == gitparse::StatusKind::Unmerged;
            bool staged = e.staged && e.y == '.';
            ImGui::BeginDisabled(busy || unmerged);
            bool checked = e.staged;
            if (ui::Checkbox("##st", &checked)) stage({ep}, checked);
            ImGui::EndDisabled();
            (void)staged;
            ImGui::SameLine(0, ui::Px(4.0f));
            const std::string name = e.path.substr(e.path.find_last_of('/') == std::string::npos ? 0 : e.path.find_last_of('/') + 1);
            ImGuiTreeNodeFlags fl = ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
            if (u.selPath == e.path) fl |= ImGuiTreeNodeFlags_Selected;
            ImGui::TreeNodeEx(name.c_str(), fl);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) openDiff(e);
            else if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) u.selPath = e.path;
            if (ImGui::BeginPopupContextItem("##fctx"))
            {
                if (ui::MenuItem(ICON_FILE, "差分を表示")) openDiff(e);
                if (ui::MenuItem(ICON_FOLDER_OPEN, "エクスプローラーで表示")) RevealInExplorerGit(root, e.path, false);
                if (ui::MenuItem(ICON_HISTORY, "このファイルの履歴", nullptr, false, e.kind != gitparse::StatusKind::Untracked)) gitui::OpenHistory(ctx, root, e.path);
                ImGui::Separator();
                if (ui::MenuItem(e.staged ? ICON_UNDO : ICON_PLUS, e.staged ? "ステージを解除" : "ステージ", nullptr, false, !busy && !unmerged)) stage({ep}, !e.staged);
                if (ui::MenuItem(ICON_TRASH, "変更を破棄...", nullptr, false, !busy && !unmerged)) askDiscard({ep});
                ImGui::EndPopup();
            }
            const char s[2] = {e.uiStatus, 0};
            ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(s).x - ui::Px(2.0f));
            ImGui::TextColored(MarkCol(gitops::MarkFor(e)), "%s", s);
            ImGui::PopID();
        }
    };
    ImGui::BeginChild("##changes", ImVec2(0, ui::Px(220.0f)), true);
    draw(rootNode, "");
    ImGui::EndChild();

    // ---- 破棄の確認（判断が要るのでモーダル）----
    if (u.askDiscard) { ImGui::OpenPopup("変更を破棄しますか###gitDiscard"); u.askDiscard = false; }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("変更を破棄しますか###gitDiscard", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::PushTextWrapPos(ui::Px(480.0f));
        ImGui::Text("%zu 件の変更を破棄して、最後のコミットの状態に戻します。", u.discardItems.size());
        ImGui::TextDisabled("今の内容は .dx12/discarded/日時 に退避してから戻します。新しいファイル（未追跡）は削除されます。");
        ImGui::PopTextWrapPos();
        const size_t show = (std::min)(u.discardNames.size(), static_cast<size_t>(10));
        for (size_t i = 0; i < show; ++i) ImGui::BulletText("%s", u.discardNames[i].c_str());
        if (u.discardNames.size() > show) ImGui::TextDisabled("ほか %zu 件", u.discardNames.size() - show);
        ImGui::Spacing();
        ImGui::BeginDisabled(busy);
        if (ImGui::Button("破棄する"))
        {
            const std::vector<gitops::DiscardItem> items = u.discardItems;
            RunGitAsync("変更の破棄", [root, items]{ return gitops::Discard(root, items); }, false, /*treeChange=*/true);
            u.discardItems.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("やめる")) { u.discardItems.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
}

// ---------------------------------------------------------------- 退避（スタッシュ）

void Application::RenderGitStashSection(const std::string& root, bool busy)
{
    if (!m_gitUi) m_gitUi = std::make_shared<GitUiState>();
    GitUiState& u = *m_gitUi;

    size_t unoCount = 0;
    for (const auto& s : u.stashes) if (s.uno) ++unoCount;
    const std::string hdr = "退避（" + std::to_string(unoCount) + "）###gitstash";
    if (!ui::CollapsingHeader(hdr.c_str(), 0)) return;

    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("コミットしていない変更を一時的にしまいます。しまうと作業ツリーが元の状態になります。");
    ImGui::PopTextWrapPos();
    const bool canPush = !m_gitChanges.empty() && !m_gitMergeInProgress;
    ImGui::BeginDisabled(busy || !canPush);
    if (ImGui::Button("今の変更を退避"))
    {
        const std::string branch = m_gitBranchCache;
        RunGitAsync("退避", [root, branch]{ return gitops::StashPush(root, branch); }, false, /*treeChange=*/true);
    }
    ImGui::EndDisabled();

    if (unoCount == 0) ImGui::TextDisabled("退避したものはありません");
    int i = 0;
    for (const auto& s : u.stashes)
    {
        if (!s.uno) continue;
        ImGui::PushID(i++);
        ImGui::TextUnformatted(s.userMessage.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s", TimeText(s.time).c_str());
        ImGui::BeginDisabled(busy);
        if (ImGui::SmallButton("戻す"))
        {
            const std::string sha = s.sha;
            RunGitAsync("退避を戻す", [root, sha]{ return gitops::StashApply(root, sha, true); }, false, /*treeChange=*/true);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("削除")) { u.dropSha = s.sha; u.dropLabel = s.userMessage; u.askDrop = true; }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("戻す: 変更を作業ツリーへ戻し、成功したら退避を消します");
        ImGui::PopID();
    }
    if (u.stashes.size() > unoCount)
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("ほかの退避 %zu 件（エンジン以外で作ったもの）は表示しません", u.stashes.size() - unoCount);
        ImGui::PopTextWrapPos();
    }

    if (u.askDrop) { ImGui::OpenPopup("退避を削除しますか###gitDropStash"); u.askDrop = false; }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("退避を削除しますか###gitDropStash", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("「%s」を削除します。元に戻せません。", u.dropLabel.c_str());
        ImGui::BeginDisabled(busy);
        if (ImGui::Button("削除する"))
        {
            const std::string sha = u.dropSha;
            RunGitAsync("退避の削除", [root, sha]{ return gitops::StashDrop(root, sha); });
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("やめる")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// ---------------------------------------------------------------- シーンのマージ

void Application::RenderGitSceneMergeSection(const std::string& root, bool busy)
{
    if (!m_gitUi) m_gitUi = std::make_shared<GitUiState>();
    GitUiState& u = *m_gitUi;
    EditorContext& ctx = *m_editorCtx;

    if (!ui::CollapsingHeader("シーンのマージ###gitscenemerge", 0)) return;
    if (!u.mergeKnown) { ImGui::TextDisabled("確認中..."); return; }

    const std::string exe = ExePathUtf8();
    if (u.merge.enabled())
    {
        ImGui::TextColored(th::Good, "シーンのマージ: 有効");
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("別のブランチのシーンを取り込むとき、エンティティと項目ごとに自動で合成します。");
        ImGui::PopTextWrapPos();
        ImGui::BeginDisabled(busy);
        if (ImGui::SmallButton("無効にする"))
        {
            RunGitAsync("シーンのマージを無効化", [root]{ return gitops::DisableSceneMerge(root); });
            u.auxDirty = true;
        }
        ImGui::EndDisabled();
    }
    else
    {
        ImGui::TextColored(th::Warn, u.merge.userDisabled ? "シーンのマージ: 無効（手動で無効にしています）" : "シーンのマージ: 未設定");
        ImGui::BeginDisabled(busy || exe.empty());
        if (ImGui::SmallButton("有効にする"))
        {
            RunGitAsync("シーンのマージを有効化", [root, exe]{ return gitops::EnsureSceneMerge(root, exe, true); });
            u.auxDirty = true;
        }
        ImGui::EndDisabled();
    }

    if (u.conflictFiles > 0)
    {
        ImGui::Spacing();
        ImGui::TextColored(th::Bad, "解決が必要なシーンの競合があります（%d 件のシーン）", u.conflictFiles);
        if (ImGui::Button("シーンの競合を解決")) ctx.showGitConflicts = true;
    }
}

} // namespace dx12e
