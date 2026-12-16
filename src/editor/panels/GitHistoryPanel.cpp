#include "editor/panels/GitPanels.h"
#include "ecs/components/Tag.h"

#include "core/VirtualGuard.h"
#include "editor/EditorIcons.h"
#include "editor/EditorTheme.h"
#include "editor/UiWidgets.h"
#include "editor/UiWidgetsGg.h"
#include "project/GitHistoryGraph.h"

#include "project/GitParse.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <ctime>
#include <memory>
#include <thread>
#include <vector>

namespace dx12e::gitui
{

namespace th = dx12e::theme;
using githistory::GitCommit;
using githistory::GraphRow;

namespace
{

constexpr int kPageSize = 500;   // 1 回に読むコミット数（「さらに読む」で続きを読む）

struct LogJob
{
    std::atomic<bool> done{false};
    std::atomic<bool> cancel{false};
    gitops::LogPage   page;
    std::string       root, path;
    int               skip = 0;
};

struct FilesJob
{
    std::atomic<bool> done{false};
    std::atomic<bool> cancel{false};
    std::vector<gitops::NameStatus> files;
    std::string       root;
    GitCommit         commit;
};

struct State
{
    std::string root, path;           // path が空ならリポジトリ全体
    std::vector<GitCommit> commits;
    std::vector<GraphRow>  rows;
    githistory::GraphBuilder gb;
    int  maxCols = 1;
    bool hasMore = false;
    bool loadedOnce = false;
    bool needReload = true;
    bool lastBusy = false;
    bool focusNext = false;
    std::string error;

    std::shared_ptr<LogJob> logJob;
    std::thread             logThread;

    int         selected = -1;
    std::string selSha;               // 再読み込みのあと選び直す
    std::shared_ptr<FilesJob> filesJob;
    std::thread               filesThread;
    std::vector<gitops::NameStatus> files;
    std::string                     filesFor;
    bool                            filesLoading = false;

