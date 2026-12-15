// ===========================================================================
// MCP: Git / GitHub（状態・ブランチ・マージ・コミット・プッシュ）と、長い操作のジョブ基盤
// ---------------------------------------------------------------------------
// Application.cpp から機械分割した実装 TU。分割の全体像は ApplicationInternal.h。
//
// ★これらは「プロジェクトフォルダの git リポジトリ」に対する操作で、エンジンの状態は
//   一切変えない。エディタの Git 窓が押しているのと同じ GitIntegration / gitops を呼ぶだけなので、
//   UI からやったのと結果が食い違うことはない。
//
// ★M-4（長い操作）の方式: GUI と同じ Git ワーカー（Application::RunGitAsync）で走らせ、完了時に遅延応答を送る。
//   ・メインスレッドで git / gh を同期実行しない（プロセス起動はワーカー）。
//   ・排他は GUI と共通（Sub<GitState>().gitOpRunning / GitHubPanel::WriteBusy）＝同じ作業ツリーを二重に書き換えない。
//   ・作業ツリーを変える操作は RunGitAsync(treeChange=true) の経路＝保存点の自動作成・未保存シーンの保存・
//     完了後のシーン読み直し（UpdateGitSceneSync）が GUI と同じ。
//   ・background:true なら即 {started, opId} を返し、git_op_status で進捗と結果を読む。git_op_cancel で止められる。
//   ・追加の method は ApplicationMcpGitOps.cpp。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/mcp/McpRegistrar.h"
#include "core/sub/GitState.h"
#include "core/sub/ProjectState.h"
#include "core/sub/McpJobState.h"
#include "core/sub/McpIoState.h"
#include "core/AppAccess.h"   // ProtectHumanEditsOrSave（人の未保存の編集を上書きせず退避する）
#include "core/mcp/McpGitCommon.h"
#include "editor/EditorContext.h"
#include "editor/panels/GitHubPanel.h"   // WriteBusy

#include "project/GitCheckpoint.h"
#include "project/GitIntegration.h"
#include "project/GitOps.h"

#include <chrono>

