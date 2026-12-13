#pragma once

// 保存点（段階 4-B）: 作業ツリーの丸ごとを、ユーザーのブランチ・インデックス・作業ツリーに一切触れずに記録する。
// docs/GIT_POWERUP_DESIGN.md 4-B。
//
// 仕組み: 一時的な GIT_INDEX_FILE（本物のインデックスのコピー）で `add -A` → `write-tree` → `commit-tree`（親なし）
//         → `update-ref refs/uno/checkpoints/<worktree>/<ブランチ>/<epoch_ms>-<乱数> <commit> <全ゼロ>`。
//   ・1 保存点 = 1 本の ref（鎖にしない）。新規作成は旧値に全ゼロの OID を渡す compare-and-swap。
//   ・間引きは `update-ref --stdin` のトランザクションで `delete <ref> <旧値>` を並べるだけ（鎖の作り直しは無い）。
//   ・一覧は `for-each-ref --sort=-refname`（epoch_ms を 13 桁ゼロ埋めにしているので名前順 = 新しい順）。
//   ・保存点は push されない（refs/uno/* は既定の refspec に入らない）。ただし remote.*.push に `refs/*` を含む refspec や
//     remote.*.mirror=true があると送られてしまう（PushLeakRisk で検出し、自動の保存点を止める）。
// ・操作の本体はここにある（窓を持たない。MCP からも呼べる）。どの関数もプロセスを起動して待つ。メインスレッドから呼ばないこと。
// ・100MB を超えるファイルは入れない（LFS で管理しているファイルはポインタ化した後の大きさで見るので除外しない）。
//   .gitignore と `.dx12/` は尊重する（入れない）。メモリ上の未保存のシーンは入らない（ディスクにあるものだけ）。

