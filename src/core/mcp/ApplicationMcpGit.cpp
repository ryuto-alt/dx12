// ===========================================================================
// MCP: Git / GitHub（状態・ブランチ・マージ・コミット・プッシュ）
// ---------------------------------------------------------------------------
// Application.cpp から機械分割した実装 TU。分割の全体像は ApplicationInternal.h。
// method の足し方は本ファイル内 McpDefine の並びに倣う（作法は ApplicationInternal.h の
// DX12E_MCP_HANDLER 付近）。
//
// ★これらは「プロジェクトフォルダの git リポジトリ」に対する操作で、エンジンの状態は
//   一切変えない。エディタの Git 窓が押しているのと同じ GitIntegration を呼ぶだけなので、
//   UI からやったのと結果が食い違うことはない。
//
// ★git のプロセス起動はどれも数十 ms かかる。MCP は同期応答なので、ここでは
//   「呼ばれた回数ぶんだけ起動する」＝毎フレーム走る類のものは 1 つも無い、で問題ない。
//
// ★外向きの操作（push / リモートへ出るもの）は AI が勝手に撃てる場所なので、
//   何をしたかが必ず result に残るようにしている（output に git の生出力をそのまま入れる）。
// ===========================================================================
#include "core/ApplicationInternal.h"

#include "project/GitIntegration.h"

