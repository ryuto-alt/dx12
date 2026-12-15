// ===========================================================================
// Application: Git 段階 2 の画面側（変更ツリー・退避・シーンのマージ・差分/履歴/競合の窓・ステータスバーの状態）
// ---------------------------------------------------------------------------
// 操作の本体は project/GitOps.*（ワーカーで実行する・窓のコードを含まない）。ここは「見せる・選ぶ」と、
// RunGitAsync（Play ガード・未保存シーンの保存・実行後のシーン読み直し）への受け渡しだけ。
// メインスレッドでは git を起動しない（状態は GitStatusService のスナップショットだけを読む）。
//
// パスの扱い: git が返す変更一覧（porcelain）のパスは「リポジトリのルートからの相対」。プロジェクトがリポジトリの
// サブフォルダにあるときは、RebuildGitUiEntries で「プロジェクトからの相対」へ直してから、変更ツリー・印・差分・破棄へ渡す
// （git を呼ぶときの作業ディレクトリがプロジェクトなので、相対のパスはそのまま効く）。
// ===========================================================================
#include "core/Application.h"
#include "ecs/components/EntityRefs.h"
#include "core/ApplicationInternal.h"
#include "core/sub/GitState.h"
#include "core/sub/ProjectState.h"
#include "core/AtomicFile.h"
#include "core/VirtualGuard.h"
#include "editor/EditorContext.h"
#include "editor/EditorIcons.h"
#include "editor/EditorTheme.h"
#include "editor/UiWidgets.h"
#include "editor/UiWidgetsGg.h"
#include "editor/panels/GitHubPanel.h"   // WriteBusy（GitHub への書き込み中は Git の操作を断る）
#include "editor/panels/GitPanels.h"
#include "editor/panels/PlayLogPanel.h"   // D3: サムネイルの Pump / 終了
#include "project/GitOps.h"
#include "project/GitOpsLogic.h"
#include "project/GitParse.h"

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <ctime>
#include <map>
#include <set>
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

constexpr size_t kMaxTreeEntries = 2000;   // 変更ツリーに出す件数の上限（超えた分は「ほか N 件」）

// 補助ワーカーの結果（退避の一覧・シーンのマージの状態・競合ファイルの数・リポジトリの配置）。
struct AuxJob
{
    std::atomic<bool> done{false};
    std::string root, exe;
    bool        ensure = false;   // シーンのマージ設定を整える（プロジェクトを開いたとき・リポジトリになったとき）
    std::vector<gitops::StashEntry> stashes;
    gitops::SceneMergeState         merge;
    int                             conflictFiles = 0;
    std::string                     ensureError;
    std::string                     prefix;       // プロジェクトのフォルダのリポジトリ内の位置（ルートと同じなら空）
    bool                            layoutOk = false;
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

std::string SizeTextGit(std::uint64_t b)
{
    char buf[48];
    if (b >= (1ull << 30)) std::snprintf(buf, sizeof(buf), "%.1f GB", static_cast<double>(b) / (1024.0 * 1024.0 * 1024.0));
    else if (b >= (1ull << 20)) std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(b) / (1024.0 * 1024.0));
    else std::snprintf(buf, sizeof(buf), "%.0f KB", static_cast<double>(b) / 1024.0);
    return buf;
}

ImVec4 MarkCol(char m) { return gitui::MarkColor(m); }

using Entry = gitparse::GitStatusEntry;

// ---- 変更ツリー（版ごとに 1 回だけ作る）----
struct TRow
{
    int         depth = 0;
    bool        isDir = false;
    std::string name;
    std::string path;          // フォルダはプロジェクトからの相対（末尾 '/' なし）、ファイルはそのパス
    const Entry* e = nullptr;  // ファイルの行
    size_t      begin = 0, end = 0;   // フォルダ: order の中の範囲
    int         state = 0;     // 0 = ステージなし / 1 = すべてステージ済み / 2 = 一部だけ（またはステージ後にさらに変更あり）
};

struct TNode
{
    std::map<std::string, TNode> dirs;
    std::vector<const Entry*> files;
};

// ファイル 1 件のチェック状態
int FileState(const Entry& e)
{
    if (!e.staged) return 0;
    return e.y == '.' ? 1 : 2;   // ステージ済みだが、作業ツリーにもさらに変更がある（MM）
}

