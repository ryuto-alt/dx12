#include "editor/panels/UndoHistoryPanel.h"

#include "editor/panels/UndoHistoryLogic.h"
#include "editor/EditorCommands.h"   // cmd::IsBlockingModalOpen（Ctrl+Alt+Z をモーダルの背後で効かせない）
#include "editor/EditorContext.h"
#include "editor/EditorIcons.h"
#include "editor/EditorTheme.h"
#include "editor/GgTabIds.gen.h"
#include "editor/UiWidgets.h"
#include "gui/UiClock.h"

#pragma warning(push)
#pragma warning(disable: 4201)
#include <imgui.h>
#pragma warning(pop)

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <string>
#include <unordered_set>
#include <vector>

namespace dx12e
{

namespace
{

namespace th = dx12e::theme;
using namespace undohist;

// タブ番号は GG の tabIds から引く。id が表から消える（sync で落ちる）と TabNoOf は 0 を返すので、ここでビルドを止める。
static_assert(theme::gg::TabNoOf("undoHistory") == 43, "GG tokens.tabIds に 43 undoHistory が無い（GG final v3.1.1 / O3）");

// 表の 1 行（描画の単位）。まとめた行・1 件・中身（AI の内訳）・初期状態の行がある。
struct FlatRow
{
    std::string idStr;           // ImGui の ID（UI テストが引く: 初期状態 = "origin" / 1 件 = "e<通し番号>" / まとめた行 = "g<最初の通し番号>" / 中身 = "k<通し番号>_<n>"）
    std::string label;
    u64         tsMs = 0;
    bool        hasTime = false;
    bool        info = false;    // 中身の説明行（押せない。薄い文字）
    i32         jump = -1;       // ダブルクリックの行き先（JumpTo の引数）
    bool        current = false;
    bool        redo = false;
    bool        ai = false;
    int         depth = 0;
    int         chevron = 0;     // 0 = 無し / 1 = 閉じている / 2 = 開いている
    u64         expandKey = 0;   // 開閉の印（UndoEntryInfo::seq）
};

struct State
{
    char query[96] = "";
    std::string lastQuery;
    std::unordered_set<u64> expanded;
    u64 expandVersion = 0;
    i32 sel = -2;                // 選んだ行の通し番号（-1 = 初期状態 / -2 = 無し）

