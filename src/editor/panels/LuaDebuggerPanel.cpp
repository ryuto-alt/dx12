#include "editor/panels/LuaDebuggerPanel.h"

#include "core/PathResolver.h"
#include "editor/EditorContext.h"
#include "editor/EditorIcons.h"
#include "editor/EditorTheme.h"
#include "editor/UiWidgets.h"
#include "scripting/debugger/LuaDebugger.h"
#include "scripting/debugger/LuaDebuggerStore.h"

#pragma warning(push)
#pragma warning(disable: 4201)
#include <imgui.h>
#pragma warning(pop)

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace dx12e
{

namespace
{

namespace th = dx12e::theme;
using namespace luadbg;

struct SourceCache
{
    std::string              file;      // チャンク名形式（"components/Door.lua"）
    std::string              resolved;  // 実在したパス（読めなければ空）
    std::vector<std::string> lines;
    bool                     ok = false;
    std::uint64_t            stamp = 0; // 読み直しの判定（止まるたびに読み直す）
};

struct State
{
    std::string   viewFile;             // 表示しているファイル（空 = 止まっている位置 / 最後のブレークポイント）
    char          fileInput[256] = "";
    char          watchInput[256] = "";
    char          evalInput[256] = "";
    std::string   evalResult;
    bool          evalOk = true;
    int           frame = 0;            // 選んでいるスタックフレーム
    std::uint64_t lastStopSerial = 0;
    bool          scrollToCurrent = false;
    SourceCache   src;
};

State& St() { static State s; return s; }

ImU32 Col(const ImVec4& c) { return ImGui::GetColorU32(c); }

bool ReadLines(const std::string& path, std::vector<std::string>& out)
{
    std::ifstream f(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(path.data()), path.size())), std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    std::string all = ss.str();
    out.clear();
    std::string cur;
    for (char c : all)
    {
        if (c == '\n') { if (!cur.empty() && cur.back() == '\r') cur.pop_back(); out.push_back(cur); cur.clear(); }
        else cur.push_back(c);
    }
    if (!cur.empty()) out.push_back(cur);
    return true;
}

// チャンク名（components = assets 相対 / game.lua = プロジェクト相対）から実ファイルを探す
std::string ResolveSource(const std::string& file)
{
    if (file.empty()) return {};
    namespace fs = std::filesystem;
    const std::string rel = NormalizeChunkPath(file);
    const std::string cands[] = { PathResolver::AssetsDir() + rel, PathResolver::BaseDir() + rel, PathResolver::ScriptsDir() + rel };
    for (const std::string& c : cands)
    {
        std::error_code ec;
        const fs::path p(std::u8string(reinterpret_cast<const char8_t*>(c.data()), c.size()));
        if (fs::is_regular_file(p, ec)) return c;
    }
    return {};
}

void LoadSource(State& st, const std::string& file)
{
    SourceCache& s = st.src;
    if (s.file == file && s.stamp == st.lastStopSerial) return;
    s.file = file;
    s.stamp = st.lastStopSerial;
    s.resolved = ResolveSource(file);
    s.ok = !s.resolved.empty() && ReadLines(s.resolved, s.lines);
    if (!s.ok) s.lines.clear();
}

const char* ReasonJa(StopReason r)
{
    switch (r)
    {
    case StopReason::Breakpoint: return "ブレークポイント";
    case StopReason::Step:       return "ステップ";
    case StopReason::Pause:      return "一時停止";
    case StopReason::Error:      return "エラー";
    }
    return "";
}

// ---- 変数の木 ----
void DrawVarRow(const Variable& v, const VarRef& ref, int depth);

void DrawChildren(const VarRef& ref, int depth)
{
    if (depth > 8) return;
    const std::vector<Variable> kids = Debugger::Instance().Children(ref);
    for (const Variable& k : kids)
    {
        VarRef cr = ref;
        cr.path.push_back(k.ord);
        DrawVarRow(k, cr, depth + 1);
    }
}

void DrawVarRow(const Variable& v, const VarRef& ref, int depth)
{
    char label[512];
    std::snprintf(label, sizeof(label), "%s", v.name.c_str());
    ImGui::PushID(static_cast<int>(std::hash<std::string>{}(v.name) ^ static_cast<size_t>(v.ord) * 2654435761u ^ static_cast<size_t>(depth)));
    bool open = false;
    if (v.expandable) open = ImGui::TreeNodeEx("##n", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", label);
    else ImGui::TreeNodeEx("##n", ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth, "%s", label);
    ImGui::SameLine(ui::Px(150.0f + 14.0f * static_cast<float>(std::min(depth, 4))));
    ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
    ImGui::TextUnformatted(v.type.c_str());
    ImGui::PopStyleColor();
    ImGui::SameLine(ui::Px(230.0f + 14.0f * static_cast<float>(std::min(depth, 4))));
    ui::PushMono();
    ImGui::TextUnformatted(v.value.c_str());
    ui::PopMono();
    if (open)
    {
        DrawChildren(ref, depth);
        ImGui::TreePop();
    }
    ImGui::PopID();
}

void DrawVarList(const std::vector<Variable>& vars, int frame, VarRef::Root root)
{
    if (vars.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
        ImGui::TextUnformatted("なし");
        ImGui::PopStyleColor();
        return;
    }
    for (const Variable& v : vars)
    {
        VarRef r;
        r.frame = frame; r.root = root; r.index = v.ord;
        DrawVarRow(v, r, 0);
    }
}

// ---- ソース ----
void DrawSource(State& st, const std::string& file, int curLine, bool stopped)
{
    LoadSource(st, file);
    Debugger& dbg = Debugger::Instance();
    ImGui::BeginChild("##luaSrc", ImVec2(0, ui::Px(240.0f)), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    if (!st.src.ok)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
        ImGui::TextWrapped(file.empty() ? "ファイルを選ぶか、下の欄に Lua のパスを入れてください。" : "ソースが見つかりません（%s）", file.c_str());
        ImGui::PopStyleColor();
        ImGui::EndChild();
        return;
    }
    const float lineH = ImGui::GetTextLineHeightWithSpacing();
    const float gutterW = ui::Px(52.0f);
    ui::PushMono();
    ImGuiListClipper clip;
    clip.Begin(static_cast<int>(st.src.lines.size()), lineH);
    if (st.scrollToCurrent && curLine > 0)
    {
        ImGui::SetScrollY(std::max(0.0f, (static_cast<float>(curLine) - 6.0f) * lineH));
        st.scrollToCurrent = false;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    while (clip.Step())
    {
        for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i)
        {
            const int line = i + 1;
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            const float w = (std::max)(ImGui::GetContentRegionAvail().x, ui::Px(600.0f));
            bool bpOn = false, bpEnabled = true;
            for (const Breakpoint& b : dbg.Breakpoints())
                if (b.line == line && FileMatches(b.file, file)) { bpOn = true; bpEnabled = b.enabled; break; }
            const bool isCur = stopped && line == curLine;
            if (isCur) dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + lineH), Col(th::Selection));
            ImGui::PushID(line);
            if (ImGui::InvisibleButton("##gut", ImVec2(gutterW, ImGui::GetTextLineHeight()))) dbg.ToggleBreakpoint(file, line);   // 高さ + ItemSpacing で次の行へ進む（lineH と一致）
            const bool hov = ImGui::IsItemHovered();
            ImGui::PopID();
            const float cy = p0.y + lineH * 0.5f;
            if (bpOn)
                dl->AddCircleFilled(ImVec2(p0.x + ui::Px(8.0f), cy), ui::Px(5.0f), Col(bpEnabled ? th::Bad : th::TextFaint));
            else if (hov)
                dl->AddCircleFilled(ImVec2(p0.x + ui::Px(8.0f), cy), ui::Px(5.0f), Col(th::TextFaint));
            char num[16];
            std::snprintf(num, sizeof(num), "%d", line);
            const float nw = ImGui::CalcTextSize(num).x;
            dl->AddText(ImVec2(p0.x + gutterW - nw - ui::Px(6.0f), p0.y), Col(isCur ? th::Text : th::TextFaint), num);
            if (isCur) dl->AddText(ImVec2(p0.x + ui::Px(18.0f), p0.y), Col(th::Accent), ">");
            dl->AddText(ImVec2(p0.x + gutterW + ui::Px(6.0f), p0.y), Col(th::Text), st.src.lines[static_cast<size_t>(i)].c_str());
        }
    }
    clip.End();
    ui::PopMono();
    ImGui::EndChild();
}

} // namespace