void BuildRows(const TNode& n, int depth, const std::string& prefix, std::vector<TRow>& rows, std::vector<const Entry*>& order)
{
    for (const auto& kv : n.dirs)
    {
        const size_t at = rows.size();
        TRow r;
        r.depth = depth; r.isDir = true; r.name = kv.first; r.path = prefix + kv.first;
        r.begin = order.size();
        rows.push_back(r);
        BuildRows(kv.second, depth + 1, prefix + kv.first + "/", rows, order);
        TRow& me = rows[at];
        me.end = order.size();
        size_t full = 0, none = 0;
        for (size_t i = me.begin; i < me.end; ++i)
        {
            const int s = FileState(*order[i]);
            if (s == 1) ++full; else if (s == 0) ++none;
        }
        const size_t total = me.end - me.begin;
        me.state = (total > 0 && full == total) ? 1 : (none == total ? 0 : 2);
    }
    for (const Entry* e : n.files)
    {
        TRow r;
        r.depth = depth; r.isDir = false;
        const size_t sl = e->path.find_last_of('/');
        r.name = sl == std::string::npos ? e->path : e->path.substr(sl + 1);
        r.path = e->path;
        r.e = e;
        r.begin = order.size();
        order.push_back(e);
        r.end = order.size();
        r.state = FileState(*e);
        rows.push_back(std::move(r));
    }
}

// チェックボックス（3 状態）。共通の ui::Checkbox は Graphite 系のテーマで「チェック済み」が背景と見分けにくいことがあるので、
// ここでは色を明示する: ステージ済み = アクセントで塗って明るい ✓ / 一部 = 薄いアクセントの塗り + 横棒 / なし = 枠だけ。
// 押されたら true。
bool StageCheck(const char* id, int state, bool disabled)
{
    const float box = ui::PxF(16.0f);
    const float frameH = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::BeginDisabled(disabled);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(box, frameH));
    ImGui::EndDisabled();
    const bool hov = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 b0(p.x, p.y + (frameH - box) * 0.5f);
    const ImVec2 b1(b0.x + box, b0.y + box);
    const float r = ui::PxF(2.0f);
    const float alpha = disabled ? 0.45f : 1.0f;
    auto col = [&](ImVec4 c, float a = 1.0f) { c.w *= a * alpha; return ImGui::ColorConvertFloat4ToU32(c); };
    const ImVec4 acc = hov && !disabled ? th::AccentHover : th::Accent;
    // ✓ の色: アクセントの明るさに合わせて、必ず読める色にする
    const float luma = 0.299f * acc.x + 0.587f * acc.y + 0.114f * acc.z;
    // 色はテーマのトークン（暗い塗りには明るい字 Text、明るい塗りには暗い面 Bg0）
    const ImVec4 ink = luma > 0.55f ? th::Bg0 : th::Text;
    if (state == 1)
    {
        dl->AddRectFilled(b0, b1, col(acc), r);
        const ImVec2 a(b0.x + box * 0.24f, b0.y + box * 0.52f);
        const ImVec2 m(b0.x + box * 0.43f, b0.y + box * 0.71f);
        const ImVec2 e(b0.x + box * 0.77f, b0.y + box * 0.30f);
        const ImVec2 pts[3] = {a, m, e};
        dl->AddPolyline(pts, 3, col(ink), ImDrawFlags_None, ui::PxF(2.0f));
    }
    else if (state == 2)
    {
        dl->AddRectFilled(b0, b1, col(acc, 0.28f), r);
        dl->AddRect(b0, b1, col(acc), r, 0, ui::PxF(1.5f));
        const float y = b0.y + box * 0.5f;
        dl->AddLine(ImVec2(b0.x + box * 0.26f, y), ImVec2(b0.x + box * 0.74f, y), col(acc), ui::PxF(2.0f));
    }
    else
    {
        dl->AddRectFilled(b0, b1, col(hov ? th::InputBgHover : th::InputBg), r);
        dl->AddRect(b0, b1, col(hov ? th::InputBorderHover : th::InputBorder), r, 0, ui::PxF(1.0f));
    }
    return pressed;
}

} // namespace

struct GitUiState   // 宣言は core/sub/GitState.h（R4 段 4b で Application の入れ子から名前空間直下へ）
{
    std::vector<Entry> raw;            // スナップショットのまま（リポジトリのルートからの相対）
    std::vector<Entry> entries;        // プロジェクトからの相対へ直したもの
    std::string root;                  // どのプロジェクトの状態か
    bool        repo = false;
    bool        prevRepo = false;
    std::uint64_t revision = ~0ull;
    std::string prefix;                // rev-parse --show-prefix（サブフォルダのプロジェクトのとき "dir/"）
    bool        layoutKnown = false;

    // 変更ツリー
    std::vector<TRow>        rows;
    std::vector<const Entry*> order;
    size_t                   hiddenEntries = 0;   // 上限を超えて出していない件数
    std::set<std::string>    closedDirs;
    std::vector<int>         visible;             // 見える行（rows の添字）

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
    std::uint64_t                    discardBytes = 0;
    bool                             discardHasStagedToo = false;
    // 退避の削除・復元の確認
    std::string                      dropSha, dropLabel;
    bool                             askDrop = false;
    std::string                      applySha, applyLabel, applyBranch;
    bool                             askApply = false;
    // シーンのマージ（サブフォルダのプロジェクトでの確認）
    bool                             askMergeSub = false;
    // 変更ツリーの選択
    std::string                      selPath;