namespace dx12e
{
using namespace appdetail;

namespace
{

// プロジェクトのルート（= git の作業ツリー）。開いていなければ MCP エラー。
// ここを 1 本にしておけば、各ハンドラは「リポジトリがある前提」で書ける。
std::string RequireRepoRoot(const std::string& rootDir)
{
    if (rootDir.empty())
        throw McpError(McpErr::NotFound, "no project is open",
                       "先にプロジェクトを開くこと（dx12_get_mode でエディタの状態を確認できる）");
    if (!GitIntegration::IsGitAvailable())
        throw McpError(McpErr::Internal, "git command not found",
                       "PATH に git が無い。エディタの Git 窓の「Git をインストール」から入れられる");
    if (!GitIntegration::IsRepo(rootDir))
        throw McpError(McpErr::NotFound, "project folder is not a git repository: " + rootDir,
                       "エディタの Git 窓で「Git リポジトリを初期化」してから使うこと");
    return rootDir;
}

// GitResult をそのまま MCP の応答へ。失敗も例外にせず ok=false で返す
// （git の失敗は「壊れた」ではなく「その操作ができない状態だった」なので、
//   AI が output を読んで次の手を決められる形にする方が回復しやすい）。
void PutGitResult(nlohmann::json& resp, const GitResult& r, nlohmann::json extra = {})
{
    resp["ok"] = true;
    nlohmann::json result = {
        {"succeeded", r.ok()},
        {"exitCode",  r.exitCode},
        {"output",    r.output},
    };
    for (auto it = extra.begin(); it != extra.end(); ++it)
        result[it.key()] = it.value();
    resp["result"] = std::move(result);
}

} // namespace

// 作業ツリーを書き換える操作の前処理（1-E）。未保存のシーンをディスクへ出してから git に渡す。
// 操作の後は m_sceneCheckPending を立て、次のフレームで「シーンがディスク上で変わったか」を確かめて読み直す。
void Application::McpGitBeforeTreeChange()
{
    if (m_engineMode != EngineMode::Editor)
        throw McpError(McpErr::ModeConflict, "cannot change the working tree while playing",
                       "Play を止めてから実行すること");
    if (m_editorCtx && m_scene && m_editorCtx->IsSceneDirty() && !m_editorCtx->currentScenePath.empty())
    {
        if (!SceneSerializer::Save(*m_scene, m_editorCtx->currentScenePath, PathResolver::AssetsDir()))
            throw McpError(McpErr::FileIo, "could not save the open scene before the git operation",
                           "シーンの保存先に書き込めるか確認すること（dx12_save_scene で保存を試せる）");
        MarkSceneClean();
    }
}

// ---- Git / GitHub ----
void Application::RegisterMcpGitMethods()
{
    using json = nlohmann::json;

    McpDefine("git_status", "", DX12E_MCP_HANDLER
        {
            // 今のブランチ / リモート / 変更ファイル / マージ中かどうかを 1 回で返す。
            // ★何かする前にこれを読めば、「未コミットの変更があるのに merge を撃つ」
            //   のような失敗する操作を事前に避けられる。
            const std::string root = RequireRepoRoot(m_projectInfo.rootDir);

            // status は 1 回の起動で、ブランチ・upstream・ahead/behind・変更・競合をまとめて取る。
            const GitStatusResult st = GitIntegration::QueryStatus(root);
            if (!st.ok)
                throw McpError(McpErr::Internal, "git status failed: " + st.error,
                               "リポジトリが壊れているか、別の git が index をロックしている可能性がある。少し待ってから再実行すること");

            json files = json::array();
            for (const auto& e : st.snap.entries)
                files.push_back({{"path", e.path},
                                 {"status", std::string(1, e.uiStatus)},
                                 {"staged", e.staged}});

            const GitRepoState rs = GitIntegration::GetRepoState(root);
            const char* repoState = rs == GitRepoState::Merging ? "merging"
                                  : rs == GitRepoState::Rebasing ? "rebasing"
                                  : rs == GitRepoState::CherryPicking ? "cherry-picking"
                                  : rs == GitRepoState::Reverting ? "reverting" : "none";
            const LfsInfo lfs = GitIntegration::GetLfsInfo(root);

            json conflicts = json::array();
            for (const std::string& p : st.snap.conflicts) conflicts.push_back(p);
            json lfsPatterns = json::array();
            for (const std::string& p : lfs.trackedPatterns) lfsPatterns.push_back(p);

            // ahead/behind は upstream があって数えられたときだけ数値、無ければ null
            const auto& br = st.snap.branch;
            resp["ok"] = true;
            resp["result"] = {
                {"branch",          br.head},
                {"detached",        br.detached},
                {"upstream",        br.hasUpstream ? json(br.upstream) : json(nullptr)},
                {"ahead",           br.hasAheadBehind ? json(br.ahead) : json(nullptr)},
                {"behind",          br.hasAheadBehind ? json(br.behind) : json(nullptr)},
                {"remoteUrl",       GitIntegration::RemoteUrl(root)},
                {"changedFiles",    files},
                {"mergeInProgress", rs == GitRepoState::Merging},
                {"repoState",       repoState},
                {"conflicts",       conflicts},
                // gh の問い合わせは遅いので 10 分キャッシュ（ログイン直後などは Git 窓の操作で更新される）
                {"githubUser",      GitIntegration::GitHubUserCached()},
                {"lfs",             {{"installed", lfs.installed},
                                     {"repoUsesLfs", lfs.repoUsesLfs},
                                     {"hooksInstalled", lfs.hooksInstalled},
                                     {"trackedPatterns", lfsPatterns}}},
            };
        });

    McpDefine("git_branches", "", DX12E_MCP_HANDLER
        {
            // ローカルブランチ一覧と、今いるブランチ。
            const std::string root = RequireRepoRoot(m_projectInfo.rootDir);
            const std::string cur  = GitIntegration::CurrentBranch(root);

            json list = json::array();
            for (const std::string& b : GitIntegration::ListBranches(root))
                list.push_back({{"name", b}, {"current", b == cur}});

            resp["ok"] = true;
            resp["result"] = {{"current", cur}, {"branches", list}};
        });

    McpDefine("git_checkout", "create:bool,name:string", DX12E_MCP_HANDLER
        {
            // ブランチを切り替える。create=true なら新規作成して切り替える。
            // ★エディタで開いているシーンのファイルが切り替えで消える/変わることがある。
            //   実行後は dx12_git_status と dx12_list_scenes を読み直すこと。
            const std::string root = RequireRepoRoot(m_projectInfo.rootDir);
            const std::string name = params.value("name", std::string());
            if (!GitIntegration::IsValidBranchName(name))
                throw McpError(McpErr::InvalidParam, "invalid branch name: " + name,
                               "空白や ~ ^ : ? * [ \\ .. は git が受け付けない");

            const bool create = params.value("create", false);
            if (!create) McpGitBeforeTreeChange();
            const GitResult r = create ? GitIntegration::CreateBranch(root, name)
                                       : GitIntegration::CheckoutBranch(root, name);
            if (!create) m_sceneCheckPending = true;   // 切り替えでシーンが変わったら、次のフレームで読み直す
            PutGitResult(resp, r, {{"branch", GitIntegration::CurrentBranch(root)},
                                   {"created", create}});
        });

    McpDefine("git_merge", "name:string,noFastForward:bool", DX12E_MCP_HANDLER
        {
            // name を「今いるブランチ」へ取り込む（エディタの Git 窓のマージと同じ）。
            // ★コンフリクトしたら succeeded=false で返り、conflicts に未解消ファイルが入る。
            //   その状態のまま作業ツリーは止まっているので、
            //   直す → dx12_git_commit で完了、または dx12_git_merge_abort で取り消す。
            const std::string root = RequireRepoRoot(m_projectInfo.rootDir);
            const std::string name = params.value("name", std::string());
            const std::string cur  = GitIntegration::CurrentBranch(root);
            if (name.empty())
                throw McpError(McpErr::InvalidParam, "missing name (branch to merge from)",
                               "dx12_git_branches で取り込み元の候補を確認すること");
            if (name == cur)
                throw McpError(McpErr::InvalidParam, "cannot merge a branch into itself: " + name,
                               "dx12_git_branches で取り込み元の候補を確認すること");

            // 未コミットの変更があると git が merge を拒否することがある。
            // 「撃ってから失敗を読む」より、先に理由を返す方が回復が速い。
            // （開いているシーンの未保存の編集は、下の McpGitBeforeTreeChange が保存するのでここでは数えない）
            McpGitBeforeTreeChange();
            const GitStatusResult before = GitIntegration::QueryStatus(root);
            if (before.ok && !before.snap.entries.empty()
                && GitIntegration::GetRepoState(root) != GitRepoState::Merging)
                throw McpError(McpErr::ModeConflict, "working tree has uncommitted changes",
                               "先に dx12_git_commit でコミットするか、変更を戻してから merge すること");

            const bool noff = params.value("noFastForward", true);
            const GitResult r = GitIntegration::Merge(root, name, noff);
            m_sceneCheckPending = true;

            json conflicts = json::array();
            for (const std::string& p : GitIntegration::ConflictedFiles(root))
                conflicts.push_back(p);

            PutGitResult(resp, r, {{"mergedFrom", name},
                                   {"into", cur},
                                   {"mergeInProgress", GitIntegration::IsMergeInProgress(root)},
                                   {"conflicts", conflicts}});
        });

    McpDefine("git_merge_abort", "", DX12E_MCP_HANDLER
        {
            // 進行中のマージを取り消して、始める前の作業ツリーへ戻す。
            const std::string root = RequireRepoRoot(m_projectInfo.rootDir);
            if (!GitIntegration::IsMergeInProgress(root))
                throw McpError(McpErr::ModeConflict, "no merge in progress",
                               "dx12_git_status の mergeInProgress を先に確認すること");
            McpGitBeforeTreeChange();
            const GitResult r = GitIntegration::AbortMerge(root);
            m_sceneCheckPending = true;
            PutGitResult(resp, r);
        });

    McpDefine("git_commit", "message:string", DX12E_MCP_HANDLER
        {
            // 変更を全部ステージしてコミットする（git add -A && git commit）。
            // ★マージのコンフリクトを解消した後の「マージを終わらせるコミット」もこれ。
            const std::string root = RequireRepoRoot(m_projectInfo.rootDir);
            const std::string msg  = params.value("message", std::string());
            if (msg.empty())
                throw McpError(McpErr::InvalidParam, "commit message must not be empty",
                    "message に 1 行目が要約のコミットメッセージを渡す（例: \"feat: 2 面の敵配置を調整\"）");

            // 解消し残したコンフリクトがあるままコミットさせない
            // （git は通らないし、通ったとしても競合マーカー入りのファイルが入るだけ）。
            const std::vector<std::string> unresolved = GitIntegration::ConflictedFiles(root);
            if (!unresolved.empty())
                throw McpError(McpErr::ModeConflict,
                               "unresolved conflicts remain (" + std::to_string(unresolved.size()) + " files)",
                               "dx12_git_status の conflicts を読んで、各ファイルを直してから再実行すること");

            McpGitBeforeTreeChange();               // Play 中は拒否（Play で変化した状態を保存・コミットさせない）。未保存のシーンは先に保存
            GitIntegration::EnsureIdentity(root);   // user.name/email 未設定の新規マシン救済
            const GitResult cr = GitIntegration::CommitAll(root, msg);
            if (cr.exitCode == kGitExitLargeFile)
            {
                // 100MB 以上のファイルが LFS の対象外のまま残っている。GitHub が受け付けないのでコミットしない。
                json files = json::array();
                for (const GitLargeFile& f : cr.largeBlocked) files.push_back({{"path", f.path}, {"size", f.size}});
                McpError err(McpErr::ModeConflict, "files of 100 MB or more are not managed by Git LFS",
                             "エディタの Git 窓の「LFS で管理」または「.gitignore に追加」で対処してから、もう一度コミットすること");
                err.name  = "E_LARGE_FILE";
                err.cause = "GitHub は 100MB を超えるファイルを直接は受け付けない。LFS 対象外のまま commit すると push できなくなる";
                err.fix.push_back(MakeMcpFix("git_status", json::object(),
                    "details.files の大きいファイルを確認し、Git 窓で LFS に載せるか .gitignore へ追加してから git_commit を撃ち直す"));
                err.details = {{"files", files}};
                throw err;
            }
            PutGitResult(resp, cr, {{"branch", GitIntegration::CurrentBranch(root)}});
        });

    McpDefine("git_push", "", DX12E_MCP_HANDLER
        {
            // 今のブランチをリモートへ送る（upstream が無ければ -u で設定して送る）。
            // ★これは【外向き】の操作。押した内容は他人から見える場所へ出る。
            const std::string root = RequireRepoRoot(m_projectInfo.rootDir);
            if (GitIntegration::RemoteUrl(root).empty())
                throw McpError(McpErr::NotFound, "no remote (origin) is configured",
                               "エディタの Git 窓で GitHub リポジトリを作成するか、リモート URL を設定すること");
            // MCP は同期応答なので、止まらないよう時間制限をつける（認証の入力待ちは環境変数で無効化済み）
            GitRunOptions net = GitIntegration::NetworkOptions();
            net.timeoutMs = 180000;
            const GitResult pr = GitIntegration::Push(root, /*setUpstream=*/true, net);
            // 失敗の原因を分類して返す（AI が次の手を選べる）。成功時は "none"。
            using gitparse::PushErrorKind;
            const PushErrorKind kind = pr.ok() ? PushErrorKind::None : gitparse::ClassifyPushError(pr.output);
            const char* kindName = kind == PushErrorKind::NonFastForward ? "non-fast-forward"
                                 : kind == PushErrorKind::LargeFile      ? "large-file"
                                 : kind == PushErrorKind::Auth           ? "auth"
                                 : kind == PushErrorKind::NoUpstream     ? "no-upstream"
                                 : kind == PushErrorKind::Network        ? "network"
                                 : kind == PushErrorKind::Other          ? "other" : "none";
            PutGitResult(resp, pr, {{"branch", GitIntegration::CurrentBranch(root)},
                                    {"errorKind", kindName}});
        });

    McpDefine("git_pull", "", DX12E_MCP_HANDLER
        {
            // リモートの変更を取り込む。コンフリクトしたら merge と同じ形で返る。
            const std::string root = RequireRepoRoot(m_projectInfo.rootDir);
            McpGitBeforeTreeChange();
            GitRunOptions net = GitIntegration::NetworkOptions();
            net.timeoutMs = 180000;
            const GitResult r = GitIntegration::Pull(root, net);
            m_sceneCheckPending = true;

            json conflicts = json::array();
            for (const std::string& p : GitIntegration::ConflictedFiles(root))
                conflicts.push_back(p);

            PutGitResult(resp, r, {{"mergeInProgress", GitIntegration::IsMergeInProgress(root)},
                                   {"conflicts", conflicts}});
        });

    McpDefine("git_fetch", "", DX12E_MCP_HANDLER
        {
            // リモートの最新を取ってくるだけ（作業ツリーは変えない）。
            const std::string root = RequireRepoRoot(m_projectInfo.rootDir);
            GitRunOptions net = GitIntegration::NetworkOptions();
            net.timeoutMs = 180000;
            PutGitResult(resp, GitIntegration::Fetch(root, net));
        });
}

} // namespace dx12e
