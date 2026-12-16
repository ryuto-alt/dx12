#include "editor/panels/AssetUsagePanel.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "core/Logger.h"
#include "core/PathResolver.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/EntityRefs.h"
#include "ecs/components/NameTag.h"
#include "editor/AssetUsageLogic.h"
#include "editor/EditorContext.h"
#include "editor/EditorIcons.h"
#include "editor/EditorTheme.h"
#include "editor/RecycleBin.h"
#include "editor/UiWidgets.h"
#include "editor/UiWidgetsGg.h"
#include "gui/VirtualInputImGui.h"   // AnchorLastItem（dx12_imgui_find 用）
#include "scene/Scene.h"

#pragma warning(push)
#pragma warning(disable: 4201)
#include <imgui.h>
#pragma warning(pop)

namespace dx12e
{

namespace
{
namespace au = assetusage;
namespace fs = std::filesystem;
namespace th = dx12e::theme;

struct State
{
    // 共有の索引（参照元の窓 / 未使用の窓どちらも「いま」を読み直して作る）
    au::Index idx;
    bool   built = false;
    double buildMs = 0.0;

    // 参照元の窓
    std::vector<au::Ref> refs;
    std::string refsFor;

    // 未使用の窓
    std::vector<au::UnusedItem> unused;
    std::set<std::string> sel;
    bool   unusedScanned = false;
    bool   confirmOpen = false;
    std::string trashError;
};

State& St() { static State s; return s; }

fs::path AssetsRoot() { std::string a = PathResolver::AssetsDir(); while (!a.empty() && (a.back() == '/' || a.back() == '\\')) a.pop_back(); return fs::path(a); }

void Rebuild(State& s)
{
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<fs::path> extra;
    // プロジェクトの設定（assets の外のデータ JSON）も参照元になりうる
    std::string base = PathResolver::BaseDir();
    while (!base.empty() && (base.back() == '/' || base.back() == '\\')) base.pop_back();
    for (const char* n : { "project.json", "settings.json" })
    {
        std::error_code ec;
        const fs::path p = fs::path(base) / n;
        if (fs::is_regular_file(p, ec)) extra.push_back(p);
    }
    std::string sc = PathResolver::ScriptsDir();
    while (!sc.empty() && (sc.back() == '/' || sc.back() == '\\')) sc.pop_back();
    s.idx = au::Build(AssetsRoot(), extra, fs::path(sc));
    s.built = true;
    s.buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

bool SamePath(const std::string& a, const std::string& b)
{
    if (a.empty() || b.empty()) return false;
    std::error_code ec;
    return au::Lower(fs::path(a).lexically_normal().generic_string()) == au::Lower(fs::path(b).lexically_normal().generic_string());
}

// 参照元の行を押した: シーンを開いてエンティティを選ぶ。
void RequestOpen(EditorContext& ctx, const au::Ref& r, const au::EntityHit* hit)
{
    auto& u = ctx.assetUsage;
    std::string abs = PathResolver::AssetsDir() + r.holder;
    u.pendingSceneAbs = abs;
    u.pendingGuid = hit ? hit->guid : std::string();
    u.pendingName = hit ? hit->name : std::string();
    u.loadRequested = false;
    u.pendingFrames = 0;
}

// 読み込み待ち → エンティティ選択（窓が閉じていても進める）。
void PumpPending(EditorContext& ctx, Scene* scene)
{
    auto& u = ctx.assetUsage;
    if (u.pendingSceneAbs.empty()) return;
    if (SamePath(ctx.currentScenePath, u.pendingSceneAbs) && scene && ctx.pendingLoadPath.empty())
    {
        auto& reg = scene->GetRegistry();
        entt::entity found = entt::null;
        if (!u.pendingGuid.empty())
        {
            const uint64_t g = ParseEntityGuidHex(u.pendingGuid);
            if (g != 0) found = FindEntityByGuid(reg, g);
        }
        if (found == entt::null && !u.pendingName.empty())
            for (auto e : reg.view<NameTag>())
                if (reg.get<NameTag>(e).name == u.pendingName) { found = e; break; }
        if (found != entt::null) ctx.Select(found);
        else if (!u.pendingGuid.empty() || !u.pendingName.empty()) ctx.Notify(ui::ToastKind::Info, "そのエンティティは、いまのシーンに見つかりませんでした");
        u = EditorContext::AssetUsageUi{ u.refsOpen, u.refsDirty, u.refsTarget, {}, {}, {}, false, 0 };
        return;
    }
    if (!u.loadRequested)
    {
        ctx.pendingLoadPath = u.pendingSceneAbs;   // 未保存の確認は既存の流れ（ConfirmDiscardScene）
        u.loadRequested = true;
    }
    if (++u.pendingFrames > 1800)   // 確認で「キャンセル」されたなど。待ち続けない
        u = EditorContext::AssetUsageUi{ u.refsOpen, u.refsDirty, u.refsTarget, {}, {}, {}, false, 0 };
}

void DrawRefsWindow(EditorContext& ctx, State& s)
{
    auto& u = ctx.assetUsage;
    if (!u.refsOpen) return;
    if (u.refsDirty || !s.built || s.refsFor != u.refsTarget)
    {
        Rebuild(s);
        s.refs = au::UsersOf(s.idx, u.refsTarget);
        s.refsFor = u.refsTarget;
        u.refsDirty = false;
    }
    ImGui::SetNextWindowSize(ui::Px(560.0f, 420.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("参照元###AssetRefs", &u.refsOpen)) { ImGui::End(); return; }

    ImGui::TextUnformatted(u.refsTarget.c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("更新")) u.refsDirty = true;
    ImGui::Separator();

    if (s.refs.empty())
    {
        ImGui::TextUnformatted("どこからも参照されていません。");
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
        ImGui::TextWrapped("データに書かれた参照だけを調べています。Lua がパスを組み立てて読み込む場合は表示されません。");
        ImGui::PopStyleColor();
    }
    else
    {
        ImGui::Text("%d 件のファイルから参照されています", static_cast<int>(s.refs.size()));
        ImGui::BeginChild("##refsList", ImVec2(0.0f, -ui::Px(24.0f)), ImGuiChildFlags_None);
        for (size_t i = 0; i < s.refs.size(); ++i)
        {
            const au::Ref& r = s.refs[i];
            ImGui::PushID(static_cast<int>(i));
            const std::string label = std::string("[") + r.kind + "] " + r.holder;
            if (r.isScene)
            {
                if (ImGui::Selectable(label.c_str())) RequestOpen(ctx, r, nullptr);
                ImGui::Indent(ui::PxF(14.0f));
                for (size_t k = 0; k < r.entities.size(); ++k)
                {
                    ImGui::PushID(static_cast<int>(k));
                    const std::string en = r.entities[k].name.empty() ? std::string("(名前なし)") : r.entities[k].name;
                    if (ImGui::Selectable(en.c_str())) RequestOpen(ctx, r, &r.entities[k]);
                    vinput_gui::AnchorLastItem("item", ("assetrefs.entity." + en).c_str());   // dx12_imgui_find 用
                    ImGui::PopID();
                }
                if (r.entitiesTruncated)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
                    ImGui::TextUnformatted("ほかにもあります（先頭だけ表示）");
                    ImGui::PopStyleColor();
                }
                ImGui::Unindent(ui::PxF(14.0f));
            }
            else
            {
                ImGui::TextUnformatted(label.c_str());
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
    }
    ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
    ImGui::Text("調べた時間 %.0f ms / データファイル %d 個", s.buildMs, static_cast<int>(s.idx.holdersScanned));
    ImGui::PopStyleColor();
    ImGui::End();
}

void DrawUnusedWindow(EditorContext& ctx, State& s)
{
    if (!ctx.showUnusedAssets) { s.confirmOpen = false; return; }
    ImGui::SetNextWindowSize(ui::Px(720.0f, 560.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("未使用アセット###UnusedAssets", &ctx.showUnusedAssets)) { ImGui::End(); return; }

    if (!s.unusedScanned)
    {
        Rebuild(s);
        s.unused = au::FindUnused(s.idx);
        s.unusedScanned = true;
        s.sel.clear();
    }
    if (ui::v2::Button("再スキャン"))
    {
        Rebuild(s);
        s.unused = au::FindUnused(s.idx);
        s.sel.clear();
        s.trashError.clear();
    }
    uint64_t total[3] = {}; size_t cnt[3] = {};
    for (const au::UnusedItem& it : s.unused) { total[static_cast<int>(it.cls)] += it.size; ++cnt[static_cast<int>(it.cls)]; }
    ImGui::SameLine();
    ImGui::Text("未使用 %d 個（%s）", static_cast<int>(cnt[0]), au::FormatBytes(total[0]).c_str());
    ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
    ImGui::TextWrapped("Lua から参照の可能性 %d 個 / モデルの付属の可能性 %d 個は、確実ではないので別に分けています。調べた時間 %.0f ms",
                       static_cast<int>(cnt[1]), static_cast<int>(cnt[2]), s.buildMs);
    ImGui::PopStyleColor();

    if (!s.trashError.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, th::Bad);
        ImGui::TextWrapped("%s", s.trashError.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::BeginChild("##unusedList", ImVec2(0.0f, -ui::Px(34.0f)), ImGuiChildFlags_None);
    au::UnusedClass curCls = static_cast<au::UnusedClass>(-1);
    std::string curKind;
    for (size_t i = 0; i < s.unused.size(); ++i)
    {
        const au::UnusedItem& it = s.unused[i];
        if (it.cls != curCls)
        {
            curCls = it.cls; curKind.clear();
            ImGui::Spacing();
            ImGui::TextUnformatted(au::ClassLabel(it.cls));
            ImGui::Separator();
        }
        if (it.kind != curKind)
        {
            curKind = it.kind;
            ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
            ImGui::TextUnformatted(it.kind.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::PushID(static_cast<int>(i));
        bool on = s.sel.count(it.rel) != 0;
        if (ImGui::Checkbox("##sel", &on)) { if (on) s.sel.insert(it.rel); else s.sel.erase(it.rel); }
        ImGui::SameLine();
        ImGui::TextUnformatted(it.rel.c_str());
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - ui::Px(70.0f) + ImGui::GetCursorPosX());
        ImGui::TextUnformatted(au::FormatBytes(it.size).c_str());
        if (it.cls == au::UnusedClass::LuaMaybe && ImGui::IsItemHovered() && !it.why.empty())
            ImGui::SetTooltip("Lua の文字列: %s", it.why.c_str());
        ImGui::PopID();
    }
    ImGui::EndChild();

    uint64_t selBytes = 0;
    for (const au::UnusedItem& it : s.unused) if (s.sel.count(it.rel)) selBytes += it.size;
    if (ui::v2::Button("確実な未使用をすべて選ぶ"))
    {
        s.sel.clear();
        for (const au::UnusedItem& it : s.unused) if (it.cls == au::UnusedClass::Unused) s.sel.insert(it.rel);
    }
    ImGui::SameLine();
    if (ui::v2::Button("選択を外す")) s.sel.clear();
    ImGui::SameLine();
    ImGui::BeginDisabled(s.sel.empty() || ctx.isPlaying);
    const std::string trashLabel = "ごみ箱へ（" + std::to_string(s.sel.size()) + " 個 / " + au::FormatBytes(selBytes) + "）";
    if (ui::v2::Button(trashLabel.c_str())) { s.confirmOpen = true; ImGui::OpenPopup("未使用アセットをごみ箱へ##UnusedTrash"); }
    vinput_gui::AnchorLastItem("button", "unusedassets.trash");   // dx12_imgui_find 用
    ImGui::EndDisabled();

    if (ui::BeginModal("未使用アセットをごみ箱へ##UnusedTrash", ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("%d 個（%s）をごみ箱へ移動します。", static_cast<int>(s.sel.size()), au::FormatBytes(selBytes).c_str());
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
        ImGui::TextUnformatted("OS のごみ箱から元に戻せます。");
        ImGui::PopStyleColor();
        ImGui::Spacing();
        if (ui::v2::Button("ごみ箱へ", ui::Px(140.0f, 0.0f)))
        {
            int ok = 0; std::string failed;
            for (const std::string& rel : std::set<std::string>(s.sel))
            {
                const fs::path p = AssetsRoot() / fs::path(rel);
                if (MoveToRecycleBin(p)) { ++ok; Logger::Info("Unused asset moved to recycle bin: {}", p.string()); }
                else if (failed.empty()) failed = rel;
            }
            Rebuild(s);
            s.unused = au::FindUnused(s.idx);
            s.sel.clear();
            s.trashError = failed.empty() ? std::string() : "ごみ箱へ移動できませんでした: " + failed + "（削除していません）";
            if (ok > 0) ctx.Notify(ui::ToastKind::Success, std::to_string(ok) + " 個をごみ箱へ移動しました");
            s.confirmOpen = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ui::v2::Button("キャンセル", ui::Px(120.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            s.confirmOpen = false;
            ImGui::CloseCurrentPopup();
        }
        ui::EndModal();
    }
    ImGui::End();
}
} // namespace

void OpenAssetRefs(EditorContext& ctx, const std::string& rel)
{
    ctx.assetUsage.refsOpen = true;
    ctx.assetUsage.refsDirty = true;
    ctx.assetUsage.refsTarget = rel;
}

void RenderAssetUsagePanels(EditorContext& ctx, Scene* scene)
{
    State& s = St();
    PumpPending(ctx, scene);
    DrawRefsWindow(ctx, s);
    DrawUnusedWindow(ctx, s);
    if (!ctx.assetUsage.refsOpen && !ctx.showUnusedAssets && (s.built || s.unusedScanned))
    {
        s = State();   // 閉じたら索引を持ち続けない
    }
}

} // namespace dx12e