namespace dx12e
{
using namespace appdetail;

namespace
{

// ジョブ 1 本のエンジン側の上限（TS 側は 700 秒 = これ + 余裕 100 秒）
constexpr int kMcpGitJobTimeoutMs = 600000;

std::int64_t NowUnix()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// 変更が見つかったパスの一覧（git diff --name-status -z の出力）
nlohmann::json DiffNames(const std::string& root, const std::vector<std::string>& args, const GitRunOptions& opt)
{
    const GitResult r = GitIntegration::RunGitArgs(root, args, opt);
    return r.ok() ? NameStatusJson(gitops::ParseNameStatusZ(r.out)) : nlohmann::json::array();
}

// dryRun の結果の共通部分。wouldChange: [{path,status}]。sceneRel のシーンに触れるなら sceneWouldReload。
void FillDry(nlohmann::json& d, const nlohmann::json& wouldChange, const std::string& sceneRel, const std::string& note = {})
{
    bool reload = false;
    for (const auto& e : wouldChange)
        if (PathTouchesScene(e.value("path", std::string()), sceneRel)) { reload = true; break; }
    d["dryRun"]           = true;
    d["executed"]         = false;
    d["wouldChange"]      = wouldChange;
    d["sceneWouldReload"] = reload;
    if (!note.empty()) d["note"] = note;
}

GitResult Done(bool ok = true, const std::string& out = {})
{
    GitResult r;
    r.exitCode = ok ? 0 : 1;
    r.output   = out;
    return r;
}

void RequireBranchName(const std::string& name)
{
    if (!GitIntegration::IsValidBranchName(name))
        throw McpError(McpErr::InvalidParam, "invalid branch name: " + name, "空白や ~ ^ : ? * [ \\ .. は git が受け付けない。git_branches で名前を確かめる");
}

} // namespace

// 作業ツリーを書き換える操作の前処理（1-E）。未保存のシーンをディスクへ出してから git に渡す。
// 操作の後は Sub<GitState>().sceneCheckPending を立て、次のフレームで「シーンがディスク上で変わったか」を確かめて読み直す。
void Application::McpGitBeforeTreeChange()
{
    McpGitRefuseWhileGuiBusy();
    if (m_engineMode != EngineMode::Editor)
    {
        McpError e(McpErr::ModeConflict, "cannot change the working tree while playing", "Play を止めてから実行すること");
        e.name  = "E_MODE_CONFLICT";
        e.cause = "Play 中は作業ツリー（シーンのファイル）を書き換える Git 操作を受け付けない";
        e.fix.push_back(MakeMcpFix("stop", nlohmann::json::object(), "Play を止めてから、同じ呼び出しを撃ち直す"));
        throw e;
    }
    // シーン変更の確認モーダルが出ている間は、人の選択を待つ（ここで保存・操作を進めない）
    if (Sub<GitState>().sceneChangeModal)
    {
        McpError e(McpErr::ModeConflict, "the scene-changed-on-disk dialog is open in the editor",
                   "エディタ側で人が「読み直す / 自分の版を残す」を選んでから撃ち直すこと");
        e.name = "E_SCENE_CONFLICT";
        e.fix.push_back(GitAskHumanFix("シーンがディスク上で変わった確認が出ています。「読み直す」か「自分の版を残す」を選んでください", "人の選択待ち"));
        throw e;
    }
    // 未保存のシーンは SaveSceneForMcp を直接叩かず、人の編集の保護（退避）を通す。
    //   人の未保存の編集があれば本体へ上書きせず退避、MCP 由来の変更だけなら本体へ保存する。
    if (m_editorCtx && m_scene && m_editorCtx->IsSceneDirty() && !m_editorCtx->currentScenePath.empty())
    {
        if (!AppAccess::ProtectHumanEditsOrSave(*this, EditorContext::DiscardReason::None))
        {
            std::string why, name;
            if (McpSceneSaveBlocked(why, name))
            {
                McpError e(McpErr::ModeConflict, why, "エディタ側で人が確認を選ぶか、open_scene で読み直してから撃ち直すこと");
                e.name = name;
                throw e;
            }
            throw McpError(McpErr::FileIo, "could not save the open scene before the git operation",
                           "シーンの保存先に書き込めるか確認すること（dx12_save_scene で保存を試せる）");
        }
    }
}

// エディタの Git 窓 / 別の MCP の Git 操作が実行している間は触らない（同じ作業ツリーを二重に書き換えない）。
void Application::McpGitRefuseWhileGuiBusy()
{
    if (Sub<McpJobState>().gitJob.active)
    {
        McpError e(McpErr::ModeConflict, "another MCP git operation is running (" + Sub<McpJobState>().gitJob.method + ", " + Sub<McpJobState>().gitJob.opId + ")",
                   "git_op_status で終わるのを待つか、git_op_cancel で止めてから撃ち直すこと");
        e.name  = "E_GIT_BUSY";
        e.cause = "Git の操作は同時に 1 本だけ（作業ツリーを二重に書き換えないため）";
        e.fix.push_back(MakeMcpFix("git_op_status", nlohmann::json::object(), "実行中の操作の進み具合を読む"));
        throw e;
    }
    if (!Sub<GitState>().gitOpRunning && !GitHubPanel::WriteBusy()) return;   // GitHub 窓の書き込み中も同じ排他
    McpError e(McpErr::ModeConflict, "a git operation is running in the editor (Git window)",
               "Git 窓の操作が終わってから撃ち直すこと（Git 窓の「キャンセル」で止めることもできる）");
    e.name  = "E_GIT_BUSY";
    e.cause = "エディタの Git 窓が操作を実行中";
    e.fix.push_back(MakeMcpFix("git_op_status", nlohmann::json::object(), "実行中の操作の名前と進み具合を読む"));
    throw e;
}

// ---- ジョブ基盤（M-4）----
void Application::McpGitStart(const McpGitJobSpec& spec, const nlohmann::json& params, nlohmann::json& resp,
                              McpDeferred& deferred, bool& isDeferred)
{
    using json = nlohmann::json;
    const bool background = params.value("background", false);
    const bool dry        = params.value("dryRun", false);
    const bool tree       = spec.treeChange && !dry;
    if (tree) McpGitBeforeTreeChange();   // Play 中は拒否 / 未保存のシーンを保存 / GUI・別ジョブの排他
    else      McpGitRefuseWhileGuiBusy();

    const std::string root = Sub<ProjectState>().projectInfo.rootDir;
    // MCP のジョブは専用の取り消しフラグ（Sub<McpJobState>().gitCancel）を見る。GUI の操作（Sub<GitState>().gitCancel）とは分ける
    // （git_op_cancel が Git 窓の操作まで止めないため）。Git 窓の「キャンセル」はジョブ中なら両方を立てる。
    Sub<McpJobState>().gitCancel.store(false);
    GitRunOptions opt = spec.network ? GitNetOptions() : GitIntegration::TreeChangeOptions(&Sub<McpJobState>().gitCancel);
    opt.cancel = &Sub<McpJobState>().gitCancel;
    // エンジン側の上限（TS 側のタイムアウト 700 秒より短い 600 秒）。止めるのは git_op_cancel / Git 窓のキャンセル
    opt.timeoutMs = kMcpGitJobTimeoutMs;

    auto data = std::make_shared<json>(json::object());
    const std::int64_t startUnix = NowUnix();
    auto task = spec.task;
    auto wrapped = [task, data, root, opt, tree, startUnix]() -> GitResult
    {
        McpTreeSnap before;
        std::string branchBefore;
        if (tree) { before = TakeTreeSnap(root); branchBefore = GitIntegration::CurrentBranch(root); }
        GitResult r;
        try { r = task(*data, opt); }
        catch (const McpError& me)
        {
            // ワーカー内で構造化エラーが投げられた（gh の対象リポジトリが決められない等）→ メインで同じエラーとして返す
            r.exitCode = 1;
            r.output = me.what();
            SetTaskError(*data, me.name.empty() ? "E_GIT_FAILED" : me.name.c_str(), me.code, me.what(), me.hint, me.cause, me.fix, me.details);
        }
        catch (const std::exception& ex) { r.exitCode = 1; r.output = std::string("internal error: ") + ex.what(); }
        if (tree)
        {
            const McpTreeSnap after = TakeTreeSnap(root);
            (*data)["changedFiles"] = ChangedFilesBetween(root, before, after);
            // 操作の直前に RunGitAsync が作った保存点（変更が無ければ作られない）
            json cp = nullptr;
            const auto cps = gitcheckpoint::List(root, branchBefore, 3);
            const gitcheckpoint::Info* best = nullptr;
            for (const auto& c : cps)
                if (c.time >= startUnix - 5 && (!best || c.time > best->time)) best = &c;
            if (best) cp = {{"ref", best->ref}, {"commit", best->commit}, {"reason", best->reason}, {"time", best->time}};
            (*data)["checkpoint"] = cp;
        }
        (*data)["_exit"]   = r.exitCode;
        (*data)["_output"] = r.output;
        json large = json::array();
        for (const GitLargeFile& f : r.largeBlocked) large.push_back({{"path", f.path}, {"size", f.size}});
        (*data)["_large"] = large;
        return r;
    };

    if (!RunGitAsync(spec.label, std::move(wrapped), false, tree))
    {
        McpError e(McpErr::ModeConflict, "the git operation could not be started (another operation is running, or the scene could not be saved)",
                   "git_op_status で実行中の操作を確かめ、終わってから撃ち直すこと");
        e.name = "E_GIT_BUSY";
        e.fix.push_back(MakeMcpFix("git_op_status", json::object(), "実行中の操作を確かめる"));
        throw e;
    }

    Sub<McpJobState>().gitJob = McpGitJob{};
    McpGitJob& j = Sub<McpJobState>().gitJob;
    j.active      = true;
    j.background  = background;
    j.opId        = "git-" + std::to_string(++Sub<McpJobState>().gitSeq);
    j.method      = spec.method;
    j.label       = spec.label;
    j.treeChange  = tree;
    j.network     = spec.network;
    j.startedAt   = std::chrono::steady_clock::now();
    j.startedUnix = startUnix;
    j.data        = data;
    j.finish      = spec.finish;
    j.genBefore   = m_sceneGeneration;

    if (background)
    {
        resp["ok"] = true;
        resp["result"] = {{"started", true}, {"opId", j.opId}, {"method", j.method}, {"label", j.label},
                          {"note", "git_op_status {opId} で進み具合と結果を読む。git_op_cancel で止められる"}};
        return;
    }
    j.reply    = deferred;
    isDeferred = true;
}

// 毎フレーム（UpdateGitOp の直後）。ワーカーが終わったジョブの応答を送る。
void Application::ServiceMcpGitJob()
{
    using json = nlohmann::json;
    McpGitJob& j = Sub<McpJobState>().gitJob;
    if (!j.active) return;

    auto sendOk = [this, &j](json result, bool reloaded, const char* note)
    {
        result["opId"] = j.opId;
        if (j.treeChange)
        {
            result["sceneReloaded"]   = reloaded;
            result["sceneGeneration"] = m_sceneGeneration;
            if (note) result["sceneNote"] = note;
        }
        Sub<McpJobState>().gitLast = {{"opId", j.opId}, {"method", j.method}, {"ok", true}, {"finishedAt", NowUnix()}, {"result", result}};
        if (j.reply.client != 0) CompleteMcp(Sub<McpIoState>().bridge.get(), j.reply, std::move(result));
        j.active = false;
    };
    auto sendErr = [this, &j](const McpError& e)
    {
        json err = json::object();
        FillMcpErrorFields(err, e);
        Sub<McpJobState>().gitLast = {{"opId", j.opId}, {"method", j.method}, {"ok", false}, {"finishedAt", NowUnix()}, {"error", err}};
        if (j.reply.client != 0) SendMcp(Sub<McpIoState>().bridge.get(), j.reply, err);
        j.active = false;
    };

    if (!j.waitingReload)
    {
        if (Sub<GitState>().gitOpRunning) return;   // ワーカーがまだ動いている（UpdateGitOp が回収したフレームで false になる）
        json& d = *j.data;
        GitResult r;
        r.exitCode = d.value("_exit", -1);
        r.output   = d.value("_output", std::string());
        if (d.contains("_large"))
            for (const auto& f : d["_large"])
            {
                GitLargeFile lf;
                lf.path = f.value("path", std::string());
                lf.size = f.value("size", static_cast<std::uint64_t>(0));
                r.largeBlocked.push_back(lf);
            }

        json result = json::object();
        for (auto it = d.begin(); it != d.end(); ++it)
            if (it.key().empty() || it.key()[0] != '_') result[it.key()] = it.value();
        if (!result.contains("succeeded")) result["succeeded"] = r.ok();
        if (!result.contains("exitCode"))  result["exitCode"]  = r.exitCode;
        if (!result.contains("output"))    result["output"]    = r.output;
        result["method"] = j.method;

        try
        {
            if (j.finish) j.finish(result, r);
            if (d.contains("_mcpError")) throw TaskErrorToMcp(d["_mcpError"]);
            if (!r.ok() && !result.value("mergeInProgress", false))
            {
                McpError cls(0, "");
                if (d.contains("_ghKind") && ClassifyGhFailure(d["_ghKind"].get<int>(), r.output, j.method, cls)) throw cls;
                if (ClassifyGitFailure(r, j.method, cls)) throw cls;
                if (d.contains("_ghKind"))
                {
                    const bool notFound = d["_ghKind"].get<int>() == static_cast<int>(ghparse::GhErrorKind::NotFound);
                    McpError e(notFound ? McpErr::NotFound : McpErr::Internal, j.method + ": " + r.output,
                               notFound ? "番号・タグ・run id を一覧（gh_pr_list / gh_issue_list / gh_run_list / gh_release_list）で確かめること"
                                        : "gh の出力（message）を読んで原因を確かめること。通信の失敗なら少し待ってから撃ち直す");
                    throw e;
                }
                // 分類できない git の失敗も「成功した結果」には見せない（succeeded:false の ok 応答だと AI が読み落とす）
                std::string tail = r.output;
                if (tail.size() > 2000) tail = tail.substr(tail.size() - 2000);
                std::string firstLine = r.output.substr(0, r.output.find('\n'));
                if (firstLine.size() > 200) firstLine.resize(200);
                throw GitError("E_GIT_FAILED", McpErr::Internal, j.method + ": " + (firstLine.empty() ? std::string("git failed (exit ") + std::to_string(r.exitCode) + ")" : firstLine),
                               "details.output の git のメッセージを読んで原因を確かめること（git_status で今の状態を見る）",
                               "git が終了コード " + std::to_string(r.exitCode) + " で終わった",
                               {MakeMcpFix("git_status", json::object(), "状態を確かめる")},
                               json{{"exitCode", r.exitCode}, {"output", tail}});
            }
        }
        catch (const McpError& e)
        {
            sendErr(e);
            return;
        }

        const bool dryResult = result.value("dryRun", false);
        if (!j.treeChange || dryResult) { sendOk(std::move(result), false, nullptr); return; }
        // 作業ツリーが変わった: シーンの読み直し（UpdateGitSceneSync が pendingLoadPath を立てる）を待ってから応答する
        j.pending       = std::move(result);
        j.waitingReload = true;
        j.waitFrames    = 0;
        return;   // 次のフレームで判定（UpdateGitSceneSync の結果が出揃うのを 1 フレーム待つ）
    }

    ++j.waitFrames;
    const bool genChanged  = m_sceneGeneration != j.genBefore;
    const bool pendingLoad = m_editorCtx && (!m_editorCtx->pendingLoadPath.empty() || m_editorCtx->pendingNewScene);
    if (Sub<GitState>().sceneChangeModal)
    {
        sendOk(std::move(j.pending), false, "シーンがディスク上で変わった確認がエディタに出ている。人が選ぶと読み直される");
    }
    else if (genChanged)
    {
        sendOk(std::move(j.pending), true, nullptr);
    }
    else if (!pendingLoad && !Sub<GitState>().sceneCheckPending && j.waitFrames > 3)
    {
        sendOk(std::move(j.pending), false, nullptr);   // 開いているシーンのファイルは変わらなかった
    }
    else if (j.waitFrames > 900)
    {
        sendOk(std::move(j.pending), false, "シーンの読み直しが終わるのを待ちきれなかった。get_mode の sceneGeneration で確かめる");
    }
}

// ---- Git / GitHub ----
void McpRegistrar::RegisterGit(Application& app, McpContext& ctx)
{
    using json = nlohmann::json;
    using namespace mcpdata;

    app.McpDefine("git_status", "", MCP_REG_HANDLER
        {
            // 今のブランチ / リモート / 変更ファイル / マージ中かどうかを 1 回で返す。
            // ★何かする前にこれを読めば、「未コミットの変更があるのに merge を撃つ」
            //   のような失敗する操作を事前に避けられる。
            const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);

            // Git 窓が開いていて GitStatusService が最新を保っているときは、そのスナップショットをそのまま返す
            // （git を起動しない＝Git 窓の表示と食い違わない）。無いとき・窓が閉じて古くなりうるときは 1 回だけ取る。
            //   optionalLocks=false: status が index を書き直そうとして、GUI や他の git と index.lock を取り合わないようにする。
            gitparse::GitStatusSnapshot snapData;
            GitRepoState                rs = GitRepoState::None;
            LfsInfo                     lfs;
            std::string                 remoteUrl;
            bool                        fromService = false;
            if (app.Sub<GitState>().gitWinSeen)
            {
                GitSnapshot svcSnap;
                if (app.Sub<GitState>().gitSvc.PeekSnapshot(svcSnap) && svcSnap.isRepo && svcSnap.full && svcSnap.statusError.empty())
                {
                    snapData = svcSnap.status; rs = svcSnap.repoState; lfs = svcSnap.lfs; remoteUrl = svcSnap.remoteUrl;
                    fromService = true;
                }
            }
            if (!fromService)
            {
                // status は 1 回の起動で、ブランチ・upstream・ahead/behind・変更・競合をまとめて取る。
                const GitStatusResult st = GitIntegration::QueryStatus(root, /*optionalLocks=*/false);
                if (!st.ok)
                    throw McpError(McpErr::Internal, "git status failed: " + st.error,
                                   "リポジトリが壊れているか、別の git が index をロックしている可能性がある。少し待ってから再実行すること");
                snapData  = st.snap;
                rs        = GitIntegration::GetRepoState(root);
                lfs       = GitIntegration::GetLfsInfo(root);
                remoteUrl = GitIntegration::RemoteUrl(root);
            }

            json files = json::array();
            for (const auto& e : snapData.entries)
                files.push_back({{"path", e.path},
                                 {"status", std::string(1, e.uiStatus)},
                                 {"staged", e.staged}});

            const char* repoState = rs == GitRepoState::Merging ? "merging"
                                  : rs == GitRepoState::Rebasing ? "rebasing"
                                  : rs == GitRepoState::CherryPicking ? "cherry-picking"
                                  : rs == GitRepoState::Reverting ? "reverting" : "none";

            json conflicts = json::array();
            for (const std::string& p : snapData.conflicts) conflicts.push_back(p);
            json lfsPatterns = json::array();
            for (const std::string& p : lfs.trackedPatterns) lfsPatterns.push_back(p);

            // ahead/behind は upstream があって数えられたときだけ数値、無ければ null
            const auto& br = snapData.branch;
            resp["ok"] = true;
            resp["result"] = {
                {"branch",          br.head},
                {"detached",        br.detached},
                {"upstream",        br.hasUpstream ? json(br.upstream) : json(nullptr)},
                {"ahead",           br.hasAheadBehind ? json(br.ahead) : json(nullptr)},
                {"behind",          br.hasAheadBehind ? json(br.behind) : json(nullptr)},
                {"remoteUrl",       remoteUrl},
                {"changedFiles",    files},
                {"mergeInProgress", rs == GitRepoState::Merging},
                {"repoState",       repoState},
                {"conflicts",       conflicts},
                // gh の問い合わせは遅いので 10 分キャッシュ。メインスレッドでは待たず、未取得なら空で返して裏で取る
                // （次に呼ぶと入っている。ログイン直後などは Git 窓の操作で更新される）
                {"githubUser",      GitIntegration::GitHubUserPeek()},
                {"lfs",             {{"installed", lfs.installed},
                                     {"repoUsesLfs", lfs.repoUsesLfs},
                                     {"hooksInstalled", lfs.hooksInstalled},
                                     {"trackedPatterns", lfsPatterns}}},
                // 退避（stash）と保存点（checkpoint）の件数。中身は git_stash_list / git_checkpoint_list
                {"stashCount",      gitops::StashList(root).size()},
                {"checkpointCount", gitcheckpoint::List(root, "", 0).size()},
                {"opRunning",       app.Sub<GitState>().gitOpRunning || app.Sub<McpJobState>().gitJob.active},
            };
        });

