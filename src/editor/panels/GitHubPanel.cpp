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
#include <algorithm>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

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
    // 止めて回収する（State の破棄の前に、すべての仕事をこれで終わらせる）
    void Wait() { Cancel(); Join(); m_running = false; }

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

enum class OpTag { None, PrCreate, PrMerge, PrComment, IssueCreate, IssueComment, IssueClose, RunRerun, Switch, Login, Publish, DeleteBranch };

struct OpResult
{
    OpTag       tag = OpTag::None;
    bool        ok = false;
    bool        cancelled = false;
    std::string message;                     // 成功: 完了の文言 / 失敗: 理由
    std::string url;
    std::string leftoverUrl, leftoverNote;   // 公開の失敗・中止のあとに GitHub に残っていたリリース（消さない。開く導線だけ出す）
};

struct CheckResult
{
    bool        ok = false;
    std::string error;
    std::string folder, tag;                 // この確認の対象
    ReleasePlan plan;
    std::string conflict;                    // 空 = タグの重複なし
    ReleaseTarget target;                    // 公開する commit
    bool        rootWarn = false;            // 出力フォルダがプロジェクトのルート / その親
    std::vector<std::string> symlinks;       // zip に入れないリンク
    std::vector<std::pair<std::string, std::uint64_t>> top;   // 入るファイルの大きい順（最大 10 件）
};

// 進捗の文言（ワーカーと共有するので State とは別の寿命にする）
struct Progress
{
    std::mutex  mx;
    std::string text;
};

enum class ConfirmKind { None, RerunAll, DeleteRemote, CheckoutDirty, CloseBusy };

struct State
{
    std::string root;

    // ---- 共通 ----
    Feed<Env> envFeed;                       // Env は Result<Env> に包まず独自に（下の EnvFeed で包む）
    Task<OpResult> op;
    std::string    opLabel;
    bool           opWrite = false;          // 実行中の op が GitHub / リモートへ書き込むもの（ログイン・アカウント切り替えを除く）
    Clock::time_point opStart{};
    std::shared_ptr<Progress> prog = std::make_shared<Progress>();
    int            tab = 0;
    bool           tabsInit = false;
    std::uint64_t  seenTreeGen = 0;          // 作業ツリーを変える操作が終わった回数（Application が数える）
    // 確認モーダル（取り消せない / 影響の大きい操作の前）
    ConfirmKind    confirmKind = ConfirmKind::None;
    bool           openConfirm = false;
    std::string    confirmText, confirmArg;
    std::int64_t   confirmNum = 0;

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
    GhPr mergePr;                            // マージ確認に出す PR（開いた時点のコピー）
    Task<Result<PrTarget>> prTargetTask;     // 作成フォームの宛先（ブランチを取り直す）
    Result<PrTarget> prTarget;
    bool prTargetLoaded = false;
    bool prTargetDirty = true;
    std::string prTargetBase;                // prTarget を求めたときの base
    Task<Result<bool>> dirtyTask;            // チェックアウト前の未コミット確認
    int  checkoutNumber = 0;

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
    std::string relFolder, relTag, relTitle, relNotes;
    bool relDraft = false, relPre = false;
    bool relFolderInit = false;
    Task<CheckResult> relCheck;
    CheckResult relChecked;
    bool relHasChecked = false;
    bool openPublish = false;
    std::string leftoverUrl, leftoverNote;   // 直近の公開の失敗のあとに残っていたリリース

    // 読み取りの仕事だけ止める（プロジェクトを切り替えたとき。書き込みの op は別に扱う）
    void CancelReads()
    {
        envFeed.task.Cancel(); prList.task.Cancel(); prDetail.task.Cancel(); prDraftTask.Cancel(); prTargetTask.Cancel(); dirtyTask.Cancel();
        isList.task.Cancel(); isDetail.task.Cancel(); runList.task.Cancel(); runJobs.task.Cancel(); logTask.Cancel();
        relList.task.Cancel(); relCheck.Cancel();
    }
    // 破棄の前にすべての裏スレッドを止めて回収する（メンバーの破棄順に依らず、ワーカーが生きたまま壊れることを防ぐ）
    ~State()
    {
        op.Wait();
        envFeed.task.Wait(); prList.task.Wait(); prDetail.task.Wait(); prDraftTask.Wait(); prTargetTask.Wait(); dirtyTask.Wait();
        isList.task.Wait(); isDetail.task.Wait(); runList.task.Wait(); runJobs.task.Wait(); logTask.Wait();
        relList.task.Wait(); relCheck.Wait();
    }
};

std::unique_ptr<State> g;
std::vector<std::unique_ptr<State>> g_retired;   // プロジェクトを切り替えたとき、書き込みが走っていた State（終わるまで生かして結果を知らせる）

// 読み取りの呼び出しに共通の設定（-R で対象のリポジトリを必ず渡す）
CallOptions Opts(const std::atomic<bool>& cancel, const std::string& repo)
{
    CallOptions o;
    o.cancel = &cancel;
    o.repo   = repo;
    return o;
}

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

void StartLogin();   // 下で定義