    int stagedCount = 0;
};

void Application::GitUiAdopt(const GitSnapshot& s)
{
    if (!Sub<GitState>().gitUi) Sub<GitState>().gitUi = std::make_shared<GitUiState>();
    GitUiState& u = *Sub<GitState>().gitUi;
    u.repo = s.isRepo;
    u.raw = s.isRepo ? s.status.entries : std::vector<Entry>{};
    if (s.revision != u.revision) { u.revision = s.revision; u.auxDirty = true; }

    RebuildGitUiEntries();

    if (!m_editorCtx) return;
    EditorContext& ctx = *m_editorCtx;
    if (!s.isRepo)
    {
        ctx.gitBar = EditorContext::GitBar{};
        return;
    }
    const gitops::BranchBadge badge = gitops::MakeBranchBadge(s.status);
    ctx.gitBar.text = gitops::BadgeText(badge);
    ctx.gitBar.level = !s.status.conflicts.empty() ? 2 : (badge.changes > 0 ? 1 : 0);
    std::string tip = "クリックで Git 窓を開きます";
    if (!s.status.conflicts.empty()) tip = "競合があります。" + tip;
    else if (badge.changes > 0) tip = "未コミットの変更 " + std::to_string(badge.changes) + " 件。" + tip;
    ctx.gitBar.tip = tip;
}

void Application::RebuildGitUiEntries()
{
    if (!Sub<GitState>().gitUi) return;
    GitUiState& u = *Sub<GitState>().gitUi;

    // リポジトリのルートからの相対 → プロジェクトからの相対（プロジェクトの外の変更は、このプロジェクトの画面には出さない）
    u.entries.clear();
    u.entries.reserve(u.raw.size());
    for (const Entry& r : u.raw)
    {
        Entry e = r;
        e.path = gitops::RepoRelToProjectRel(u.prefix, r.path);
        if (e.path.empty()) continue;
        if (!e.origPath.empty()) e.origPath = gitops::RepoRelToProjectRel(u.prefix, r.origPath);
        u.entries.push_back(std::move(e));
    }
    u.stagedCount = 0;
    for (const Entry& e : u.entries) if (e.staged) ++u.stagedCount;

    // 変更ツリー: 版ごとに 1 回だけ作る（描画は見える行だけ）
    u.rows.clear();
    u.order.clear();
    u.hiddenEntries = 0;
    std::vector<const Entry*> sorted;
    sorted.reserve(u.entries.size());
    for (const Entry& e : u.entries) sorted.push_back(&e);
    std::sort(sorted.begin(), sorted.end(), [](const Entry* a, const Entry* b) { return a->path < b->path; });
    if (sorted.size() > kMaxTreeEntries)
    {
        u.hiddenEntries = sorted.size() - kMaxTreeEntries;
        sorted.resize(kMaxTreeEntries);
    }
    TNode rootNode;
    for (const Entry* e : sorted)
    {
        TNode* cur = &rootNode;
        size_t start = 0;
        for (;;)
        {
            const size_t slash = e->path.find('/', start);
            if (slash == std::string::npos) { cur->files.push_back(e); break; }
            cur = &cur->dirs[e->path.substr(start, slash - start)];
            start = slash + 1;
        }
    }
    BuildRows(rootNode, 0, "", u.rows, u.order);

    // アセットブラウザの印
    if (!m_editorCtx) return;
    EditorContext& ctx = *m_editorCtx;
    if (!u.repo)
    {
        ctx.gitMarkRoot.clear();
        ctx.gitFileMarks.reset();
        ctx.gitDirMarks.reset();
        return;
    }
    gitops::MarkMap marks = gitops::BuildMarks(u.entries);
    ctx.gitFileMarks = std::make_shared<const std::unordered_map<std::string, char>>(std::move(marks.files));
    ctx.gitDirMarks  = std::make_shared<const std::unordered_map<std::string, char>>(std::move(marks.dirs));
    std::string root = Sub<ProjectState>().projectInfo.rootDir;
    for (char& c : root) if (c == '\\') c = '/';
    while (!root.empty() && root.back() == '/') root.pop_back();
    ctx.gitMarkRoot = root;
}