    app.McpDefine("git_branches", "", MCP_REG_HANDLER
        {
            // ローカルブランチ一覧と、今いるブランチ。
            const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
            const std::string cur  = GitIntegration::CurrentBranch(root);

            // local=true: ローカルにある / remoteOnly=true: リモート（origin）にしか無い（merge には origin/名前 が使われる）
            json list = json::array();
            for (const gitparse::GitBranchRef& b : GitIntegration::ListBranchRefs(root))
                list.push_back({{"name", b.name}, {"current", b.name == cur},
                                {"local", b.local}, {"remoteOnly", !b.local && b.remote}});

            resp["ok"] = true;
            resp["result"] = {{"current", cur}, {"branches", list}};
        });

    app.McpDefine("git_checkout", "background:bool,create:bool,dryRun:bool,name:string", MCP_REG_HANDLER
        {
            // ブランチを切り替える。create=true なら新規作成して切り替える。
            // ★エディタで開いているシーンのファイルが切り替えで消える/変わることがある。完了時に sceneReloaded / changedFiles で分かる。
            const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
            const std::string name = params.value("name", std::string());
            RequireBranchName(name);
            const bool create = params.value("create", false);
            const bool dry    = params.value("dryRun", false);
            const std::string sceneRel = SceneRelOf(app.m_editorCtx ? app.m_editorCtx->currentScenePath : std::string(), app.Sub<ProjectState>().projectInfo.rootDir);

            McpGitJobSpec s;
            s.method     = method;
            s.label      = create ? "MCP: ブランチ作成" : "MCP: ブランチ切り替え";
            s.treeChange = !create;
            s.task = [root, name, create, dry, sceneRel](json& d, const GitRunOptions& opt) -> GitResult
            {
                if (dry)
                {
                    const std::string target = create ? "HEAD" : GitIntegration::ResolveMergeRef(root, name);
                    FillDry(d, create ? json::array() : DiffNames(root, {"diff", "--name-status", "-z", "-M", "HEAD", target.empty() ? name : target}, opt),
                            sceneRel, create ? "新しいブランチを作って切り替える（ファイルは変わらない）" : "");
                    d["branch"] = GitIntegration::CurrentBranch(root);
                    return Done();
                }
                const GitResult r = create ? GitIntegration::CreateBranch(root, name, opt) : GitIntegration::CheckoutBranch(root, name, opt);
                d["branch"]  = GitIntegration::CurrentBranch(root);
                d["created"] = create;
                return r;
            };
            app.McpGitStart(s, params, resp, deferred, isDeferred);
        });

