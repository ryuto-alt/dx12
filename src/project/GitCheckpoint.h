#pragma once

// 保存点（段階 4-B）: 作業ツリーの丸ごとを、ユーザーのブランチ・インデックス・作業ツリーに一切触れずに記録する。
// docs/GIT_POWERUP_DESIGN.md 4-B。
//
// 仕組み: 一時的な GIT_INDEX_FILE（本物のインデックスのコピー）で `add -A` → `write-tree` → `commit-tree`（親は前の保存点）
//         → `update-ref refs/uno/checkpoints/<ブランチ>`。保存点は push されない（refs/uno/* は既定の refspec に入らない）。
// ・操作の本体はここにある（窓を持たない。MCP からも呼べる）。どの関数もプロセスを起動して待つ。メインスレッドから呼ばないこと。
// ・100MB を超えるファイルは入れない。.gitignore と `.dx12/` は尊重する（入れない）。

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
    int minDrop  = 10;    // 消す件数がこれ未満なら今回は消さない（毎回チェーンを作り直さないため）。1 以上
};

struct Info
{
    std::string  commit;
    std::string  tree;
    std::string  reason;     // 保存の理由（コミットの件名）
    std::int64_t time = 0;   // UNIX 秒
};

// ---- 純ロジック ----

// 間引き: times（任意の順）のうち残すものに true。新しい順に maxCount 件まで、かつ now - maxDays 日より新しいもの。
// いちばん新しい 1 件は必ず残す。
std::vector<bool> SelectKeep(const std::vector<std::int64_t>& times, std::int64_t now, const PruneConfig& cfg);

// ブランチ名から ref 名を作る。空（detached）は "refs/uno/checkpoints/_detached"。
std::string RefForBranch(const std::string& branch);

// 100MB 超などで保存点から外すか
bool IsTooLarge(std::uint64_t bytes);

// ---- 操作 ----

struct CreateOptions
{
    bool               skipIfUnchanged = true;   // 前の保存点（無ければ HEAD）と同じ内容なら作らない
    PruneConfig        prune;
    bool               doPrune = true;
    const std::atomic<bool>* cancel = nullptr;
};

struct CreateResult
{
    bool        ok = false;        // 失敗していない（unchanged でも true）
    bool        created = false;
    bool        unchanged = false;
    std::string commit;            // created のとき、または unchanged で最新の保存点
    std::string error;
    int         skippedLarge = 0;  // 100MB 超で外したファイル数
};

// 保存点を 1 つ作る。reason は一覧に出す短い文（例: "プルの前"）。
CreateResult Create(const std::string& workDir, const std::string& reason, const CreateOptions& opt = {});

// 保存点の一覧（新しい順）。branch が空なら今のブランチ。limit 0 = 全部。
std::vector<Info> List(const std::string& workDir, const std::string& branch = {}, int limit = 0);

// 保存点がある ref の一覧（ブランチ名ではなく refs/uno/checkpoints/ 以降の部分）
std::vector<std::string> ListBranches(const std::string& workDir);

struct FileDiff
{
    char        status = 'M';   // 'M' 今と違う / 'D' 今は無い（保存点にはある）/ 'A' 今にはあるが保存点には無い
    std::string path;
};
// 保存点と今の作業ツリーの違い（追跡中のファイルだけ）。戻せるのは M と D。
std::vector<FileDiff> DiffToWorkTree(const std::string& workDir, const std::string& commit);

// 保存点の時点のファイルを作業ツリーへ戻す。paths が空なら保存点にあるファイルすべて。
// 戻す前に、今の状態をもう 1 つ保存点として取る。保存点に無いファイルは消さない。インデックスは触らない。
// 作業ツリーが変わるので、窓からは RunGitAsync(treeChange=true) の経路で呼ぶこと。
GitResult Restore(const std::string& workDir, const std::string& commit, const std::vector<std::string>& paths,
                  const GitRunOptions& opt = GitIntegration::TreeChangeOptions());

// 間引く。消した件数を返す（minDrop 未満のときは 0）。チェーンを作り直す。
int Prune(const std::string& workDir, const std::string& branch, const PruneConfig& cfg, std::int64_t now);

// ---- 一定間隔の自動保存（Application が毎フレーム呼ぶ。軽い） ----
// 変更があるときだけ intervalSec ごとに裏スレッドで Create する。allow=false の間（Play 中・Git 操作中）は取らない。
void SchedulerTick(const std::string& root, bool allow, int intervalSec);
// 設定した間隔が来たか（テスト・表示用）
void SchedulerShutdown();

// 危険な操作の直前に呼ぶ（ワーカー内から）。失敗しても操作は止めない。結果は Logger に出す。
void CreateBeforeOperation(const std::string& workDir, const std::string& label);

} // namespace dx12e::gitcheckpoint
