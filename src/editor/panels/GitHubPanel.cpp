#include "editor/panels/GitHubPanel.h"

#include "editor/EditorContext.h"
#include "editor/EditorTheme.h"
#include "editor/Toast.h"
#include "editor/UiWidgets.h"

#include "core/CrashHandler.h"
#include "project/GhClient.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>
#pragma warning(pop)

#include <windows.h>

#include <atomic>
#include <cfloat>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>

namespace dx12e
{
namespace GitHubPanel
{
namespace
{
using namespace ghclient;
using Clock = std::chrono::steady_clock;

constexpr double kRefreshSec = 120.0;   // 窓が見えている間だけ、この間隔で取り直す

// ---------------------------------------------------------------- 裏スレッドの 1 本の仕事
template <class R>
class Task
{
public:
    Task() = default;
    Task(const Task&) = delete;
    Task& operator=(const Task&) = delete;
    ~Task() { Cancel(); Join(); }

    bool Busy() const { return m_running; }
    // 実行中なら false。f は (const std::atomic<bool>& cancel) -> R。ワーカーでは ImGui / シーンに触れない。
    template <class F>
    bool Start(F f)
    {
        if (m_running) return false;
        Join();
        m_cancel.store(false);
        m_done.store(false);
        m_running = true;
        m_thread = std::thread([this, f = std::move(f)]() mutable {
            CrashHandler::PrepareThread();
            R r = f(m_cancel);
            m_value = std::move(r);
            m_done.store(true);
        });
        return true;
    }
    // 終わっていれば結果を取り出す（1 回だけ true）
    bool Poll(R& out)
    {
        if (!m_running || !m_done.load()) return false;
        Join();
        out = std::move(m_value);
        m_running = false;
        return true;
    }
    void Cancel() { m_cancel.store(true); }

private:
    void Join() { if (m_thread.joinable()) m_thread.join(); }
    std::thread       m_thread;
    std::atomic<bool> m_cancel{false};
    std::atomic<bool> m_done{false};
    bool              m_running = false;     // メインスレッドだけが触る
    R                 m_value{};
};

// 一覧・詳細のような「取ってきて持っておく」もの
template <class T>
struct Feed
{
    Task<Result<T>> task;
    Result<T>       res;
    bool            loaded = false;
    bool            dirty  = true;           // 取り直したい
    Clock::time_point at{};

    void Poll()
    {
        Result<T> r;
        if (task.Poll(r)) { res = std::move(r); loaded = true; at = Clock::now(); }
    }
    bool Busy() const { return task.Busy(); }
    bool Due() const
    {
        if (task.Busy()) return false;
        if (dirty || !loaded) return true;
        return std::chrono::duration<double>(Clock::now() - at).count() > kRefreshSec;
    }
    template <class F> void Start(F f) { if (task.Start(std::move(f))) dirty = false; }
};

// ---------------------------------------------------------------- 状態
struct Env
{
    bool                  authOk = false;
    GhErrorKind           authKind = GhErrorKind::None;
    std::string           authErr;
    std::vector<GhAccount> accounts;
    bool                  repoOk = false;
    GhErrorKind           repoKind = GhErrorKind::None;
    std::string           repoErr;
    GhRepo                repo;
    std::string           webUrl;            // リポジトリの URL（gh が取れなければ origin から）
    std::string           branch;            // 今のブランチ
};

enum class OpTag { None, PrCreate, PrMerge, PrComment, IssueCreate, IssueComment, IssueClose, RunRerun, Switch, Login, Publish };

struct OpResult
{
    OpTag       tag = OpTag::None;
    bool        ok = false;
    bool        cancelled = false;
    std::string message;                     // 成功: 完了の文言 / 失敗: 理由
    std::string url;
};

struct CheckResult
{
    bool        ok = false;
    std::string error;
    std::string folder, tag;                 // この確認の対象
    ReleasePlan plan;
    std::string conflict;                    // 空 = タグの重複なし
};

struct State
{
    std::string root;

    // ---- 共通 ----
    Feed<Env> envFeed;                       // Env は Result<Env> に包まず独自に（下の EnvFeed で包む）
    Task<OpResult> op;
    std::string    opLabel;
    Clock::time_point opStart{};
    std::mutex     progMx;
    std::string    prog;
    int            tab = 0;
    bool           tabsInit = false;

    // ---- PR ----
    int  prFilter = 0, prState = 0;          // 0 自分 / 1 レビュー待ち / 2 すべて ; 0 オープン / 1 マージ済み / 2 クローズ / 3 すべて
    Feed<std::vector<GhPr>> prList;
    int  prSel = 0;
    int  prSelLoaded = 0;
    Feed<GhPr> prDetail;
    bool prCreateOpen = false;
    Task<Result<PrDraft>> prDraftTask;
    std::string prTitle, prBody, prBase, prReviewers;
    bool prDraftFlag = false;
    std::string prComment;
    bool openMerge = false;
    int  mergeMethod = 1;                    // 0 マージ / 1 スカッシュ / 2 リベース
    bool mergeDelete = true;
    int  mergeNumber = 0;
    std::string mergeTitle;

    // ---- Issue ----
    int  isFilter = 0;                       // 0 開いている / 1 自分の担当 / 2 閉じた / 3 すべて
    std::string isLabel;
    Feed<std::vector<GhIssue>> isList;
    int  isSel = 0, isSelLoaded = 0;
    Feed<GhIssue> isDetail;
    bool isCreateOpen = false;
    std::string isTitle, isBody, isLabels;
    std::string isComment;

    // ---- Actions ----
    bool runThisBranch = false;
    Feed<std::vector<GhRun>> runList;
    std::int64_t runSel = 0, runSelLoaded = 0;
    Feed<std::vector<GhJob>> runJobs;
    Task<Result<std::string>> logTask;
    std::string runLog;
    std::int64_t runLogFor = 0;
    std::string runLogErr;

    // ---- リリース ----
    Feed<std::vector<GhRelease>> relList;
    std::string relFolder, relTag, relTitle, relNotes, relTarget;
    bool relDraft = false, relPre = false;
    bool relFolderInit = false;
    Task<CheckResult> relCheck;
    CheckResult relChecked;
    bool relHasChecked = false;
    bool openPublish = false;
    std::string publishTmpDir;