    app.McpDefine("git_merge", "background:bool,dryRun:bool,name:string,noFastForward:bool", MCP_REG_HANDLER
        {
            // name を「今いるブランチ」へ取り込む（エディタの Git 窓のマージと同じ）。
            // ★コンフリクトしたら succeeded=false・mergeInProgress=true・conflicts[] で返る（エラーにはしない）。
            //   その状態のまま作業ツリーは止まっているので、直す → git_commit で完了、または git_merge_abort で取り消す。
            const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
            const std::string name = params.value("name", std::string());
            const std::string cur  = GitIntegration::CurrentBranch(root);
            if (name.empty())
                throw McpError(McpErr::InvalidParam, "missing name (branch to merge from)", "git_branches で取り込み元の候補を確認すること");
            if (name == cur)
                throw McpError(McpErr::InvalidParam, "cannot merge a branch into itself: " + name, "git_branches で取り込み元の候補を確認すること");
            const bool noff = params.value("noFastForward", true);
            const bool dry  = params.value("dryRun", false);
            const std::string sceneRel = SceneRelOf(app.m_editorCtx ? app.m_editorCtx->currentScenePath : std::string(), app.Sub<ProjectState>().projectInfo.rootDir);

            McpGitJobSpec s;
            s.method     = method;
            s.label      = "MCP: マージ";
            s.treeChange = true;
            s.task = [root, name, cur, noff, dry, sceneRel](json& d, const GitRunOptions& opt) -> GitResult
            {
                if (dry)
                {
                    const std::string ref = GitIntegration::ResolveMergeRef(root, name);
                    FillDry(d, DiffNames(root, {"diff", "--name-status", "-z", "-M", "HEAD..." + (ref.empty() ? name : ref)}, opt), sceneRel);
                    d["commitsToMerge"] = GitIntegration::CommitsToMerge(root, ref.empty() ? name : ref);
                    d["mergedFrom"] = name;
                    d["into"] = cur;
                    return Done();
                }
                // 未コミットの変更があると git が merge を拒否することがある。撃つ前に理由を返す（追跡されていないファイルだけなら通る）
                const GitStatusResult before = GitIntegration::QueryStatus(root, /*optionalLocks=*/false);
                if (before.ok && GitIntegration::GetRepoState(root) != GitRepoState::Merging)
                {
                    for (const auto& e : before.snap.entries)
                        if (e.kind != gitparse::StatusKind::Untracked)
                            return Done(false, "error: your local changes would be overwritten by merge (uncommitted tracked change: " + e.path + ")");
                }
                const GitResult r = GitIntegration::Merge(root, name, noff, opt);
                json conflicts = json::array();
                for (const std::string& p : GitIntegration::ConflictedFiles(root)) conflicts.push_back(p);
                d["mergedFrom"]      = name;
                d["into"]            = cur;
                d["mergeInProgress"] = GitIntegration::IsMergeInProgress(root);
                d["conflicts"]       = conflicts;
                if (!conflicts.empty())
                    d["fix"] = json::array({{{"tool", "git_scene_conflicts"}, {"args", json::object()}, {"why", "シーンの競合は項目ごとに選べる"}},
                                            {{"tool", "git_merge_abort"}, {"args", json::object()}, {"why", "解決をやめて始める前へ戻す"}}});
                return r;
            };
            app.McpGitStart(s, params, resp, deferred, isDeferred);
        });