#include "project/GitIntegration.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace dx12e::gitcheckpoint
{

constexpr std::uint64_t kMaxFileBytes = 100ull * 1024 * 1024;

struct PruneConfig
{
    int maxCount = 200;   // 残す数
    int maxDays  = 14;    // 残す日数
    int minDrop  = 10;    // 消す件数がこれ未満なら今回は消さない（毎回 ref を消す操作をしないため）。1 以上
};

struct Info
{
    std::string  ref;        // refs/uno/checkpoints/<worktree>/<ブランチ>/<epoch_ms>-<乱数>
    std::string  commit;
    std::string  tree;
    std::string  reason;     // 保存の理由（コミットの件名）
    std::int64_t time = 0;   // UNIX 秒
    int          skippedCount = 0;                // 100MB 超などで入らなかったファイルの数
    std::vector<std::string> skipped;             // その一部（最大 50 件）
};

// ---- 純ロジック ----

// 間引き: times（任意の順）のうち残すものに true。新しい順に maxCount 件まで、かつ now - maxDays 日より新しいもの。
// いちばん新しい 1 件は必ず残す。
std::vector<bool> SelectKeep(const std::vector<std::int64_t>& times, std::int64_t now, const PruneConfig& cfg);

// worktree の識別子（git ディレクトリのパスから作る 8 桁の 16 進。大文字小文字・区切りの違いは同じにする）
std::string WorktreeIdFromGitDir(const std::string& gitDir);
// "refs/uno/checkpoints/<wt>/<ブランチ>/"。branch が空（detached）は "_detached"。
std::string RefPrefix(const std::string& worktreeId, const std::string& branch);
// prefix + 13 桁ゼロ埋めの epoch_ms + "-" + rnd
std::string MakeRefName(const std::string& prefix, std::int64_t epochMs, const std::string& rnd);
// 保存点の ref を分解する。保存点の形でなければ false。branch は "feature/a" のように '/' を含んでよい。
bool ParseRefName(const std::string& ref, std::string& worktreeId, std::string& branch, std::int64_t& epochMs);

// 100MB 超などで保存点から外すか
bool IsTooLarge(std::uint64_t bytes);

// `git config --get-regexp "^remote\..*\.(push|mirror)$"` の出力から、保存点（refs/uno/*）が push に混ざる設定を探す。
// 見つからなければ空。見つかれば画面に出せる短い説明。
std::string DetectPushLeak(const std::string& configOutput);

// ---- 操作 ----

struct CreateOptions
{
    bool               skipIfUnchanged = true;   // 前の保存点（無ければ HEAD）と同じ内容なら作らない
    const std::atomic<bool>* cancel = nullptr;
    int                timeoutMs = 0;            // 全体の時間の上限。0 = 上限なし（個々の git は 10 分まで）
};

struct CreateResult
{
    bool        ok = false;        // 失敗していない（unchanged でも true）
    bool        created = false;
    bool        unchanged = false;
    bool        timedOut = false;  // 時間切れ（timeoutMs）で作れなかった
    bool        cancelled = false;
    std::string commit;            // created のとき、または unchanged で最新の保存点
    std::string error;
    int         skippedLarge = 0;  // 100MB 超で外したファイル数
    std::vector<std::string> skipped;   // 外したファイルのパス（リポジトリ相対）
    std::string warnings;          // add が一部失敗したときの stderr など（空なら無し）
    std::string pushLeakWarning;   // push に保存点が混ざる設定があるとき（空なら無し）
};

// 保存点を 1 つ作る（間引きはしない）。reason は一覧に出す短い文（例: "プルの前"）。
CreateResult Create(const std::string& workDir, const std::string& reason, const CreateOptions& opt = {});

// 保存点の一覧（新しい順）。branch が空なら今のブランチ。limit 0 = 全部。今の worktree のものだけ。
std::vector<Info> List(const std::string& workDir, const std::string& branch = {}, int limit = 0);

// 今の worktree で保存点があるブランチ名
std::vector<std::string> ListBranches(const std::string& workDir);

struct FileDiff
{
    char        status = 'M';   // 'M' 今と違う / 'D' 今は無い（保存点にはある）/ 'A' 今にはあるが保存点には無い
    std::string path;
};
// 保存点と今の作業ツリーの違い（追跡中のファイルだけ）。戻せるのは M と D。
std::vector<FileDiff> DiffToWorkTree(const std::string& workDir, const std::string& commit);

// 保存点の時点のファイルを作業ツリーへ戻す。paths が空なら保存点にあるファイルすべて。
// 戻す前に、今の状態をもう 1 つ保存点として取る。その保存点に入らなかったファイル（100MB 超）は戻さない（上書きで失われるため）。
// 前の保存点を作るときの add に失敗があれば、戻さずに中止する。保存点に無いファイルは消さない。インデックスは触らない。
// 作業ツリーが変わるので、窓からは RunGitAsync(treeChange=true) の経路で呼ぶこと。
GitResult Restore(const std::string& workDir, const std::string& commit, const std::vector<std::string>& paths,
                  const GitRunOptions& opt = GitIntegration::TreeChangeOptions());

// 間引く。消した件数を返す（minDrop 未満のときは 0）。自動保存のときだけ呼ぶ（危険な操作の直前には呼ばない）。
int Prune(const std::string& workDir, const std::string& branch, const PruneConfig& cfg, std::int64_t now);

// push に保存点が混ざる設定を探す（git config を 1 回起動する）。無ければ空。
std::string PushLeakRisk(const std::string& workDir);

// ---- 一定間隔の自動保存（Application が毎フレーム呼ぶ。軽い） ----
// 変更があるときだけ intervalSec ごとに裏スレッドで Create + Prune する。allow=false の間（Play 中・Git 操作中）は取らない。
// push に保存点が混ざる設定があるときは自動では取らない（手動の Create はできる）。
// root が空・変わったときは、動いている取得をキャンセルして回収する。
void SchedulerTick(const std::string& root, bool allow, int intervalSec);
// 動いている取得をキャンセルして回収する
void SchedulerShutdown();

enum class BeforeOpResult { Created, Unchanged, Failed, TimedOut, Cancelled, Skipped };

// 危険な操作の直前に呼ぶ（ワーカー内から）。失敗しても操作は止めない。結果は Logger に出す。
// timeoutMs の上限（既定 20 秒）と cancel を渡す。間引きはしない。
BeforeOpResult CreateBeforeOperation(const std::string& workDir, const std::string& label,
                                     const std::atomic<bool>* cancel = nullptr, int timeoutMs = 20000);

// 死んだプロセスが残した一時インデックス（uno-checkpoint-<pid>-*.idx）を消す
int CleanStaleTempIndexes(const std::string& gitDir);

} // namespace dx12e::gitcheckpoint