    // 履歴の写し（変わったときだけ作り直す。毎フレームは行を描くだけ）
    bool   cacheValid = false;
    u64    cacheEdit = 0, cachePush = 0, cacheExpand = 0;
    size_t cacheU = 0, cacheR = 0;
    std::vector<UndoEntryInfo> undo, redo;
    std::vector<FlatRow> flat;
    int rowCount = 0;            // 直近のフレームの行数（テスト用）
    double lastRenderUs = 0.0;   // 直近のフレームで窓の描画にかかった時間（マイクロ秒。テスト用の計測）
};

State& St() { static State s; return s; }

constexpr const char* kOriginLabel = "初期状態";

const UndoEntryInfo* EntryAt(const State& st, i32 idx)
{
    if (idx < 0) return nullptr;
    const size_t u = st.undo.size();
    const size_t i = static_cast<size_t>(idx);
    if (i < u) return &st.undo[i];
    if (i - u < st.redo.size()) return &st.redo[i - u];
    return nullptr;
}

void PushEntryRow(State& st, const UndoSystem& /*us*/, i32 idx, int depth)
{
    const UndoEntryInfo* e = EntryAt(st, idx);
    if (!e) return;
    const bool redo = static_cast<size_t>(idx) >= st.undo.size();
    FlatRow r;
    r.idStr = "e" + std::to_string(idx);
    r.label = e->name;
    r.tsMs = e->tsMs; r.hasTime = true;
    r.jump = idx;
    r.current = !redo && idx == CurrentIndex(st.undo.size());
    r.redo = redo; r.ai = e->isAi; r.depth = depth;
    r.expandKey = e->seq;
    const bool open = e->children > 0 && st.expanded.count(e->seq) != 0;
    r.chevron = e->children > 0 ? (open ? 2 : 1) : 0;
    const u32 childCount = e->children;
    st.flat.push_back(std::move(r));
    if (!open) return;
    // 中身の名前は UndoSystem が公開していない（UndoCore.h は A1 の IF 以外で形を変えない）ので、件数だけを 1 行で示す。
    FlatRow c;
    c.idStr = "k" + std::to_string(idx) + "_0";
    c.label = std::to_string(childCount) + " 件の変更を束ねています";
    c.info = true; c.redo = redo; c.ai = false; c.depth = depth + 1;
    st.flat.push_back(std::move(c));
}

void Rebuild(State& st, const UndoSystem& us)
{
    us.Entries(st.undo, st.redo);
    st.flat.clear();
    const std::string q = st.query;

    // 初期状態（最初まで全部戻す）
    if (MatchesQuery(kOriginLabel, q))
    {
        FlatRow r;
        r.idStr = "origin"; r.label = kOriginLabel; r.jump = -1; r.current = st.undo.empty();
        st.flat.push_back(std::move(r));
    }
    const std::vector<Group> groups = BuildGroups(st.undo, st.redo);
    for (const Group& g : groups)
    {
        if (!MatchesQuery(g.name, q)) continue;
        if (g.Count() <= 1)
        {
            PushEntryRow(st, us, g.first, 0);
            continue;
        }
        const bool open = st.expanded.count(g.seq) != 0;
        FlatRow r;
        r.idStr = "g" + std::to_string(g.first);
        r.label = GroupLabel(g);
        r.tsMs = g.tsMs; r.hasTime = true;
        r.jump = JumpTarget(g);
        r.current = IsCurrent(g, st.undo.size());
        r.redo = g.side == Side::Redo; r.ai = g.isAi;
        r.chevron = open ? 2 : 1; r.expandKey = g.seq;
        st.flat.push_back(std::move(r));
        if (open)
            for (i32 i = g.first; i <= g.last; ++i) PushEntryRow(st, us, i, 1);
    }
}

void Refresh(State& st, const UndoSystem& us)
{
    const bool changed = !st.cacheValid || st.cacheEdit != us.EditSeq() || st.cachePush != us.PushSeq()
        || st.cacheU != us.UndoDepth() || st.cacheR != us.RedoDepth() || st.cacheExpand != st.expandVersion
        || st.lastQuery != st.query;
    if (!changed) return;
    // 積み直し・全消し・上限の押し出しで中身が入れ替わったら、選んだ行の通し番号は別の物を指す。外す。
    if (st.cacheValid && (st.cachePush != us.PushSeq() || st.cacheU + st.cacheR != us.UndoDepth() + us.RedoDepth())) st.sel = -2;
    Rebuild(st, us);
    st.cacheValid = true;
    st.cacheEdit = us.EditSeq(); st.cachePush = us.PushSeq();
    st.cacheU = us.UndoDepth(); st.cacheR = us.RedoDepth();
    st.cacheExpand = st.expandVersion; st.lastQuery = st.query;
    if (st.sel >= static_cast<i32>(st.cacheU + st.cacheR)) st.sel = -2;
}

ImU32 Col(const ImVec4& c) { return ImGui::GetColorU32(c); }

enum class RowAct { None, Select, Jump, Toggle };

// 1 行を描く。押された結果を返す（flat は描いている最中に変えない。反映は呼び出し側が描画の後で行う）。
RowAct DrawRow(const State& st, const FlatRow& r, bool focused, bool deterministic, double now)
{
    const float h = ui::Px(24.0f);
    const float indent = ui::Px(8.0f + 14.0f * static_cast<float>(r.depth));
    const float chevW = ui::Px(18.0f);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 p1(p0.x + w, p0.y + h);

    ImGui::PushID(r.idStr.c_str());
    bool chevClicked = false;
    if (r.chevron != 0)
    {
        ImGui::SetCursorScreenPos(ImVec2(p0.x + indent, p0.y));
        chevClicked = ImGui::InvisibleButton("##c", ImVec2(chevW, h));
    }
    const bool chevHover = r.chevron != 0 && ImGui::IsItemHovered();
    bool hovered = false, clicked = false, dbl = false;
    ImGui::SetCursorScreenPos(ImVec2(p0.x + indent + chevW, p0.y));
    const ImVec2 bodySize((std::max)(1.0f, w - indent - chevW), h);
    if (!r.info)
    {
        clicked = ImGui::InvisibleButton("##r", bodySize);   // 面は自前で塗る（ImGui の Selectable の色に頼らない）
        hovered = ImGui::IsItemHovered();
        dbl = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
    }
    else
    {
        ImGui::Dummy(bodySize);
    }
    ImGui::PopID();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool selected = !r.info && r.jump == st.sel && r.chevron != 2;
    const bool rowHover = hovered || chevHover;
    if (selected)                   dl->AddRectFilled(p0, p1, Col(rowHover ? th::SelectionActive : th::Selection));
    else if (rowHover && !r.info)   dl->AddRectFilled(p0, p1, Col(th::SelectionHover));

    // 現在位置の指針（黄の予算 04: 選択行の左指針。窓がフォーカス外なら NeedleDim。窓の中でこの 1 本だけ）
    if (r.current)
        ui::deco::NeedleBar(dl, p0, ImVec2(p0.x + th::AccentPx(), p1.y), ImGui::GetColorU32(focused ? th::Accent : th::NeedleDim));

    const float cy = (p0.y + p1.y) * 0.5f;
    if (r.chevron != 0)
        ui::DrawIconCentered(dl, r.chevron == 2 ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT,
                             ImVec2(p0.x + indent + chevW * 0.5f, cy), Col(th::TextDim), ui::Px(14.0f));

    float tx = p0.x + indent + chevW + ui::Px(4.0f);
    if (r.ai)
    {
        // AI（MCP）の項目は雲の印（アイコンは種別の表に MCP が無いので、MCP ブリッジ窓と同じ ICON_CLOUD）
        ui::DrawIconCentered(dl, ICON_CLOUD, ImVec2(tx + ui::Px(7.0f), cy), Col(r.redo ? th::TextFaint : th::TextMid), ui::Px(14.0f));
        tx += ui::Px(20.0f);
    }
    const ImVec4& tcol = r.info ? th::TextFaint : (r.redo ? th::TextDim : th::Text);   // redo 側は 1 段落とす（t3）
    const float fh = ImGui::GetTextLineHeight();
    float rightLimit = p1.x - ui::Px(8.0f);
    if (r.hasTime)
    {
        const std::string t = FormatTime(r.tsMs, now, deterministic);
        const float tw = ImGui::CalcTextSize(t.c_str()).x;
        dl->AddText(ImVec2(rightLimit - tw, cy - fh * 0.5f), Col(th::TextFaint), t.c_str());
        rightLimit -= tw + ui::Px(10.0f);
    }
    dl->PushClipRect(ImVec2(tx, p0.y), ImVec2((std::max)(tx, rightLimit), p1.y), true);   // 名前は時刻に重ならないよう切る
    dl->AddText(ImVec2(tx, cy - fh * 0.5f), Col(tcol), r.label.c_str());
    dl->PopClipRect();

    if (chevClicked) return RowAct::Toggle;
    if (dbl)         return RowAct::Jump;
    if (clicked)     return RowAct::Select;
    return RowAct::None;
}

// Ctrl+Alt+Z で窓を開閉する。表（EditorCommandTable.h の edit.history）は同じキーを持つが、
// EditorCommands.cpp の Execute には edit.history の分岐が無い（W2 では凍結）ので、キーはここで見る。
void HandleShortcut(EditorContext& ctx)
{
    if (!ctx.appForeground || cmd::IsBlockingModalOpen(ctx)) return;
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || ImGui::IsAnyItemActive() || ctx.mouseCaptured) return;
    if (!(io.KeyCtrl && io.KeyAlt && !io.KeyShift)) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Z, /*repeat=*/false)) ctx.showUndoHistory = !ctx.showUndoHistory;
}