    app.McpDefine("git_merge_abort", "", MCP_REG_HANDLER
        {
            // 進行中のマージを取り消して、始める前の作業ツリーへ戻す。
            const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
            app.McpGitStart(McpGitJobSpec{method, "MCP: マージを中止", true, false,
                [root](json& d, const GitRunOptions& opt) -> GitResult
                {
                    if (!GitIntegration::IsMergeInProgress(root))
                        return Done(false, "fatal: there is no merge to abort (no merge in progress)");
                    const GitResult r = GitIntegration::AbortMerge(root, opt);
                    d["mergeInProgress"] = GitIntegration::IsMergeInProgress(root);
                    return r;
                }, nullptr}, params, resp, deferred, isDeferred);
        });

    app.McpDefine("git_commit", "background:bool,dryRun:bool,message:string,stagedOnly:bool", MCP_REG_HANDLER
        {
            // 変更をコミットする。既定は全部ステージして（git add -A）コミット。stagedOnly:true ならステージ済みのものだけ。
            // ★マージのコンフリクトを解消した後の「マージを終わらせるコミット」もこれ。
            const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
            const std::string msg  = params.value("message", std::string());
            const bool stagedOnly  = params.value("stagedOnly", false);
            const bool dry         = params.value("dryRun", false);
            if (msg.empty() && !dry)
                throw McpError(McpErr::InvalidParam, "commit message must not be empty",
                    "message に 1 行目が要約のコミットメッセージを渡す（例: \"feat: 2 面の敵配置を調整\"）。git_commit_suggest で案を作れる");
            const std::string sceneRel = SceneRelOf(app.m_editorCtx ? app.m_editorCtx->currentScenePath : std::string(), app.Sub<ProjectState>().projectInfo.rootDir);

            McpGitJobSpec s;
            s.method     = method;
            s.label      = "MCP: コミット";
            s.treeChange = true;
            s.task = [root, msg, stagedOnly, dry, sceneRel](json& d, const GitRunOptions& opt) -> GitResult
            {
                // 解消し残したコンフリクトがあるままコミットさせない（競合マーカー入りのファイルが入るだけ）
                const std::vector<std::string> unresolved = GitIntegration::ConflictedFiles(root);
                if (!unresolved.empty())
                {
                    SetTaskError(d, "E_SCENE_CONFLICT", McpErr::ModeConflict,
                                 "unresolved conflicts remain (" + std::to_string(unresolved.size()) + " files)",
                                 "git_status の conflicts を読んで直してから撃ち直すこと。シーンの競合は git_scene_conflicts / git_scene_resolve",
                                 "未解決の競合ファイルがある",
                                 {MakeMcpFix("git_scene_conflicts", json::object(), "シーンの競合を項目ごとに見る"),
                                  MakeMcpFix("git_status", json::object(), "競合ファイルの一覧")},
                                 json{{"conflicts", unresolved}});
                    return Done(false);
                }
                if (dry)
                {
                    const GitStatusResult st = GitIntegration::QueryStatus(root, false);
                    json would = json::array();
                    if (st.ok)
                        for (const auto& e : st.snap.entries)
                            if (!stagedOnly || e.staged) would.push_back({{"path", e.path}, {"status", std::string(1, e.uiStatus)}});
                    FillDry(d, would, sceneRel, stagedOnly ? "ステージ済みのファイルだけがコミットされる" : "すべての変更がステージされてコミットされる");
                    json large = json::array();
                    std::vector<GitLargeFile> blocked, warned;
                    if (st.ok) GitIntegration::FindLargeFiles(root, st.snap, blocked, warned);
                    for (const auto& f : blocked) large.push_back({{"path", f.path}, {"size", f.size}});
                    d["wouldBeBlockedByLargeFile"] = large;
                    d["messageLength"] = msg.size();
                    return Done();
                }
                GitIntegration::EnsureIdentity(root);   // user.name/email 未設定の新規マシン救済
                const GitResult cr = stagedOnly ? gitops::CommitStaged(root, msg, opt) : GitIntegration::CommitAll(root, msg, false, opt);
                d["branch"] = GitIntegration::CurrentBranch(root);
                if (cr.ok())
                {
                    const GitResult h = GitIntegration::RunGitArgs(root, {"rev-parse", "HEAD"});
                    if (h.ok()) { std::string sha = h.out; while (!sha.empty() && std::isspace(static_cast<unsigned char>(sha.back()))) sha.pop_back(); d["commit"] = sha; }
                }
                return cr;
            };
            app.McpGitStart(s, params, resp, deferred, isDeferred);
        });