    // ダイアログ
    bool        askBranch = false, askRevert = false, askRestore = false;
    // ダイアログを開いた時点のコミットの写し（一覧が読み直されても、別のコミットを指さない。添字は持たない）
    GitCommit   dlgCommit;
    bool        dlgHas = false;
    std::string dlgFile;
    std::array<char, 128> branchBuf{};
};

State& St() { static State s; return s; }

void JoinLog(State& s)
{
    if (s.logJob) s.logJob->cancel.store(true);
    if (s.logThread.joinable()) s.logThread.join();
}
void JoinFiles(State& s)
{
    if (s.filesJob) s.filesJob->cancel.store(true);
    if (s.filesThread.joinable()) s.filesThread.join();
}

void StartLog(State& s, int skip)
{
    JoinLog(s);
    auto job = std::make_shared<LogJob>();
    job->root = s.root; job->path = s.path; job->skip = skip;
    s.logJob = job;
    s.logThread = std::thread([job]()
    {
        try { job->page = gitops::ReadLog(job->root, job->skip, kPageSize, job->path, &job->cancel); }
        catch (const std::exception& ex) { job->page.ok = false; job->page.error = ex.what(); }
        job->done.store(true);
    });
}

void Reset(State& s)
{
    JoinLog(s);
    JoinFiles(s);
    s.logJob.reset();
    s.filesJob.reset();
    s.commits.clear();
    s.rows.clear();
    s.gb.Reset();
    s.maxCols = 1;
    s.hasMore = false;
    s.files.clear();
    s.filesFor.clear();
    s.filesLoading = false;
    s.selected = -1;
    s.error.clear();
    s.needReload = true;
}

void StartFiles(State& s, const GitCommit& c)
{
    JoinFiles(s);
    auto job = std::make_shared<FilesJob>();
    job->root = s.root; job->commit = c;
    s.filesJob = job;
    s.filesFor = c.hash;
    s.filesLoading = true;
    s.files.clear();
    s.filesThread = std::thread([job]()
    {
        try { job->files = gitops::CommitChanges(job->root, job->commit, &job->cancel); } catch (...) {}
        job->done.store(true);
    });
}

void Poll(State& s)
{
    if (s.logJob && s.logJob->done.load())
    {
        if (s.logThread.joinable()) s.logThread.join();
        LogJob& j = *s.logJob;
        if (j.page.ok)
        {
            if (j.skip == 0) { s.commits.clear(); s.rows.clear(); s.gb.Reset(); s.maxCols = 1; }
            if (j.path.empty()) s.gb.Append(j.page.commits, s.rows);
            for (auto& c : j.page.commits) s.commits.push_back(std::move(c));
            for (const auto& r : s.rows) s.maxCols = (std::max)(s.maxCols, r.columnCount);
            s.hasMore = j.page.hasMore;
            s.error.clear();
            s.loadedOnce = true;
            if (!s.selSha.empty())
            {
                for (size_t i = 0; i < s.commits.size(); ++i)
                    if (s.commits[i].hash == s.selSha) { s.selected = static_cast<int>(i); StartFiles(s, s.commits[i]); break; }
                s.selSha.clear();
            }
        }
        else s.error = j.page.error.empty() ? "履歴を読めませんでした" : j.page.error;
        s.logJob.reset();
    }
    if (s.filesJob && s.filesJob->done.load())
    {
        if (s.filesThread.joinable()) s.filesThread.join();
        if (s.filesJob->commit.hash == s.filesFor) { s.files = s.filesJob->files; s.filesLoading = false; }
        s.filesJob.reset();
    }
}

ImU32 LaneColor(int idx)
{
    // 枝の色はテーマのトークンから取る（毎回引くのでテーマ切り替えに追従する）
    const ImVec4* pal[] = { &th::TypeCamera, &th::TypeScene, &th::TypePhysics, &th::TypeUi,
                            &th::TypeLight,  &th::TypeAudio, &th::TypePrefab,  &th::TypeScript };   // 赤（Bad）は「エラー」の意味が強いので枝の識別には使わない
    const int n = static_cast<int>(sizeof(pal) / sizeof(pal[0]));
    return ImGui::GetColorU32(*pal[((idx % n) + n) % n]);
}

std::string DateText(long long t)
{
    const std::time_t tt = static_cast<std::time_t>(t);
    std::tm tmv{};
    localtime_s(&tmv, &tt);
    char buf[40];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tmv);
    return buf;
}

const char* StatusWord(char s)
{
    switch (s)
    {
    case 'A': return "追加";
    case 'D': return "削除";
    case 'R': return "名前変更";
    case 'C': return "コピー";
    case 'T': return "種類変更";
    default:  return "変更";
    }
}

void OpenCommitFileDiff(EditorContext& ctx, const State& s, const GitCommit& c, const gitops::NameStatus& f)
{
    DiffRequest r;
    r.path = f.path;
    r.oldPath = f.oldPath;
    r.status = f.status;
    r.leftRev = c.parents.empty() ? "-" : c.parents[0];
    r.rightRev = c.hash;
    if (f.status == 'A' || f.status == 'C') r.leftRev = (f.status == 'A') ? "-" : r.leftRev;
    if (f.status == 'D') r.rightRev = "-";
    r.title = "コミット " + c.shortHash + "  " + c.subject;
    OpenDiff(ctx, s.root, r);
}

void DrawRefChip(ImDrawList* dl, ImVec2& pos, const githistory::GitRef& r, float rowH)
{
    ImU32 col = ImGui::GetColorU32(th::TextDim);
    switch (r.kind)
    {
    case githistory::RefKind::Branch: col = ImGui::GetColorU32(r.isHead ? th::Accent : th::Info); break;
    case githistory::RefKind::RemoteBranch: col = ImGui::GetColorU32(th::TextDim); break;
    case githistory::RefKind::Tag: col = ImGui::GetColorU32(th::Warn); break;
    case githistory::RefKind::Head: col = ImGui::GetColorU32(th::Accent); break;
    }
    const std::string label = r.name;
    const ImVec2 ts = ImGui::CalcTextSize(label.c_str());
    const float padX = ui::Px(5.0f);
    const ImVec2 a(pos.x, pos.y + ui::Px(2.0f)), b(pos.x + ts.x + padX * 2.0f, pos.y + rowH - ui::Px(2.0f));
    dl->AddRect(a, b, col, ui::PxF(3.0f), 0, ui::PxF(1.0f));
    dl->AddText(ImVec2(a.x + padX, pos.y + (rowH - ts.y) * 0.5f), col, label.c_str());
    pos.x = b.x + ui::Px(4.0f);
}

void DrawList(EditorContext& ctx, State& s, const Host& host)
{
    const float rowH = (std::max)(ImGui::GetFrameHeight(), ui::Px(24.0f));
    const float laneW = ui::Px(14.0f);
    const bool graph = s.path.empty();
    const float gw = graph ? static_cast<float>((std::min)(s.maxCols, 12)) * laneW + ui::Px(8.0f) : ui::Px(4.0f);

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGuiListClipper clip;
    clip.Begin(static_cast<int>(s.commits.size()), rowH);
    while (clip.Step())
    {
        for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i)
        {
            const GitCommit& c = s.commits[static_cast<size_t>(i)];
            ImGui::PushID(i);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float w = ImGui::GetContentRegionAvail().x;
            ImGui::InvisibleButton("##row", ImVec2(w, rowH));
            const bool hovered = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right))
            {
                if (s.selected != i) { s.selected = i; StartFiles(s, c); }
            }
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 rMax(p.x + w, p.y + rowH);
            if (i == s.selected) dl->AddRectFilled(p, rMax, ImGui::GetColorU32(th::Selection));
            else if (hovered) dl->AddRectFilled(p, rMax, ImGui::GetColorU32(th::WithAlpha(th::Bg3, 0.55f)));