// 選んだ行（無ければ現在位置）の詳細。束ねた中身の名前の一覧（Describe() が無いコマンドは名前だけ）。
void DrawDetail(const State& st, const UndoSystem& /*us*/, double now, bool deterministic)
{
    const i32 cur = CurrentIndex(st.undo.size());
    const i32 idx = st.sel != -2 ? st.sel : cur;
    if (idx == -1)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextMid);
        ImGui::TextUnformatted(kOriginLabel);
        ImGui::PopStyleColor();
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
        ImGui::TextWrapped("履歴の最初まで全部戻します。ダブルクリックで移動します。");
        ImGui::PopStyleColor();
        return;
    }
    const UndoEntryInfo* e = EntryAt(st, idx);
    if (!e) return;
    ImGui::PushStyleColor(ImGuiCol_Text, th::TextMid);
    ImGui::TextUnformatted(e->name.c_str());
    ImGui::PopStyleColor();
    ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
    const bool redo = static_cast<size_t>(idx) >= st.undo.size();
    const char* state = idx == cur ? "現在の位置" : redo ? "戻した先（やり直せる）" : "過去";
    ImGui::Text("%s  /  %s  /  %s", state, e->isAi ? "AI (MCP) の操作" : "人の操作", FormatTime(e->tsMs, now, deterministic).c_str());
    if (e->children > 0) ImGui::Text("内訳: %u 件の変更を束ねています", static_cast<unsigned>(e->children));
    else                 ImGui::TextUnformatted("内訳: なし（名前のみ）");
    ImGui::PopStyleColor();
}

} // namespace

