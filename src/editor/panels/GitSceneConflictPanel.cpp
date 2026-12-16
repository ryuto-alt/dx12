#include "editor/panels/GitPanels.h"

#include "editor/EditorIcons.h"
#include "editor/EditorTheme.h"
#include "editor/UiWidgets.h"
#include "project/SceneDiff.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

namespace dx12e::gitui
{

namespace th = dx12e::theme;

namespace
{

struct FileState
{
    gitops::SceneConflictFile file;
    std::vector<char>         takeTheirs;   // 競合 1 件ごと。0 = 自分（ours）/ 1 = 相手（theirs）
};

struct State
{
    std::string             root;
    std::vector<FileState>  files;
    bool                    dirty = true;
    bool                    lastBusy = false;
    std::chrono::steady_clock::time_point lastLoad{};
};

State& St() { static State s; return s; }

void Load(State& s)
{
    s.files.clear();
    if (!s.root.empty())
    {
        for (auto& f : gitops::ListSceneConflictFiles(s.root))
        {
            FileState fs;
            fs.takeTheirs.assign(f.conflicts.size(), 0);
            fs.file = std::move(f);
            s.files.push_back(std::move(fs));
        }
    }
    s.dirty = false;
    s.lastLoad = std::chrono::steady_clock::now();
}

std::string ValueText(bool has, const nlohmann::json& v)
{
    if (!has) return "(なし)";
    return scenediff::DescribeValue(v, 80);
}

std::string ConflictLabel(const scenemerge::SceneConflict& c)
{
    std::string name = c.entityName.empty() ? std::string("(名前なし)") : c.entityName;
    if (c.type == "setting") return "シーンの設定  " + c.component + (c.field.empty() ? "" : "." + c.field);
    if (c.type == "entity") return "エンティティ  " + name;
    if (c.type == "component") return name + "  /  " + c.component + "（コンポーネント）";
    return name + "  /  " + c.component + (c.field.empty() ? "" : "." + c.field);
}

} // namespace

int CountSceneConflictFiles(const std::string& root)
{
    if (root.empty()) return 0;
    return static_cast<int>(gitops::ListSceneConflictFiles(root).size());
}

void RefreshSceneConflicts() { St().dirty = true; }

void ShutdownGitConflicts()
{
    State& s = St();
    s.files.clear();
    s.dirty = true;
}

void RenderGitSceneConflictPanel(EditorContext& ctx, const Host& host)
{
    if (!ctx.showGitConflicts) return;
    State& s = St();
    ImGui::SetNextWindowSize(ui::Px(820.0f, 560.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("シーンの競合###GitSceneConflicts", &ctx.showGitConflicts)) { ImGui::End(); return; }
    if (host.root.empty()) { ImGui::TextDisabled("プロジェクトを開くと使えます。"); ImGui::End(); return; }
    if (s.root != host.root) { s.root = host.root; s.dirty = true; }
    if (s.lastBusy && !host.busy) s.dirty = true;
    s.lastBusy = host.busy;
    if (s.dirty) Load(s);

    if (ImGui::SmallButton("読み直す")) s.dirty = true;
    ImGui::Separator();
    if (s.files.empty())
    {
        ImGui::TextDisabled("解決する競合はありません。");
        ImGui::End();
        return;
    }
    ImGui::TextWrapped("同じ場所を両側で変えたものです。項目ごとに、自分の変更か相手の変更かを選んでください。選ばなかった項目は自分の変更のままです。");

    int fi = 0;
    for (FileState& fs : s.files)
    {
        ImGui::PushID(fi++);
        const bool open = ImGui::CollapsingHeader((fs.file.scene + "  (" + std::to_string(fs.file.conflicts.size()) + " 件)").c_str(), ImGuiTreeNodeFlags_DefaultOpen);
        if (open)
        {
            if (ImGui::SmallButton("すべて自分")) std::fill(fs.takeTheirs.begin(), fs.takeTheirs.end(), static_cast<char>(0));
            ImGui::SameLine();
            if (ImGui::SmallButton("すべて相手")) std::fill(fs.takeTheirs.begin(), fs.takeTheirs.end(), static_cast<char>(1));
            ImGui::SameLine(0, ui::Px(16.0f));
            ImGui::BeginDisabled(host.busy);
            if (ui::v2::Button("この内容で解決する"))
            {
                const std::string root = s.root;
                const gitops::SceneConflictFile file = fs.file;
                std::vector<bool> take;
                for (char c : fs.takeTheirs) take.push_back(c != 0);
                if (host.run) host.run("シーンの競合を解決", [root, file, take]{ return gitops::ResolveSceneConflicts(root, file, take); }, true);
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("選んだ内容でシーンを書き出し、解決済みにします。コミットは別に行います。");
            if (fs.file.legacy)
            {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(th::Warn, "旧形式のため全体を書き直します。");
                ImGui::TextDisabled("解決すると、このシーンのファイルは現在の形式で書き直され、行の差分が大きくなります。");
                ImGui::PopTextWrapPos();
            }

            for (size_t i = 0; i < fs.file.conflicts.size(); ++i)
            {
                const auto& c = fs.file.conflicts[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::Separator();
                ImGui::TextUnformatted(ConflictLabel(c).c_str());
                bool theirs = fs.takeTheirs[i] != 0;
                if (ToggleButton("自分", !theirs)) fs.takeTheirs[i] = 0;
                ImGui::SameLine();
                ImGui::TextColored(th::Info, "%s", ValueText(c.hasOurs, c.ours).c_str());
                if (ToggleButton("相手", theirs)) fs.takeTheirs[i] = 1;
                ImGui::SameLine();
                ImGui::TextColored(th::Warn, "%s", ValueText(c.hasTheirs, c.theirs).c_str());
                ImGui::TextDisabled("元: %s", ValueText(c.hasBase, c.base).c_str());
                if (c.type == "entity" && !c.guid.empty() && host.selectEntity)
                {
                    ImGui::SameLine(0, ui::Px(12.0f));
                    if (ImGui::SmallButton("ヒエラルキーで選ぶ")) host.selectEntity(c.guid);
                }
                ImGui::PopID();
            }
        }
        ImGui::PopID();
    }
    ImGui::End();
}

} // namespace dx12e::gitui