            if (graph && static_cast<size_t>(i) < s.rows.size())
            {
                const GraphRow& gr = s.rows[static_cast<size_t>(i)];
                auto X = [&](int col) { return p.x + ui::Px(4.0f) + (static_cast<float>((std::min)(col, 11)) + 0.5f) * laneW; };
                const float top = p.y, mid = p.y + rowH * 0.5f, bot = p.y + rowH;
                const float th1 = ui::PxF(1.6f);
                for (const auto& t : gr.through) dl->AddLine(ImVec2(X(t.col), top), ImVec2(X(t.col), bot), LaneColor(t.color), th1);
                for (const auto& u : gr.up) dl->AddLine(ImVec2(X(u.fromCol), top), ImVec2(X(gr.column), mid), LaneColor(u.color), th1);
                for (const auto& d : gr.down) dl->AddLine(ImVec2(X(gr.column), mid), ImVec2(X(d.toCol), bot), LaneColor(d.color), th1);
                const ImVec2 nc(X(gr.column), mid);
                if (gr.isMerge)
                {
                    dl->AddCircleFilled(nc, ui::PxF(4.5f), ImGui::GetColorU32(th::Bg1));
                    dl->AddCircle(nc, ui::PxF(4.5f), LaneColor(gr.color), 0, ui::PxF(2.0f));
                }
                else dl->AddCircleFilled(nc, ui::PxF(4.0f), LaneColor(gr.color));
            }