    ~State() { op.Cancel(); }
};

std::unique_ptr<State> g;

// Result<Env> を作るための薄い変換（Feed<T> は Result<T> を持つ）
Result<Env> EnvResult(Env e)
{
    Result<Env> r;
    r.ok = true;
    r.value = std::move(e);
    return r;
}

// ---------------------------------------------------------------- 描画の補助
ImVec4 StateColor(CheckState s)
{
    switch (s)
    {
    case CheckState::Success: return ImVec4(0.36f, 0.80f, 0.48f, 1.0f);
    case CheckState::Failure: return ImVec4(0.93f, 0.40f, 0.40f, 1.0f);
    case CheckState::Pending: return ImVec4(0.95f, 0.78f, 0.30f, 1.0f);
    case CheckState::Neutral: return ImVec4(0.62f, 0.64f, 0.68f, 1.0f);
    case CheckState::None:    break;
    }
    return ImVec4(0.50f, 0.52f, 0.56f, 1.0f);
}
const char* StateWord(CheckState s)
{
    switch (s)
    {
    case CheckState::Success: return "成功";
    case CheckState::Failure: return "失敗";
    case CheckState::Pending: return "実行中";
    case CheckState::Neutral: return "スキップ";
    case CheckState::None:    break;
    }
    return "-";
}
const ImVec4 kDim(0.62f, 0.64f, 0.68f, 1.0f);
const ImVec4 kWarnCol(0.95f, 0.78f, 0.30f, 1.0f);
const ImVec4 kErrCol(0.93f, 0.40f, 0.40f, 1.0f);

std::int64_t NowSec() { return static_cast<std::int64_t>(std::time(nullptr)); }

int ResizeCb(ImGuiInputTextCallbackData* d)
{
    if (d->EventFlag == ImGuiInputTextFlags_CallbackResize)
    {
        auto* s = static_cast<std::string*>(d->UserData);
        s->resize(static_cast<size_t>(d->BufTextLen));
        d->Buf = s->data();
    }
    return 0;
}
bool InputStr(const char* id, std::string& s, ImGuiInputTextFlags flags = 0)
{
    flags |= ImGuiInputTextFlags_CallbackResize;
    return ImGui::InputText(id, s.data(), s.capacity() + 1, flags, ResizeCb, &s);
}
bool InputStrMulti(const char* id, std::string& s, const ImVec2& size, ImGuiInputTextFlags flags = 0)
{
    flags |= ImGuiInputTextFlags_CallbackResize;
    return ImGui::InputTextMultiline(id, s.data(), s.capacity() + 1, size, flags, ResizeCb, &s);
}

void Notify(EditorContext& ctx, ui::ToastKind k, const std::string& m) { ctx.Notify(k, m); }

// 理由と導線（インストール / ログイン）の帯。表示したら true（以降の中身は出さない）。
bool EnvBanner(const GitHubHost& host)
{
    State& s = *g;
    if (!s.envFeed.loaded)
    {
        ImGui::TextDisabled("GitHub の状態を確認しています...");
        return true;
    }
    const Env& e = s.envFeed.res.value;
    if (e.authKind == GhErrorKind::NotInstalled)
    {
        ImGui::TextColored(kWarnCol, "%s", GhErrorHint(GhErrorKind::NotInstalled));
        ImGui::TextDisabled("GitHub CLI をインストールしてください（winget install GitHub.cli）。");
        if (ImGui::Button("ダウンロードページを開く")) OpenUrl("https://cli.github.com/");
        return true;
    }
    if (!e.authOk)
    {
        ImGui::TextColored(kWarnCol, "%s", GhErrorHint(GhErrorKind::NotLoggedIn));
        const bool busy = s.op.Busy();
        ImGui::BeginDisabled(busy);
        if (ui::PrimaryButton("ログイン"))
        {
            s.opLabel = "GitHub にログイン";
            s.opStart = Clock::now();
            s.op.Start([](const std::atomic<bool>& cancel) {
                OpResult r; r.tag = OpTag::Login;
                const GitResult gr = LoginInConsole(cancel);
                r.ok = gr.ok(); r.cancelled = gr.exitCode == kGitExitCancelled;
                r.message = gr.ok() ? "ログインしました" : "ログインできませんでした";
                return r;
            });
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("別のコンソール窓が開きます。ブラウザの案内に従ってください。");
        return true;
    }
    if (!e.repoOk)
    {
        ImGui::TextColored(kWarnCol, "%s", GhErrorHint(e.repoKind == GhErrorKind::None ? GhErrorKind::Other : e.repoKind));
        if (!e.repoErr.empty()) ImGui::TextDisabled("%s", e.repoErr.c_str());
        if (e.repoKind == GhErrorKind::NotGitHubRepo)
            ImGui::TextDisabled("Git 窓の「リポジトリを作成」で GitHub に作ると使えます。");
        return true;
    }
    (void)host;
    return false;
}

void StartOpLabel(const std::string& label) { g->opLabel = label; g->opStart = Clock::now(); }

// ---------------------------------------------------------------- 取得
void StartEnv(const std::string& root)
{
    g->envFeed.Start([root](const std::atomic<bool>& cancel) {
        Env e;
        CallOptions o; o.cancel = &cancel;
        if (!IsGhAvailable()) { e.authKind = GhErrorKind::NotInstalled; e.authErr = GhErrorHint(e.authKind); return EnvResult(std::move(e)); }
        Result<std::vector<GhAccount>> a = AuthStatus(root);
        e.authOk = a.ok && !a.value.empty();
        e.authKind = a.ok ? (a.value.empty() ? GhErrorKind::NotLoggedIn : GhErrorKind::None) : a.kind;
        e.authErr = a.error;
        if (a.ok) e.accounts = std::move(a.value);
        e.branch = GitIntegration::CurrentBranch(root);
        const std::string remote = GitIntegration::RemoteUrl(root);
        if (!remote.empty()) e.webUrl = gitparse::ToWebUrl(remote);
        if (e.authOk)
        {
            Result<GhRepo> r = RepoView(root, o);
            e.repoOk = r.ok; e.repoKind = r.kind; e.repoErr = r.error;
            if (r.ok) { e.repo = r.value; if (!r.value.url.empty()) e.webUrl = r.value.url; }
        }
        return EnvResult(std::move(e));
    });
}

void MarkAllDirty()
{
    State& s = *g;
    s.envFeed.dirty = true; s.prList.dirty = true; s.prDetail.dirty = true; s.isList.dirty = true; s.isDetail.dirty = true;
    s.runList.dirty = true; s.runJobs.dirty = true; s.relList.dirty = true;
}

void PollAll(EditorContext& ctx)
{
    State& s = *g;
    s.envFeed.Poll(); s.prList.Poll(); s.prDetail.Poll(); s.isList.Poll(); s.isDetail.Poll();
    s.runList.Poll(); s.runJobs.Poll(); s.relList.Poll();

    Result<PrDraft> d;
    if (s.prDraftTask.Poll(d))
    {
        if (d.ok) { if (s.prTitle.empty()) s.prTitle = d.value.title; if (s.prBody.empty()) s.prBody = d.value.body; }
        else Notify(ctx, ui::ToastKind::Warn, "下書きを作れませんでした: " + d.error);
    }
    Result<std::string> lg;
    if (s.logTask.Poll(lg))
    {
        if (lg.ok) { s.runLog = lg.value; s.runLogErr.clear(); }
        else { s.runLog.clear(); s.runLogErr = lg.error; }
    }
    CheckResult cr;
    if (s.relCheck.Poll(cr)) { s.relChecked = std::move(cr); s.relHasChecked = true; }

    OpResult r;
    if (s.op.Poll(r))
    {
        if (r.cancelled)
        {
            Notify(ctx, ui::ToastKind::Warn, r.tag == OpTag::Publish ? "公開を中止しました。GitHub にリリースが途中まで作られていないか確認してください" : "中止しました");
        }
        else if (r.ok)
        {
            Notify(ctx, ui::ToastKind::Success, r.message);
            switch (r.tag)
            {
            case OpTag::PrCreate:     s.prCreateOpen = false; s.prTitle.clear(); s.prBody.clear(); s.prReviewers.clear(); s.prList.dirty = true; break;
            case OpTag::PrMerge:      s.prList.dirty = true; s.prDetail.dirty = true; break;
            case OpTag::PrComment:    s.prComment.clear(); s.prDetail.dirty = true; break;
            case OpTag::IssueCreate:  s.isCreateOpen = false; s.isTitle.clear(); s.isBody.clear(); s.isLabels.clear(); s.isList.dirty = true; break;
            case OpTag::IssueComment: s.isComment.clear(); s.isDetail.dirty = true; break;
            case OpTag::IssueClose:   s.isList.dirty = true; s.isDetail.dirty = true; break;
            case OpTag::RunRerun:     s.runList.dirty = true; break;
            case OpTag::Switch: case OpTag::Login: MarkAllDirty(); break;
            case OpTag::Publish:      s.relList.dirty = true; s.relHasChecked = false; s.relNotes.clear(); break;
            case OpTag::None: break;
            }
        }
        else Notify(ctx, ui::ToastKind::Error, r.message);
    }
}

// 書き込み系の共通起動（1 本だけ）
template <class F>
void StartOp(const std::string& label, F f)
{
    if (g->op.Busy()) return;
    StartOpLabel(label);
    g->op.Start(std::move(f));
}

// Result<std::string> → OpResult
OpResult ToOp(OpTag tag, const Result<std::string>& r, const std::string& okMsg, const std::atomic<bool>& cancel)
{
    OpResult o; o.tag = tag; o.ok = r.ok;
    o.cancelled = !r.ok && cancel.load();
    o.url = r.ok ? r.value : std::string();
    o.message = r.ok ? okMsg + (r.value.compare(0, 8, "https://") == 0 ? "（" + r.value + "）" : std::string()) : (r.error.empty() ? "失敗しました" : r.error);
    return o;
}

void OpBanner()
{
    State& s = *g;
    if (!s.op.Busy()) return;
    const double sec = std::chrono::duration<double>(Clock::now() - s.opStart).count();
    std::string p;
    { std::lock_guard<std::mutex> lk(s.progMx); p = s.prog; }
    ImGui::TextColored(kWarnCol, "%s 実行中... %d 秒", s.opLabel.c_str(), static_cast<int>(sec));
    if (!p.empty()) { ImGui::SameLine(); ImGui::TextDisabled("%s", p.c_str()); }
    ImGui::SameLine();
    if (ImGui::SmallButton("キャンセル")) s.op.Cancel();
}

void FeedStatus(const char* what, bool loaded, bool busy, bool ok, const std::string& err, GhErrorKind kind)
{
    if (busy && !loaded) ImGui::TextDisabled("%s を取得しています...", what);
    else if (loaded && !ok)
    {
        ImGui::TextColored(kErrCol, "%s", GhErrorHint(kind == GhErrorKind::None ? GhErrorKind::Other : kind));
        if (!err.empty()) ImGui::TextDisabled("%s", err.c_str());
    }
}

void OpenBrowser(EditorContext& ctx, const std::string& url)
{
    if (!OpenUrl(url)) Notify(ctx, ui::ToastKind::Warn, "ブラウザで開けませんでした");
}

// ---------------------------------------------------------------- プルリクエスト
void DrawPrTab(EditorContext& ctx, const GitHubHost& host)
{
    State& s = *g;
    const std::string root = host.root;
    const Env& env = s.envFeed.res.value;

    // 取得
    if (s.prList.Due())
    {
        const PrFilter f = s.prFilter == 0 ? PrFilter::Mine : s.prFilter == 1 ? PrFilter::ReviewRequested : PrFilter::All;
        static const char* kStates[] = { "open", "merged", "closed", "all" };
        const std::string st = kStates[s.prState];
        s.prList.Start([root, f, st](const std::atomic<bool>& c) { CallOptions o; o.cancel = &c; return PrList(root, f, st, 50, o); });
    }
    if (s.prSel != 0 && (s.prSel != s.prSelLoaded || s.prDetail.Due()) && !s.prDetail.Busy())
    {
        const int n = s.prSel;
        s.prSelLoaded = n;
        s.prDetail.Start([root, n](const std::atomic<bool>& c) { CallOptions o; o.cancel = &c; return PrView(root, n, o); });
    }

    // ツールバー
    static const char* kF[] = { "自分のもの", "レビュー待ち", "すべて" };
    static const char* kS[] = { "オープン", "マージ済み", "クローズ", "すべて" };
    ImGui::SetNextItemWidth(ui::Px(120));
    if (ImGui::Combo("##prf", &s.prFilter, kF, 3)) { s.prList.dirty = true; s.prSel = 0; }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui::Px(110));
    if (ImGui::Combo("##prs", &s.prState, kS, 4)) { s.prList.dirty = true; s.prSel = 0; }
    ImGui::SameLine();
    if (ImGui::Button("更新")) { s.prList.dirty = true; s.prDetail.dirty = true; }
    ImGui::SameLine();
    if (ui::PrimaryButton("プルリクエストを作成"))
    {
        s.prCreateOpen = !s.prCreateOpen;
        if (s.prCreateOpen)
        {
            if (s.prBase.empty()) s.prBase = env.repo.defaultBranch;
            if (s.prTitle.empty() && s.prBody.empty())
            {
                const std::string base = s.prBase;
                s.prDraftTask.Start([root, base](const std::atomic<bool>& c) { CallOptions o; o.cancel = &c; return PrDraftForCurrentBranch(root, base, o); });
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("ブラウザで開く##prweb") && !env.webUrl.empty()) OpenBrowser(ctx, env.webUrl + "/pulls");
    if (s.prList.loaded && s.prList.res.ok && s.prList.Busy()) { ImGui::SameLine(); ImGui::TextDisabled("更新中..."); }

    // 作成フォーム
    if (s.prCreateOpen)
    {
        ImGui::Separator();
        ImGui::TextDisabled("%s → ", env.branch.empty() ? "(ブランチなし)" : env.branch.c_str());
        ImGui::SameLine(0, 0);
        ImGui::SetNextItemWidth(ui::Px(160));
        InputStr("##prbase", s.prBase);
        ImGui::SameLine();
        ui::Checkbox("下書き", &s.prDraftFlag);
        ImGui::SetNextItemWidth(-FLT_MIN);
        InputStr("##prtitle", s.prTitle);
        InputStrMulti("##prbody", s.prBody, ImVec2(-FLT_MIN, ui::Px(110)));
        ImGui::SetNextItemWidth(ui::Px(260));
        InputStr("##prrev", s.prReviewers);
        ImGui::SameLine(); ImGui::TextDisabled("レビュアー（カンマ区切り・省略可）");
        const bool canCreate = !s.prTitle.empty() && !s.op.Busy() && !env.branch.empty();
        ImGui::BeginDisabled(!canCreate);
        if (ui::PrimaryButton("作成（未プッシュなら先にプッシュ）"))
        {
            PrCreateArgs a; a.title = s.prTitle; a.body = s.prBody; a.base = s.prBase; a.draft = s.prDraftFlag; a.reviewers = s.prReviewers;
            StartOp("プルリクエストを作成", [root, a](const std::atomic<bool>& c) {
                CallOptions o; o.cancel = &c;
                return ToOp(OpTag::PrCreate, PrCreate(root, a, o), "プルリクエストを作成しました", c);
            });
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("閉じる##prc")) s.prCreateOpen = false;
        ImGui::Separator();
    }

    // 一覧
    FeedStatus("プルリクエスト", s.prList.loaded, s.prList.Busy(), s.prList.res.ok, s.prList.res.error, s.prList.res.kind);
    const float listH = (std::max)(ui::Px(120), ImGui::GetContentRegionAvail().y * 0.42f);
    if (s.prList.loaded && s.prList.res.ok)
    {
        if (ImGui::BeginTable("##prtbl", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV, ImVec2(0, listH)))
        {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, ui::Px(46));
            ImGui::TableSetupColumn("題", ImGuiTableColumnFlags_WidthStretch, 3.0f);
            ImGui::TableSetupColumn("作者", ImGuiTableColumnFlags_WidthFixed, ui::Px(90));
            ImGui::TableSetupColumn("ブランチ", ImGuiTableColumnFlags_WidthStretch, 1.5f);
            ImGui::TableSetupColumn("状態", ImGuiTableColumnFlags_WidthFixed, ui::Px(80));
            ImGui::TableSetupColumn("CI", ImGuiTableColumnFlags_WidthFixed, ui::Px(60));
            ImGui::TableSetupColumn("レビュー", ImGuiTableColumnFlags_WidthFixed, ui::Px(90));
            ImGui::TableHeadersRow();
            const std::vector<GhPr>& v = s.prList.res.value;
            for (const GhPr& p : v)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::PushID(p.number);
                char num[16]; std::snprintf(num, sizeof(num), "%d", p.number);
                if (ImGui::Selectable(num, s.prSel == p.number, ImGuiSelectableFlags_SpanAllColumns))
                { s.prSel = p.number; s.prDetail.dirty = true; s.prDetail.loaded = false; }
                ImGui::PopID();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(p.title.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(p.author.c_str());
                ImGui::TableNextColumn(); ImGui::TextDisabled("%s", p.headRef.c_str());
                ImGui::TableNextColumn();
                const bool open = p.state == "OPEN";
                ImGui::TextColored(p.state == "MERGED" ? ImVec4(0.65f, 0.55f, 0.95f, 1) : p.state == "CLOSED" ? kErrCol : p.isDraft ? kDim : StateColor(CheckState::Success),
                                   "%s", PrStateLabel(p));
                ImGui::TableNextColumn();
                if (open && p.ci.overall != CheckState::None) ImGui::TextColored(StateColor(p.ci.overall), "%s", StateWord(p.ci.overall));
                else ImGui::TextDisabled("-");
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(ReviewDecisionLabel(p.reviewDecision));
            }
            ImGui::EndTable();
        }
        if (s.prList.res.value.empty()) ImGui::TextDisabled("該当するプルリクエストはありません");
    }

    // 詳細
    ImGui::Separator();
    if (s.prSel == 0) { ImGui::TextDisabled("プルリクエストを選ぶと詳細を表示します"); return; }
    FeedStatus("詳細", s.prDetail.loaded, s.prDetail.Busy(), s.prDetail.res.ok, s.prDetail.res.error, s.prDetail.res.kind);
    if (!s.prDetail.loaded || !s.prDetail.res.ok || s.prDetail.res.value.number != s.prSel) return;
    const GhPr& p = s.prDetail.res.value;
    ImGui::BeginChild("##prdetail", ImVec2(0, 0), false);
    ImGui::Text("#%d  %s", p.number, p.title.c_str());
    ImGui::TextDisabled("%s  %s → %s  +%d -%d  %s", PrStateLabel(p), p.headRef.c_str(), p.baseRef.c_str(), p.additions, p.deletions, p.author.c_str());
    const bool open = p.state == "OPEN";
    const bool canTree = open && !host.gitBusy && !s.op.Busy() && static_cast<bool>(host.runTreeChange);
    ImGui::BeginDisabled(!canTree);
    if (ImGui::Button("チェックアウト"))
    {
        const int n = p.number;
        host.runTreeChange("PR #" + std::to_string(n) + " をチェックアウト",
            [root, n](const GitRunOptions& opt) { return PrCheckout(root, n, opt); });
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("手元に取り込みます（シーンは保存・読み直しされます）");
    ImGui::SameLine();
    ImGui::BeginDisabled(!open || s.op.Busy());
    if (ImGui::Button("マージ...")) { s.openMerge = true; s.mergeNumber = p.number; s.mergeTitle = p.title; }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("ブラウザで開く##prd")) OpenBrowser(ctx, p.url);
    if (open && p.isDraft) ImGui::TextDisabled("下書きです（マージ前にブラウザで「レビュー可能」にしてください）");
    if (open && p.mergeable == "CONFLICTING") ImGui::TextColored(kWarnCol, "競合があります");

    if (!p.body.empty())
    {
        ImGui::Separator();
        ImGui::TextWrapped("%s", p.body.c_str());
    }
    ImGui::Separator();
    ImGui::Text("チェック");
    ImGui::SameLine(); ImGui::TextDisabled("成功 %d / 失敗 %d / 実行中 %d", p.ci.success, p.ci.failure, p.ci.pending);
    if (p.checks.empty()) ImGui::TextDisabled("チェックはありません");
    for (size_t i = 0; i < p.checks.size(); ++i)
    {
        const GhCheck& c = p.checks[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::TextColored(StateColor(c.state), "%s", StateWord(c.state));
        ImGui::SameLine(ui::Px(80));
        if (ImGui::Selectable((c.workflow.empty() ? c.name : c.workflow + " / " + c.name).c_str()) && !c.url.empty()) OpenBrowser(ctx, c.url);
        ImGui::PopID();
    }
    if (!p.reviews.empty())
    {
        ImGui::Separator();
        ImGui::Text("レビュー");
        for (const GhReview& r : p.reviews)
        {
            ImGui::TextDisabled("%s", r.author.c_str());
            ImGui::SameLine();
            ImGui::TextColored(r.state == "APPROVED" ? StateColor(CheckState::Success) : r.state == "CHANGES_REQUESTED" ? kErrCol : kDim, "%s",
                               r.state == "APPROVED" ? "承認" : r.state == "CHANGES_REQUESTED" ? "変更を依頼" : r.state == "COMMENTED" ? "コメント" : r.state.c_str());
            if (!r.body.empty()) ImGui::TextWrapped("%s", r.body.c_str());
        }
    }
    if (!p.comments.empty())
    {
        ImGui::Separator();
        ImGui::Text("コメント");
        for (const GhComment& c : p.comments) { ImGui::TextDisabled("%s", c.author.c_str()); ImGui::TextWrapped("%s", c.body.c_str()); }
    }
    if (!p.files.empty())
    {
        ImGui::Separator();
        if (ImGui::TreeNode("##prfiles", "変更ファイル（%d）", static_cast<int>(p.files.size())))
        {
            for (const GhPrFile& f : p.files) ImGui::Text("%s  +%d -%d", f.path.c_str(), f.additions, f.deletions);
            ImGui::TreePop();
        }
    }
    ImGui::Separator();
    InputStrMulti("##prcomment", s.prComment, ImVec2(-FLT_MIN, ui::Px(60)));
    ImGui::BeginDisabled(s.prComment.empty() || s.op.Busy());
    if (ImGui::Button("コメントする"))
    {
        const int n = p.number; const std::string body = s.prComment;
        StartOp("コメントを投稿", [root, n, body](const std::atomic<bool>& c) {
            CallOptions o; o.cancel = &c;
            return ToOp(OpTag::PrComment, PrComment(root, n, body, o), "コメントしました", c);
        });
    }
    ImGui::EndDisabled();
    ImGui::EndChild();
}

// ---------------------------------------------------------------- Issue
void DrawIssueTab(EditorContext& ctx, const GitHubHost& host)
{
    State& s = *g;
    const std::string root = host.root;
    const Env& env = s.envFeed.res.value;

    if (s.isList.Due())
    {
        const IssueFilter f = s.isFilter == 0 ? IssueFilter::Open : s.isFilter == 1 ? IssueFilter::Mine : s.isFilter == 2 ? IssueFilter::Closed : IssueFilter::All;
        const std::string label = s.isLabel;
        s.isList.Start([root, f, label](const std::atomic<bool>& c) { CallOptions o; o.cancel = &c; return IssueList(root, f, label, 50, o); });
    }
    if (s.isSel != 0 && (s.isSel != s.isSelLoaded || s.isDetail.Due()) && !s.isDetail.Busy())
    {
        const int n = s.isSel;
        s.isSelLoaded = n;
        s.isDetail.Start([root, n](const std::atomic<bool>& c) { CallOptions o; o.cancel = &c; return IssueView(root, n, o); });
    }

    static const char* kF[] = { "開いている", "自分の担当", "閉じた", "すべて" };
    ImGui::SetNextItemWidth(ui::Px(120));
    if (ImGui::Combo("##isf", &s.isFilter, kF, 4)) { s.isList.dirty = true; s.isSel = 0; }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui::Px(110));
    if (InputStr("##islabel", s.isLabel, ImGuiInputTextFlags_EnterReturnsTrue)) { s.isList.dirty = true; }
    ImGui::SameLine(); ImGui::TextDisabled("ラベル");
    ImGui::SameLine();
    if (ImGui::Button("更新##is")) { s.isList.dirty = true; s.isDetail.dirty = true; }
    ImGui::SameLine();
    if (ui::PrimaryButton("Issue を作成")) s.isCreateOpen = !s.isCreateOpen;
    ImGui::SameLine();
    if (ImGui::Button("不具合を報告"))
    {
        // スクリーンショットをクリップボードへ → 環境情報入りの新規 Issue 画面をブラウザで開く（画像は人が貼る）
        if (host.captureScreenshotToClipboard) host.captureScreenshotToClipboard();
        BugReportEnv be; be.engineVersion = host.engineVersion; be.gpu = host.gpuName; be.sceneName = host.sceneName;
        // OS 名（RtlGetVersion。互換のための偽装を受けない）
        {
            using RtlGetVersionFn = LONG (WINAPI*)(OSVERSIONINFOW*);
            OSVERSIONINFOW vi{}; vi.dwOSVersionInfoSize = sizeof(vi);
            if (HMODULE nt = GetModuleHandleW(L"ntdll.dll"))
                if (auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(nt, "RtlGetVersion")))
                    if (fn(&vi) == 0)
                        be.os = std::string(vi.dwBuildNumber >= 22000 ? "Windows 11" : "Windows 10") + "（ビルド " + std::to_string(vi.dwBuildNumber) + "）";
        }
        const std::string url = BuildNewIssueUrl(env.webUrl, "", BuildBugReportBody(be), "bug");
        if (env.webUrl.empty()) Notify(ctx, ui::ToastKind::Warn, "リポジトリの URL が分かりません");
        else
        {
            OpenBrowser(ctx, url);
            Notify(ctx, ui::ToastKind::Info, "スクリーンショットをコピーします。Issue の本文に貼り付けてください");
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("画面をクリップボードへコピーして、環境情報入りの新規 Issue をブラウザで開きます。画像は貼り付けてください。");
    ImGui::SameLine();
    if (ImGui::Button("ブラウザで開く##isweb") && !env.webUrl.empty()) OpenBrowser(ctx, env.webUrl + "/issues");

    if (s.isCreateOpen)
    {
        ImGui::Separator();
        ImGui::SetNextItemWidth(-FLT_MIN);
        InputStr("##istitle", s.isTitle);
        InputStrMulti("##isbody", s.isBody, ImVec2(-FLT_MIN, ui::Px(100)));
        ImGui::SetNextItemWidth(ui::Px(260));
        InputStr("##islabels", s.isLabels);
        ImGui::SameLine(); ImGui::TextDisabled("ラベル（カンマ区切り・省略可）");
        ImGui::BeginDisabled(s.isTitle.empty() || s.op.Busy());
        if (ui::PrimaryButton("作成##isc"))
        {
            const std::string t = s.isTitle, b = s.isBody, l = s.isLabels;
            StartOp("Issue を作成", [root, t, b, l](const std::atomic<bool>& c) {
                CallOptions o; o.cancel = &c;
                return ToOp(OpTag::IssueCreate, IssueCreate(root, t, b, l, o), "Issue を作成しました", c);
            });
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("閉じる##isc2")) s.isCreateOpen = false;
        ImGui::Separator();
    }

    FeedStatus("Issue", s.isList.loaded, s.isList.Busy(), s.isList.res.ok, s.isList.res.error, s.isList.res.kind);
    const float listH = (std::max)(ui::Px(120), ImGui::GetContentRegionAvail().y * 0.42f);
    if (s.isList.loaded && s.isList.res.ok)
    {
        if (ImGui::BeginTable("##istbl", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV, ImVec2(0, listH)))
        {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, ui::Px(46));
            ImGui::TableSetupColumn("題", ImGuiTableColumnFlags_WidthStretch, 3.0f);
            ImGui::TableSetupColumn("ラベル", ImGuiTableColumnFlags_WidthStretch, 1.2f);
            ImGui::TableSetupColumn("担当", ImGuiTableColumnFlags_WidthFixed, ui::Px(90));
            ImGui::TableSetupColumn("コメント", ImGuiTableColumnFlags_WidthFixed, ui::Px(64));
            ImGui::TableHeadersRow();
            for (const GhIssue& is : s.isList.res.value)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::PushID(is.number);
                char num[16]; std::snprintf(num, sizeof(num), "%d", is.number);
                if (ImGui::Selectable(num, s.isSel == is.number, ImGuiSelectableFlags_SpanAllColumns))
                { s.isSel = is.number; s.isDetail.dirty = true; s.isDetail.loaded = false; }
                ImGui::PopID();
                ImGui::TableNextColumn();
                if (is.state == "CLOSED") ImGui::TextDisabled("%s", is.title.c_str()); else ImGui::TextUnformatted(is.title.c_str());
                ImGui::TableNextColumn();
                std::string labels; for (const std::string& l : is.labels) { if (!labels.empty()) labels += ", "; labels += l; }
                ImGui::TextDisabled("%s", labels.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(is.assignees.empty() ? "" : is.assignees[0].c_str());
                ImGui::TableNextColumn(); ImGui::Text("%d", is.commentCount);
            }
            ImGui::EndTable();
        }
        if (s.isList.res.value.empty()) ImGui::TextDisabled("該当する Issue はありません");
    }

    ImGui::Separator();
    if (s.isSel == 0) { ImGui::TextDisabled("Issue を選ぶと詳細を表示します"); return; }
    FeedStatus("詳細", s.isDetail.loaded, s.isDetail.Busy(), s.isDetail.res.ok, s.isDetail.res.error, s.isDetail.res.kind);
    if (!s.isDetail.loaded || !s.isDetail.res.ok || s.isDetail.res.value.number != s.isSel) return;
    const GhIssue& is = s.isDetail.res.value;
    ImGui::BeginChild("##isdetail", ImVec2(0, 0), false);
    ImGui::Text("#%d  %s", is.number, is.title.c_str());
    ImGui::TextDisabled("%s  %s", is.state == "CLOSED" ? "閉じています" : "開いています", is.author.c_str());
    if (ImGui::Button("ブラウザで開く##isd")) OpenBrowser(ctx, is.url);
    ImGui::SameLine();
    ImGui::BeginDisabled(is.state == "CLOSED" || s.op.Busy());
    if (ImGui::Button("閉じる"))
    {
        const int n = is.number;
        StartOp("Issue を閉じる", [root, n](const std::atomic<bool>& c) {
            CallOptions o; o.cancel = &c;
            Result<std::string> r = IssueClose(root, n, {}, o);
            return ToOp(OpTag::IssueClose, r, "Issue を閉じました", c);
        });
    }
    ImGui::EndDisabled();
    if (!is.body.empty()) { ImGui::Separator(); ImGui::TextWrapped("%s", is.body.c_str()); }
    if (!is.comments.empty())
    {
        ImGui::Separator();
        for (const GhComment& c : is.comments) { ImGui::TextDisabled("%s", c.author.c_str()); ImGui::TextWrapped("%s", c.body.c_str()); }
    }
    ImGui::Separator();
    InputStrMulti("##iscomment", s.isComment, ImVec2(-FLT_MIN, ui::Px(60)));
    ImGui::BeginDisabled(s.isComment.empty() || s.op.Busy());
    if (ImGui::Button("コメントする##is"))
    {
        const int n = is.number; const std::string body = s.isComment;
        StartOp("コメントを投稿", [root, n, body](const std::atomic<bool>& c) {
            CallOptions o; o.cancel = &c;
            return ToOp(OpTag::IssueComment, IssueComment(root, n, body, o), "コメントしました", c);
        });
    }
    ImGui::EndDisabled();
    ImGui::EndChild();
}

// ---------------------------------------------------------------- Actions
void DrawActionsTab(EditorContext& ctx, const GitHubHost& host)
{
    State& s = *g;
    const std::string root = host.root;
    const Env& env = s.envFeed.res.value;

    if (s.runList.Due())
    {
        const std::string br = s.runThisBranch ? env.branch : std::string();
        s.runList.Start([root, br](const std::atomic<bool>& c) { CallOptions o; o.cancel = &c; return RunList(root, br, 20, o); });
    }
    if (s.runSel != 0 && (s.runSel != s.runSelLoaded || s.runJobs.Due()) && !s.runJobs.Busy())
    {
        const std::int64_t id = s.runSel;
        s.runSelLoaded = id;
        s.runJobs.Start([root, id](const std::atomic<bool>& c) { CallOptions o; o.cancel = &c; return RunJobs(root, id, o); });
    }

    if (ui::Checkbox("今のブランチだけ", &s.runThisBranch)) { s.runList.dirty = true; }
    ImGui::SameLine();
    if (ImGui::Button("更新##run")) { s.runList.dirty = true; s.runJobs.dirty = true; }
    ImGui::SameLine();
    if (ImGui::Button("ブラウザで開く##runweb") && !env.webUrl.empty()) OpenBrowser(ctx, env.webUrl + "/actions");

    FeedStatus("実行の一覧", s.runList.loaded, s.runList.Busy(), s.runList.res.ok, s.runList.res.error, s.runList.res.kind);
    const float listH = (std::max)(ui::Px(120), ImGui::GetContentRegionAvail().y * 0.42f);
    const std::int64_t now = NowSec();
    if (s.runList.loaded && s.runList.res.ok)
    {
        if (ImGui::BeginTable("##runtbl", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV, ImVec2(0, listH)))
        {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("状態", ImGuiTableColumnFlags_WidthFixed, ui::Px(64));
            ImGui::TableSetupColumn("内容", ImGuiTableColumnFlags_WidthStretch, 3.0f);
            ImGui::TableSetupColumn("ブランチ", ImGuiTableColumnFlags_WidthStretch, 1.2f);
            ImGui::TableSetupColumn("きっかけ", ImGuiTableColumnFlags_WidthFixed, ui::Px(80));
            ImGui::TableSetupColumn("所要時間", ImGuiTableColumnFlags_WidthFixed, ui::Px(86));
            ImGui::TableSetupColumn("開始", ImGuiTableColumnFlags_WidthFixed, ui::Px(80));
            ImGui::TableHeadersRow();
            for (const GhRun& r : s.runList.res.value)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::PushID(static_cast<int>(r.databaseId & 0x7fffffff));
                if (ImGui::Selectable("##runrow", s.runSel == r.databaseId, ImGuiSelectableFlags_SpanAllColumns))
                { s.runSel = r.databaseId; s.runJobs.dirty = true; s.runJobs.loaded = false; s.runLog.clear(); s.runLogErr.clear(); s.runLogFor = 0; }
                ImGui::PopID();
                ImGui::SameLine(0, 0);
                ImGui::TextColored(StateColor(r.state), "%s", StateWord(r.state));
                ImGui::TableNextColumn(); ImGui::Text("%s  %s", r.workflow.c_str(), r.title.c_str());
                ImGui::TableNextColumn(); ImGui::TextDisabled("%s", r.branch.c_str());
                ImGui::TableNextColumn(); ImGui::TextDisabled("%s", r.event.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(FormatDuration(RunDurationSec(r, now)).c_str());
                ImGui::TableNextColumn(); ImGui::TextDisabled("%s", FormatAgo(now, ParseIso8601Utc(r.createdAt)).c_str());
            }
            ImGui::EndTable();
        }
        if (s.runList.res.value.empty()) ImGui::TextDisabled("実行はありません");
    }

    ImGui::Separator();
    if (s.runSel == 0) { ImGui::TextDisabled("実行を選ぶとジョブを表示します"); return; }
    const GhRun* sel = nullptr;
    if (s.runList.loaded && s.runList.res.ok)
        for (const GhRun& r : s.runList.res.value) if (r.databaseId == s.runSel) { sel = &r; break; }
    ImGui::BeginChild("##rundetail", ImVec2(0, 0), false);
    if (sel)
    {
        ImGui::Text("%s  %s", sel->workflow.c_str(), sel->title.c_str());
        if (ImGui::Button("ブラウザで開く##rund")) OpenBrowser(ctx, sel->url);
        ImGui::SameLine();
        ImGui::BeginDisabled(s.op.Busy() || sel->status != "completed");
        if (ImGui::Button("失敗したジョブを再実行"))
        {
            const std::int64_t id = sel->databaseId;
            StartOp("再実行", [root, id](const std::atomic<bool>& c) {
                CallOptions o; o.cancel = &c;
                return ToOp(OpTag::RunRerun, RunRerun(root, id, true, o), "再実行を依頼しました", c);
            });
        }
        ImGui::SameLine();
        if (ImGui::Button("すべて再実行"))
        {
            const std::int64_t id = sel->databaseId;
            StartOp("再実行", [root, id](const std::atomic<bool>& c) {
                CallOptions o; o.cancel = &c;
                return ToOp(OpTag::RunRerun, RunRerun(root, id, false, o), "再実行を依頼しました", c);
            });
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(s.logTask.Busy() || sel->state != CheckState::Failure);
        if (ImGui::Button("失敗ログを読む"))
        {
            const std::int64_t id = sel->databaseId;
            s.runLogFor = id;
            s.logTask.Start([root, id](const std::atomic<bool>& c) { CallOptions o; o.cancel = &c; return RunFailedLogTail(root, id, 200, o); });
        }
        ImGui::EndDisabled();
    }
    FeedStatus("ジョブ", s.runJobs.loaded, s.runJobs.Busy(), s.runJobs.res.ok, s.runJobs.res.error, s.runJobs.res.kind);
    if (s.runJobs.loaded && s.runJobs.res.ok)
        for (const GhJob& j : s.runJobs.res.value)
        {
            ImGui::TextColored(StateColor(j.state), "%s", StateWord(j.state));
            ImGui::SameLine(ui::Px(80));
            ImGui::TextUnformatted(j.name.c_str());
        }
    if (s.logTask.Busy()) ImGui::TextDisabled("ログを取得しています...");
    if (!s.runLogErr.empty()) ImGui::TextColored(kErrCol, "%s", s.runLogErr.c_str());
    if (!s.runLog.empty() && s.runLogFor == s.runSel)
    {
        ImGui::Separator();
        ImGui::TextDisabled("失敗したジョブのログ（末尾）");
        ImGui::BeginChild("##runlog", ImVec2(0, 0), true, ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::TextUnformatted(s.runLog.c_str());
        ImGui::EndChild();
    }
    ImGui::EndChild();
}

// ---------------------------------------------------------------- リリース
std::string TempZipDir()
{
    wchar_t tmp[MAX_PATH] = {};
    const DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (n == 0 || n >= MAX_PATH) return {};
    std::filesystem::path p = std::filesystem::path(tmp) / L"UnoEngine-release";
    const std::wstring w = p.wstring();
    const int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring Widen(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string FormatBytes(std::uint64_t b)
{
    char buf[48];
    if (b >= (1ull << 30))      std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(b) / (1ull << 30));
    else if (b >= (1ull << 20)) std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(b) / (1ull << 20));
    else                        std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(b) / 1024.0);
    return buf;
}

void DrawReleaseTab(EditorContext& ctx, const GitHubHost& host)
{
    State& s = *g;
    const std::string root = host.root;
    const Env& env = s.envFeed.res.value;

    if (s.relList.Due()) s.relList.Start([root](const std::atomic<bool>& c) { CallOptions o; o.cancel = &c; return ReleaseList(root, 30, o); });
    if (!s.relFolderInit) { s.relFolderInit = true; s.relFolder = host.buildOutputDir; }
    if (s.relTag.empty() && s.relList.loaded)
    {
        std::vector<std::string> tags;
        if (s.relList.res.ok) for (const GhRelease& r : s.relList.res.value) tags.push_back(r.tagName);
        s.relTag = SuggestTag(host.projectVersion, tags);
    }

    ImGui::TextDisabled("ビルドしたゲームのフォルダを zip にして GitHub のリリースとして公開します。");
    ImGui::SetNextItemWidth(-ui::Px(120));
    InputStr("##relfolder", s.relFolder);
    ImGui::SameLine(); ImGui::TextDisabled("出力フォルダ");
    ImGui::SetNextItemWidth(ui::Px(200)); InputStr("##reltag", s.relTag);
    ImGui::SameLine(); ImGui::TextDisabled("タグ");
    ImGui::SetNextItemWidth(-ui::Px(120)); InputStr("##reltitle", s.relTitle);
    ImGui::SameLine(); ImGui::TextDisabled("題");
    ImGui::SetNextItemWidth(ui::Px(200)); InputStr("##reltarget", s.relTarget);
    ImGui::SameLine(); ImGui::TextDisabled("対象ブランチ（空 = 既定）");
    InputStrMulti("##relnotes", s.relNotes, ImVec2(-FLT_MIN, ui::Px(80)));
    ui::Checkbox("下書き", &s.relDraft);
    ImGui::SameLine(); ui::Checkbox("プレリリース", &s.relPre);
    ImGui::TextDisabled("ノートが空のときは、前のタグからの変更を自動で書きます。");

    const bool tagOk = ValidateTag(s.relTag) == TagCheck::Ok;
    if (!s.relTag.empty() && !tagOk) ImGui::TextColored(kErrCol, "タグに使えない文字・形式があります");

    ImGui::BeginDisabled(s.relCheck.Busy() || s.relFolder.empty() || !tagOk);
    if (ImGui::Button("内容を確認"))
    {
        const std::string folder = s.relFolder, tag = s.relTag;
        s.relCheck.Start([root, folder, tag](const std::atomic<bool>& c) {
            CheckResult r; r.folder = folder; r.tag = tag;
            CallOptions o; o.cancel = &c;
            std::vector<ReleaseFileEntry> files = ListFolderFiles(folder, &c);
            if (files.empty()) { r.error = "フォルダが見つからないか、空です"; return r; }
            r.plan = SelectReleaseFiles(files);
            Result<std::string> cf = ReleaseTagConflict(root, tag, o);
            if (!cf.ok) { r.error = "タグを確認できませんでした: " + cf.error; return r; }
            r.conflict = cf.value;
            r.ok = true;
            return r;
        });
        s.relHasChecked = false;
    }
    ImGui::EndDisabled();
    if (s.relCheck.Busy()) { ImGui::SameLine(); ImGui::TextDisabled("確認しています..."); }

    const bool fresh = s.relHasChecked && s.relChecked.folder == s.relFolder && s.relChecked.tag == s.relTag;
    bool canPublish = false;
    if (s.relHasChecked)
    {
        const CheckResult& c = s.relChecked;
        if (!fresh) ImGui::TextDisabled("入力が変わりました。もう一度「内容を確認」してください。");
        else if (!c.ok) ImGui::TextColored(kErrCol, "%s", c.error.c_str());
        else
        {
            ImGui::Text("zip に入れるファイル: %d 個（%s）／ 除外: %d 個", static_cast<int>(c.plan.included.size()), FormatBytes(c.plan.totalBytes).c_str(), static_cast<int>(c.plan.excluded.size()));
            if (!c.plan.tooLarge.empty())
            {
                ImGui::TextColored(kErrCol, "1 ファイル 2GB 以上のものがあります（GitHub に上げられません）");
                for (const std::string& f : c.plan.tooLarge) ImGui::TextDisabled("  %s", f.c_str());
            }
            if (!c.conflict.empty()) ImGui::TextColored(kErrCol, "%s。別のタグにしてください", c.conflict.c_str());
            if (c.plan.included.empty()) ImGui::TextColored(kErrCol, "公開できるファイルがありません");
            canPublish = c.plan.tooLarge.empty() && c.conflict.empty() && !c.plan.included.empty();
        }
    }
    ImGui::BeginDisabled(!(fresh && canPublish) || s.op.Busy());
    if (ui::PrimaryButton("公開...")) s.openPublish = true;
    ImGui::EndDisabled();

    ImGui::Separator();
    ImGui::Text("最近のリリース");
    ImGui::SameLine();
    if (ImGui::SmallButton("更新##rel")) s.relList.dirty = true;
    FeedStatus("リリース", s.relList.loaded, s.relList.Busy(), s.relList.res.ok, s.relList.res.error, s.relList.res.kind);
    if (s.relList.loaded && s.relList.res.ok)
    {
        if (ImGui::BeginTable("##reltbl", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV, ImVec2(0, 0)))
        {
            ImGui::TableSetupColumn("タグ", ImGuiTableColumnFlags_WidthFixed, ui::Px(110));
            ImGui::TableSetupColumn("名前", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("状態", ImGuiTableColumnFlags_WidthFixed, ui::Px(110));
            ImGui::TableHeadersRow();
            const std::int64_t now = NowSec();
            for (const GhRelease& r : s.relList.res.value)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::PushID(r.tagName.c_str());
                if (ImGui::Selectable(r.tagName.c_str(), false, ImGuiSelectableFlags_SpanAllColumns) && !env.webUrl.empty())
                    OpenBrowser(ctx, env.webUrl + "/releases/tag/" + PercentEncode(r.tagName));
                ImGui::PopID();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(r.name.c_str());
                ImGui::TableNextColumn();
                std::string st = r.isDraft ? "下書き" : r.isPrerelease ? "プレリリース" : r.isLatest ? "最新" : "";
                if (!r.isDraft) { const std::string ago = FormatAgo(now, ParseIso8601Utc(r.publishedAt)); st += st.empty() ? ago : " " + ago; }
                ImGui::TextDisabled("%s", st.c_str());
            }
            ImGui::EndTable();
        }
    }
}

// ---------------------------------------------------------------- アカウント
void DrawAccountTab(EditorContext& ctx, const GitHubHost& host)
{
    State& s = *g;
    const std::string root = host.root;
    if (!s.envFeed.loaded) { ImGui::TextDisabled("確認しています..."); return; }
    const Env& e = s.envFeed.res.value;

    if (e.authKind == GhErrorKind::NotInstalled) { EnvBanner(host); return; }
    ImGui::Text("アカウント");
    if (e.accounts.empty()) ImGui::TextColored(kWarnCol, "ログインしていません");
    for (const GhAccount& a : e.accounts)
    {
        ImGui::PushID((a.host + a.login).c_str());
        ImGui::TextColored(a.active ? StateColor(CheckState::Success) : kDim, "%s", a.active ? "使用中" : "      ");
        ImGui::SameLine(ui::Px(70));
        ImGui::Text("%s", a.login.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s  権限: %s", a.host.c_str(), a.scopes.c_str());
        if (!a.active)
        {
            ImGui::SameLine();
            ImGui::BeginDisabled(s.op.Busy());
            if (ImGui::SmallButton("切り替える"))
            {
                const std::string login = a.login, host2 = a.host;
                StartOp("アカウントを切り替え", [root, login, host2](const std::atomic<bool>& c) {
                    Result<std::string> r = AuthSwitch(root, login, host2);
                    return ToOp(OpTag::Switch, r, login + " に切り替えました", c);
                });
            }
            ImGui::EndDisabled();
        }
        ImGui::PopID();
    }
    ImGui::BeginDisabled(s.op.Busy());
    if (ImGui::Button(e.accounts.empty() ? "ログイン" : "別のアカウントを追加"))
    {
        StartOp("GitHub にログイン", [](const std::atomic<bool>& cancel) {
            OpResult r; r.tag = OpTag::Login;
            const GitResult gr = LoginInConsole(cancel);
            r.ok = gr.ok(); r.cancelled = gr.exitCode == kGitExitCancelled;
            r.message = gr.ok() ? "ログインしました" : "ログインできませんでした";
            return r;
        });
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("別のコンソール窓が開きます。トークンはエンジンでは扱いません。");
    ImGui::SameLine();
    if (ImGui::SmallButton("再確認")) s.envFeed.dirty = true;

    ImGui::Separator();
    ImGui::Text("リポジトリ");
    if (!e.repoOk)
    {
        if (e.authOk) { ImGui::TextColored(kWarnCol, "%s", GhErrorHint(e.repoKind == GhErrorKind::None ? GhErrorKind::Other : e.repoKind)); if (!e.repoErr.empty()) ImGui::TextDisabled("%s", e.repoErr.c_str()); }
        return;
    }
    ImGui::Text("%s", e.repo.nameWithOwner.c_str());
    ImGui::SameLine();
    ImGui::TextColored(e.repo.isPrivate ? kDim : kWarnCol, "%s", e.repo.isPrivate ? "非公開" : "公開");
    ImGui::TextDisabled("既定ブランチ: %s", e.repo.defaultBranch.c_str());
    if (!e.repo.description.empty()) ImGui::TextWrapped("%s", e.repo.description.c_str());
    if (!e.webUrl.empty() && ImGui::Button("ブラウザで開く##acc")) OpenBrowser(ctx, e.webUrl);
}

// ---------------------------------------------------------------- モーダル
void DrawModals(EditorContext& ctx, const GitHubHost& host)
{
    State& s = *g;
    const std::string root = host.root;
    const Env& env = s.envFeed.res.value;

    if (s.openMerge) { ImGui::OpenPopup("マージの確認###ghmerge"); s.openMerge = false; }
    if (ImGui::BeginPopupModal("マージの確認###ghmerge", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("#%d  %s", s.mergeNumber, s.mergeTitle.c_str());
        ImGui::Text("を取り込み先のブランチへマージします。");
        ImGui::RadioButton("マージコミットを作る", &s.mergeMethod, 0);
        ImGui::RadioButton("スカッシュ（1 つにまとめる）", &s.mergeMethod, 1);
        ImGui::RadioButton("リベース", &s.mergeMethod, 2);
        ui::Checkbox("マージ後にブランチを削除する", &s.mergeDelete);
        ImGui::TextColored(kWarnCol, "マージは取り消せません。");
        if (ui::PrimaryButton("マージする"))
        {
            const int n = s.mergeNumber;
            const MergeMethod m = s.mergeMethod == 0 ? MergeMethod::Merge : s.mergeMethod == 1 ? MergeMethod::Squash : MergeMethod::Rebase;
            const bool del = s.mergeDelete;
            StartOp("マージ", [root, n, m, del](const std::atomic<bool>& c) {
                CallOptions o; o.cancel = &c;
                return ToOp(OpTag::PrMerge, PrMerge(root, n, m, del, o), "マージしました", c);
            });
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("やめる")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (s.openPublish) { ImGui::OpenPopup("リリースの公開###ghpublish"); s.openPublish = false; }
    if (ImGui::BeginPopupModal("リリースの公開###ghpublish", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("%s に公開します", env.repo.nameWithOwner.c_str());
        if (!env.repo.isPrivate && !s.relDraft) ImGui::TextColored(kWarnCol, "公開リポジトリです。誰でもダウンロードできるようになります。");
        ImGui::Text("タグ: %s", s.relTag.c_str());
        ImGui::Text("題: %s", s.relTitle.empty() ? s.relTag.c_str() : s.relTitle.c_str());
        ImGui::Text("ファイル: %d 個（%s）", static_cast<int>(s.relChecked.plan.included.size()), FormatBytes(s.relChecked.plan.totalBytes).c_str());
        if (s.relDraft) ImGui::TextDisabled("下書きとして作ります");
        if (s.relPre) ImGui::TextDisabled("プレリリースにします");
        if (ui::PrimaryButton("公開する"))
        {
            ReleaseCreateArgs a; a.tag = s.relTag; a.title = s.relTitle; a.notes = s.relNotes; a.target = s.relTarget; a.draft = s.relDraft; a.prerelease = s.relPre;
            const std::string folder = s.relFolder;
            const std::string tmpDir = TempZipDir();
            const std::string zipName = ReleaseZipName(host.projectName.empty() ? "game" : host.projectName, a.tag);
            State* st = &s;
            StartOp("リリースを公開", [root, a, folder, tmpDir, zipName, st](const std::atomic<bool>& c) mutable {
                auto setProg = [st](const std::string& p) { std::lock_guard<std::mutex> lk(st->progMx); st->prog = p; };
                OpResult r; r.tag = OpTag::Publish;
                if (tmpDir.empty()) { r.message = "一時フォルダを用意できませんでした"; return r; }
                const std::string zipPath = tmpDir + "\\" + zipName;
                CallOptions o; o.cancel = &c;
                setProg("zip を作成中...");
                Result<std::uint64_t> z = BuildReleaseZip(folder, zipPath, o);
                if (!z.ok) { r.cancelled = c.load(); r.message = z.error; setProg({}); return r; }
                setProg("アップロード中（" + FormatBytes(z.value) + "）...");
                a.assetPath = zipPath;
                Result<std::string> cr = ReleaseCreate(root, a, o);
                std::error_code ec;
                const std::wstring wz = Widen(zipPath), wd = Widen(tmpDir);
                std::filesystem::remove(std::filesystem::path(wz), ec);   // 後始末（zip と空の一時フォルダ）
                std::filesystem::remove(std::filesystem::path(wd), ec);
                setProg({});
                return ToOp(OpTag::Publish, cr, "リリースを公開しました", c);
            });
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("やめる##pub")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    (void)ctx;
}

} // namespace

// ---------------------------------------------------------------- 入口
void Render(EditorContext& ctx, const GitHubHost& host)
{
    if (!ctx.showGitHub) return;
    bool open = true;
    ImGui::SetNextWindowSize(ui::Px(860, 620), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ui::Px(470, 110), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("GitHub###GitHub", &open))
    {
        ImGui::End();
        if (!open) ctx.showGitHub = false;
        return;
    }
    if (!open) ctx.showGitHub = false;

    if (!g || g->root != host.root)
    {
        g = std::make_unique<State>();
        g->root = host.root;
    }
    State& s = *g;
    if (host.root.empty())
    {
        ImGui::TextDisabled("プロジェクトを開くと使えます");
        ImGui::End();
        return;
    }

    PollAll(ctx);
    if (s.envFeed.Due())
        StartEnv(host.root);
    OpBanner();

    EnvBanner(host);
    {
        // タブ（環境が使えないときはアカウントのタブだけ）
        const bool usable = s.envFeed.loaded && s.envFeed.res.value.authOk && s.envFeed.res.value.repoOk;
        if (ImGui::BeginTabBar("##ghtabs"))
        {
            if (usable)
            {
                // 使えるようになった最初の 1 回だけ先頭のタブを選ぶ（未ログイン中に「アカウント」が選ばれたままになるのを防ぐ）
                const ImGuiTabItemFlags firstFlag = s.tabsInit ? 0 : ImGuiTabItemFlags_SetSelected;
                s.tabsInit = true;
                if (ImGui::BeginTabItem("プルリクエスト", nullptr, firstFlag)) { s.tab = 0; DrawPrTab(ctx, host); ImGui::EndTabItem(); }
                if (ImGui::BeginTabItem("Issue"))          { s.tab = 1; DrawIssueTab(ctx, host); ImGui::EndTabItem(); }
                if (ImGui::BeginTabItem("Actions"))        { s.tab = 2; DrawActionsTab(ctx, host); ImGui::EndTabItem(); }
                if (ImGui::BeginTabItem("リリース"))       { s.tab = 3; DrawReleaseTab(ctx, host); ImGui::EndTabItem(); }
            }
            if (ImGui::BeginTabItem("アカウント"))         { s.tab = 4; DrawAccountTab(ctx, host); ImGui::EndTabItem(); }
            ImGui::EndTabBar();
        }
    }
    DrawModals(ctx, host);
    ImGui::End();
}

bool CopyBgraToClipboard(const unsigned char* bgra, unsigned width, unsigned height)
{
    if (!bgra || width == 0 || height == 0) return false;
    const size_t rowBytes = static_cast<size_t>(width) * 4;
    const size_t imgBytes = rowBytes * height;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + imgBytes);
    if (!mem) return false;
    auto* p = static_cast<unsigned char*>(GlobalLock(mem));
    if (!p) { GlobalFree(mem); return false; }
    BITMAPINFOHEADER bi{};
    bi.biSize = sizeof(bi); bi.biWidth = static_cast<LONG>(width); bi.biHeight = static_cast<LONG>(height);   // 正 = 下から上
    bi.biPlanes = 1; bi.biBitCount = 32; bi.biCompression = BI_RGB; bi.biSizeImage = static_cast<DWORD>(imgBytes);
    std::memcpy(p, &bi, sizeof(bi));
    unsigned char* dst = p + sizeof(bi);
    for (unsigned y = 0; y < height; ++y)
    {
        const unsigned char* src = bgra + static_cast<size_t>(height - 1 - y) * rowBytes;
        unsigned char* d = dst + static_cast<size_t>(y) * rowBytes;
        std::memcpy(d, src, rowBytes);
        for (unsigned x = 0; x < width; ++x) d[x * 4 + 3] = 255;
    }
    GlobalUnlock(mem);
    bool ok = false;
    if (OpenClipboard(nullptr))
    {
        EmptyClipboard();
        if (SetClipboardData(CF_DIB, mem)) { ok = true; mem = nullptr; }   // 成功したら所有権は OS へ
        CloseClipboard();
    }
    if (mem) GlobalFree(mem);
    return ok;
}

void Shutdown() { g.reset(); }

} // namespace GitHubPanel
} // namespace dx12e