    app.McpDefine("git_push", "background:bool", MCP_REG_HANDLER
        {
            // 今のブランチをリモートへ送る（origin と今のブランチ名を明示して -u で送る。remote.*.push の設定に任せない＝refs/uno を送らない）。
            // ★これは【外向き】の操作。押した内容は他人から見える場所へ出る。force push は無い。
            const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
            McpGitJobSpec s;
            s.method  = method;
            s.label   = "MCP: プッシュ";
            s.network = true;
            s.task = [root](json& d, const GitRunOptions& opt) -> GitResult
            {
                if (GitIntegration::RemoteUrl(root).empty())
                    return Done(false, "fatal: no such remote 'origin' (no remote repository specified)");
                const std::string branch = GitIntegration::CurrentBranch(root);
                if (branch.empty())
                {
                    SetTaskError(d, "E_MODE_CONFLICT", McpErr::ModeConflict, "HEAD is detached; there is no branch to push",
                                 "git_branches でブランチを選んで git_checkout してから撃ち直すこと", "切り離された HEAD は push できない",
                                 {MakeMcpFix("git_branches", json::object(), "切り替え先のブランチを選ぶ")});
                    return Done(false);
                }
                const std::string leak = gitcheckpoint::PushLeakRisk(root);
                const GitResult pr = GitIntegration::Push(root, /*setUpstream=*/true, opt);   // 内部で `-u -- origin <branch>` と明示する
                using gitparse::PushErrorKind;
                const PushErrorKind kind = pr.ok() ? PushErrorKind::None : gitparse::ClassifyPushError(pr.output);
                const char* kindName = kind == PushErrorKind::NonFastForward ? "non-fast-forward"
                                     : kind == PushErrorKind::LargeFile      ? "large-file"
                                     : kind == PushErrorKind::Auth           ? "auth"
                                     : kind == PushErrorKind::NoUpstream     ? "no-upstream"
                                     : kind == PushErrorKind::Network        ? "network"
                                     : kind == PushErrorKind::Other          ? "other" : "none";
                d["branch"]    = branch;
                d["errorKind"] = kindName;
                d["pushed"]    = pr.ok();
                if (!leak.empty()) d["warning"] = leak;
                return pr;
            };
            app.McpGitStart(s, params, resp, deferred, isDeferred);
        });