// GH_TOKEN / GITHUB_TOKEN があると gh はそれを優先する。ログインの操作が効かない理由になるので先に知らせる。
void TokenEnvWarning()
{
    const std::string name = AuthTokenEnvName();
    if (name.empty()) return;
    ImGui::TextColored(kWarnCol, "環境変数 %s が設定されています。gh はこれを優先するため、ログインやアカウントの切り替えが効かないことがあります。", name.c_str());
}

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
        TokenEnvWarning();
        ImGui::BeginDisabled(busy);
        if (ui::PrimaryButton("ログイン")) StartLogin();
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("別のコンソール窓が開きます。ブラウザの案内に従ってください。");
        return true;
    }
    if (!e.repoOk)
    {
        ImGui::TextColored(kWarnCol, "%s", !e.repoErr.empty() ? e.repoErr.c_str() : GhErrorHint(e.repoKind == GhErrorKind::None ? GhErrorKind::Other : e.repoKind));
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

void MarkAllDirty(State& s)
{
    s.prTargetDirty = true;
    s.envFeed.dirty = true; s.prList.dirty = true; s.prDetail.dirty = true; s.isList.dirty = true; s.isDetail.dirty = true;
    s.runList.dirty = true; s.runJobs.dirty = true; s.relList.dirty = true;
}

// 作業ツリーを変えるチェックアウトを Git 窓と同じ経路（Play ガード・保存・シーン読み直し）へ渡す
void DoCheckout(const GitHubHost& host, int n, const std::string& repo)
{
    if (!host.runTreeChange) return;
    const std::string root = host.root;
    host.runTreeChange("PR #" + std::to_string(n) + " をチェックアウト",
        [root, n, repo](const GitRunOptions& opt) { return PrCheckout(root, n, repo, opt); });
}

void OpenConfirm(State& s, ConfirmKind k, const std::string& text, const std::string& arg = {}, std::int64_t num = 0)
{
    s.confirmKind = k; s.confirmText = text; s.confirmArg = arg; s.confirmNum = num; s.openConfirm = true;
}

// 読み取りの結果の取り込み
void PollFeeds(EditorContext& ctx, const GitHubHost& host, State& s)
{
    s.envFeed.Poll(); s.prList.Poll(); s.prDetail.Poll(); s.isList.Poll(); s.isDetail.Poll();
    s.runList.Poll(); s.runJobs.Poll(); s.relList.Poll();

    Result<PrDraft> d;
    if (s.prDraftTask.Poll(d))
    {
        if (d.ok) { if (s.prTitle.empty()) s.prTitle = d.value.title; if (s.prBody.empty()) s.prBody = d.value.body; }
        else Notify(ctx, ui::ToastKind::Warn, "下書きを作れませんでした: " + d.error);
    }
    Result<PrTarget> pt;
    if (s.prTargetTask.Poll(pt)) { s.prTarget = std::move(pt); s.prTargetLoaded = true; }
    Result<bool> dirty;
    if (s.dirtyTask.Poll(dirty))
    {
        const std::string repo = s.envFeed.res.value.repo.nameWithOwner;
        if (!dirty.ok) Notify(ctx, ui::ToastKind::Warn, "作業ツリーの状態を確認できませんでした: " + dirty.error);
        else if (dirty.value)
            OpenConfirm(s, ConfirmKind::CheckoutDirty, "未コミットの変更があります。チェックアウトすると変更が上書きされたり、衝突したりすることがあります。続けますか。", repo, s.checkoutNumber);
        else DoCheckout(host, s.checkoutNumber, repo);
    }
    Result<std::string> lg;
    if (s.logTask.Poll(lg))
    {
        if (lg.ok) { s.runLog = lg.value; s.runLogErr.clear(); }
        else { s.runLog.clear(); s.runLogErr = lg.error; }
    }
    CheckResult cr;
    if (s.relCheck.Poll(cr)) { s.relChecked = std::move(cr); s.relHasChecked = true; }
}

// 書き込みの結果の取り込み（ウィンドウを閉じていても毎フレーム呼ばれ、トーストが必ず届く）
void PollOp(EditorContext& ctx, State& s)
{
    OpResult r;
    if (!s.op.Poll(r)) return;
    s.opWrite = false;
    if (!r.leftoverUrl.empty()) { s.leftoverUrl = r.leftoverUrl; s.leftoverNote = r.leftoverNote; }
    const bool authOp = r.tag == OpTag::Login || r.tag == OpTag::Switch;
    if (r.cancelled)
    {
        std::string m = authOp ? "中止しました" : "中止しました（GitHub 側で完了している場合があります）";
        if (!r.leftoverNote.empty()) m += "。" + r.leftoverNote;
        Notify(ctx, ui::ToastKind::Warn, m);
    }
    else if (r.ok) Notify(ctx, ui::ToastKind::Success, r.message);
    else Notify(ctx, ui::ToastKind::Error, r.leftoverNote.empty() ? r.message : r.message + "。" + r.leftoverNote);

    // 失敗・中止でも GitHub 側で変わっているかもしれないものは取り直す
    switch (r.tag)
    {
    case OpTag::PrCreate:     s.prList.dirty = true; s.prTargetDirty = true; if (r.ok) { s.prCreateOpen = false; s.prTitle.clear(); s.prBody.clear(); s.prReviewers.clear(); } break;
    case OpTag::PrMerge:      s.prList.dirty = true; s.prDetail.dirty = true; break;
    case OpTag::DeleteBranch: s.prDetail.dirty = true; break;
    case OpTag::Publish:      s.relList.dirty = true; if (r.ok) { s.relHasChecked = false; s.relNotes.clear(); s.leftoverUrl.clear(); s.leftoverNote.clear(); } break;
    default: break;
    }
    if (!r.ok) return;
    switch (r.tag)
    {
    case OpTag::PrComment:    s.prComment.clear(); s.prDetail.dirty = true; break;
    case OpTag::IssueCreate:  s.isCreateOpen = false; s.isTitle.clear(); s.isBody.clear(); s.isLabels.clear(); s.isList.dirty = true; break;
    case OpTag::IssueComment: s.isComment.clear(); s.isDetail.dirty = true; break;
    case OpTag::IssueClose:   s.isList.dirty = true; s.isDetail.dirty = true; break;
    case OpTag::RunRerun:     s.runList.dirty = true; break;
    case OpTag::Switch: case OpTag::Login: MarkAllDirty(s); break;
    default: break;
    }
}

// Git 操作が走っている間・別の書き込みが走っている間は書き込みを出さない
bool WriteLocked(const GitHubHost& host) { return host.gitBusy || g->op.Busy() || g->dirtyTask.Busy(); }

// 書き込み系の共通起動（1 本だけ）。write = GitHub / リモートを書き換えるもの（ログイン・アカウント切り替えは false）
template <class F>
void StartOp(const std::string& label, F f, bool write = true)
{
    if (g->op.Busy()) return;
    StartOpLabel(label);
    g->opWrite = write;
    g->op.Start(std::move(f));
}

void StartLogin()
{
    StartOp("GitHub にログイン", [](const std::atomic<bool>& cancel) {
        OpResult r; r.tag = OpTag::Login;
        const GitResult gr = LoginInConsole(cancel);
        r.ok = gr.ok(); r.cancelled = gr.exitCode == kGitExitCancelled;
        if (!gr.ok())
        {
            std::string why = !gr.err.empty() ? gr.err : gr.output;
            if (why.size() > 200) why = why.substr(0, 200) + "...";
            r.message = "ログインできませんでした（終了コード " + std::to_string(gr.exitCode) + (why.empty() ? "" : "。" + why) + "）";
        }
        else r.message = "ログインしました";
        return r;
    }, false);
}

// Result<std::string> → OpResult
OpResult ToOp(OpTag tag, const Result<std::string>& r, const std::string& okMsg, const std::atomic<bool>& cancel)
{
    OpResult o; o.tag = tag; o.ok = r.ok;
    o.cancelled = !r.ok && (cancel.load() || r.exitCode == kGitExitCancelled);
    o.url = r.ok ? r.value : std::string();
    o.message = r.ok ? okMsg + (r.value.compare(0, 8, "https://") == 0 ? "（" + r.value + "）" : std::string()) : (r.error.empty() ? "失敗しました" : r.error);
    return o;
}

void OpBanner(const GitHubHost& host)
{
    State& s = *g;
    if (host.gitBusy && !s.op.Busy()) ImGui::TextDisabled("Git 操作の実行中は、GitHub への書き込みはできません。");
    if (!s.op.Busy()) return;
    const double sec = std::chrono::duration<double>(Clock::now() - s.opStart).count();
    std::string p;
    { std::lock_guard<std::mutex> lk(s.prog->mx); p = s.prog->text; }
    ImGui::TextColored(kWarnCol, "%s 実行中... %d 秒", s.opLabel.c_str(), static_cast<int>(sec));
    if (!p.empty()) { ImGui::SameLine(); ImGui::TextDisabled("%s", p.c_str()); }
    ImGui::SameLine();
    if (ImGui::SmallButton("キャンセル")) s.op.Cancel();
}

void FeedStatus(const char* what, bool loaded, bool busy, bool ok, const std::string& err, GhErrorKind kind)
{
    if (busy && !loaded) ImGui::TextDisabled("%s を取得しています...", what);
    else if (loaded && !ok)
        ImGui::TextColored(kErrCol, "%s", !err.empty() ? err.c_str() : GhErrorHint(kind == GhErrorKind::None ? GhErrorKind::Other : kind));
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
    const std::string repo = env.repo.nameWithOwner;
    const bool locked = WriteLocked(host);

    // 取得
    if (s.prList.Due())
    {
        const PrFilter f = s.prFilter == 0 ? PrFilter::Mine : s.prFilter == 1 ? PrFilter::ReviewRequested : PrFilter::All;
        static const char* kStates[] = { "open", "merged", "closed", "all" };
        const std::string st = kStates[s.prState];
        s.prList.Start([root, repo, f, st](const std::atomic<bool>& c) { return PrList(root, f, st, 50, Opts(c, repo)); });
    }
    if (s.prSel != 0 && (s.prSel != s.prSelLoaded || s.prDetail.Due()) && !s.prDetail.Busy())
    {
        const int n = s.prSel;
        s.prSelLoaded = n;
        s.prDetail.Start([root, repo, n](const std::atomic<bool>& c) { return PrView(root, n, Opts(c, repo)); });
    }
    // 作成フォームの宛先（ブランチ・push 先を取り直す）
    if (s.prCreateOpen && !s.prTargetTask.Busy() && (s.prTargetDirty || s.prTargetBase != s.prBase))
    {
        s.prTargetDirty = false;
        s.prTargetBase = s.prBase;
        const std::string base = s.prBase;
        s.prTargetTask.Start([root, repo, base](const std::atomic<bool>& c) { return PrResolveTarget(root, base, Opts(c, repo)); });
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
            s.prTargetDirty = true; s.prTargetLoaded = false;   // 開くたびにブランチ・宛先を取り直す
            s.envFeed.dirty = true;
            if (s.prBase.empty()) s.prBase = env.repo.defaultBranch;
            if (s.prTitle.empty() && s.prBody.empty())
            {
                const std::string base = s.prBase;
                s.prDraftTask.Start([root, repo, base](const std::atomic<bool>& c) { return PrDraftForCurrentBranch(root, base, Opts(c, repo)); });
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
        const bool targetFresh = s.prTargetLoaded && s.prTargetBase == s.prBase && !s.prTargetTask.Busy();
        const bool targetOk = targetFresh && s.prTarget.ok;
        const PrTarget& tg = s.prTarget.value;
        ImGui::TextDisabled("%s → ", targetOk ? tg.branch.c_str() : "(確認中)");
        ImGui::SameLine(0, 0);
        ImGui::SetNextItemWidth(ui::Px(160));
        InputStr("##prbase", s.prBase);
        ImGui::SameLine();
        ui::Checkbox("下書き", &s.prDraftFlag);
        if (targetOk)
        {
            ImGui::TextDisabled("宛先: %s（%s ← %s）", tg.repo.c_str(), tg.base.c_str(), tg.head.c_str());
            if (tg.fork()) ImGui::TextColored(kWarnCol, "fork からの提案です。push 先: %s（%s）", tg.headRepo.c_str(), tg.remote.c_str());
        }
        else if (targetFresh) ImGui::TextColored(kErrCol, "%s", s.prTarget.error.c_str());
        ImGui::SetNextItemWidth(-FLT_MIN);
        InputStr("##prtitle", s.prTitle);
        ImGui::TextDisabled("↑ タイトル");
        InputStrMulti("##prbody", s.prBody, ImVec2(-FLT_MIN, ui::Px(110)));
        ImGui::SetNextItemWidth(ui::Px(260));
        InputStr("##prrev", s.prReviewers);
        ImGui::SameLine(); ImGui::TextDisabled("レビュアー（カンマ区切り・省略可）");
        const bool canCreate = !s.prTitle.empty() && !locked && targetOk;
        ImGui::BeginDisabled(!canCreate);
        if (ui::PrimaryButton("作成（未プッシュなら先にプッシュ）"))
        {
            PrCreateArgs a; a.title = s.prTitle; a.body = s.prBody; a.base = s.prBase; a.draft = s.prDraftFlag; a.reviewers = s.prReviewers;
            a.expectBranch = tg.branch;   // 実行の直前にブランチが変わっていたら作らない
            StartOp("プルリクエストを作成", [root, repo, a](const std::atomic<bool>& c) {
                const Result<PrCreated> pr = PrCreate(root, a, Opts(c, repo));
                OpResult o; o.tag = OpTag::PrCreate; o.ok = pr.ok;
                o.cancelled = !pr.ok && (c.load() || pr.exitCode == kGitExitCancelled);
                if (pr.ok)
                {
                    o.url = pr.value.url;
                    o.message = "プルリクエストを作成しました（" + pr.value.target.branch + " → " + pr.value.target.base + "）" + (pr.value.url.empty() ? std::string() : "（" + pr.value.url + "）");
                }
                else o.message = pr.error.empty() ? "失敗しました" : pr.error;
                return o;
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
            ImGui::TableSetupColumn("タイトル", ImGuiTableColumnFlags_WidthStretch, 3.0f);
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
    const bool canTree = open && !locked && static_cast<bool>(host.runTreeChange);
    ImGui::BeginDisabled(!canTree);
    if (ImGui::Button("チェックアウト"))
    {
        // 先に未コミットの変更を確認する（あれば確認モーダル。なければそのままチェックアウト）
        s.checkoutNumber = p.number;
        s.dirtyTask.Start([root](const std::atomic<bool>& c) { return HasUncommittedChanges(root, Opts(c, std::string())); });
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("手元に取り込みます（シーンは保存・読み直しされます）");
    ImGui::SameLine();
    ImGui::BeginDisabled(!open || locked);
    if (ImGui::Button("マージ...")) { s.openMerge = true; s.mergePr = p; }
    ImGui::EndDisabled();
    // マージ済み・クローズ済みの PR のブランチは、リモートからだけ消せる（手元のブランチには触れない）
    const bool sameRepoBranch = !p.isCrossRepository && !p.headRef.empty() && p.headRef != p.baseRef && p.headRef != env.repo.defaultBranch;
    if (!open && sameRepoBranch)
    {
        ImGui::SameLine();
        ImGui::BeginDisabled(locked);
        if (ImGui::Button("リモートのブランチを削除..."))
            OpenConfirm(s, ConfirmKind::DeleteRemote, "リモートのブランチ「" + p.headRef + "」を削除します（手元のブランチは消えません）。取り消せません。", p.headRef, p.number);
        ImGui::EndDisabled();
    }
    ImGui::SameLine();
    if (ImGui::Button("ブラウザで開く##prd")) OpenBrowser(ctx, p.url);
    if (open && p.isDraft) ImGui::TextDisabled("下書きです（マージ前にブラウザで「レビュー可能」にしてください）");
    if (open && p.mergeable == "CONFLICTING") ImGui::TextColored(kWarnCol, "競合があります");
    if (p.state == "MERGED" && env.branch == p.headRef)
        ImGui::TextColored(kWarnCol, "手元もこのブランチにいます。既定ブランチへ切り替えるなら Git 窓で行ってください。");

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
            const std::string rl = ReviewStateLabel(r.state);
            ImGui::TextColored(r.state == "APPROVED" ? StateColor(CheckState::Success) : r.state == "CHANGES_REQUESTED" ? kErrCol : kDim, "%s",
                               rl.empty() ? r.state.c_str() : rl.c_str());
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
    ImGui::BeginDisabled(s.prComment.empty() || locked);
    if (ImGui::Button("コメントする"))
    {
        const int n = p.number; const std::string body = s.prComment;
        StartOp("コメントを投稿", [root, repo, n, body](const std::atomic<bool>& c) {
            return ToOp(OpTag::PrComment, PrComment(root, n, body, Opts(c, repo)), "コメントしました", c);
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
    const std::string repo = env.repo.nameWithOwner;
    const bool locked = WriteLocked(host);

    if (s.isList.Due())
    {
        const IssueFilter f = s.isFilter == 0 ? IssueFilter::Open : s.isFilter == 1 ? IssueFilter::Mine : s.isFilter == 2 ? IssueFilter::Closed : IssueFilter::All;
        const std::string label = s.isLabel;
        s.isList.Start([root, repo, f, label](const std::atomic<bool>& c) { return IssueList(root, f, label, 50, Opts(c, repo)); });
    }
    if (s.isSel != 0 && (s.isSel != s.isSelLoaded || s.isDetail.Due()) && !s.isDetail.Busy())
    {
        const int n = s.isSel;
        s.isSelLoaded = n;
        s.isDetail.Start([root, repo, n](const std::atomic<bool>& c) { return IssueView(root, n, Opts(c, repo)); });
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
        ImGui::BeginDisabled(s.isTitle.empty() || locked);
        if (ui::PrimaryButton("作成##isc"))
        {
            const std::string t = s.isTitle, b = s.isBody, l = s.isLabels;
            StartOp("Issue を作成", [root, repo, t, b, l](const std::atomic<bool>& c) {
                return ToOp(OpTag::IssueCreate, IssueCreate(root, t, b, l, Opts(c, repo)), "Issue を作成しました", c);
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
            ImGui::TableSetupColumn("タイトル", ImGuiTableColumnFlags_WidthStretch, 3.0f);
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
    ImGui::BeginDisabled(is.state == "CLOSED" || locked);
    if (ImGui::Button("閉じる"))
    {
        const int n = is.number;
        StartOp("Issue を閉じる", [root, repo, n](const std::atomic<bool>& c) {
            Result<std::string> r = IssueClose(root, n, {}, Opts(c, repo));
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
    ImGui::BeginDisabled(s.isComment.empty() || locked);
    if (ImGui::Button("コメントする##is"))
    {
        const int n = is.number; const std::string body = s.isComment;
        StartOp("コメントを投稿", [root, repo, n, body](const std::atomic<bool>& c) {
            return ToOp(OpTag::IssueComment, IssueComment(root, n, body, Opts(c, repo)), "コメントしました", c);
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
    const std::string repo = env.repo.nameWithOwner;
    const bool locked = WriteLocked(host);

    if (s.runList.Due())
    {
        const std::string br = s.runThisBranch ? env.branch : std::string();
        s.runList.Start([root, repo, br](const std::atomic<bool>& c) { return RunList(root, br, 20, Opts(c, repo)); });
    }
    if (s.runSel != 0 && (s.runSel != s.runSelLoaded || s.runJobs.Due()) && !s.runJobs.Busy())
    {
        const std::int64_t id = s.runSel;
        s.runSelLoaded = id;
        s.runJobs.Start([root, repo, id](const std::atomic<bool>& c) { return RunJobs(root, id, Opts(c, repo)); });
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
        ImGui::BeginDisabled(locked || sel->status != "completed");
        if (ImGui::Button("失敗したジョブを再実行"))
        {
            const std::int64_t id = sel->databaseId;
            StartOp("再実行", [root, repo, id](const std::atomic<bool>& c) {
                return ToOp(OpTag::RunRerun, RunRerun(root, id, true, Opts(c, repo)), "再実行を依頼しました", c);
            });
        }
        ImGui::SameLine();
        if (ImGui::Button("すべて再実行"))
            OpenConfirm(s, ConfirmKind::RerunAll, "この実行のすべてのジョブを再実行します（成功したジョブも含み、Actions の時間を使います）。", repo, sel->databaseId);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(s.logTask.Busy() || sel->state != CheckState::Failure);
        if (ImGui::Button("失敗ログを読む"))
        {
            const std::int64_t id = sel->databaseId;
            s.runLogFor = id;
            s.logTask.Start([root, repo, id](const std::atomic<bool>& c) { return RunFailedLogTail(root, id, 200, Opts(c, repo)); });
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
    // 起動・公開のたびに別のフォルダ（他のエンジンや前回の残りと混ざらない）
    std::filesystem::path p = std::filesystem::path(tmp) / L"UnoEngine-release"
        / (std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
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

// 公開用の一時 zip と、その一時フォルダ（空のはず）を、どの経路で終わっても片づける。
// 消すのは zip 1 つと空のフォルダだけ（再帰削除はしない）。他のものが入っていれば消えずに残る。
struct TempZipGuard
{
    std::wstring zip, dir;
    ~TempZipGuard()
    {
        std::error_code ec;
        if (!zip.empty()) std::filesystem::remove(std::filesystem::path(zip), ec);
        if (!dir.empty())
        {
            std::filesystem::remove(std::filesystem::path(dir), ec);
            std::filesystem::remove(std::filesystem::path(dir).parent_path(), ec);   // UnoEngine-release（空のときだけ消える）
        }
    }
};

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
    const std::string repo = env.repo.nameWithOwner;
    const bool locked = WriteLocked(host);

    if (s.relList.Due()) s.relList.Start([root, repo](const std::atomic<bool>& c) { return ReleaseList(root, 30, Opts(c, repo)); });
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
    ImGui::SameLine(); ImGui::TextDisabled("タイトル");
    InputStrMulti("##relnotes", s.relNotes, ImVec2(-FLT_MIN, ui::Px(80)));
    ui::Checkbox("下書き", &s.relDraft);
    ImGui::SameLine(); ui::Checkbox("プレリリース", &s.relPre);
    ImGui::TextDisabled("ノートが空のときは、前のタグからの変更を自動で書きます。公開の対象は今のコミットです。");

    const bool tagOk = ValidateTag(s.relTag) == TagCheck::Ok;
    if (!s.relTag.empty() && !tagOk) ImGui::TextColored(kErrCol, "タグに使えない文字・形式があります");

    if (!s.leftoverUrl.empty())
    {
        ImGui::TextColored(kWarnCol, "%s", s.leftoverNote.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("ブラウザで開く##left")) OpenBrowser(ctx, s.leftoverUrl);
        ImGui::SameLine();
        if (ImGui::SmallButton("閉じる##left")) { s.leftoverUrl.clear(); s.leftoverNote.clear(); }
    }

    ImGui::BeginDisabled(s.relCheck.Busy() || s.relFolder.empty() || !tagOk);
    if (ImGui::Button("内容を確認"))
    {
        const std::string folder = s.relFolder, tag = s.relTag;
        s.relCheck.Start([root, repo, folder, tag](const std::atomic<bool>& c) {
            CheckResult r; r.folder = folder; r.tag = tag;
            const CallOptions o = Opts(c, repo);
            std::vector<ReleaseFileEntry> files = ListFolderFiles(folder, &c);
            if (files.empty()) { r.error = "フォルダが見つからないか、空です"; return r; }
            r.plan = SelectReleaseFiles(files);
            for (const ReleaseFileEntry& f : files) if (f.symlink) r.symlinks.push_back(f.relPath);
            r.rootWarn = IsRootOrAncestor(folder, root);
            // 入るファイルの大きい順（上位 10 件）
            std::vector<size_t> idx(r.plan.included.size());
            for (size_t i = 0; i < idx.size(); ++i) idx[i] = i;
            const size_t topN = (std::min<size_t>)(10, idx.size());
            std::partial_sort(idx.begin(), idx.begin() + static_cast<std::ptrdiff_t>(topN), idx.end(),
                              [&](size_t a, size_t b) { return r.plan.includedSizes[a] > r.plan.includedSizes[b]; });
            for (size_t i = 0; i < topN; ++i) r.top.emplace_back(r.plan.included[idx[i]], r.plan.includedSizes[idx[i]]);
            Result<ReleaseTarget> tg = ResolveReleaseTarget(root, o);
            if (!tg.ok) { r.error = "公開するコミットを確認できませんでした: " + tg.error; return r; }
            r.target = tg.value;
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
            ImGui::TextDisabled("公開するコミット: %s  %s", c.target.shortSha.c_str(), c.target.subject.c_str());
            if (!c.target.onRemote)
                ImGui::TextColored(kErrCol, "今のコミットはまだリモートにありません。先に push してください（Git 窓）。");
            if (c.target.dirty) ImGui::TextColored(kWarnCol, "未コミットの変更があります。公開されるのは上のコミットで、変更は含まれません。");
            if (c.rootWarn) ImGui::TextColored(kWarnCol, "出力フォルダがプロジェクトのフォルダ（またはその親）です。ビルド出力のフォルダを指定してください。");
            if (!c.plan.tooLarge.empty())
            {
                ImGui::TextColored(kErrCol, "1 ファイル 2GB 以上のものがあります（GitHub に上げられません）");
                for (const std::string& f : c.plan.tooLarge) ImGui::TextDisabled("  %s", f.c_str());
            }
            int secrets = 0;
            for (const ReleaseExcluded& e : c.plan.excludedDetail) if (e.secret) ++secrets;
            if (secrets > 0) ImGui::TextDisabled("秘密情報らしいファイルを %d 個、zip から除きました（詳細は公開の確認で見られます）。", secrets);
            if (!c.conflict.empty()) ImGui::TextColored(kErrCol, "%s。別のタグにしてください", c.conflict.c_str());
            if (c.plan.included.empty()) ImGui::TextColored(kErrCol, "公開できるファイルがありません");
            canPublish = c.plan.tooLarge.empty() && c.conflict.empty() && !c.plan.included.empty() && c.target.onRemote;
        }
    }
    ImGui::BeginDisabled(!(fresh && canPublish) || locked);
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
                }, false);
            }
            ImGui::EndDisabled();
        }
        ImGui::PopID();
    }
    TokenEnvWarning();
    ImGui::BeginDisabled(s.op.Busy());
    if (ImGui::Button(e.accounts.empty() ? "ログイン" : "別のアカウントを追加")) StartLogin();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("別のコンソール窓が開きます。トークンはエンジンでは扱いません。");
    ImGui::SameLine();
    if (ImGui::SmallButton("再確認")) s.envFeed.dirty = true;

    ImGui::Separator();
    ImGui::Text("リポジトリ");
    if (!e.repoOk)
    {
        if (e.authOk) ImGui::TextColored(kWarnCol, "%s", !e.repoErr.empty() ? e.repoErr.c_str() : GhErrorHint(e.repoKind == GhErrorKind::None ? GhErrorKind::Other : e.repoKind));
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

    const std::string repo = env.repo.nameWithOwner;

    if (s.openMerge) { ImGui::OpenPopup("マージの確認###ghmerge"); s.openMerge = false; }
    if (ImGui::BeginPopupModal("マージの確認###ghmerge", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        const GhPr& p = s.mergePr;
        ImGui::Text("宛先: %s", repo.c_str());
        ImGui::Text("#%d  %s", p.number, p.title.c_str());
        ImGui::Text("%s → %s%s", p.headRef.c_str(), p.baseRef.c_str(), p.isCrossRepository ? "（fork から）" : "");
        ImGui::Separator();
        // 問題があるものは色で示す（赤 = マージできない / 要注意、黄 = 確認が要る）
        if (p.ci.failure > 0) ImGui::TextColored(kErrCol, "チェック: 失敗 %d / 成功 %d / 実行中 %d", p.ci.failure, p.ci.success, p.ci.pending);
        else if (p.ci.pending > 0) ImGui::TextColored(kWarnCol, "チェック: 実行中 %d / 成功 %d", p.ci.pending, p.ci.success);
        else if (p.ci.success > 0) ImGui::TextColored(StateColor(CheckState::Success), "チェック: すべて成功（%d）", p.ci.success);
        else ImGui::TextDisabled("チェック: なし");
        if (p.isDraft) ImGui::TextColored(kErrCol, "下書きです。ブラウザで「レビュー可能」にするまでマージできません。");
        if (p.mergeable == "CONFLICTING") ImGui::TextColored(kErrCol, "競合があります。先に解消してください。");
        if (p.mergeStateStatus == "BEHIND") ImGui::TextColored(kWarnCol, "取り込み先より古いブランチです。");
        else if (p.mergeStateStatus == "BLOCKED") ImGui::TextColored(kWarnCol, "必須の条件（レビュー・チェックなど）を満たしていない可能性があります。");
        else if (p.mergeStateStatus == "UNSTABLE") ImGui::TextColored(kWarnCol, "必須ではないチェックが失敗しています。");
        {
            const std::string rv = ReviewDecisionLabel(p.reviewDecision);
            const ImVec4 col = p.reviewDecision == "APPROVED" ? StateColor(CheckState::Success) : p.reviewDecision == "CHANGES_REQUESTED" ? kErrCol
                             : p.reviewDecision == "REVIEW_REQUIRED" ? kWarnCol : kDim;
            ImGui::TextColored(col, "レビュー: %s", rv.empty() ? "なし" : rv.c_str());
        }
        ImGui::Separator();
        ImGui::RadioButton("マージコミットを作る", &s.mergeMethod, 0);
        ImGui::RadioButton("スカッシュ（1 つにまとめる）", &s.mergeMethod, 1);
        ImGui::RadioButton("リベース", &s.mergeMethod, 2);
        ImGui::TextDisabled("ブランチは削除しません（リモートのブランチは、マージ後に詳細の画面から別に削除できます）。");
        if (env.branch == p.headRef)
            ImGui::TextColored(kWarnCol, "手元もこのブランチにいます。マージ後に既定ブランチへ切り替えるなら Git 窓で行ってください。");
        ImGui::TextColored(kWarnCol, "マージは取り消せません。");
        ImGui::BeginDisabled(p.isDraft || WriteLocked(host));
        if (ui::PrimaryButton("マージする"))
        {
            const int n = p.number;
            const MergeMethod m = s.mergeMethod == 0 ? MergeMethod::Merge : s.mergeMethod == 1 ? MergeMethod::Squash : MergeMethod::Rebase;
            StartOp("マージ", [root, repo, n, m](const std::atomic<bool>& c) {
                return ToOp(OpTag::PrMerge, PrMerge(root, n, m, Opts(c, repo)), "マージしました", c);
            });
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("やめる")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (s.openConfirm) { ImGui::OpenPopup("確認###ghconfirm"); s.openConfirm = false; }
    if (ImGui::BeginPopupModal("確認###ghconfirm", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::PushTextWrapPos(ui::Px(460));
        ImGui::TextUnformatted(s.confirmText.c_str());
        ImGui::PopTextWrapPos();
        ImGui::BeginDisabled(s.confirmKind != ConfirmKind::CloseBusy && s.confirmKind != ConfirmKind::CheckoutDirty && WriteLocked(host));
        if (ui::PrimaryButton(s.confirmKind == ConfirmKind::CloseBusy ? "閉じる" : "実行する"))
        {
            const ConfirmKind k = s.confirmKind;
            const std::string arg = s.confirmArg;
            const std::int64_t num = s.confirmNum;
            s.confirmKind = ConfirmKind::None;
            switch (k)
            {
            case ConfirmKind::RerunAll:
                StartOp("再実行", [root, arg, num](const std::atomic<bool>& c) {
                    return ToOp(OpTag::RunRerun, RunRerun(root, num, false, Opts(c, arg)), "再実行を依頼しました", c);
                });
                break;
            case ConfirmKind::DeleteRemote:
                StartOp("リモートのブランチを削除", [root, repo, arg](const std::atomic<bool>& c) {
                    return ToOp(OpTag::DeleteBranch, DeleteRemoteBranch(root, repo, arg, Opts(c, repo)), "リモートのブランチを削除しました", c);
                });
                break;
            case ConfirmKind::CheckoutDirty: DoCheckout(host, static_cast<int>(num), arg); break;
            case ConfirmKind::CloseBusy:     ctx.showGitHub = false; break;
            case ConfirmKind::None: break;
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("やめる##conf")) { s.confirmKind = ConfirmKind::None; ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    if (s.openPublish) { ImGui::OpenPopup("リリースの公開###ghpublish"); s.openPublish = false; }
    if (ImGui::BeginPopupModal("リリースの公開###ghpublish", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        const CheckResult& ck = s.relChecked;
        ImGui::Text("%s に公開します", repo.c_str());
        if (!env.repo.isPrivate && !s.relDraft) ImGui::TextColored(kWarnCol, "公開リポジトリです。誰でもダウンロードできるようになります。");
        ImGui::Text("タグ: %s", s.relTag.c_str());
        ImGui::Text("タイトル: %s", s.relTitle.empty() ? s.relTag.c_str() : s.relTitle.c_str());
        ImGui::Text("タグを付けるコミット: %s  %s", ck.target.shortSha.c_str(), ck.target.subject.c_str());
        if (ck.target.dirty) ImGui::TextColored(kWarnCol, "未コミットの変更があります。公開されるのは上のコミットで、変更は含まれません。");
        if (ck.rootWarn) ImGui::TextColored(kWarnCol, "出力フォルダがプロジェクトのフォルダ（またはその親）です。意図したフォルダか確かめてください。");
        ImGui::Text("ファイル: %d 個（%s）", static_cast<int>(ck.plan.included.size()), FormatBytes(ck.plan.totalBytes).c_str());
        if (ImGui::TreeNode("##pubin", "入るファイル（大きい順に最大 10 件 / 全 %d 件）", static_cast<int>(ck.plan.included.size())))
        {
            for (const auto& t : ck.top) ImGui::Text("%s  %s", FormatBytes(t.second).c_str(), t.first.c_str());
            ImGui::TreePop();
        }
        if (ImGui::TreeNode("##pubout", "除外したファイル（%d 件）", static_cast<int>(ck.plan.excludedDetail.size())))
        {
            // 秘密情報らしいものを先に（理由つき）。多いときは先頭だけ
            int shown = 0;
            for (int pass = 0; pass < 2; ++pass)
                for (const ReleaseExcluded& e : ck.plan.excludedDetail)
                {
                    if ((pass == 0) != e.secret) continue;
                    if (shown++ >= 300) continue;
                    ImGui::TextColored(e.secret ? kWarnCol : kDim, "%s  - %s", e.relPath.c_str(), e.reason.c_str());
                }
            if (shown > 300) ImGui::TextDisabled("ほか %d 件", shown - 300);
            ImGui::TreePop();
        }
        if (s.relDraft) ImGui::TextDisabled("下書きとして作ります");
        if (s.relPre) ImGui::TextDisabled("プレリリースにします");
        ImGui::BeginDisabled(WriteLocked(host));
        if (ui::PrimaryButton("公開する"))
        {
            ReleaseCreateArgs a; a.tag = s.relTag; a.title = s.relTitle; a.notes = s.relNotes; a.draft = s.relDraft; a.prerelease = s.relPre;
            a.target = ck.target.sha;   // 確認で見せたコミットそのもの
            const std::string folder = s.relFolder;
            const std::string tmpDir = TempZipDir();
            const std::string zipName = ReleaseZipName(host.projectName.empty() ? "game" : host.projectName, a.tag);
            const ReleasePlan plan = ck.plan;
            const std::vector<std::string> links = ck.symlinks;
            const std::string releasesUrl = env.webUrl.empty() ? std::string() : env.webUrl + "/releases";
            const std::shared_ptr<Progress> prog = s.prog;
            StartOp("リリースを公開", [root, repo, a, folder, tmpDir, zipName, plan, links, releasesUrl, prog](const std::atomic<bool>& c) mutable {
                auto setProg = [prog](const std::string& p) { std::lock_guard<std::mutex> lk(prog->mx); prog->text = p; };
                OpResult r; r.tag = OpTag::Publish;
                if (tmpDir.empty()) { r.message = "一時フォルダを用意できませんでした"; return r; }
                const std::string zipPath = tmpDir + "\\" + zipName;
                TempZipGuard guard{ Widen(zipPath), Widen(tmpDir) };   // どの経路で終わっても zip と一時フォルダを片づける
                const CallOptions o = Opts(c, repo);
                setProg("zip を作成中...");
                Result<std::uint64_t> z = BuildReleaseZip(folder, zipPath, o, links);
                if (!z.ok) { r.cancelled = c.load() || z.exitCode == kGitExitCancelled; r.message = z.error; setProg({}); return r; }
                setProg("zip の中身を確認中...");
                Result<std::uint64_t> vz = VerifyZip(zipPath, plan, o);   // 予定（プレビュー）と違えば止める
                if (!vz.ok) { r.cancelled = c.load(); r.message = vz.error; setProg({}); return r; }
                setProg("アップロード中（" + FormatBytes(z.value) + "）...");
                a.assetPath = zipPath;
                Result<std::string> cr = ReleaseCreate(root, a, o);
                r = ToOp(OpTag::Publish, cr, "リリースを公開しました", c);
                if (!cr.ok)
                {
                    // 失敗・中止のあと、GitHub にリリース（下書き）が残っていないか確かめる。自動では消さない。
                    CallOptions o2; o2.repo = repo;   // 中止の合図を渡さない（確認自体を止めない）
                    const Result<GhRelease> rv = ReleaseView(root, a.tag, o2);
                    if (rv.ok)
                    {
                        r.leftoverUrl  = rv.value.url.empty() ? releasesUrl : rv.value.url;
                        r.leftoverNote = rv.value.isDraft ? "下書きのリリースが残っています（ブラウザで開く）" : "リリースが GitHub に作られています（ブラウザで開く）";
                    }
                    else if (rv.kind != GhErrorKind::NotFound && !releasesUrl.empty())
                    {
                        r.leftoverUrl  = releasesUrl;
                        r.leftoverNote = "リリースが残っていないか確認できませんでした（ブラウザで開く）";
                    }
                }
                setProg({});
                return r;
            });
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("やめる##pub")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    (void)ctx;
}

} // namespace

// ---------------------------------------------------------------- 入口
bool CiForBranch(const std::string& branch, std::string& text, int& level)
{
    if (!g || branch.empty() || !g->prList.loaded || !g->prList.res.ok) return false;
    for (const GhPr& p : g->prList.res.value)
    {
        if (p.state != "OPEN" || p.headRef != branch) continue;
        switch (p.ci.overall)
        {
        case CheckState::Failure: text = "CI 失敗"; level = 2; return true;
        case CheckState::Pending: text = "CI 実行中"; level = 1; return true;
        case CheckState::Success: text = "CI 成功"; level = 0; return true;
        default: return false;
        }
    }
    return false;
}

bool WriteBusy()
{
    if (g && g->op.Busy() && g->opWrite) return true;
    for (const auto& r : g_retired) if (r->op.Busy() && r->opWrite) return true;
    return false;
}

// 窓の開閉に関係なく毎フレーム呼ぶ。書き込みの結果の通知・プロジェクトの切り替えの後始末・ツリーが変わったあとの取り直し。
static void Service(EditorContext& ctx, const GitHubHost& host)
{
    // 切り替え前のプロジェクトで走っていた書き込みは、終わるまで生かして結果を知らせる
    for (auto it = g_retired.begin(); it != g_retired.end();)
    {
        PollOp(ctx, **it);
        if ((*it)->op.Busy()) ++it; else it = g_retired.erase(it);
    }
    if (g && g->root != host.root)
    {
        g->CancelReads();
        if (g->op.Busy()) g_retired.push_back(std::move(g));
        g.reset();
    }
    if (!g) return;
    PollFeeds(ctx, host, *g);
    PollOp(ctx, *g);
    if (g->seenTreeGen != host.treeGeneration)
    {
        // チェックアウトなどで作業ツリー・ブランチが変わった。ブランチ・一覧・詳細を取り直す
        g->seenTreeGen = host.treeGeneration;
        MarkAllDirty(*g);
    }
}

void Render(EditorContext& ctx, const GitHubHost& host)
{
    Service(ctx, host);
    if (!ctx.showGitHub) return;
    bool open = true;
    ImGui::SetNextWindowSize(ui::Px(860, 620), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ui::Px(470, 110), ImGuiCond_FirstUseEver);
    const bool shown = ImGui::Begin("GitHub###GitHub", &open);
    if (!g && !host.root.empty())
    {
        g = std::make_unique<State>();
        g->root = host.root;
        g->seenTreeGen = host.treeGeneration;
    }
    if (!open)
    {
        // ×で閉じるとき、書き込みが走っていれば確認する（閉じても処理は続き、結果は通知で届く）
        if (g && g->op.Busy() && g->opWrite) OpenConfirm(*g, ConfirmKind::CloseBusy, "GitHub への書き込みが実行中です。ウィンドウを閉じても処理は続き、結果は通知でお知らせします。閉じますか。");
        else ctx.showGitHub = false;
    }
    if (!shown)
    {
        ImGui::End();
        return;
    }
    if (host.root.empty() || !g)
    {
        ImGui::TextDisabled("プロジェクトを開くと使えます");
        ImGui::End();
        return;
    }
    State& s = *g;

    if (s.envFeed.Due())
        StartEnv(host.root);
    OpBanner(host);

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

void Shutdown() { g.reset(); g_retired.clear(); }

} // namespace GitHubPanel
} // namespace dx12e