void ResetLuaDebuggerPanelForTest()
{
    St() = State{};
}

void RenderLuaDebuggerPanel(EditorContext& ctx)
{
    Debugger& dbg = Debugger::Instance();
    // 設定の読み込み（プロジェクトを切り替えたときだけ）と保存（変わったときだけ）。窓を閉じていても回す
    SyncProject(dbg, PathResolver::BaseDir());
    SaveIfChanged(dbg);

    if (!ctx.showLuaDebugger) return;
    State& st = St();

    ImGui::SetNextWindowSize(ui::Px(860.0f, 700.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Lua デバッガ###LuaDebugger", &ctx.showLuaDebugger))
    {
        ImGui::End();
        return;
    }

    const bool stopped = dbg.IsStopped();
    StopInfo stop;
    std::vector<FrameInfo> stack;
    if (stopped)
    {
        stop = dbg.Stop();
        if (stop.serial != st.lastStopSerial)
        {
            st.lastStopSerial = stop.serial;
            st.frame = 0;
            st.viewFile.clear();
            st.scrollToCurrent = true;
            st.evalResult.clear();
        }
        stack = dbg.Stack();
        if (st.frame >= static_cast<int>(stack.size())) st.frame = 0;
    }

    // ---- ボタン帯 ----
    ImGui::BeginDisabled(!stopped);
    if (ui::PrimaryButton("続行  F9")) dbg.Continue();
    ImGui::SameLine();
    if (ui::v2::Button("ステップオーバー  F10")) dbg.StepOver();
    ImGui::SameLine();
    if (ui::v2::Button("ステップイン  Ctrl+F10")) dbg.StepIn();
    ImGui::SameLine();
    if (ui::v2::Button("ステップアウト  Shift+F10")) dbg.StepOut();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(stopped);
    if (dbg.IsPauseRequested()) { if (ui::v2::Button("一時停止を取り消す")) dbg.CancelPause(); }
    else if (ui::v2::Button("次の行で止める")) dbg.Pause();
    ImGui::EndDisabled();

    bool boe = dbg.BreakOnError();
    if (ui::Checkbox("エラーで止める", &boe)) dbg.SetBreakOnError(boe);
    ImGui::SameLine();
    bool once = dbg.BreakOnceEachError();
    if (ui::Checkbox("同じエラーは 1 回だけ", &once)) dbg.SetBreakOnceEachError(once);

    // ---- 状態行 ----
    if (stopped)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, stop.reason == StopReason::Error ? th::Bad : th::Warn);
        ImGui::Text("停止中（%s）  %s:%d", ReasonJa(stop.reason), stop.file.c_str(), stop.line);
        ImGui::PopStyleColor();
        if (!stop.message.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, th::TextMid);
            ImGui::TextWrapped("%s", stop.message.c_str());
            ImGui::PopStyleColor();
        }
    }
    else
    {
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
        ImGui::TextUnformatted("実行中。ブレークポイントを置いて Play すると、その行で止まります。");
        ImGui::PopStyleColor();
    }

    // ---- ソース ----
    std::string file = st.viewFile;
    int curLine = 0;
    if (stopped && !stack.empty() && st.viewFile.empty())
    {
        const FrameInfo& f = stack[static_cast<size_t>(st.frame)];
        if (f.isLua) { file = f.file; curLine = f.line; }
        else { file = stop.file; curLine = stop.line; }
    }
    else if (stopped && !stack.empty() && NormalizeChunkPath(st.viewFile) == NormalizeChunkPath(stack[static_cast<size_t>(st.frame)].file))
        curLine = stack[static_cast<size_t>(st.frame)].line;
    if (file.empty() && !dbg.Breakpoints().empty()) file = dbg.Breakpoints().back().file;
    DrawSource(st, file, curLine, stopped);

    ImGui::SetNextItemWidth(ui::Px(260.0f));
    if (ui::InputTextWithHint("##luaFile", "表示する Lua（例 components/Door.lua）", st.fileInput, sizeof(st.fileInput), ImGuiInputTextFlags_EnterReturnsTrue))
    {
        st.viewFile = st.fileInput;
        st.scrollToCurrent = false;
    }
    ImGui::SameLine();
    if (stopped && ui::v2::Button("止まった位置へ")) { st.viewFile.clear(); st.scrollToCurrent = true; }

    ImGui::Spacing();

    // ---- 下段: コールスタック | 変数・ウォッチ・ブレークポイント ----
    if (ImGui::BeginTable("##luaLower", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV))
    {
        ImGui::TableSetupColumn("stack", ImGuiTableColumnFlags_WidthFixed, ui::Px(260.0f));
        ImGui::TableSetupColumn("vars", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextMid);
        ImGui::TextUnformatted("コールスタック");
        ImGui::PopStyleColor();
        ImGui::BeginChild("##luaStack", ImVec2(0, ui::Px(200.0f)), ImGuiChildFlags_None);
        if (!stopped)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
            ImGui::TextUnformatted("止まっているときに表示されます");
            ImGui::PopStyleColor();
        }
        for (const FrameInfo& f : stack)
        {
            char lab[320];
            if (f.isLua) std::snprintf(lab, sizeof(lab), "%s  %s:%d", f.name.c_str(), f.file.c_str(), f.line);
            else         std::snprintf(lab, sizeof(lab), "%s  [C]", f.name.c_str());
            ImGui::PushID(f.index);
            if (ImGui::Selectable(lab, st.frame == f.index) && f.isLua)
            {
                st.frame = f.index;
                st.viewFile = f.file;
                st.scrollToCurrent = true;
            }
            ImGui::PopID();
        }
        ImGui::EndChild();

        ImGui::TableSetColumnIndex(1);
        if (ImGui::BeginTabBar("##luaTabs"))
        {
            if (ImGui::BeginTabItem("ローカル"))
            {
                ImGui::BeginChild("##luaLocals", ImVec2(0, ui::Px(200.0f)), ImGuiChildFlags_None);
                if (stopped) DrawVarList(dbg.Locals(st.frame), st.frame, VarRef::Root::Local);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("アップバリュー"))
            {
                ImGui::BeginChild("##luaUp", ImVec2(0, ui::Px(200.0f)), ImGuiChildFlags_None);
                if (stopped) DrawVarList(dbg.Upvalues(st.frame), st.frame, VarRef::Root::Upvalue);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("ウォッチ"))
            {
                ImGui::BeginChild("##luaWatch", ImVec2(0, ui::Px(172.0f)), ImGuiChildFlags_None);
                const std::vector<std::string> watches = dbg.Watches();
                int removeAt = -1;
                for (size_t i = 0; i < watches.size(); ++i)
                {
                    ImGui::PushID(static_cast<int>(i));
                    if (ImGui::SmallButton("x")) removeAt = static_cast<int>(i);
                    ImGui::SameLine();
                    if (stopped)
                    {
                        const EvalResult r = dbg.Evaluate(watches[i], st.frame);
                        Variable v;
                        v.name = watches[i]; v.type = r.ok ? r.type : "error"; v.value = r.ok ? r.value : r.error;
                        v.expandable = r.ok && r.expandable; v.childCount = r.childCount; v.ord = static_cast<int>(i);
                        VarRef ref;
                        ref.frame = st.frame; ref.root = VarRef::Root::Expr; ref.expr = watches[i];
                        DrawVarRow(v, ref, 0);
                    }
                    else ImGui::TextUnformatted(watches[i].c_str());
                    ImGui::PopID();
                }
                if (removeAt >= 0) dbg.RemoveWatch(removeAt);
                ImGui::EndChild();
                ImGui::SetNextItemWidth(ui::Px(220.0f));
                if (ui::InputTextWithHint("##luaWatchAdd", "ウォッチ式（例 self.hp）", st.watchInput, sizeof(st.watchInput), ImGuiInputTextFlags_EnterReturnsTrue))
                {
                    if (st.watchInput[0]) dbg.AddWatch(st.watchInput);
                    st.watchInput[0] = '\0';
                }
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("式の評価"))
            {
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ui::InputTextWithHint("##luaEval", "式 または 代入（例 self.hp = 10）。止まっている間だけ", st.evalInput, sizeof(st.evalInput), ImGuiInputTextFlags_EnterReturnsTrue))
                {
                    if (stopped)
                    {
                        const EvalResult r = dbg.Evaluate(st.evalInput, st.frame);
                        st.evalOk = r.ok;
                        st.evalResult = r.ok ? (r.type + " : " + r.value) : r.error;
                    }
                }
                ImGui::PushStyleColor(ImGuiCol_Text, st.evalOk ? th::Text : th::Bad);
                ImGui::TextWrapped("%s", st.evalResult.c_str());
                ImGui::PopStyleColor();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("ブレークポイント"))
            {
                ImGui::BeginChild("##luaBps", ImVec2(0, ui::Px(200.0f)), ImGuiChildFlags_None);
                std::vector<Breakpoint> bps = dbg.Breakpoints();
                if (bps.empty())
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
                    ImGui::TextUnformatted("ソースの行番号をクリックして置きます。");
                    ImGui::PopStyleColor();
                }
                int removeIdx = -1;
                for (size_t i = 0; i < bps.size(); ++i)
                {
                    ImGui::PushID(static_cast<int>(i));
                    bool en = bps[i].enabled;
                    if (ui::Checkbox("##en", &en))
                    {
                        std::vector<Breakpoint> same;
                        for (const Breakpoint& b : bps) if (b.file == bps[i].file) same.push_back(b);
                        for (Breakpoint& b : same) if (b.line == bps[i].line) b.enabled = en;
                        dbg.SetBreakpoints(bps[i].file, same);
                    }
                    ImGui::SameLine();
                    ImGui::Text("%s:%d", bps[i].file.c_str(), bps[i].line);
                    if (!bps[i].condition.empty()) { ImGui::SameLine(); ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim); ImGui::Text("if %s", bps[i].condition.c_str()); ImGui::PopStyleColor(); }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("削除")) removeIdx = static_cast<int>(i);
                    ImGui::PopID();
                }
                if (removeIdx >= 0) dbg.RemoveBreakpoint(bps[static_cast<size_t>(removeIdx)].file, bps[static_cast<size_t>(removeIdx)].line);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        ImGui::EndTable();
    }

    ImGui::End();
}

} // namespace dx12e
