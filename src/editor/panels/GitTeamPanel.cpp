#include "editor/panels/GitTeamPanel.h"

#include "editor/EditorContext.h"
#include "editor/EditorTheme.h"
#include "editor/Toast.h"
#include "editor/UiWidgets.h"

#include "core/CrashHandler.h"
#include "project/CommitSuggest.h"
#include "project/ConflictForecast.h"
#include "project/GitCheckpoint.h"
#include "project/GitLfsLocks.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>
#pragma warning(pop)

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace dx12e
{
namespace GitTeamPanel
{
namespace
{
using Clock = std::chrono::steady_clock;
namespace th = dx12e::theme;

constexpr double kForecastSec = 300.0;   // 窓が見えている間だけ、この間隔で予報を取り直す
constexpr double kVisibleSlack = 5.0;    // 最後に NoteVisible が呼ばれてからこの秒数は「見えている」

// ---------------------------------------------------------------- 裏スレッド（1 本の順番待ち）
// work は裏スレッドで実行する（git / git-lfs だけ。ImGui・シーンには触れない）。戻した Done はメインスレッドで実行される。
class Runner
{
public:
    using Done = std::function<void(EditorContext&)>;
    using Work = std::function<Done(const std::atomic<bool>&)>;

    ~Runner() { Shutdown(); }

    void Submit(Work w)
    {
        {
            std::lock_guard<std::mutex> lk(m_mu);
            m_queue.push_back(std::move(w));
            ++m_pending;
        }
        if (!m_thread.joinable())
            m_thread = std::thread([this] { Loop(); });
        m_cv.notify_one();
    }
    // メインスレッドで毎フレーム。終わった仕事の Done を実行する。
    void Drain(EditorContext& ctx)
    {
        std::vector<Done> done;
        {
            std::lock_guard<std::mutex> lk(m_mu);
            done.swap(m_done);
        }
        for (Done& d : done) if (d) d(ctx);
    }
    bool Busy() const { return m_pending.load() > 0; }
    void Shutdown()
    {
        m_stop.store(true);
        m_cancel.store(true);
        m_cv.notify_all();
        if (m_thread.joinable()) m_thread.join();
    }

private:
    void Loop()
    {
        CrashHandler::PrepareThread();
        for (;;)
        {
            Work w;
            {
                std::unique_lock<std::mutex> lk(m_mu);
                m_cv.wait(lk, [this] { return m_stop.load() || !m_queue.empty(); });
                if (m_stop.load()) return;
                w = std::move(m_queue.front());
                m_queue.pop_front();
            }
            Done d = w(m_cancel);
            {
                std::lock_guard<std::mutex> lk(m_mu);
                m_done.push_back(std::move(d));
            }
            --m_pending;
        }
    }

    std::mutex              m_mu;
    std::condition_variable m_cv;
    std::deque<Work>        m_queue;
    std::vector<Done>       m_done;
    std::thread             m_thread;
    std::atomic<bool>       m_stop{false};
    std::atomic<bool>       m_cancel{false};
    std::atomic<int>        m_pending{0};
};

enum class Confirm { None, ForceUnlock, Restore };

struct State
{
    std::string  root;
    gitlocks::LockService locks;
    Runner       ops;     // ロック・解除・保存点の作成（利用者の操作の結果）
    Runner       scan;    // 一覧・差分・予報・提案（読み取り）

    Clock::time_point visibleAt{};     // 最後に NoteVisible が呼ばれた時刻
    bool         everVisible = false;

    // ロック
    char         lockPath[260] = {};
    std::string  warnedPath;
    Clock::time_point warnedAt{};

    // 保存点
    std::vector<gitcheckpoint::Info> ckpts;
    std::string  leakWarn;          // push に保存点が混ざる設定があるときの説明（空なら無し）
    bool         ckptLoaded = false;
    bool         ckptDirty = true;
    bool         ckptLoading = false;
    Clock::time_point ckptAt{};
    int          ckptSel = -1;
    std::vector<gitcheckpoint::FileDiff> diffFiles;
    std::vector<char> diffChecked;
    std::string  diffCommit;
    bool         diffLoading = false;

    // 予報
    conflictforecast::Forecast forecast;
    bool         forecastValid = false;
    bool         forecastBusy = false;
    Clock::time_point forecastAt{};
    std::uint64_t forecastTreeGen = 0;

    // 提案
    bool         suggestBusy = false;
    bool         suggestReady = false;
    std::string  suggestText;

    // 確認モーダル
    Confirm      confirm = Confirm::None;
    bool         confirmOpen = false;
    std::string  confirmPath;       // 強制解除のファイル
    std::string  confirmOwner;
    std::string  restoreCommit;
    std::vector<std::string> restorePaths;
    std::string  restoreLabel;

    std::uint64_t seenTreeGen = 0;
    GitTeamHost  host;                 // 直近のフレームの host（メニューからの操作で使う）
};

State& S()
{
    static State s;
    return s;
}

bool VisibleRecently(const State& s)
{
    return s.everVisible && std::chrono::duration<double>(Clock::now() - s.visibleAt).count() <= kVisibleSlack;
}

std::string FormatTime(std::int64_t t)
{
    std::time_t tt = static_cast<std::time_t>(t);
    std::tm tmv{};
    if (localtime_s(&tmv, &tt) != 0) return "?";
    char buf[48];
    std::strftime(buf, sizeof(buf), "%m/%d %H:%M", &tmv);
    return buf;
}

std::string FileNameOf(const std::string& rel)
{
    const size_t s = rel.find_last_of("/\\");
    return s == std::string::npos ? rel : rel.substr(s + 1);
}

std::string FirstLineOf(const std::string& s)
{
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const size_t e = s.find_first_of("\r\n", b);
    std::string line = s.substr(b, e == std::string::npos ? std::string::npos : e - b);
    if (line.size() > 200) line.resize(200);
    return line;
}

// ---------------------------------------------------------------- ロックの操作
void StartLock(EditorContext& ctx, const std::string& absOrRel)
{
    State& s = S();
    if (s.root.empty()) return;
    const std::string rel = gitlocks::ToRepoRelative(s.root, absOrRel);
    if (rel.empty()) { ctx.Notify(ui::ToastKind::Warn, "プロジェクトの外のファイルはロックできません"); return; }
    const std::string root = s.root;
    s.ops.Submit([root, rel](const std::atomic<bool>& cancel) -> Runner::Done {
        GitResult r = gitlocks::Lock(root, rel, &cancel);
        const bool ok = r.ok();
        const std::string msg = FirstLineOf(r.err.empty() ? r.output : r.err);
        return [ok, rel, msg](EditorContext& c) {
            if (ok) c.Notify(ui::ToastKind::Success, "ロックしました: " + rel);
            else    c.Notify(ui::ToastKind::Error, "ロックできませんでした: " + rel + (msg.empty() ? "" : "（" + msg + "）"));
            S().locks.RequestRefresh();
        };
    });
}

void StartUnlock(EditorContext& ctx, const std::string& rel, bool force)
{
    State& s = S();
    if (s.root.empty()) return;
    (void)ctx;
    const std::string root = s.root;
    s.ops.Submit([root, rel, force](const std::atomic<bool>& cancel) -> Runner::Done {
        GitResult r = gitlocks::Unlock(root, rel, force, &cancel);
        const bool ok = r.ok();
        const std::string msg = FirstLineOf(r.err.empty() ? r.output : r.err);
        return [ok, rel, msg](EditorContext& c) {
            if (ok) c.Notify(ui::ToastKind::Success, "ロックを解除しました: " + rel);
            else    c.Notify(ui::ToastKind::Error, "ロックを解除できませんでした: " + rel + (msg.empty() ? "" : "（" + msg + "）"));
            S().locks.RequestRefresh();
        };
    });
}

// ---------------------------------------------------------------- 保存点・予報の読み込み
void StartLoadCheckpoints()
{
    State& s = S();
    if (s.root.empty() || s.ckptLoading) return;
    s.ckptLoading = true;
    s.ckptDirty = false;
    const std::string root = s.root;
    s.scan.Submit([root](const std::atomic<bool>&) -> Runner::Done {
        auto list = gitcheckpoint::List(root, {}, 100);
        std::string leak = gitcheckpoint::PushLeakRisk(root);
        return [root, list = std::move(list), leak = std::move(leak)](EditorContext&) mutable {
            State& st = S();
            st.ckptLoading = false;
            if (st.root != root) return;
            st.leakWarn = std::move(leak);
            st.ckpts = std::move(list);
            st.ckptLoaded = true;
            st.ckptAt = Clock::now();
            if (st.ckptSel >= int(st.ckpts.size())) { st.ckptSel = -1; st.diffFiles.clear(); st.diffCommit.clear(); }
        };
    });
}

void StartDiff(const std::string& commit)
{
    State& s = S();
    if (s.root.empty() || commit.empty()) return;
    s.diffLoading = true;
    s.diffCommit = commit;
    s.diffFiles.clear();
    s.diffChecked.clear();
    const std::string root = s.root;
    s.scan.Submit([root, commit](const std::atomic<bool>&) -> Runner::Done {
        auto d = gitcheckpoint::DiffToWorkTree(root, commit);
        return [root, commit, d = std::move(d)](EditorContext&) mutable {
            State& st = S();
            if (st.root != root || st.diffCommit != commit) return;
            st.diffLoading = false;
            // 戻せるのは「今と違う」「今は無い」だけ（保存点に無いファイルは対象外）
            d.erase(std::remove_if(d.begin(), d.end(), [](const gitcheckpoint::FileDiff& f) { return f.status == 'A'; }), d.end());
            st.diffFiles = std::move(d);
            st.diffChecked.assign(st.diffFiles.size(), 1);
        };
    });
}

void StartForecast(std::uint64_t treeGen)
{
    State& s = S();
    if (s.root.empty() || s.forecastBusy) return;
    s.forecastBusy = true;
    s.forecastTreeGen = treeGen;
    const std::string root = s.root;
    s.scan.Submit([root](const std::atomic<bool>& cancel) -> Runner::Done {
        auto f = conflictforecast::Run(root, &cancel);
        return [root, f = std::move(f)](EditorContext&) mutable {
            State& st = S();
            st.forecastBusy = false;
            if (st.root != root) return;
            st.forecast = std::move(f);
            st.forecastValid = true;
            st.forecastAt = Clock::now();
        };
    });
}

void ResetForRoot(const std::string& root)
{
    State& s = S();
    s.root = root;
    s.locks.SetRoot(root);
    s.ckpts.clear(); s.ckptLoaded = false; s.ckptDirty = true; s.ckptSel = -1;
    s.diffFiles.clear(); s.diffCommit.clear(); s.diffChecked.clear();
    s.forecast = {}; s.forecastValid = false; s.forecastAt = {};
    s.suggestReady = false; s.suggestText.clear();
    s.confirm = Confirm::None; s.confirmOpen = false;
    gitcheckpoint::SchedulerTick(std::string(), false, 600);   // ルートが変わったことを知らせる（次の Tick で数え直す）
}

// ---------------------------------------------------------------- 描画
void DrawLocksTab(EditorContext& ctx, const GitTeamHost& host)
{
    State& s = S();
    const gitlocks::LocksResult res = s.locks.Peek();
    if (ImGui::SmallButton("取り直す")) s.locks.RequestRefresh();
    ImGui::SameLine();
    if (s.locks.Busy()) ImGui::TextDisabled("取得中...");
    else ImGui::TextDisabled("数分ごとに自動で取ります");

    if (res.avail != gitlocks::Availability::Available)
    {
        ImGui::Spacing();
        ImGui::TextWrapped("ロックは使えません: %s", res.avail == gitlocks::Availability::Unknown ? "確認中です"
                           : (res.reason.empty() ? gitlocks::AvailabilityText(res.avail).c_str() : res.reason.c_str()));
        if (res.avail == gitlocks::Availability::Unsupported)
            ImGui::TextDisabled("GitHub などロックに対応したサーバーで使えます。");
        else if (res.avail == gitlocks::Availability::NotLfsRepo)
            ImGui::TextDisabled("Git 窓の「大きいファイル（Git LFS）」で LFS を有効にすると使えます。");
        return;
    }

    ImGui::Spacing();
    // 今のシーン / 任意のファイルをロック
    ImGui::BeginDisabled(host.currentScenePath.empty());
    if (ImGui::Button("このシーンをロックして編集")) StartLock(ctx, host.currentScenePath);
    ImGui::EndDisabled();
    ImGui::SetNextItemWidth(ui::Px(280));
    ImGui::InputTextWithHint("##lockpath", "ロックするファイル（リポジトリからのパス）", s.lockPath, sizeof(s.lockPath));
    ImGui::SameLine();
    ImGui::BeginDisabled(s.lockPath[0] == '\0');
    if (ImGui::Button("ロック")) { StartLock(ctx, s.lockPath); s.lockPath[0] = '\0'; }
    ImGui::EndDisabled();
    ImGui::Spacing();

    if (res.locks.empty()) { ImGui::TextDisabled("ロックされているファイルはありません"); return; }
    if (!res.ownerKnown) ImGui::TextDisabled("このサーバーでは自分のロックと他の人のロックを見分けられません（警告と強制解除は出しません）");

    if (ImGui::BeginTable("##locks", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY))
    {
        ImGui::TableSetupColumn("ファイル", ImGuiTableColumnFlags_WidthStretch, 3.0f);
        ImGui::TableSetupColumn("持ち主", ImGuiTableColumnFlags_WidthFixed, ui::Px(110));
        ImGui::TableSetupColumn("日時", ImGuiTableColumnFlags_WidthFixed, ui::Px(110));
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, ui::Px(110));
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < res.locks.size(); ++i)
        {
            const gitlocks::LfsLock& l = res.locks[i];
            ImGui::PushID(int(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(!res.ownerKnown ? th::TextMid : l.mine ? th::Good : th::Warn, "%s", "●");
            ImGui::SameLine();
            ImGui::TextUnformatted(l.path.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(!res.ownerKnown ? (l.owner.empty() ? "不明" : l.owner.c_str())
                                                   : l.mine ? "自分" : (l.owner.empty() ? "他の人" : l.owner.c_str()));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(l.lockedAt.size() >= 16 ? (l.lockedAt.substr(5, 5) + " " + l.lockedAt.substr(11, 5)).c_str() : l.lockedAt.c_str());
            ImGui::TableNextColumn();
            if (!res.ownerKnown)
            {
                // 自分のロックか分からないときは、通常の解除（サーバーが持ち主を確かめる）だけにする。強制解除は出さない
                if (ImGui::SmallButton("解除")) StartUnlock(ctx, l.path, false);
            }
            else if (l.mine)
            {
                if (ImGui::SmallButton("解除")) StartUnlock(ctx, l.path, false);
            }
            else if (ImGui::SmallButton("強制解除"))
            {
                s.confirm = Confirm::ForceUnlock; s.confirmOpen = true;
                s.confirmPath = l.path; s.confirmOwner = l.owner;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

void DrawCheckpointsTab(const GitTeamHost& host)
{
    State& s = S();
    // 作成・自動保存の設定
    if (ImGui::Button("今すぐ保存点を作る"))
    {
        const std::string root = s.root;
        s.ops.Submit([root](const std::atomic<bool>& cancel) -> Runner::Done {
            gitcheckpoint::CreateOptions o;
            o.cancel = &cancel;
            gitcheckpoint::CreateResult r = gitcheckpoint::Create(root, "手動", o);
            return [r](EditorContext& c) {
                if (!r.ok) c.Notify(ui::ToastKind::Error, "保存点を作れませんでした: " + FirstLineOf(r.error));
                else if (r.unchanged) c.Notify(ui::ToastKind::Info, "前の保存点から変更がないため、作りませんでした");
                else c.Notify(ui::ToastKind::Success, "保存点を作りました");
                if (r.ok && r.skippedLarge > 0)
                    c.Notify(ui::ToastKind::Warn, "100MB を超える大きいファイル " + std::to_string(r.skippedLarge) + " 件は保存点に入れていません");
                if (r.ok && !r.warnings.empty())
                    c.Notify(ui::ToastKind::Warn, "保存点に入らなかったファイルがあります: " + FirstLineOf(r.warnings));
                if (r.ok && !r.pushLeakWarning.empty())
                    c.Notify(ui::ToastKind::Warn, "注意: " + FirstLineOf(r.pushLeakWarning));
                S().ckptDirty = true;
            };
        });
    }
    ImGui::SameLine();
    bool autoOn = host.autoEnabled;
    int minutes = host.autoMinutes;
    bool changed = false;
    if (ImGui::Checkbox("自動で保存する", &autoOn)) changed = true;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui::Px(70));
    if (ImGui::InputInt("分ごと", &minutes, 0, 0)) { minutes = std::clamp(minutes, 1, 240); changed = true; }
    if (changed && host.setAuto) host.setAuto(autoOn, std::clamp(minutes, 1, 240));
    ImGui::TextDisabled("プル・ブランチ切り替え・マージなどの前にも自動で作ります。変更があるときだけ。保存点は通常の push では送られません。");
    if (!s.leakWarn.empty())
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(th::Bad, "%s。自動の保存点は止めています（手動では作れます）。", s.leakWarn.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::Spacing();

    if (s.ckptDirty || (!s.ckptLoaded && !s.ckptLoading)) StartLoadCheckpoints();
    if (!s.ckptLoaded) { ImGui::TextDisabled("読み込み中..."); return; }
    if (s.ckpts.empty()) { ImGui::TextDisabled("保存点はまだありません"); return; }

    const float listH = ImGui::GetContentRegionAvail().y * 0.5f;
    if (ImGui::BeginChild("##ckptlist", ImVec2(0, (std::max)(listH, ui::Px(120))), ImGuiChildFlags_Borders))
    {
        for (size_t i = 0; i < s.ckpts.size(); ++i)
        {
            const gitcheckpoint::Info& c = s.ckpts[i];
            char label[256];
            std::snprintf(label, sizeof(label), "%s   %s%s###ck%zu", FormatTime(c.time).c_str(), c.reason.c_str(),
                          c.skippedCount > 0 ? "   （大きいファイルの一部は入っていません）" : "", i);
            if (ImGui::Selectable(label, s.ckptSel == int(i)))
            {
                s.ckptSel = int(i);
                StartDiff(c.commit);
            }
        }
    }
    ImGui::EndChild();

    if (s.ckptSel < 0 || s.ckptSel >= int(s.ckpts.size())) { ImGui::TextDisabled("保存点を選ぶと、今との違いが出ます"); return; }
    const gitcheckpoint::Info& sel = s.ckpts[size_t(s.ckptSel)];
    ImGui::Text("%s の保存点（%s）", FormatTime(sel.time).c_str(), sel.reason.c_str());
    if (sel.skippedCount > 0)
    {
        ImGui::TextColored(th::Warn, "100MB を超える大きいファイル %d 件は、この保存点に入っていません（戻せません）", sel.skippedCount);
        if (ImGui::IsItemHovered() && !sel.skipped.empty())
        {
            std::string tip;
            for (const std::string& p : sel.skipped) tip += p + "\n";
            ImGui::SetTooltip("%s", tip.c_str());
        }
    }
    if (s.diffLoading) { ImGui::TextDisabled("今との違いを調べています..."); return; }
    if (s.diffFiles.empty()) { ImGui::TextDisabled("今の状態との違いはありません（追跡中のファイル）"); return; }

    if (ImGui::BeginChild("##ckptfiles", ImVec2(0, -ui::Px(34)), ImGuiChildFlags_Borders))
    {
        for (size_t i = 0; i < s.diffFiles.size(); ++i)
        {
            bool on = i < s.diffChecked.size() && s.diffChecked[i] != 0;
            ImGui::PushID(int(i));
            if (ImGui::Checkbox("##on", &on)) s.diffChecked[i] = on ? 1 : 0;
            ImGui::SameLine();
            const bool missing = s.diffFiles[i].status == 'D';
            ImGui::TextColored(missing ? th::Bad : th::Warn, "%s", missing ? "削除済" : "変更");
            ImGui::SameLine();
            ImGui::TextUnformatted(s.diffFiles[i].path.c_str());
            ImGui::PopID();
        }
    }
    ImGui::EndChild();

    size_t checked = 0;
    for (char c : s.diffChecked) checked += c ? 1 : 0;
    ImGui::BeginDisabled(host.gitBusy || host.playing || checked == 0);
    char btn[96];
    std::snprintf(btn, sizeof(btn), "選んだ %zu 件を戻す", checked);
    if (ImGui::Button(btn))
    {
        s.confirm = Confirm::Restore; s.confirmOpen = true;
        s.restoreCommit = sel.commit;
        s.restorePaths.clear();
        for (size_t i = 0; i < s.diffFiles.size(); ++i) if (s.diffChecked[i]) s.restorePaths.push_back(s.diffFiles[i].path);
        s.restoreLabel = std::to_string(s.restorePaths.size()) + " 件のファイル";
    }
    if (host.playing && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Play 中は戻せません。停止してから戻してください");
    ImGui::SameLine();
    ImGui::BeginDisabled(host.gitBusy || host.playing);
    const bool restoreAll = ImGui::Button("保存点の時点のファイルをすべて戻す");
    ImGui::EndDisabled();
    if (host.playing && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Play 中は戻せません。停止してから戻してください");
    if (restoreAll)
    {
        s.confirm = Confirm::Restore; s.confirmOpen = true;
        s.restoreCommit = sel.commit;
        s.restorePaths.clear();
        s.restoreLabel = "保存点にあるすべてのファイル";
    }
    ImGui::EndDisabled();
}

void DrawForecastTab(const GitTeamHost& host)
{
    State& s = S();
    ImGui::BeginDisabled(s.forecastBusy);
    if (ImGui::SmallButton("今すぐ調べる")) StartForecast(host.treeGeneration);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled(s.forecastBusy ? "調べています..." : "フェッチ済みの origin の既定ブランチと、手元の変更（未コミット + 未 push）を比べます");
    ImGui::Spacing();
    if (!s.forecastValid)
    {
        if (!s.forecastBusy) ImGui::TextDisabled("まだ調べていません");
        return;
    }
    const conflictforecast::Forecast& f = s.forecast;
    const int conflicts = f.ConflictCount();
    const ImVec4 col = !f.available ? th::TextMid : conflicts > 0 ? th::Bad : f.SameFileCount() > 0 ? th::Warn : th::Good;
    ImGui::TextColored(col, "%s", conflictforecast::SummaryText(f).c_str());
    if (f.available)
    {
        ImGui::TextDisabled("%s", f.usedMergeTree ? "判定: git merge-tree" : "判定: 変更ファイルの重なり + 中身の 3-way");
        ImGui::TextDisabled("%s", f.fetchedAt > 0 ? ("最後にフェッチした時刻: " + FormatTime(f.fetchedAt) + "（それ以降の相手の変更は含みません）").c_str()
                                                  : "最後にフェッチした時刻は分かりません");
    }
    if (!f.available || f.files.empty()) return;
    ImGui::Spacing();
    if (ImGui::BeginTable("##forecast", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY))
    {
        ImGui::TableSetupColumn("ファイル", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("予報", ImGuiTableColumnFlags_WidthFixed, ui::Px(120));
        ImGui::TableSetupColumn("理由", ImGuiTableColumnFlags_WidthStretch, 3.0f);
        ImGui::TableHeadersRow();
        for (const conflictforecast::FileForecast& ff : f.files)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(ff.path.c_str());
            ImGui::TableNextColumn();
            if (ff.level == conflictforecast::Level::Conflict) ImGui::TextColored(th::Bad, "競合しそう");
            else ImGui::TextColored(th::Warn, "同じファイルを変更中");
            ImGui::TableNextColumn(); ImGui::TextWrapped("%s", ff.detail.c_str());
        }
        ImGui::EndTable();
    }
}

void DrawModals(EditorContext& ctx, const GitTeamHost& host)
{
    State& s = S();
    if (s.confirmOpen) { ImGui::OpenPopup("確認###GitTeamConfirm"); s.confirmOpen = false; }
    bool open = true;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("確認###GitTeamConfirm", &open, ImGuiWindowFlags_AlwaysAutoResize)) return;
    if (s.confirm == Confirm::ForceUnlock)
    {
        ImGui::PushTextWrapPos(ui::Px(420));
        ImGui::TextWrapped("「%s」は %s さんがロックしています。強制的に解除すると、相手の編集中の作業とぶつかることがあります。解除しますか。",
                           s.confirmPath.c_str(), s.confirmOwner.empty() ? "他の人" : s.confirmOwner.c_str());
        ImGui::PopTextWrapPos();
        if (ImGui::Button("強制解除する")) { StartUnlock(ctx, s.confirmPath, true); s.confirm = Confirm::None; ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button("やめる")) { s.confirm = Confirm::None; ImGui::CloseCurrentPopup(); }
    }
    else if (s.confirm == Confirm::Restore)
    {
        ImGui::PushTextWrapPos(ui::Px(420));
        ImGui::TextWrapped("%s を保存点の内容に戻します。今の状態は、戻す前にもう 1 つ保存点として残します。", s.restoreLabel.c_str());
        ImGui::PopTextWrapPos();
        if (ImGui::Button("戻す"))
        {
            if (host.runTreeChange)
            {
                const std::string root = s.root, commit = s.restoreCommit;
                const std::vector<std::string> paths = s.restorePaths;
                host.runTreeChange("保存点から復元", [root, commit, paths](const GitRunOptions& opt) {
                    return gitcheckpoint::Restore(root, commit, paths, opt);
                });
                s.ckptDirty = true;
            }
            s.confirm = Confirm::None;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("やめる")) { s.confirm = Confirm::None; ImGui::CloseCurrentPopup(); }
    }
    else ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}
} // namespace

// ---------------------------------------------------------------- 公開
bool ForecastForBar(std::string& text, int& level)
{
    const State& s = S();
    if (!s.forecastValid || !s.forecast.available) return false;
    const int c = s.forecast.ConflictCount();
    const int same = s.forecast.SameFileCount();
    if (c > 0)    { text = "競合しそう " + std::to_string(c); level = 2; return true; }
    if (same > 0) { text = "同じファイルを相手も変更 " + std::to_string(same); level = 1; return true; }
    return false;
}

void NoteVisible()
{
    State& s = S();
    s.visibleAt = Clock::now();
    s.everVisible = true;
    s.locks.NoteVisible();
}

void Render(EditorContext& ctx, const GitTeamHost& host)
{
    State& s = S();
    if (host.root != s.root) ResetForRoot(host.root);
    s.host = host;
    s.ops.Drain(ctx);
    s.scan.Drain(ctx);

    // 一定間隔の自動保存（変更があるときだけ。Git 操作中・Play 中は取らない）
    gitcheckpoint::SchedulerTick(host.root, host.canAutoCheckpoint && host.autoEnabled, std::clamp(host.autoMinutes, 1, 240) * 60);

    if (host.treeGeneration != s.seenTreeGen)
    {
        s.seenTreeGen = host.treeGeneration;
        s.ckptDirty = true;
        s.locks.RequestRefresh();
    }
    if (ctx.showGitTeam) NoteVisible();

    // 競合の予報: 見えている間だけ、初回・一定時間ごと・作業ツリーが変わったとき
    if (!host.root.empty() && VisibleRecently(s) && !s.forecastBusy)
    {
        const bool stale = !s.forecastValid
            || std::chrono::duration<double>(Clock::now() - s.forecastAt).count() > kForecastSec
            || s.forecastTreeGen != host.treeGeneration;
        if (stale && !host.gitBusy) StartForecast(host.treeGeneration);
    }

    if (!ctx.showGitTeam) return;
    bool open = true;
    ImGui::SetNextWindowSize(ui::Px(640, 560), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ui::Px(500, 120), ImGuiCond_FirstUseEver);
    const bool shown = ImGui::Begin("Git チーム###GitTeam", &open);
    if (!open) ctx.showGitTeam = false;
    if (!shown) { ImGui::End(); return; }
    if (host.root.empty()) { ImGui::TextDisabled("プロジェクトを開くと使えます"); ImGui::End(); return; }

    if (ImGui::BeginTabBar("##gitteamtabs"))
    {
        if (ImGui::BeginTabItem("ロック"))      { DrawLocksTab(ctx, host);       ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("保存点"))      { DrawCheckpointsTab(host);      ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("競合の予報"))  { DrawForecastTab(host);         ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    DrawModals(ctx, host);
    ImGui::End();
}

gitlocks::LockState LockStateOf(const std::string& absPath)
{
    State& s = S();
    if (s.root.empty() || s.locks.Count() == 0 || !s.locks.Available()) return gitlocks::LockState::None;
    const std::string rel = gitlocks::ToRepoRelative(s.root, absPath);
    if (rel.empty()) return gitlocks::LockState::None;
    return s.locks.StateFor(rel);
}

namespace
{
void DrawLockMenuFor(EditorContext& ctx, const std::string& absPath, const char* lockLabel)
{
    State& s = S();
    if (s.root.empty() || absPath.empty() || !s.locks.Available()) return;
    const std::string rel = gitlocks::ToRepoRelative(s.root, absPath);
    if (rel.empty()) return;
    ImGui::Separator();
    switch (s.locks.StateFor(rel))
    {
    case gitlocks::LockState::None:
        if (ImGui::MenuItem(lockLabel)) StartLock(ctx, absPath);
        break;
    case gitlocks::LockState::Mine:
        if (ImGui::MenuItem("ロックを解除")) StartUnlock(ctx, rel, false);
        break;
    case gitlocks::LockState::Locked:
        ImGui::BeginDisabled();
        ImGui::MenuItem("ロック中（持ち主は不明）");
        ImGui::EndDisabled();
        break;
    case gitlocks::LockState::Other:
    {
        const std::string owner = s.locks.OtherOwnerOf(rel);
        const std::string label = (owner.empty() ? std::string("他の人") : owner) + " がロック中";
        ImGui::BeginDisabled();
        ImGui::MenuItem(label.c_str());
        ImGui::EndDisabled();
        break;
    }
    }
}
} // namespace

void DrawAssetLockMenu(EditorContext& ctx, const std::string& absPath)
{
    DrawLockMenuFor(ctx, absPath, "ロックして編集");
}

void DrawSceneLockMenu(EditorContext& ctx)
{
    DrawLockMenuFor(ctx, ctx.currentScenePath, "シーンファイルをロックして編集");
}

void DrawLockBadge(const std::string& absPath, float x, float y)
{
    const gitlocks::LockState st = LockStateOf(absPath);
    if (st == gitlocks::LockState::None) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = ui::PxF(5.0f);
    const ImVec4 col = st == gitlocks::LockState::Mine ? th::Good : st == gitlocks::LockState::Locked ? th::TextMid : th::Bad;
    dl->AddCircleFilled(ImVec2(x + r, y + r), r, ImGui::GetColorU32(col));
    dl->AddCircle(ImVec2(x + r, y + r), r, IM_COL32(0, 0, 0, 160));
}

void WarnIfLockedByOther(EditorContext& ctx, const std::string& absPath, const char* verb)
{
    State& s = S();
    if (s.root.empty() || absPath.empty() || !s.locks.Available() || s.locks.Count() == 0) return;
    const std::string rel = gitlocks::ToRepoRelative(s.root, absPath);
    if (rel.empty()) return;
    const std::string owner = s.locks.OtherOwnerOf(rel);
    if (owner.empty()) return;
    const auto now = Clock::now();
    if (s.warnedPath == rel && std::chrono::duration<double>(now - s.warnedAt).count() < 60.0) return;   // 同じ警告を続けて出さない
    s.warnedPath = rel;
    s.warnedAt = now;
    ctx.Notify(ui::ToastKind::Warn, owner + " が「" + FileNameOf(rel) + "」をロック中です。" + verb
               + "は続けますが、相手の変更とぶつかるかもしれません");
}

void DrawSuggestButton(EditorContext& ctx, const std::string& root, char* msgBuf, std::size_t msgCap, bool enabled)
{
    State& s = S();
    // 結果を受け取る（空のままなら入れる。UTF-8 の途中で切らない）
    if (s.suggestReady)
    {
        s.suggestReady = false;
        if (msgBuf[0] == '\0' && !s.suggestText.empty() && msgCap > 1)
        {
            size_t n = (std::min)(s.suggestText.size(), msgCap - 1);
            while (n > 0 && n < s.suggestText.size() && (static_cast<unsigned char>(s.suggestText[n]) & 0xC0) == 0x80) --n;
            std::memcpy(msgBuf, s.suggestText.data(), n);
            msgBuf[n] = '\0';
        }
    }
    const bool canClick = enabled && msgBuf[0] == '\0' && !s.suggestBusy && !root.empty();
    ImGui::BeginDisabled(!canClick);
    if (ImGui::SmallButton(s.suggestBusy ? "考え中..." : "提案"))
    {
        s.suggestBusy = true;
        s.scan.Submit([root](const std::atomic<bool>& cancel) -> Runner::Done {
            std::string text = commitsuggest::Suggest(root, &cancel);
            return [text = std::move(text)](EditorContext& c) mutable {
                State& st = S();
                st.suggestBusy = false;
                if (text.empty()) { c.Notify(ui::ToastKind::Info, "変更から提案を作れませんでした"); return; }
                st.suggestText = std::move(text);
                st.suggestReady = true;
            };
        });
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("変更したファイルから、メッセージの案を作ります（メッセージが空のときだけ）");
    (void)ctx;
}

void DrawGitWindowSummary(EditorContext& ctx)
{
    State& s = S();
    if (s.root.empty()) return;
    bool any = false;
    if (s.forecastValid && s.forecast.available && (s.forecast.ConflictCount() > 0 || s.forecast.SameFileCount() > 0))
    {
        const bool bad = s.forecast.ConflictCount() > 0;
        ImGui::TextColored(bad ? th::Bad : th::Warn, "%s", conflictforecast::SummaryText(s.forecast).c_str());
        any = true;
    }
    if (s.locks.Available() && s.locks.Count() > 0)
    {
        ImGui::TextDisabled("ロック中のファイル: %d 件", s.locks.Count());
        any = true;
    }
    if (any)
    {
        ImGui::SameLine();
        if (ImGui::SmallButton("Git チームを開く")) ctx.showGitTeam = true;
    }
}

void Shutdown()
{
    State& s = S();
    s.ops.Shutdown();
    s.scan.Shutdown();
    s.locks.Shutdown();
    gitcheckpoint::SchedulerShutdown();
}

} // namespace GitTeamPanel
} // namespace dx12e