void Application::UpdateGitUi()
{
    if (!Sub<GitState>().gitUi) Sub<GitState>().gitUi = std::make_shared<GitUiState>();
    GitUiState& u = *Sub<GitState>().gitUi;
    const std::string& root = Sub<ProjectState>().projectInfo.rootDir;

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
        u.raw.clear();
        u.prefix.clear();
        u.layoutKnown = false;
        u.closedDirs.clear();
        u.repo = false;
        u.prevRepo = false;
        RebuildGitUiEntries();
        if (m_editorCtx) m_editorCtx->gitBar = EditorContext::GitBar{};
    }

    // 補助ワーカーの結果を取り込む
    if (u.aux && u.aux->done.load())
    {
        if (u.auxThread.joinable()) u.auxThread.join();
        u.stashes = u.aux->stashes;
        u.merge = u.aux->merge;
        u.mergeKnown = true;
        u.conflictFiles = u.aux->conflictFiles;
        if (u.aux->layoutOk && (!u.layoutKnown || u.prefix != u.aux->prefix))
        {
            u.prefix = u.aux->prefix;
            u.layoutKnown = true;
            RebuildGitUiEntries();   // サブフォルダのプロジェクトだと、パスの直し方が変わる
        }
        if (!u.aux->ensureError.empty() && m_editorCtx) m_editorCtx->Notify(ui::ToastKind::Warn, "シーンのマージ設定を書けませんでした: " + u.aux->ensureError);
        if (m_editorCtx && u.conflictFiles > 0 && m_editorCtx->gitBar.level < 2) m_editorCtx->gitBar.level = 2;
        u.aux.reset();
    }

    // 操作が終わった（作業ツリーや退避が変わったかもしれない）
    if (u.lastBusy && !Sub<GitState>().gitOpRunning) u.auxDirty = true;
    u.lastBusy = Sub<GitState>().gitOpRunning;

    // リポジトリになった（初期化・クローン）→ シーンのマージ設定を整える
    if (u.repo && !u.prevRepo) { u.ensureWanted = true; u.auxDirty = true; }
    u.prevRepo = u.repo;

    if (u.repo && !root.empty() && !u.aux && u.auxDirty && !Sub<GitState>().gitOpRunning)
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
                const gitops::RepoLayout lay = gitops::QueryRepoLayout(job->root);
                job->layoutOk = lay.ok;
                job->prefix = lay.prefix;
                if (job->ensure)
                {
                    gitops::EnsureDx12Excluded(job->root);   // エンジンの作業用フォルダ（.dx12）を変更一覧に出さない（info/exclude・追跡されない）
                    const GitResult r = gitops::EnsureSceneMerge(job->root, job->exe, false);
                    // サブフォルダのプロジェクトは、確認が要るので自動では登録しない（エラーではない）
                    if (!r.ok() && r.exitCode != gitops::kGitExitNeedsConfirm) job->ensureError = r.output;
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
    if (Sub<GitState>().gitUi && Sub<GitState>().gitUi->auxThread.joinable()) Sub<GitState>().gitUi->auxThread.join();
    gitui::ShutdownGitPanels();
    ShutdownPlayLogPanel();
}

int Application::GitStagedCount() const
{
    return Sub<GitState>().gitUi ? Sub<GitState>().gitUi->stagedCount : 0;
}

void Application::CommitStagedOnly(const std::string& root)
{
    const std::string msg = Sub<GitState>().gitCommitMsgBuf.data();
    const GitRunOptions opt = GitNetOptions();
    RunGitAsync("コミット（選んだ変更）", [root, msg, opt]{ return gitops::CommitStaged(root, msg, opt); }, false, /*treeChange=*/true);
}

// ---------------------------------------------------------------- 窓

void Application::RenderGitUiWindows()
{
    if (!m_editorCtx) return;
    EditorContext& ctx = *m_editorCtx;
    // 閉じている窓も呼ぶ（差分窓は閉じたときに計算結果と画像を手放す）
    gitui::Host host;
    host.root = Sub<ProjectState>().projectInfo.rootDir;
    host.busy = Sub<GitState>().gitOpRunning || GitHubPanel::WriteBusy();   // GitHub への書き込み中も、破棄・退避・取り消しなどのボタンを塞ぐ（RunGitAsync も断る）
    host.currentBranch = Sub<GitState>().gitBranchCache;
    host.webUrl = gitparse::ToWebUrl(Sub<GitState>().gitRemoteCache);
    host.revision = Sub<GitState>().gitUi ? Sub<GitState>().gitUi->revision : 0;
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
    // 窓が閉じていても呼ぶ（捨てたテクスチャの解放待ちを進める）
    gitui::PumpGitDiffImages(m_graphicsDevice.get(), m_srvHeap.get(), static_cast<ID3D12GraphicsCommandList*>(cmdList));
    PumpPlayLogShots(m_graphicsDevice.get(), m_srvHeap.get(), cmdList);   // D3 プレイ記録のサムネイル（同じ経路で上げる）
}