void ResetUndoHistoryPanelForTest()
{
    State& st = St();
    st.query[0] = '\0';
    st.lastQuery.clear();
    st.expanded.clear();
    ++st.expandVersion;
    st.sel = -2;
    st.cacheValid = false;
}

int UndoHistoryPanelRowCountForTest() { return St().rowCount; }
double UndoHistoryPanelLastRenderUsForTest() { return St().lastRenderUs; }

// 置かれた移動の要求を 1 フレーム 1 歩ずつ進める（窓が閉じていても毎フレーム呼ばれる）。
// 実行は Application のフレーム境界の pendingUndo / pendingRedo 経路（cmdList を結んで Undo / Redo する）。
void PumpJump(EditorContext& ctx)
{
    if (!HasPendingJump()) return;
    static size_t lastU = static_cast<size_t>(-1);
    static int stall = 0;
    static int lastDir = 0;
    auto finish = [&]() { i32 dummy; TakeJump(dummy); lastU = static_cast<size_t>(-1); stall = 0; lastDir = 0; };
    if (ctx.isPlaying)
    {
        finish();
        ctx.Notify(ui::ToastKind::Warn, "Play 中は履歴を移動できません。停止してから操作してください");
        return;
    }
    if (ctx.pendingUndo || ctx.pendingRedo) return;   // 前の 1 歩がまだ実行されていない
    const i32 target = PendingJump().index;
    const size_t u = ctx.undoSystem.UndoDepth();
    const i64 total = static_cast<i64>(u + ctx.undoSystem.RedoDepth());
    if (target < -1 || target >= total)
    {
        finish();
        ctx.Notify(ui::ToastKind::Warn, JumpFailMessage("index_out_of_range"));
        return;
    }
    const int dir = JumpStepDir(static_cast<i64>(u) - 1, target);
    if (dir == 0) { finish(); return; }
    if (u == lastU && ++stall > 5)
    {
        finish();
        ctx.Notify(ui::ToastKind::Warn, JumpFailMessage("移動が進まない"));
        return;
    }
    // 前の 1 歩のあとに Undo の深さがちょうど 1 だけ動いていなければ、途中で人の編集や Ctrl+Z / Y が入った。
    // 続けると行き先がずれるので止める。
    if (lastU != static_cast<size_t>(-1) && u != lastU
        && static_cast<i64>(u) != static_cast<i64>(lastU) + lastDir)
    {
        finish();
        ctx.Notify(ui::ToastKind::Warn, JumpFailMessage("他の操作が入ったため"));
        return;
    }
    if (u != lastU) stall = 0;
    lastU = u;
    lastDir = dir;
    if (dir < 0) ctx.pendingUndo = true; else ctx.pendingRedo = true;
}

