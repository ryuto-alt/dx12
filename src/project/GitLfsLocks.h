#pragma once

// Git LFS のファイルロック（段階 4-A）。docs/GIT_POWERUP_DESIGN.md。
//
// ・操作の本体はここにある（窓を持たない。MCP からも呼べる）。
// ・git lfs の呼び出しは GitIntegration のプロセス層を使う。メインスレッドから Query / Lock / Unlock を呼ばないこと。
// ・ロック一覧は LockService が数分ごとに裏で取ってキャッシュする。取るのは「Git 窓か GitHub 窓が見えている間」だけ
//   （窓が NoteVisible() を毎フレーム呼ぶ）。毎フレーム起動しない。

#include "project/GitIntegration.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dx12e::gitlocks
{

struct LfsLock
{
    std::string id;
    std::string path;       // リポジトリ相対。区切りは '/'
    std::string owner;
    std::string lockedAt;
    bool        mine = false;   // 自分のロック（--verify で分かったとき）
};

// `git lfs locks --json`（配列）と `--verify --json`（{"ours":[...],"theirs":[...]}）の両方を読む。
// 壊れた入力は false（out は空）。owner は {"name":"x"} でも文字列でもよい。
bool ParseLocksJson(const std::string& text, std::vector<LfsLock>& out);

enum class Availability
{
    Unknown,      // まだ取っていない
    Available,    // 使える
    NoGit,        // git が無い
    NoLfs,        // git lfs が入っていない
    NotLfsRepo,   // このリポジトリは LFS を使っていない
    NoRemote,     // リモートが無い
    Unsupported,  // サーバーがロックに対応していない
    Error,        // 認証・通信などの失敗（reason に出力の要約）
};

// `git lfs locks` が失敗したときの stderr から、使えない理由を分類する。reason に画面へ出せる短い文を入れる。
Availability ClassifyLocksFailure(const std::string& errText, std::string* reason);

struct LocksResult
{
    Availability          avail = Availability::Unknown;
    std::string           reason;     // 使えないときの理由（標準語の短い文）
    std::vector<LfsLock>  locks;
    bool                  verified = false;   // --verify で取れた（mine がサーバーの判定）
    // 自分のロックかどうかを判定できているか。verified か、--verify が使えない古い git-lfs で
    // 自分の名前（lfs.username・リモートの URL のユーザー名・gh のログイン名）と owner を比べて判定できたとき true。
    // false のときは mine を信じない（自分か他人か分からない＝警告も強制解除も出さない中立の表示にする）。
    bool                  ownerKnown = false;
};

// 自分の名前の候補（比較用）。リモート URL の "https://user@host/..." の user（"git" は除く）・設定の名前・gh のログイン名。重複・空は除く。
std::vector<std::string> SelfNameCandidates(const std::string& remoteUrl, const std::vector<std::string>& configNames,
                                            const std::string& ghUser);
// owner が selfNames のどれかと（大文字小文字を無視して）一致するロックに mine=true を付ける。
// selfNames が空なら何もせず false（判定できない）を返す。
bool MarkMine(std::vector<LfsLock>& locks, const std::vector<std::string>& selfNames);

// 画面に出す理由の文（Available 以外）
std::string AvailabilityText(Availability a);

// ロックを取りに行く（ネットワークあり）。ワーカーから呼ぶ。
LocksResult QueryLocks(const std::string& workDir, const std::atomic<bool>* cancel = nullptr);

// relPath（リポジトリ相対）をロック / 解除する。force=true は他人のロックも外す（呼び出し側で確認を取ること）。
GitResult Lock(const std::string& workDir, const std::string& relPath, const std::atomic<bool>* cancel = nullptr);
GitResult Unlock(const std::string& workDir, const std::string& relPath, bool force, const std::atomic<bool>* cancel = nullptr);

// 絶対パス（または root からの相対）を、リポジトリ相対（'/' 区切り）にする。root の外なら空。
std::string ToRepoRelative(const std::string& root, const std::string& path);

// 一覧から path のロックを探す（大文字小文字は区別しない＝Windows）。無ければ nullptr。
const LfsLock* FindLock(const std::vector<LfsLock>& locks, const std::string& relPath);

// Locked: ロックされているが、自分か他人か分からない（古い git-lfs・サーバーで判定できないとき。中立の表示）
enum class LockState { None, Mine, Other, Locked };

// 裏でロック一覧を取ってキャッシュする。
class LockService
{
public:
    ~LockService() { Shutdown(); }

    void SetRoot(const std::string& root);
    // 窓が見えているフレームに呼ぶ（毎フレームでよい。軽い）。最後に呼ばれてから数秒は「見えている」とみなす。
    void NoteVisible();
    // 今すぐ取り直す（ロック・解除の直後など。数秒だけ「見えている」扱いにして取る）
    void RequestRefresh();
    void SetIntervalSec(int sec) { m_intervalSec.store(sec < 30 ? 30 : sec); }

    // 最新のキャッシュ（取れていなければ avail == Unknown）
    LocksResult Peek() const;
    // 更新のたびに増える
    std::uint64_t Generation() const { return m_generation.load(); }
    bool Busy() const { return m_busy.load(); }
    // ロックが使えるか・ロックの数（毎フレーム呼んでよい。ロックを取らない）
    bool Available() const { return m_available.load(); }
    int  Count() const { return m_count.load(); }

    LockState StateFor(const std::string& relPath) const;
    // 相手のロックなら所有者名を返す。そうでなければ空。
    std::string OtherOwnerOf(const std::string& relPath) const;

    void Shutdown();

    // テスト用: 裏スレッドを使わずにキャッシュを差し込む
    void SetCacheForTest(const LocksResult& r)
    {
        std::lock_guard<std::mutex> lk(m_mu);
        m_cache = r;
    }

private:
    void EnsureThread();
    void Loop();

    mutable std::mutex       m_mu;
    std::condition_variable  m_cv;
    std::string              m_root;
    LocksResult              m_cache;
    std::atomic<std::uint64_t> m_generation{0};
    std::atomic<std::int64_t>  m_visibleStamp{0};   // steady_clock の ms
    std::atomic<int>         m_intervalSec{180};
    std::atomic<bool>        m_refreshRequested{false};
    std::atomic<bool>        m_busy{false};
    std::atomic<bool>        m_available{false};
    std::atomic<int>         m_count{0};
    std::atomic<bool>        m_stop{false};
    std::atomic<bool>        m_cancel{false};
    std::thread              m_thread;
    bool                     m_rootDirty = false;
};

} // namespace dx12e::gitlocks