// ---------------------------------------------------------------- 変更ツリー

void Application::RenderGitChangeTree(const std::string& root, bool busy)
{
    if (!Sub<GitState>().gitUi) Sub<GitState>().gitUi = std::make_shared<GitUiState>();
    GitUiState& u = *Sub<GitState>().gitUi;
    EditorContext& ctx = *m_editorCtx;

    if (u.entries.empty()) { ImGui::TextDisabled("変更なし（クリーン）"); return; }

    // pathspec を使った一括: 範囲に競合中のファイルが無いときは、フォルダ（またはプロジェクト全体 "."）をそのまま渡す
    auto stage = [&](const std::vector<const Entry*>& es, bool on, const std::string& pathspec)
    {
        std::vector<std::string> paths;
        bool anyUnmerged = false;
        for (const Entry* e : es) if (e->kind == gitparse::StatusKind::Unmerged) anyUnmerged = true;
        if (!pathspec.empty() && !anyUnmerged && es.size() > 1)
        {
            paths.push_back(pathspec);
            if (!on) for (const Entry* e : es) if (e->staged && !e->origPath.empty()) paths.push_back(e->origPath);
        }
        else
        {
            for (const Entry* e : es)
            {
                if (e->kind == gitparse::StatusKind::Unmerged) continue;
                if (on) { if (!e->staged || e->y != '.') paths.push_back(e->path); }
                else if (e->staged) { paths.push_back(e->path); if (!e->origPath.empty()) paths.push_back(e->origPath); }
            }
        }
        if (paths.empty()) return;
        RunGitAsync(on ? "ステージ" : "ステージ解除", [root, paths, on]
        {
            return on ? gitops::Stage(root, paths) : gitops::Unstage(root, paths);
        });
    };
    auto askDiscard = [&](const std::vector<const Entry*>& es)
    {
        u.discardItems.clear();
        u.discardNames.clear();
        u.discardHasStagedToo = false;
        for (const Entry* e : es)
        {
            if (e->kind == gitparse::StatusKind::Unmerged) continue;
            u.discardItems.push_back(gitops::DiscardItemFromEntry(*e));
            u.discardNames.push_back(e->path);
            if (u.discardItems.back().stagedToo) u.discardHasStagedToo = true;
        }
        u.discardBytes = gitops::EstimateDiscardBytes(root, u.discardItems);
        u.askDiscard = !u.discardItems.empty();
    };
    auto openDiff = [&](const Entry& e)
    {
        gitui::DiffRequest r;
        r.path = e.path;
        r.oldPath = e.origPath;
        r.status = gitops::MarkFor(e);
        r.leftRev = "HEAD";
        const bool untracked = e.kind == gitparse::StatusKind::Untracked;
        const bool stagedOnly = e.staged && e.y == '.';
        r.rightRev = stagedOnly ? ":" : "";
        if (untracked) r.leftRev = "-";
        r.title = untracked ? "未追跡（新しいファイル）" : (stagedOnly ? "ステージ済み と 最後のコミット" : "作業ツリー と 最後のコミット");
        gitui::OpenDiff(ctx, root, r);
        u.selPath = e.path;
    };
    std::vector<const Entry*> allEntries;
    allEntries.reserve(u.entries.size());
    for (const Entry& e : u.entries) allEntries.push_back(&e);

    // 上部の一括操作（すべて = 隠れている分も含めたプロジェクト全体）
    ImGui::BeginDisabled(busy);
    if (ImGui::SmallButton("すべてステージ")) stage(allEntries, true, ".");
    ImGui::SameLine();
    if (ImGui::SmallButton("すべて解除")) stage(allEntries, false, ".");
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("ステージ済み %d / %zu 件", u.stagedCount, u.entries.size());

    // 見える行（閉じたフォルダの中を飛ばす）
    u.visible.clear();
    {
        int skipDepth = -1;
        for (size_t i = 0; i < u.rows.size(); ++i)
        {
            const TRow& r = u.rows[i];
            if (skipDepth >= 0 && r.depth > skipDepth) continue;
            skipDepth = -1;
            u.visible.push_back(static_cast<int>(i));
            if (r.isDir && u.closedDirs.count(r.path)) skipDepth = r.depth;
        }
    }

    // 高さは窓に合わせて伸びる（下の退避・シーンのマージのぶんを残す）
    const float availH = ImGui::GetContentRegionAvail().y;
    const float childH = (std::max)(ui::Px(140.0f), availH - ui::Px(210.0f));
    ImGui::BeginChild("##changes", ImVec2(0, childH), true);
    const float rowH = ImGui::GetFrameHeightWithSpacing();
    ImGuiListClipper clip;
    clip.Begin(static_cast<int>(u.visible.size()), rowH);
    while (clip.Step())
    {
        for (int vi = clip.DisplayStart; vi < clip.DisplayEnd; ++vi)
        {
            const int ri = u.visible[static_cast<size_t>(vi)];
            const TRow& row = u.rows[static_cast<size_t>(ri)];
            ImGui::PushID(ri);
            if (row.depth > 0) ImGui::Indent(ui::Px(14.0f) * static_cast<float>(row.depth));
            const float frameH = ImGui::GetFrameHeight();
            if (row.isDir)
            {
                std::vector<const Entry*> in(u.order.begin() + static_cast<std::ptrdiff_t>(row.begin), u.order.begin() + static_cast<std::ptrdiff_t>(row.end));
                if (StageCheck("##dst", row.state, busy)) stage(in, row.state != 1, row.path);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip(row.state == 1 ? "フォルダ内はすべてステージ済み（クリックで解除）" : row.state == 2 ? "一部だけステージ済み（クリックで残りもステージ）" : "クリックでフォルダ内をステージ");
                ImGui::SameLine(0, ui::Px(4.0f));
                const bool closed = u.closedDirs.count(row.path) != 0;
                ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.0f, 0.5f));
                const std::string label = std::string(closed ? ICON_CHEVRON_RIGHT : ICON_CHEVRON_DOWN) + " " + row.name;
                if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_None, ImVec2(0, frameH)))
                {
                    if (closed) u.closedDirs.erase(row.path); else u.closedDirs.insert(row.path);
                }
                ImGui::PopStyleVar();
                if (ImGui::BeginPopupContextItem("##dctx"))
                {
                    if (ui::MenuItem(ICON_PLUS, "フォルダ内をすべてステージ", nullptr, false, !busy)) stage(in, true, row.path);
                    if (ui::MenuItem(ICON_UNDO, "フォルダ内のステージを解除", nullptr, false, !busy)) stage(in, false, row.path);
                    if (ui::MenuItem(ICON_FOLDER_OPEN, "エクスプローラーで表示")) RevealInExplorerGit(root, row.path, true);
                    ImGui::Separator();
                    if (ui::MenuItem(ICON_TRASH, "フォルダ内の変更を破棄...", nullptr, false, !busy)) askDiscard(in);
                    ImGui::EndPopup();
                }
            }
            else
            {
                const Entry& e = *row.e;
                const bool unmerged = e.kind == gitparse::StatusKind::Unmerged;
                if (StageCheck("##st", row.state, busy || unmerged) && !busy && !unmerged) stage({row.e}, row.state != 1, std::string());
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip(unmerged ? "競合中のファイルです。先に解決してください"
                                      : row.state == 2 ? "ステージ済みの後にさらに変更があります（クリックで最新の内容をステージ）"
                                      : row.state == 1 ? "ステージ済み（クリックで解除）" : "クリックでステージ");
                ImGui::SameLine(0, ui::Px(4.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.0f, 0.5f));
                const bool sel = u.selPath == e.path;
                if (ImGui::Selectable(row.name.c_str(), sel, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(0, frameH)))
                {
                    u.selPath = e.path;
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) openDiff(e);
                }
                ImGui::PopStyleVar();
                if (ImGui::BeginPopupContextItem("##fctx"))
                {
                    if (ui::MenuItem(ICON_FILE, "差分を表示")) openDiff(e);
                    if (ui::MenuItem(ICON_FOLDER_OPEN, "エクスプローラーで表示")) RevealInExplorerGit(root, e.path, false);
                    if (ui::MenuItem(ICON_HISTORY, "このファイルの履歴", nullptr, false, e.kind != gitparse::StatusKind::Untracked)) gitui::OpenHistory(ctx, root, e.path);
                    ImGui::Separator();
                    if (ui::MenuItem(e.staged ? ICON_UNDO : ICON_PLUS, e.staged ? "ステージを解除" : "ステージ", nullptr, false, !busy && !unmerged)) stage({row.e}, !e.staged, std::string());
                    if (ui::MenuItem(ICON_TRASH, "変更を破棄...", nullptr, false, !busy && !unmerged)) askDiscard({row.e});
                    ImGui::EndPopup();
                }
                const char s[2] = {gitops::MarkFor(e), 0};
                ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(s).x - ui::Px(6.0f));
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(MarkCol(gitops::MarkFor(e)), "%s", s);
            }
            if (row.depth > 0) ImGui::Unindent(ui::Px(14.0f) * static_cast<float>(row.depth));
            ImGui::PopID();
        }
    }
    if (u.hiddenEntries > 0)
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("ほか %zu 件（表示は先頭 %zu 件まで。「すべてステージ」などはこれも含みます）", u.hiddenEntries, kMaxTreeEntries);
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();

    // ---- 破棄の確認（判断が要るのでモーダル）----
    if (u.askDiscard) { ImGui::OpenPopup("変更を破棄しますか###gitDiscard"); u.askDiscard = false; }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ui::BeginModal("変更を破棄しますか###gitDiscard",ImGuiWindowFlags_AlwaysAutoResize))
    {
        const bool large = gitops::JudgeDiscardSize(u.discardBytes) == gitops::DiscardSizeVerdict::NeedConfirm;
        ImGui::PushTextWrapPos(ui::Px(480.0f));
        ImGui::Text("%zu 件の変更を破棄して、最後のコミットの状態に戻します。", u.discardItems.size());
        ImGui::TextDisabled("今の内容は .dx12/discarded/日時 に退避してから戻します。新しいファイル（未追跡）は削除されます。");
        if (u.discardHasStagedToo) ImGui::TextDisabled("ステージ済みの版と作業ツリーの版が違うファイルは、両方を退避します。");
        if (large) ImGui::TextColored(th::Warn, "退避が約 %s になります。ディスクの空きに注意してください。", SizeTextGit(u.discardBytes).c_str());
        ImGui::PopTextWrapPos();
        const size_t show = (std::min)(u.discardNames.size(), static_cast<size_t>(10));
        for (size_t i = 0; i < show; ++i) ImGui::BulletText("%s", u.discardNames[i].c_str());
        if (u.discardNames.size() > show) ImGui::TextDisabled("ほか %zu 件", u.discardNames.size() - show);
        ImGui::Spacing();
        ImGui::BeginDisabled(busy);
        if (ImGui::Button(large ? "退避して破棄する" : "破棄する"))
        {
            const std::vector<gitops::DiscardItem> items = u.discardItems;
            const bool allowLarge = large;
            RunGitAsync("変更の破棄", [root, items, allowLarge]
            {
                return gitops::Discard(root, items, nullptr, GitIntegration::TreeChangeOptions(), allowLarge);
            }, false, /*treeChange=*/true);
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
    if (!Sub<GitState>().gitUi) Sub<GitState>().gitUi = std::make_shared<GitUiState>();
    GitUiState& u = *Sub<GitState>().gitUi;

    size_t unoCount = 0;
    for (const auto& s : u.stashes) if (s.uno) ++unoCount;
    const std::string hdr = "退避（" + std::to_string(unoCount) + "）###gitstash";
    if (!ui::CollapsingHeader(hdr.c_str(), 0)) return;

    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("コミットしていない変更を一時的にしまいます。しまうと作業ツリーが元の状態になります。");
    ImGui::PopTextWrapPos();
    const bool canPush = !Sub<GitState>().gitChanges.empty() && !Sub<GitState>().gitMergeInProgress;
    ImGui::BeginDisabled(busy || !canPush);
    if (ImGui::Button("今の変更を退避"))
    {
        const std::string branch = Sub<GitState>().gitBranchCache;
        RunGitAsync("退避", [root, branch]{ return gitops::StashPush(root, branch); }, false, /*treeChange=*/true);
    }
    ImGui::EndDisabled();

    if (unoCount == 0) ImGui::TextDisabled("退避したものはありません");
    int i = 0;
    for (const auto& s : u.stashes)
    {
        if (!s.uno) continue;
        ImGui::PushID(i++);
        const std::string br = gitops::StashBranchOf(s.userMessage);
        const std::string wt = gitops::StashWorktreeOf(s.userMessage);
        std::string label = br.empty() ? std::string("(ブランチなし)") : br;
        if (!wt.empty()) label += "  [" + wt + "]";
        ImGui::TextUnformatted(label.c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", s.userMessage.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s", TimeText(s.time).c_str());
        ImGui::BeginDisabled(busy);
        if (ImGui::SmallButton("戻す"))
        {
            if (!br.empty() && br != Sub<GitState>().gitBranchCache)
            {
                // 別のブランチで作った退避: 確認してから戻す
                u.applySha = s.sha; u.applyLabel = label; u.applyBranch = br; u.askApply = true;
            }
            else
            {
                const std::string sha = s.sha;
                RunGitAsync("退避を戻す", [root, sha]{ return gitops::StashApply(root, sha, true); }, false, /*treeChange=*/true);
            }
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("削除")) { u.dropSha = s.sha; u.dropLabel = label + "  " + TimeText(s.time); u.askDrop = true; }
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
    if (ui::BeginModal("退避を削除しますか###gitDropStash",ImGuiWindowFlags_AlwaysAutoResize))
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

    if (u.askApply) { ImGui::OpenPopup("別のブランチの退避を戻しますか###gitApplyStash"); u.askApply = false; }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ui::BeginModal("別のブランチの退避を戻しますか###gitApplyStash",ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::PushTextWrapPos(ui::Px(460.0f));
        ImGui::Text("この退避は、ブランチ「%s」で作りました。今のブランチは「%s」です。", u.applyBranch.c_str(), Sub<GitState>().gitBranchCache.c_str());
        ImGui::TextDisabled("変更が合わないと、競合することがあります。競合したときは退避は消さずに残ります。");
        ImGui::PopTextWrapPos();
        ImGui::BeginDisabled(busy);
        if (ImGui::Button("このまま戻す"))
        {
            const std::string sha = u.applySha;
            RunGitAsync("退避を戻す", [root, sha]{ return gitops::StashApply(root, sha, true); }, false, /*treeChange=*/true);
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
    if (!Sub<GitState>().gitUi) Sub<GitState>().gitUi = std::make_shared<GitUiState>();
    GitUiState& u = *Sub<GitState>().gitUi;
    EditorContext& ctx = *m_editorCtx;

    if (!ui::CollapsingHeader("シーンのマージ###gitscenemerge", 0)) return;
    if (!u.mergeKnown) { ImGui::TextDisabled("確認中..."); return; }

    const std::string exe = ExePathUtf8();
    if (u.merge.enabled())
    {
        ImGui::TextColored(th::Good, "シーンのマージ: 有効");
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("別のブランチのシーンを取り込むとき、エンティティと項目ごとに自動で合成します。この設定はこの PC だけに効きます。");
        ImGui::PopTextWrapPos();
        ImGui::BeginDisabled(busy);
        if (ImGui::SmallButton("無効にする"))
        {
            RunGitAsync("シーンのマージを無効化", [root]{ return gitops::DisableSceneMerge(root); });
            u.auxDirty = true;
        }
        if (!u.merge.sharedOk)
        {
            ImGui::SameLine();
            if (ImGui::SmallButton("チームで共有する（.gitattributes に書く）"))
            {
                RunGitAsync("シーンのマージの共有", [root]{ return gitops::ShareSceneMergeAttributes(root); });
                u.auxDirty = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("プロジェクトの .gitattributes に設定を書きます。コミットすると、ほかの人の PC でも同じ設定が効きます。");
        }
        ImGui::EndDisabled();
    }
    else
    {
        ImGui::TextColored(th::Warn, u.merge.userDisabled ? "シーンのマージ: 無効（手動で無効にしています）" : "シーンのマージ: 未設定");
        if (!u.merge.foreign.empty())
        {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("別の設定（merge=%s）が効いているパターンがあるため、自動では変えません。", u.merge.foreign.c_str());
            ImGui::PopTextWrapPos();
        }
        if (u.merge.subfolder)
        {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("このプロジェクトはリポジトリのサブフォルダにあります。有効にすると、リポジトリ全体のシーン・プレハブのマージに影響します。");
            ImGui::PopTextWrapPos();
        }
        ImGui::BeginDisabled(busy || exe.empty());
        if (ImGui::SmallButton(u.merge.subfolder ? "確認して有効にする..." : "有効にする"))
        {
            if (u.merge.subfolder) u.askMergeSub = true;
            else
            {
                RunGitAsync("シーンのマージを有効化", [root, exe]{ return gitops::EnsureSceneMerge(root, exe, true); });
                u.auxDirty = true;
            }
        }
        ImGui::EndDisabled();
    }

    if (u.askMergeSub) { ImGui::OpenPopup("シーンのマージを有効にしますか###gitMergeSub"); u.askMergeSub = false; }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ui::BeginModal("シーンのマージを有効にしますか###gitMergeSub",ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::PushTextWrapPos(ui::Px(480.0f));
        ImGui::Text("このプロジェクトは、リポジトリのサブフォルダ（%s）にあります。", u.prefix.c_str());
        ImGui::TextDisabled("このリポジトリの中の assets/scenes と .prefab のマージに、エンジンのマージドライバを使います。設定はこの PC だけに保存され、ファイルは書き換えません。");
        ImGui::PopTextWrapPos();
        ImGui::BeginDisabled(busy);
        if (ImGui::Button("有効にする"))
        {
            RunGitAsync("シーンのマージを有効化", [root, exe]{ return gitops::EnsureSceneMerge(root, exe, true); });
            u.auxDirty = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("やめる")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (u.conflictFiles > 0)
    {
        ImGui::Spacing();
        ImGui::TextColored(th::Bad, "解決が必要なシーンの競合があります（%d 件のシーン）", u.conflictFiles);
        if (ImGui::Button("シーンの競合を解決")) ctx.showGitConflicts = true;
    }
}

} // namespace dx12e