void RenderUndoHistoryPanel(EditorContext& ctx)
{
    PumpJump(ctx);
    HandleShortcut(ctx);
    State& st = St();
    if (!ctx.showUndoHistory) { st.rowCount = 0; return; }

    // 描画の所要時間（100 行でも cpuScopeMs.editorUi を 0.05ms 以上増やさないことを UI テストが確かめる）
    struct RenderTimer
    {
        State& s; std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        ~RenderTimer() { s.lastRenderUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count(); }
    } renderTimer{st};

    // ### 付きの固定 ID（UI 自動テストと WorkspaceManager が窓を引く。表示名を変えても壊れない）
    if (!ImGui::Begin("Undo 履歴###UndoHistory", &ctx.showUndoHistory))
    {
        st.rowCount = 0;
        ImGui::End();
        return;
    }
    const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    const bool deterministic = ui::clock::Deterministic();
    const double now = ui::clock::Now();

    ImGui::SetNextItemWidth(-FLT_MIN);
    ui::SearchField("##undoSearch", st.query, sizeof(st.query), "履歴を検索");

    Refresh(st, ctx.undoSystem);
    st.rowCount = static_cast<int>(st.flat.size());

    const float detailH = ui::Px(78.0f);
    const float listH = (std::max)(ui::Px(60.0f), ImGui::GetContentRegionAvail().y - detailH - ImGui::GetStyle().ItemSpacing.y);

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##undoList", ImVec2(0, listH), ImGuiChildFlags_None, ImGuiWindowFlags_None);
    ImGui::PopStyleVar();   // WindowPadding（子窓を作った後は不要）

    if (!st.flat.empty())
    {
        // 行の高さは一定なので、見える行だけ描く（100 行でも描画は窓に収まる分だけ）。
        RowAct act = RowAct::None;
        const FlatRow* actRow = nullptr;
        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(st.flat.size()), ui::Px(24.0f));
        while (clip.Step())
        {
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i)
            {
                const FlatRow& r = st.flat[static_cast<size_t>(i)];
                const RowAct a = DrawRow(st, r, focused, deterministic, now);
                if (a != RowAct::None) { act = a; actRow = &r; }
            }
        }
        clip.End();
        if (actRow)
        {
            if (act == RowAct::Toggle)
            {
                if (!st.expanded.erase(actRow->expandKey)) st.expanded.insert(actRow->expandKey);
                ++st.expandVersion;
            }
            else
            {
                st.sel = actRow->jump;
                // ダブルクリック: JumpTo は要求として置く（モデルの再読み込みを伴うので、窓の Pump が 1 歩ずつ pendingUndo / pendingRedo で進める）
                if (act == RowAct::Jump && actRow->jump != CurrentIndex(st.undo.size()))
                    RequestJump(actRow->jump);
            }
        }
    }
    // 空の表示（履歴が無い / 検索に一致する行が無い）
    if (st.flat.empty() || (st.undo.empty() && st.redo.empty()))
    {
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
        ImGui::Dummy(ImVec2(0, ui::Px(6.0f)));
        ImGui::Indent(ui::Px(10.0f));
        ImGui::TextUnformatted(st.flat.empty() ? "一致する履歴はありません" : "履歴はまだありません");
        ImGui::Unindent(ui::Px(10.0f));
        ImGui::PopStyleColor();
    }
    // Enter: 選んだ行へ移動（窓にフォーカスがあるとき）
    if (focused && st.sel != -2 && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Enter, false)
        && st.sel != CurrentIndex(st.undo.size()))
        RequestJump(st.sel);
    ImGui::EndChild();
    ImGui::PopStyleVar();   // ItemSpacing

    ImGui::Separator();
    ImGui::BeginChild("##undoDetail", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_None);
    DrawDetail(st, ctx.undoSystem, now, deterministic);
    ImGui::EndChild();

    ImGui::End();
}

} // namespace dx12e