    app.McpDefine("git_pull", "background:bool,dryRun:bool", MCP_REG_HANDLER
        {
            // リモートの変更を取り込む。コンフリクトしたら merge と同じ形（conflicts[] と mergeInProgress:true）で返る。
            const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
            const bool dry = params.value("dryRun", false);
            const std::string sceneRel = SceneRelOf(app.m_editorCtx ? app.m_editorCtx->currentScenePath : std::string(), app.Sub<ProjectState>().projectInfo.rootDir);
            McpGitJobSpec s;
            s.method     = method;
            s.label      = "MCP: プル";
            s.treeChange = true;
            s.network    = true;
            s.task = [root, dry, sceneRel](json& d, const GitRunOptions& opt) -> GitResult
            {
                if (dry)
                {
                    // 最後に取得した状態（git_fetch 済みの分）との差。ネットワークには出ない
                    json would = DiffNames(root, {"diff", "--name-status", "-z", "-M", "HEAD...@{u}"}, GitIntegration::TreeChangeOptions());
                    FillDry(d, would, sceneRel, "最後の git_fetch までの状態との差。最新との差は git_fetch してから確かめる");
                    return Done();
                }
                const GitResult r = GitIntegration::Pull(root, opt);
                json conflicts = json::array();
                for (const std::string& p : GitIntegration::ConflictedFiles(root)) conflicts.push_back(p);
                d["mergeInProgress"] = GitIntegration::IsMergeInProgress(root);
                d["conflicts"]       = conflicts;
                if (!conflicts.empty())
                    d["fix"] = json::array({{{"tool", "git_scene_conflicts"}, {"args", json::object()}, {"why", "シーンの競合は項目ごとに選べる"}},
                                            {{"tool", "git_merge_abort"}, {"args", json::object()}, {"why", "取り込みをやめて始める前へ戻す"}}});
                return r;
            };
            app.McpGitStart(s, params, resp, deferred, isDeferred);
        });

