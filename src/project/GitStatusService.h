#pragma once

// Git 状態の取得を担当する専用ワーカー。
//
//   ・メインスレッドは出来上がったスナップショットを読むだけ（git を起動しない）。
//   ・取得は `git status --porcelain=v2 --branch -z` を 1 回起動して、ブランチ・upstream・ahead/behind・
//     変更・競合をまとめて取る。リモート URL・ブランチ一覧・LFS の状況は「全部取り直し」のときだけ。
//   ・きっかけは ReadDirectoryChangesW によるフォルダ監視（300ms のまとめ待ち）。外の CLI での操作
//     （.git/HEAD・index・refs の変化）も拾う。監視に失敗した環境だけ 5 秒ごとに確認する。
//   ・窓が見えていない間（SetActive(false)）は何もしない（監視も止める）。
//   ・自動フェッチ: リモートがあり、窓が見えていて、ほかの操作が走っていない（SetBusy(false)）ときに一定間隔で実行する。

#include "project/GitIntegration.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dx12e
{

struct GitSnapshot
{
    // ---- 環境（最初の取得で 1 回だけ調べる）----
    bool envChecked    = false;
    bool gitAvailable  = false;
    bool ghAvailable   = false;
    bool lfsInstalled  = false;

    // ---- リポジトリ ----
    bool isRepo = false;
    gitparse::GitStatusSnapshot status;        // 解析済みの生の状態
    std::vector<GitFileChange>  changes;       // 表示用の変更一覧
    std::vector<std::string>    conflicts;     // 未解消のパス
    std::string                 branch;        // 今のブランチ（detached・未コミットは空）
    bool                        detached = false;
    std::string                 upstream;
    int                         ahead  = -1;   // upstream が無い / 取れないときは -1
    int                         behind = -1;
    GitRepoState                repoState = GitRepoState::None;
    std::string                 statusError;   // status が失敗したときの出力（通常は空）

    // 全部取り直しのときだけ更新される項目（軽い更新では前回の値を持ち越す）
    std::string                 remoteUrl;
    std::vector<std::string>    branches;      // ローカル + リモート（重複なし）の名前
    std::vector<gitparse::GitBranchRef> branchRefs;   // 同じ一覧。ローカルにあるか・リモートにしか無いかの区別つき
    LfsInfo                     lfs;

    std::uint64_t               revision = 0;  // 取得のたびに増える
    bool                        full     = false;  // このスナップショットが全部取り直しの結果か
};

class GitStatusService
{
public:
    GitStatusService();
    ~GitStatusService();
    GitStatusService(const GitStatusService&) = delete;
    GitStatusService& operator=(const GitStatusService&) = delete;

    // 監視対象のフォルダ（プロジェクトのルート）。変わったら全部取り直す。
    void SetRoot(const std::string& dir);
    // 窓が見えているか。毎フレーム呼んでよい（変化したときだけ動く）。
    void SetActive(bool visible);
    // 取り直しを要求する（full=true で remote・ブランチ一覧・LFS も）。
    void RequestRefresh(bool full = true);
    // git / gh / git-lfs の有無を調べ直す（インストール直後に呼ぶ。次の全部取り直しで反映される）。
    void InvalidateEnv() { m_envRecheck.store(true); RequestRefresh(true); }
    // アプリの git 操作（コミット・プッシュなど）が走っている間 true。自動フェッチを止めるのに使う。
    void SetBusy(bool busy);
    // 自動フェッチの設定（intervalSec 秒ごと）。
    void SetAutoFetch(bool enabled, int intervalSec = 300);
    // 自動フェッチをしてよい状況か（Git 窓が見えている・AC 電源・最小化でない・Play 中でない）。false の間はネットワークに出ない。
    // 状態表示（git status）は SetActive の間ずっと続く。毎フレーム呼んでよい（変化したときだけ動く）。
    void SetFetchAllowed(bool allowed);

    // 新しいスナップショットがあれば out にコピーして true。
    bool TakeSnapshot(GitSnapshot& out);
    // 最後のスナップショットの写し（無ければ false）。
    bool PeekSnapshot(GitSnapshot& out) const;

    // 自動フェッチで新しいコミットが来たとき、その件数を 1 回だけ返す。
    bool TakeFetchNotice(int& newCommits);

    // プロジェクトのフォルダの（.git 以外の）ファイルが変わった回数。シーンファイルの外部変更の検知に使う。
    std::uint64_t FsEventCount() const { return m_fsEvents.load(); }

    // 停止してスレッドを回収する（デストラクタでも呼ばれる）。
    void Stop();

private:
    struct Watcher;

    void WorkerMain();
    void Refresh(bool full, const std::string& root);
    void DoAutoFetch(const std::string& root);

    std::thread          m_thread;
    void*                m_wake = nullptr;   // HANDLE（自動リセットイベント）
    std::atomic<bool>    m_stop{false};
    std::atomic<bool>    m_active{false};
    std::atomic<bool>    m_busy{false};
    std::atomic<bool>    m_wantFull{false};
    std::atomic<bool>    m_wantLight{false};
    std::atomic<bool>    m_envRecheck{false};
    std::atomic<bool>    m_autoFetch{true};
    std::atomic<bool>    m_fetchAllowed{false};
    std::atomic<int>     m_fetchIntervalSec{300};
    std::atomic<std::uint64_t> m_fsEvents{0};

    mutable std::mutex   m_mutex;            // 以下を守る
    std::string          m_root;
    std::string          m_workerRoot;       // ワーカーが今扱っているルート
    GitSnapshot          m_latest;
    bool                 m_hasLatest = false;
    bool                 m_fresh     = false;
    int                  m_fetchNotice = 0;
    std::uint64_t        m_revision  = 0;
    bool                 m_envChecked = false;
    GitSnapshot          m_env;              // env 部分だけ使う
};

} // namespace dx12e