            ImVec2 tp(p.x + gw, p.y);
            const float textY = p.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f;
            const float rightW = ui::Px(190.0f);
            dl->PushClipRect(ImVec2(p.x + gw, p.y), ImVec2(p.x + w - rightW, p.y + rowH), true);
            for (const auto& r : c.refs) DrawRefChip(dl, tp, r, rowH);
            dl->AddText(ImVec2(tp.x, textY), ImGui::GetColorU32(th::Text), c.subject.c_str());
            dl->PopClipRect();
            dl->PushClipRect(ImVec2(p.x + w - rightW, p.y), ImVec2(p.x + w, p.y + rowH), true);
            dl->AddText(ImVec2(p.x + w - rightW + ui::Px(4.0f), textY), ImGui::GetColorU32(th::TextDim), c.authorName.c_str());
            const std::string dt = DateText(c.time);
            dl->AddText(ImVec2(p.x + w - ImGui::CalcTextSize(dt.c_str()).x - ui::Px(6.0f), textY), ImGui::GetColorU32(th::TextDim), dt.c_str());
            dl->PopClipRect();

            if (ImGui::BeginPopupContextItem("##ctx", ImGuiPopupFlags_MouseButtonRight))
            {
                if (ui::MenuItem(ICON_COPY, "ハッシュをコピー"))
                {
                    ImGui::SetClipboardText(c.hash.c_str());
                    ctx.Notify(ui::ToastKind::Info, "ハッシュをコピーしました: " + c.shortHash);
                }
                if (ui::MenuItem(ICON_GIT_BRANCH, "ここからブランチを作る...", nullptr, false, !host.busy))
                {
                    s.dlgCommit = c; s.dlgHas = true; s.askBranch = true; s.branchBuf.fill('\0');
                }
                if (ui::MenuItem(ICON_HISTORY, "このコミットを取り消す（revert）...", nullptr, false, !host.busy))
                {
                    s.dlgCommit = c; s.dlgHas = true; s.askRevert = true;
                }
                if (!host.webUrl.empty() && ui::MenuItem(ICON_EXTERNAL, "GitHub で開く"))
                    dx12e::guard::ShellExecuteGuarded(nullptr, "open", (host.webUrl + "/commit/" + c.hash).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
    }
    ImGui::PopStyleVar();
    if (s.hasMore)
    {
        ImGui::Spacing();
        ImGui::BeginDisabled(s.logJob != nullptr);
        if (ui::v2::Button("さらに読む")) StartLog(s, static_cast<int>(s.commits.size()));
        ImGui::EndDisabled();
    }
}

void DrawDetail(EditorContext& ctx, State& s, const Host& host)
{
    if (s.selected < 0 || s.selected >= static_cast<int>(s.commits.size())) { ImGui::TextDisabled("コミットを選ぶと、変更したファイルが出ます。"); return; }
    const GitCommit& c = s.commits[static_cast<size_t>(s.selected)];
    ImGui::TextUnformatted(c.subject.c_str());
    ImGui::TextDisabled("%s  %s <%s>  %s", c.hash.c_str(), c.authorName.c_str(), c.authorEmail.c_str(), DateText(c.time).c_str());
    if (c.parents.size() > 1) ImGui::TextDisabled("マージコミット（最初の親との差を表示）");
    ImGui::Separator();
    if (s.filesLoading) { ImGui::TextDisabled("読み込み中..."); return; }
    if (s.files.empty()) { ImGui::TextDisabled("変更したファイルはありません"); return; }
    ImGui::BeginChild("##hfiles", ImVec2(0, 0));
    int idx = 0;
    for (const auto& f : s.files)
    {
        ImGui::PushID(idx++);
        const char st[2] = {f.status, 0};
        ImGui::PushStyleColor(ImGuiCol_Text, MarkColor(f.status == 'A' ? 'A' : f.status == 'D' ? 'D' : f.status == 'R' ? 'R' : 'M'));
        ImGui::TextUnformatted(st);
        ImGui::PopStyleColor();
        ImGui::SameLine();
        std::string label = f.path;
        if (!f.oldPath.empty()) label += "  （旧: " + f.oldPath + "）";
        if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_SpanAllColumns))
            OpenCommitFileDiff(ctx, s, c, f);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s（クリックで差分）", StatusWord(f.status));
        if (ImGui::BeginPopupContextItem("##fctx"))
        {
            if (ui::MenuItem(ICON_FILE, "差分を表示")) OpenCommitFileDiff(ctx, s, c, f);
            if (ui::MenuItem(ICON_HISTORY, "このファイルの履歴")) OpenHistory(ctx, s.root, f.path);
            if (ui::MenuItem(ICON_UNDO, "このファイルをこの版に戻す...", nullptr, false, !host.busy && f.status != 'D'))
            {
                s.dlgCommit = c; s.dlgHas = true; s.dlgFile = f.path; s.askRestore = true;
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
}

void DrawDialogs(EditorContext& ctx, State& s, const Host& host)
{
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    auto commitAt = [&]() -> const GitCommit* { return s.dlgHas ? &s.dlgCommit : nullptr; };

    if (s.askBranch) { ImGui::OpenPopup("ブランチを作る###gitHistBranch"); s.askBranch = false; }
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ui::BeginModal("ブランチを作る###gitHistBranch",ImGuiWindowFlags_AlwaysAutoResize))
    {
        const GitCommit* c = commitAt();
        if (!c) ImGui::CloseCurrentPopup();
        else
        {
            ImGui::Text("コミット %s から新しいブランチを作り、そのブランチへ切り替えます。", c->shortHash.c_str());
            ImGui::TextDisabled("作業ツリーが変わります。保存していない変更があるときは、先にコミットか退避をしてください。");
            ImGui::SetNextItemWidth(ui::Px(320.0f));
            ui::InputTextWithHint("##hbname", "ブランチ名", s.branchBuf.data(), s.branchBuf.size());
            const std::string name = s.branchBuf.data();
            const bool valid = gitparse::IsValidBranchName(name);
            ImGui::BeginDisabled(!valid || host.busy);
            if (ui::v2::Button("作って切り替える"))
            {
                const std::string root = s.root, sha = c->hash;
                if (host.run) host.run("ブランチ作成", [root, name, sha]{ return gitops::CreateBranchAt(root, name, sha); }, true);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ui::v2::Button("やめる")) ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (s.askRevert) { ImGui::OpenPopup("コミットを取り消しますか###gitHistRevert"); s.askRevert = false; }
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ui::BeginModal("コミットを取り消しますか###gitHistRevert",ImGuiWindowFlags_AlwaysAutoResize))
    {
        const GitCommit* c = commitAt();
        if (!c) ImGui::CloseCurrentPopup();
        else
        {
            ImGui::PushTextWrapPos(ui::Px(460.0f));
            ImGui::Text("「%s」(%s) の変更を打ち消す、新しいコミットを作ります。", c->subject.c_str(), c->shortHash.c_str());
            ImGui::TextDisabled("履歴は書き換えません。作業ツリーが変わり、開いているシーンは読み直されます。競合したときは自動で元に戻します。");
            ImGui::PopTextWrapPos();
            ImGui::BeginDisabled(host.busy);
            if (ui::v2::Button("取り消す"))
            {
                const std::string root = s.root, sha = c->hash;
                const bool isMerge = c->parents.size() > 1;
                if (host.run) host.run("コミットの取り消し", [root, sha, isMerge]{ return gitops::RevertCommit(root, sha, isMerge); }, true);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ui::v2::Button("やめる")) ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (s.askRestore) { ImGui::OpenPopup("ファイルをこの版に戻しますか###gitHistRestore"); s.askRestore = false; }
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ui::BeginModal("ファイルをこの版に戻しますか###gitHistRestore",ImGuiWindowFlags_AlwaysAutoResize))
    {
        const GitCommit* c = commitAt();
        if (!c) ImGui::CloseCurrentPopup();
        else
        {
            ImGui::PushTextWrapPos(ui::Px(460.0f));
            ImGui::Text("%s をコミット %s の内容に戻します。", s.dlgFile.c_str(), c->shortHash.c_str());
            ImGui::TextDisabled("コミットはしません。今の中身は .dx12/discarded に退避します。");
            ImGui::PopTextWrapPos();
            ImGui::BeginDisabled(host.busy);
            if (ui::v2::Button("戻す"))
            {
                const std::string root = s.root, sha = c->hash, file = s.dlgFile;
                if (host.run) host.run("ファイルを戻す", [root, sha, file]{ return gitops::RestoreFileAt(root, sha, file); }, true);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ui::v2::Button("やめる")) ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    (void)ctx;
}

} // namespace

// ================================================================ 公開

void OpenHistory(EditorContext& ctx, const std::string& root, const std::string& path)
{
    State& s = St();
    if (s.root != root || s.path != path) { s.root = root; s.path = path; Reset(s); }
    ctx.showGitHistory = true;
    s.focusNext = true;
}

void RefreshHistory()
{
    State& s = St();
    s.selSha = (s.selected >= 0 && s.selected < static_cast<int>(s.commits.size())) ? s.commits[static_cast<size_t>(s.selected)].hash : std::string();
    s.needReload = true;
}

void ShutdownGitHistory()
{
    State& s = St();
    JoinLog(s);
    JoinFiles(s);
    s.logJob.reset();
    s.filesJob.reset();
}

void RenderGitHistoryPanel(EditorContext& ctx, const Host& host)
{
    if (!ctx.showGitHistory) return;
    State& s = St();
    ImGui::SetNextWindowSize(ui::Px(980.0f, 640.0f), ImGuiCond_FirstUseEver);
    if (s.focusNext) { ImGui::SetNextWindowFocus(); s.focusNext = false; }
    if (!ImGui::Begin("Git 履歴###GitHistory", &ctx.showGitHistory)) { ImGui::End(); return; }
    if (host.root.empty()) { ImGui::TextDisabled("プロジェクトを開くと履歴を見られます。"); ImGui::End(); return; }
    if (s.root != host.root) { s.root = host.root; s.path.clear(); Reset(s); }

    // 作業ツリーを変える操作が終わったら読み直す
    if (s.lastBusy && !host.busy) RefreshHistory();
    s.lastBusy = host.busy;
    if (s.needReload && !s.logJob)
    {
        s.needReload = false;
        StartLog(s, 0);
    }
    Poll(s);

    if (s.path.empty()) ImGui::TextUnformatted("リポジトリ全体の履歴");
    else
    {
        ImGui::Text("ファイルの履歴: %s", s.path.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("全体に戻す")) { s.path.clear(); Reset(s); }
    }
    ImGui::SameLine(0, ui::Px(16.0f));
    if (ImGui::SmallButton("読み直す")) { RefreshHistory(); }
    if (s.logJob) { ImGui::SameLine(); ImGui::TextDisabled("読み込み中..."); }
    if (!s.error.empty()) ImGui::TextColored(th::Bad, "%s", s.error.c_str());
    ImGui::Separator();

    const float h = ImGui::GetContentRegionAvail().y;
    ImGui::BeginChild("##hlist", ImVec2(0, h * 0.58f), ImGuiChildFlags_Borders);
    if (s.commits.empty() && s.loadedOnce) ImGui::TextDisabled("コミットがありません");
    DrawList(ctx, s, host);
    ImGui::EndChild();
    ImGui::BeginChild("##hdetail", ImVec2(0, 0), ImGuiChildFlags_Borders);
    DrawDetail(ctx, s, host);
    ImGui::EndChild();

    DrawDialogs(ctx, s, host);
    ImGui::End();
}

void ShutdownGitPanels()
{
    ShutdownGitDiff();
    ShutdownGitHistory();
    ShutdownGitConflicts();
}

} // namespace dx12e::gitui