    app.McpDefine("git_fetch", "background:bool", MCP_REG_HANDLER
        {
            // リモートの最新を取ってくるだけ（作業ツリーは変えない）。
            const std::string root = RequireRepoRoot(app.Sub<ProjectState>().projectInfo.rootDir);
            McpGitJobSpec s;
            s.method  = method;
            s.label   = "MCP: フェッチ";
            s.network = true;
            s.task = [root](json& d, const GitRunOptions& opt) -> GitResult
            {
                const GitResult r = GitIntegration::Fetch(root, opt);
                if (r.ok())
                {
                    const GitStatusResult st = GitIntegration::QueryStatus(root, false);
                    if (st.ok && st.snap.branch.hasAheadBehind) { d["ahead"] = st.snap.branch.ahead; d["behind"] = st.snap.branch.behind; }
                }
                return r;
            };
            app.McpGitStart(s, params, resp, deferred, isDeferred);
        });

    // ---- 進み具合・キャンセル（読み取り / ランタイム）----
    {
        McpMeta m = GitM("git_op_status", "Git / GitHub 操作の進み具合と結果を読む（background:true で始めた操作の結果もここ）。実行中の操作名・経過秒・進捗の行・キャンセルできるか・直近に終わった操作の結果。",
                         "git op status 進捗 progress 実行中 background バックグラウンド 結果", McpEffect::Read, 60000, false, false,
                         {P("opId", "string", false, nullptr, nullptr, nullptr, nullptr, "知りたい操作の id（background の応答の opId）。省略は実行中 / 直近の操作")});
        m.next = {{"git_op_cancel", "実行中の操作を止める"}};
        app.McpDefine("git_op_status", McpMeta(m), MCP_REG_HANDLER
            {
                const McpGitJob& j = app.Sub<McpJobState>().gitJob;
                const std::string want = params.value("opId", std::string());
                std::string progress;
                { std::lock_guard<std::mutex> lk(app.Sub<GitState>().gitProgMutex); progress = app.Sub<GitState>().gitProgress; }
                json r = {{"running", app.Sub<GitState>().gitOpRunning || j.active},
                          {"guiOperation", app.Sub<GitState>().gitOpRunning && !j.active},
                          {"label", app.Sub<GitState>().gitOpRunning ? app.Sub<GitState>().gitOpLabel : std::string()},
                          {"progress", progress},
                          {"cancellable", app.Sub<GitState>().gitOpCancellable}};
                if (j.active)
                {
                    r["opId"]       = j.opId;
                    r["method"]     = j.method;
                    r["elapsedSec"] = std::chrono::duration<double>(std::chrono::steady_clock::now() - j.startedAt).count();
                    r["waitingForSceneReload"] = j.waitingReload;
                }
                if (!app.Sub<McpJobState>().gitLast.is_null() && (want.empty() || app.Sub<McpJobState>().gitLast.value("opId", std::string()) == want))
                    r["last"] = app.Sub<McpJobState>().gitLast;
                else if (!want.empty() && !(j.active && j.opId == want))
                {
                    McpError e(McpErr::NotFound, "no such git operation: " + want, "opId は background:true の応答に入っている。直近の 1 件しか覚えていない");
                    e.name = "E_NOT_FOUND";
                    throw e;
                }
                resp["ok"] = true;
                resp["result"] = std::move(r);
            });

        McpMeta c = GitM("git_op_cancel", "実行中の MCP の Git / GitHub 操作を止める（push / pull / fetch などネットワーク操作。止めた操作は E_CANCELLED で終わる）。止めた後は git_status で状態を確かめる。",
                         "git cancel キャンセル 中止 止める abort", McpEffect::Runtime, 60000, false, false,
                         {P("opId", "string", false, nullptr, nullptr, nullptr, nullptr, "止める操作の id。省略は実行中の操作")});
        app.McpDefine("git_op_cancel", McpMeta(c), MCP_REG_HANDLER
            {
                const std::string want = params.value("opId", std::string());
                if (!app.Sub<McpJobState>().gitJob.active || (!want.empty() && want != app.Sub<McpJobState>().gitJob.opId))
                {
                    McpError e(McpErr::NotFound, "no running MCP git operation", "git_op_status で実行中の操作を確かめる");
                    e.name = "E_NOT_FOUND";
                    throw e;
                }
                // 作業スレッドが動いている間だけ取り消しを立てる。完了済みでシーンの読み直し待ちなら「すでに終了」
                if (app.Sub<McpJobState>().gitJob.waitingReload || !app.Sub<GitState>().gitOpRunning)
                {
                    resp["ok"] = true;
                    resp["result"] = {{"cancelRequested", false}, {"alreadyFinished", true}, {"opId", app.Sub<McpJobState>().gitJob.opId}, {"method", app.Sub<McpJobState>().gitJob.method},
                                      {"note", "操作はすでに終わっている（結果は git_op_status か元の呼び出しの応答）"}};
                    return;
                }
                app.Sub<McpJobState>().gitCancel.store(true);
                resp["ok"] = true;
                resp["result"] = {{"cancelRequested", true}, {"opId", app.Sub<McpJobState>().gitJob.opId}, {"method", app.Sub<McpJobState>().gitJob.method},
                                  {"note", "止まるまで少しかかる。結果は git_op_status か元の呼び出しの応答（E_CANCELLED）で分かる"}};
            });
    }
}

} // namespace dx12e
