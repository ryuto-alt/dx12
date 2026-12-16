#include "editor/panels/PlayLogPanel.h"

#include "core/Logger.h"
#include "core/PathResolver.h"
#include "core/mcp/McpImageEncode.h"   // mcpimg::PathFromUtf8
#include "core/playlog/PlayRecorder.h"
#include "ecs/Components.h"
#include "editor/EditorContext.h"
#include "editor/EditorIcons.h"
#include "editor/EditorTheme.h"
#include "editor/ScriptEditorOpen.h"
#include "editor/ThumbnailCache.h"   // ThumbGpu / CreateThumbTexture
#include "editor/UiWidgets.h"
#include "editor/panels/PlayLogModel.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/GraphicsDevice.h"
#include "gui/VirtualInputImGui.h"   // AnchorLastItem（dx12_imgui_find 用）
#include "scene/Scene.h"

#include <Windows.h>
#include <DirectXTex.h>

#pragma warning(push)
#pragma warning(disable: 4201)
#include <imgui.h>
#pragma warning(pop)

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace dx12e
{

namespace
{

namespace th = dx12e::theme;
namespace fs = std::filesystem;
using namespace dx12e::playlogui;

// ---------------------------------------------------------------- 状態

struct Marker { uint32_t idx = 0; Lane lane = Lane::Error; };

struct ShotTex
{
    std::string path;
    ThumbGpu    g;
    uint64_t    last = 0;
    bool        failed = false;
};
struct Grave { ThumbGpu g; uint64_t frame = 0; };

enum class Pending : unsigned char { None, Resolve, Discard };

struct State
{
    // セッション一覧
    fs::path baseDir;
    std::vector<playlog::SessionSummary> sessions;
    Ledger ledger;
    double nextScan = 0;

    // 開いているセッション
    std::string selId;
    SessionData cur;
    bool        curOpen = false;
    std::vector<Marker> markers;
    size_t      markerBuilt = 0;
    std::vector<Group> groups;
    size_t      groupsFor = static_cast<size_t>(-1);
    double      groupsAt = 0;
    std::vector<uint32_t> filtered;
    size_t      filteredFor = static_cast<size_t>(-1);
    uint32_t    filterMaskSeen = 0;
    std::string filterTextSeen;
    double      filteredAt = 0;
    std::vector<std::string> shotFiles;

    // 表示
    Filter      filter;
    char        query[96] = "";
    int         selEv = -1;
    int         scrollToEv = -1;
    int         selGroup = -1;
    double      view0 = 0, view1 = 0;
    bool        followAll = true;
    bool        tlDragged = false;
    SnapshotView snap;
    int         snapForEv = -1;
    std::string snapErr;
    Pending     pending = Pending::None;
    bool        openConfirm = false;
    std::string confirmId, confirmBody;

    // F8 のメモ入力
    bool        noteOpen = false, notePausedBefore = false, noteFocus = false;
    char        note[200] = "";

    // サムネイル
    std::vector<ShotTex> shots;
    std::deque<Grave>    grave;
    std::deque<std::pair<uint64_t, Microsoft::WRL::ComPtr<ID3D12Resource>>> uploadKeep;
    uint64_t    frame = 0;
    std::string wantShot;
    DescriptorHeap* heap = nullptr;
};
State& St() { static State s; return s; }

constexpr size_t kMaxShotTex = 8;
constexpr uint64_t kGraveFrames = 8;

ImU32 Col(const ImVec4& c) { return ImGui::GetColorU32(c); }
ImVec4 WithA(const ImVec4& c, float a) { return ImVec4(c.x, c.y, c.z, c.w * a); }

json ReadJsonFile(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return json();
    return json::parse(f, nullptr, false);
}

fs::path Join(const fs::path& base, const std::string& utf8) { return base / mcpimg::PathFromUtf8(utf8); }

// ---------------------------------------------------------------- サムネイル

void ReleaseShots(State& s)
{
    for (ShotTex& t : s.shots)
        if (t.g.Valid()) { s.grave.push_back({std::move(t.g), s.frame}); t.g = ThumbGpu{}; }
    s.shots.clear();
    s.wantShot.clear();
}

// 描ける状態なら GPU ハンドル。まだなら 0 を返して読み込みを依頼する（PumpPlayLogShots が次のフレームで上げる）。
ImTextureID TexFor(State& s, const fs::path& abs)
{
    const std::string key = abs.string();
    for (ShotTex& t : s.shots)
        if (t.path == key)
        {
            t.last = s.frame;
            return t.g.Valid() ? static_cast<ImTextureID>(t.g.handle) : static_cast<ImTextureID>(0);
        }
    s.wantShot = key;
    return static_cast<ImTextureID>(0);
}

// ---------------------------------------------------------------- セッション

std::string SessionTitle(const std::string& id)
{
    // 20261215-143012-main → 12/15 14:30 main
    if (id.size() >= 16 && id[8] == '-' && id[15] == '-')
    {
        char b[64];
        std::snprintf(b, sizeof(b), "%.2s/%.2s %.2s:%.2s", id.c_str() + 4, id.c_str() + 6, id.c_str() + 9, id.c_str() + 11);
        return std::string(b) + " " + id.substr(16);
    }
    return id;
}

void CloseSession(State& s)
{
    ReleaseShots(s);
    s.cur = SessionData{};
    s.curOpen = false;
    s.selId.clear();
    s.markers.clear(); s.markerBuilt = 0;
    s.groups.clear(); s.groupsFor = static_cast<size_t>(-1);
    s.filtered.clear(); s.filteredFor = static_cast<size_t>(-1);
    s.shotFiles.clear();
    s.selEv = -1; s.scrollToEv = -1; s.selGroup = -1; s.snapForEv = -1; s.snap = SnapshotView{}; s.snapErr.clear();
    s.view0 = s.view1 = 0; s.followAll = true;
}

void OpenSession(State& s, const std::string& id)
{
    CloseSession(s);
    s.selId = id;
    s.cur.Open(id, Join(s.baseDir, id));
    s.curOpen = true;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(s.cur.dir / "shots", ec))
    {
        if (s.shotFiles.size() >= 4000) break;
        if (e.is_regular_file(ec)) s.shotFiles.push_back(e.path().filename().string());
    }
}

void Rescan(State& s, bool force)
{
    const double now = ImGui::GetTime();
    if (!force && now < s.nextScan) return;
    s.nextScan = now + 1.5;
    const fs::path cur = playlog::Recorder().CurrentSessionDir();
    const fs::path base = !cur.empty() ? cur.parent_path() : Join(mcpimg::PathFromUtf8(PathResolver::BaseDir()), ".uno/playlogs");
    if (base != s.baseDir) { CloseSession(s); s.baseDir = base; }
    s.sessions = playlog::ListSessions(s.baseDir);
    std::sort(s.sessions.begin(), s.sessions.end(), [](const auto& a, const auto& b) { return a.id > b.id; });
    s.ledger = ParseLedger(ReadJsonFile(s.baseDir / "ledger.json"));
    s.groupsFor = static_cast<size_t>(-1);   // 台帳が変わったかもしれないので作り直す
    // 開いているセッションが消えた（解決・破棄・保持の上限）
    if (s.curOpen)
    {
        bool found = false;
        for (const auto& m : s.sessions) if (m.id == s.selId) { found = true; break; }
        if (!found) CloseSession(s);
    }
}

const playlog::SessionSummary* FindSession(const State& s, const std::string& id)
{
    for (const auto& m : s.sessions) if (m.id == id) return &m;
    return nullptr;
}

// 開いているセッションの読み込みと派生データの更新（毎フレーム。重い物は間引く）
void UpdateCurrent(State& s)
{
    if (!s.curOpen) return;
    const bool active = playlog::Recorder().IsRecording() && playlog::Recorder().CurrentSessionId() == s.selId;
    s.cur.Pump(3.0, active);
    for (; s.markerBuilt < s.cur.events.size(); ++s.markerBuilt)
    {
        Lane l;
        if (LaneOf(s.cur.events[s.markerBuilt], l)) s.markers.push_back({static_cast<uint32_t>(s.markerBuilt), l});
    }
    const double now = ImGui::GetTime();
    if ((s.groupsFor != s.cur.events.size() && now - s.groupsAt > 0.4) || (s.groupsFor == static_cast<size_t>(-1)))
    {
        s.groupsAt = now;
        s.groupsFor = s.cur.events.size();
        s.groups = MakeGroups(s.cur.events, s.ledger);
    }
    const bool filterChanged = s.filter.mask != s.filterMaskSeen || s.filter.text != s.filterTextSeen;
    if (filterChanged || (s.filteredFor != s.cur.events.size() && now - s.filteredAt > 0.3))
    {
        s.filteredAt = now;
        s.filteredFor = s.cur.events.size();
        s.filterMaskSeen = s.filter.mask; s.filterTextSeen = s.filter.text;
        s.filtered = FilterEvents(s.cur.events, s.filter);
    }
    if (s.followAll) { s.view0 = 0; s.view1 = (std::max)(s.cur.duration, 1.0); }
}

// ---------------------------------------------------------------- 色・マーカー

ImVec4 LaneColor(Lane l)
{
    switch (l)
    {
    case Lane::Error: return th::Bad;      case Lane::Warn: return th::Warn;     case Lane::Hitch: return th::Warn;
    case Lane::Scene: return th::Accent;   case Lane::Bookmark: return th::Good; case Lane::Anomaly: return th::Bad;
    default: return th::TextDim;
    }
}
ImVec4 StatusColor(const std::string& st)
{
    if (st == "resolved") return th::Good;
    if (st == "regressed") return th::Bad;
    if (st == "ignored") return th::TextFaint;
    if (st == "reviewing") return th::Accent;
    return th::Warn;   // new / open
}

void DrawMarker(ImDrawList* dl, ImVec2 c, Lane lane, ImU32 col, float r)
{
    switch (lane)
    {
    case Lane::Hitch:    dl->AddQuadFilled(ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r), ImVec2(c.x - r, c.y), col); break;
    case Lane::Scene:    dl->AddRectFilled(ImVec2(c.x - r * 0.8f, c.y - r * 0.8f), ImVec2(c.x + r * 0.8f, c.y + r * 0.8f), col); break;
    case Lane::Bookmark: dl->AddTriangleFilled(ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y + r), ImVec2(c.x - r, c.y + r), col); break;
    case Lane::Anomaly:  dl->AddTriangleFilled(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y - r), ImVec2(c.x, c.y + r), col); break;
    default:             dl->AddCircleFilled(c, r, col, 12); break;
    }
}

// ---------------------------------------------------------------- 行の動作

entt::entity FindEntityByName(Scene* scene, const std::string& name)
{
    if (!scene || name.empty()) return entt::null;
    auto& reg = scene->GetRegistry();
    for (auto [e, nt] : reg.view<NameTag>().each())
        if (nt.name == name) return e;
    return entt::null;
}

void LoadSnapshot(State& s, int evIdx)
{
    s.snapForEv = evIdx; s.snap = SnapshotView{}; s.snapErr.clear();
    if (evIdx < 0 || evIdx >= static_cast<int>(s.cur.events.size())) return;
    const Ev& e = s.cur.events[static_cast<size_t>(evIdx)];
    if (e.k != "bookmark" || e.snapshot.empty()) return;
    s.snap = ReadSnapshot(ReadJsonFile(Join(s.cur.dir, e.snapshot)));
    if (!s.snap.ok) s.snapErr = "スナップショットを読めません（消えたか、書きかけです）";
}

void OpenLuaLocation(EditorContext& ctx, const Ev& e)
{
    if (e.script.empty()) return;
    const auto res = scripteditor::OpenAt(e.script, e.line > 0 ? e.line : 1, PathResolver::AssetsDir(), PathResolver::BaseDir());
    if (!res.launched && !res.reason.empty()) ctx.Notify(ui::ToastKind::Warn, res.reason, 4.0f);
}

void SelectEntityOf(EditorContext& ctx, Scene* scene, const Ev& e)
{
    if (e.entity.empty()) return;
    const entt::entity en = FindEntityByName(scene, e.entity);
    if (en != entt::null) ctx.Select(en);
    else ctx.Notify(ui::ToastKind::Info, "エンティティ「" + e.entity + "」は今のシーンにありません", 3.0f);
}

// 行を押したときの動作: エンティティ → 選択、Lua エラー → 外部エディタ、しおり → スナップショット
void Activate(State& s, EditorContext& ctx, Scene* scene, int evIdx, bool openEditor)
{
    if (evIdx < 0 || evIdx >= static_cast<int>(s.cur.events.size())) return;
    s.selEv = evIdx;
    const Ev& e = s.cur.events[static_cast<size_t>(evIdx)];
    SelectEntityOf(ctx, scene, e);
    if (e.k == "lua_error" && openEditor) OpenLuaLocation(ctx, e);
    if (e.k == "bookmark") LoadSnapshot(s, evIdx);
}

void RequestPlayFromBookmark(EditorContext& ctx, const SnapshotView& v)
{
    auto& o = ctx.playStartOverride;
    o = EditorContext::PlayStartOverride{};
    o.pending = true;
    o.hasPlayer = v.hasPlayer; o.hasCamera = v.hasCamera;
    for (int i = 0; i < 3; ++i) { o.player[i] = v.player[i]; o.camPos[i] = v.camPos[i]; }
    o.camYaw = v.camYaw; o.camPitch = v.camPitch;
    ctx.pendingPlayRequest = 1;
}

// ---------------------------------------------------------------- 操作（SetSessionStatus を呼ぶだけ。自前で消さない）

void DoStatus(State& s, EditorContext& ctx, const std::string& id, const char* status, const bool* pinned, const char* okMsg)
{
    bool deleted = false;
    const std::string err = playlog::SetSessionStatus(s.baseDir, id, status, nullptr, pinned, deleted, playlog::Recorder().CurrentSessionId());
    if (!err.empty()) { ctx.Notify(ui::ToastKind::Warn, err, 4.0f); return; }
    if (okMsg && okMsg[0]) ctx.Notify(ui::ToastKind::Success, okMsg, 3.0f);
    if (deleted && s.selId == id) CloseSession(s);
    Rescan(s, true);
}

// ---------------------------------------------------------------- 左: セッション一覧

void DrawSessionList(State& s)
{
    const std::string activeId = playlog::Recorder().CurrentSessionId();
    if (s.sessions.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
        ImGui::Dummy(ImVec2(0, ui::Px(6.0f)));
        ImGui::TextWrapped("プレイ記録はまだありません。Play するとここに記録されます。");
        ImGui::PopStyleColor();
        return;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rowH = ui::Px(46.0f);
    for (const auto& m : s.sessions)
    {
        const bool sel = m.id == s.selId;
        const bool active = !activeId.empty() && m.id == activeId;
        ImGui::PushID(m.id.c_str());
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        if (ImGui::Selectable("##row", sel, 0, ImVec2(0, rowH)))
            if (!sel) OpenSession(s, m.id);
        const bool hov = ImGui::IsItemHovered();
        vinput_gui::AnchorLastItem("item", ("playlog.session." + m.id).c_str());   // dx12_imgui_find 用
        ImGui::PopID();
        const float fh = ImGui::GetTextLineHeight();
        const float x = p0.x + ui::Px(8.0f);
        const ImVec4 stCol = active ? th::Bad : StatusColor(m.status);
        dl->AddRectFilled(ImVec2(p0.x, p0.y + ui::Px(4.0f)), ImVec2(p0.x + th::AccentPx(), p0.y + rowH - ui::Px(4.0f)), Col(stCol));
        dl->AddText(ImVec2(x, p0.y + ui::Px(5.0f)), Col(th::Text), SessionTitle(m.id).c_str());
        char line2[160];
        const int mins = static_cast<int>(m.durationSec / 60.0);
        const int secs = static_cast<int>(m.durationSec) % 60;
        std::snprintf(line2, sizeof(line2), "エラー %d  警告 %d  しおり %d  %d:%02d", m.errors, m.warnings, m.bookmarks, mins, secs);
        dl->AddText(ImVec2(x, p0.y + ui::Px(5.0f) + fh + ui::Px(2.0f)), Col(m.errors > 0 ? th::TextMid : th::TextDim), line2);
        const char* st = active ? "記録中" : StatusLabel(m.status);
        const float tw = ImGui::CalcTextSize(st).x;
        float rx = p0.x + w - tw - ui::Px(8.0f);
        dl->AddText(ImVec2(rx, p0.y + ui::Px(5.0f)), Col(stCol), st);
        if (m.pinned)
        {
            rx -= ui::Px(18.0f);
            ui::DrawIconCentered(dl, ICON_PIN, ImVec2(rx + ui::Px(7.0f), p0.y + ui::Px(5.0f) + fh * 0.5f), Col(th::Accent), ui::Px(13.0f));
        }
        if (hov) ImGui::SetTooltip("%s\n%s / %s / %.1f MB", m.id.c_str(), m.mode.c_str(), m.endReason.empty() ? "記録中または異常終了" : m.endReason.c_str(),
                                   static_cast<double>(m.bytes) / (1024.0 * 1024.0));
    }
}

// ---------------------------------------------------------------- 右上: 操作

void DrawHeader(State& s, EditorContext& ctx)
{
    const playlog::SessionSummary* m = FindSession(s, s.selId);
    if (!m)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
        ImGui::TextUnformatted("左の一覧からセッションを選んでください");
        ImGui::PopStyleColor();
        return;
    }
    const std::string activeId = playlog::Recorder().CurrentSessionId();
    const bool active = !activeId.empty() && m->id == activeId;
    ui::PushBold();
    ImGui::TextUnformatted(SessionTitle(m->id).c_str());
    ui::PopBold();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, active ? th::Bad : StatusColor(m->status));
    ImGui::TextUnformatted(active ? "記録中" : StatusLabel(m->status));
    ImGui::PopStyleColor();
    if (s.cur.Loading())
    {
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
        ImGui::Text("読み込み中 %.1f MB", static_cast<double>(s.cur.BytesRead()) / (1024.0 * 1024.0));
        ImGui::PopStyleColor();
    }
    else if (s.cur.badLines > 0 || s.cur.droppedEvents > 0)
    {
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
        ImGui::Text("（壊れた行 %zu / 省略 %zu）", s.cur.badLines, s.cur.droppedEvents);
        ImGui::PopStyleColor();
    }

    bool pinned = m->pinned;
    if (ui::v2::Button(pinned ? "ピンを外す" : "ピン留め"))
    {
        const bool np = !pinned;
        DoStatus(s, ctx, m->id, "", &np, nullptr);
        return;
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(m->status == "reviewing" || active);
    if (ui::v2::Button("確認中にする")) { DoStatus(s, ctx, m->id, "reviewing", nullptr, nullptr); ImGui::EndDisabled(); return; }
    ImGui::EndDisabled();
    ImGui::SameLine();
    const std::string why = ResolveBlockReason(!s.cur.Loading(), m->pinned, active, m->status, m->bookmarks, s.groups);
    ImGui::BeginDisabled(!why.empty());
    if (ui::v2::Button("解決（記録を消す）"))
    {
        s.pending = Pending::Resolve; s.openConfirm = true; s.confirmId = m->id;
        s.confirmBody = "このセッションの記録（スクショ・入力・イベント）を消します。エラーの署名は台帳に残り、再発すると検出されます。";
    }
    ImGui::EndDisabled();
    if (!why.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", why.c_str());
    ImGui::SameLine();
    ImGui::BeginDisabled(active || m->pinned);
    if (ui::DangerButton("破棄"))
    {
        s.pending = Pending::Discard; s.openConfirm = true; s.confirmId = m->id;
        int open = 0;
        for (const Group& g : s.groups) if (g.status != "resolved" && g.status != "ignored") ++open;
        s.confirmBody = "このセッションの記録を消します。元に戻せません。";
        if (open > 0) s.confirmBody += "\n未解決のエラーが " + std::to_string(open) + " 件あります（台帳には署名が残りません）。";
    }
    ImGui::EndDisabled();
    if ((active || m->pinned) && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", active ? "記録中のセッションは消せません" : "ピン留めされています");
}

void DrawConfirm(State& s, EditorContext& ctx)
{
    const bool discard = s.pending == Pending::Discard;
    const char* id = discard ? "セッションを破棄します###PlayLogDiscard" : "記録を消して解決にします###PlayLogResolve";
    if (s.openConfirm) { ImGui::OpenPopup(id); s.openConfirm = false; }
    const ui::ConfirmDesc d{discard ? "セッションを破棄します" : "記録を消して解決にします", s.confirmBody.c_str(),
                            discard ? "破棄する" : "解決する", discard ? "ピン留めと記録中のセッションは消せません" : nullptr, true};
    const ui::ConfirmResult r = ui::ConfirmModal(id, d);
    if (r == ui::ConfirmResult::Confirm)
    {
        if (discard) DoStatus(s, ctx, s.confirmId, "discarded", nullptr, "破棄しました");
        else         DoStatus(s, ctx, s.confirmId, "resolved", nullptr, "解決として記録を消しました");
        s.pending = Pending::None;
    }
    else if (r == ui::ConfirmResult::Cancel) s.pending = Pending::None;
}

// ---------------------------------------------------------------- タイムライン

double NiceStep(double minSec)
{
    static const double k[] = {0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1800, 3600};
    for (double v : k) if (v >= minSec) return v;
    return 3600;
}

void DrawShotTooltip(State& s, const std::string& fileName, const std::string& relPath)
{
    fs::path abs;
    if (!relPath.empty()) abs = Join(s.cur.dir, relPath);
    else if (!fileName.empty()) abs = s.cur.dir / "shots" / mcpimg::PathFromUtf8(fileName);
    if (abs.empty()) return;
    const ImTextureID tex = TexFor(s, abs);
    const ImVec2 sz = ui::Px(256.0f, 144.0f);
    if (tex) ImGui::Image(tex, sz);
    else
    {
        ImGui::Dummy(sz);
        const ImVec2 a = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddRectFilled(a, ImVec2(a.x + sz.x, a.y + sz.y), Col(th::Bg3));
        ImGui::GetWindowDrawList()->AddText(ImVec2(a.x + ui::Px(8.0f), a.y + ui::Px(8.0f)), Col(th::TextDim), "読み込み中");
    }
}

void DrawTimeline(State& s, EditorContext& ctx, Scene* scene)
{
    const float rulerH = ui::Px(18.0f), fpsH = ui::Px(54.0f), laneH = ui::Px(16.0f), labelW = ui::Px(66.0f), pad = ui::Px(8.0f);
    const int nLane = static_cast<int>(Lane::kCount);
    const float totalH = rulerH + fpsH + laneH * static_cast<float>(nLane) + ui::Px(4.0f);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = (std::max)(ImGui::GetContentRegionAvail().x, ui::Px(200.0f));
    const float x0 = p0.x + labelW, x1 = p0.x + w - pad;
    const float yFps = p0.y + rulerH, yLane = yFps + fpsH;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();

    ImGui::InvisibleButton("##timeline", ImVec2(w, totalH), ImGuiButtonFlags_MouseButtonLeft);
    vinput_gui::AnchorLastItem("item", "playlog.timeline");   // dx12_imgui_find 用（左端から labelW が時間軸の始まり）
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    const ImVec2 mp = io.MousePos;
    const bool inPlot = hovered && mp.x >= x0 && mp.x <= x1;

    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + totalH), Col(th::Bg2), ui::PxF(3.0f));

    const double dur = (std::max)(s.cur.duration, 1.0);
    if (!s.followAll) { s.view1 = (std::min)(s.view1, dur); s.view0 = (std::max)(0.0, (std::min)(s.view0, s.view1 - 1.0)); }
    double v0 = s.view0, v1 = (std::max)(s.view1, s.view0 + 1.0);

    // ホイールで拡大 / 縮小（カーソルの位置を中心に）、ドラッグで移動、ダブルクリックで全体
    if (inPlot && io.MouseWheel != 0.0f)
    {
        const double mt = XToTime(static_cast<double>(mp.x), v0, v1, static_cast<double>(x0), static_cast<double>(x1));
        const double f = io.MouseWheel > 0 ? 0.8 : 1.25;
        double n0 = mt - (mt - v0) * f, n1 = mt + (v1 - mt) * f;
        if (n1 - n0 > dur) { n0 = 0; n1 = dur; }
        if (n1 - n0 < 1.0) { const double c = (n0 + n1) * 0.5; n0 = c - 0.5; n1 = c + 0.5; }
        if (n0 < 0) { n1 -= n0; n0 = 0; }
        if (n1 > dur) { n0 -= n1 - dur; n1 = dur; n0 = (std::max)(n0, 0.0); }
        v0 = n0; v1 = n1; s.followAll = (n1 - n0 >= dur - 1e-6);
    }
    if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, ui::Px(4.0f)))
    {
        s.tlDragged = true;
        const double dt = -static_cast<double>(io.MouseDelta.x) / static_cast<double>(x1 - x0) * (v1 - v0);
        double n0 = v0 + dt, n1 = v1 + dt;
        if (n0 < 0) { n1 -= n0; n0 = 0; }
        if (n1 > dur) { n0 -= n1 - dur; n1 = dur; }
        v0 = (std::max)(n0, 0.0); v1 = n1; s.followAll = false;
    }
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) { v0 = 0; v1 = dur; s.followAll = true; }
    if (!s.followAll || !active) { s.view0 = v0; s.view1 = v1; }
    if (s.followAll) { v0 = 0; v1 = dur; }
    const double span = v1 - v0;
    auto X = [&](double t) { return static_cast<float>(TimeToX(t, v0, v1, static_cast<double>(x0), static_cast<double>(x1))); };

    // 目盛
    {
        const double step = NiceStep(static_cast<double>(ui::Px(70.0f)) / static_cast<double>(x1 - x0) * span);
        for (double t = std::ceil(v0 / step) * step; t <= v1; t += step)
        {
            const float x = X(t);
            dl->AddLine(ImVec2(x, p0.y + rulerH - ui::Px(4.0f)), ImVec2(x, p0.y + totalH), Col(WithA(th::Border, 0.7f)), 1.0f);
            dl->AddText(ImVec2(x + ui::Px(3.0f), p0.y + ui::Px(1.0f)), Col(th::TextDim), FormatClock(t).c_str());
        }
    }

    // 一時停止の区間（fps とレーンの両方に薄い帯。レーン「一時停止」には濃い棒）
    const auto spans = PauseSpans(s.cur.events, s.cur.duration);
    const int pauseRow = static_cast<int>(Lane::Pause);
    int hoverPause = -1;
    for (size_t i = 0; i < spans.size(); ++i)
    {
        const float a = (std::max)(X(spans[i].t0), x0), b = (std::min)(X(spans[i].t1), x1);
        if (b < x0 || a > x1) continue;
        const float bb = (std::max)(b, a + ui::Px(2.0f));
        dl->AddRectFilled(ImVec2(a, yFps), ImVec2(bb, yLane), Col(WithA(th::TextDim, 0.14f)));
        const float ly = yLane + laneH * static_cast<float>(pauseRow);
        dl->AddRectFilled(ImVec2(a, ly + ui::Px(3.0f)), ImVec2(bb, ly + laneH - ui::Px(3.0f)), Col(WithA(th::TextMid, 0.7f)), ui::PxF(2.0f));
        if (inPlot && mp.y >= ly && mp.y <= ly + laneH && mp.x >= a && mp.x <= bb) hoverPause = static_cast<int>(i);
    }

    // fps の折れ線（ビンごとの平均 = 青、最小 = 橙の細線）
    {
        const int cols = (std::max)(16, (std::min)(2000, static_cast<int>((x1 - x0) / ui::Px(2.0f))));
        const auto bins = BinFps(s.cur.samples, v0, v1, cols);
        float maxFps = 60.0f;
        for (const auto& b : bins) if (b.has) maxFps = (std::max)(maxFps, b.avgFps);
        maxFps = std::ceil(maxFps / 30.0f) * 30.0f;
        auto Y = [&](float f) { return yFps + fpsH - ui::Px(3.0f) - (std::min)(f, maxFps) / maxFps * (fpsH - ui::Px(8.0f)); };
        dl->AddLine(ImVec2(x0, Y(30.0f)), ImVec2(x1, Y(30.0f)), Col(WithA(th::Border, 0.8f)), 1.0f);
        dl->AddText(ImVec2(p0.x + ui::Px(6.0f), Y(30.0f) - ui::Px(7.0f)), Col(th::TextFaint), "30");
        dl->AddText(ImVec2(p0.x + ui::Px(6.0f), yFps + ui::Px(2.0f)), Col(th::TextDim), "fps");
        ImVec2 prevA(0, 0), prevM(0, 0); bool have = false;
        for (size_t i = 0; i < bins.size(); ++i)
        {
            if (!bins[i].has) { have = false; continue; }
            const float x = x0 + (static_cast<float>(i) + 0.5f) / static_cast<float>(bins.size()) * (x1 - x0);
            const ImVec2 a(x, Y(bins[i].avgFps)), mn(x, Y(bins[i].minFps));
            if (have)
            {
                dl->AddLine(prevM, mn, Col(WithA(th::Warn, 0.55f)), ui::PxF(1.0f));
                dl->AddLine(prevA, a, Col(th::Info), ui::PxF(1.5f));   // 平均の線。黄（Accent）は線に使わない（UiTokenLint）
            }
            prevA = a; prevM = mn; have = true;
        }
    }

    // レーン
    int hoverMarker = -1; float bestDx = ui::Px(7.0f);
    for (int li = 0; li < nLane; ++li)
    {
        const float ly = yLane + laneH * static_cast<float>(li);
        dl->AddLine(ImVec2(p0.x, ly), ImVec2(p0.x + w, ly), Col(WithA(th::Border, 0.5f)), 1.0f);
        dl->AddText(ImVec2(p0.x + ui::Px(6.0f), ly + (laneH - ImGui::GetTextLineHeight()) * 0.5f), Col(th::TextDim), LaneName(static_cast<Lane>(li)));
    }
    const float r = ui::Px(4.5f);
    for (const Marker& mk : s.markers)
    {
        if (mk.lane == Lane::Pause) continue;
        const Ev& e = s.cur.events[mk.idx];
        if (e.t < v0 || e.t > v1) continue;
        const int li = static_cast<int>(mk.lane);
        const float cx = X(e.t), cy = yLane + laneH * (static_cast<float>(li) + 0.5f);
        const bool sel = static_cast<int>(mk.idx) == s.selEv;
        if (sel) dl->AddCircle(ImVec2(cx, cy), r + ui::Px(3.0f), Col(th::Text), 16, ui::PxF(1.5f));
        DrawMarker(dl, ImVec2(cx, cy), mk.lane, Col(LaneColor(mk.lane)), r);
        if (inPlot && mp.y >= cy - laneH * 0.5f && mp.y <= cy + laneH * 0.5f)
        {
            const float dx = std::fabs(mp.x - cx);
            if (dx <= bestDx) { bestDx = dx; hoverMarker = static_cast<int>(mk.idx); }
        }
    }

    // 選択イベントの縦線
    if (s.selEv >= 0 && s.selEv < static_cast<int>(s.cur.events.size()))
    {
        const double t = s.cur.events[static_cast<size_t>(s.selEv)].t;
        if (t >= v0 && t <= v1) dl->AddLine(ImVec2(X(t), yFps), ImVec2(X(t), yLane + laneH * static_cast<float>(nLane)), Col(WithA(th::Text, 0.35f)), 1.0f);
    }

    // クリック（ドラッグでなければ）: マーカーを選ぶ
    if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
    {
        if (!s.tlDragged && hoverMarker >= 0) { s.scrollToEv = hoverMarker; Activate(s, ctx, scene, hoverMarker, true); }
        s.tlDragged = false;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) s.tlDragged = false;

    // ホバー: マーカー → 説明 + サムネイル / 一時停止の棒 / fps の面 → その時刻の fps + 近いスクショ
    if (inPlot)
    {
        const double mt = XToTime(static_cast<double>(mp.x), v0, v1, static_cast<double>(x0), static_cast<double>(x1));
        const bool inFps = mp.y >= yFps && mp.y < yLane;
        if (hoverMarker >= 0)
        {
            const Ev& e = s.cur.events[static_cast<size_t>(hoverMarker)];
            Lane l = Lane::Error; LaneOf(e, l);
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(ui::Px(320.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, LaneColor(l));
            ImGui::Text("%s  %s", LaneName(l), FormatClock(e.t).c_str());
            ImGui::PopStyleColor();
            ImGui::TextUnformatted(Describe(e).c_str());
            if (!e.script.empty()) ImGui::TextDisabled("%s:%d", e.script.c_str(), e.line);
            ImGui::PopTextWrapPos();
            std::string rel, fn;
            if (e.k == "bookmark") rel = BookmarkShotPath(e, s.shotFiles, [&](const std::string& r) { std::error_code ec; return fs::exists(Join(s.cur.dir, r), ec); });
            if (rel.empty()) { const int i = NearestShot(s.shotFiles, e.t, 3.0); if (i >= 0) fn = s.shotFiles[static_cast<size_t>(i)]; }
            DrawShotTooltip(s, fn, rel);
            ImGui::EndTooltip();
        }
        else if (hoverPause >= 0)
        {
            const PauseSpan& sp = spans[static_cast<size_t>(hoverPause)];
            ImGui::SetTooltip("一時停止 %s - %s（%s）", FormatClock(sp.t0).c_str(), FormatClock(sp.t1).c_str(), sp.reason.empty() ? "理由なし" : PauseReasonLabel(sp.reason));
        }
        else if (inFps)
        {
            dl->AddLine(ImVec2(mp.x, yFps), ImVec2(mp.x, yLane), Col(WithA(th::Text, 0.4f)), 1.0f);
            float fps = -1.0f;
            auto it = std::lower_bound(s.cur.samples.begin(), s.cur.samples.end(), static_cast<float>(mt), [](const Sample& a, float v) { return a.t < v; });
            if (it != s.cur.samples.end()) fps = it->fps;
            ImGui::BeginTooltip();
            if (fps >= 0) ImGui::Text("%s  %.0f fps", FormatClock(mt).c_str(), static_cast<double>(fps));
            else          ImGui::Text("%s", FormatClock(mt).c_str());
            const int i = NearestShot(s.shotFiles, mt, 5.0);
            if (i >= 0) DrawShotTooltip(s, s.shotFiles[static_cast<size_t>(i)], std::string());
            ImGui::EndTooltip();
        }
    }
}

// ---------------------------------------------------------------- イベント一覧・詳細・まとめ

void DrawFilterBar(State& s)
{
    struct C { const char* label; uint32_t bit; };
    static const C chips[] = {{"エラー", kFError}, {"警告", kFWarn}, {"ヒッチ", kFHitch}, {"シーン", kFScene}, {"しおり", kFBookmark},
                              {"異常", kFAnomaly}, {"一時停止", kFPause}, {"ログ", kFLog}, {"入力", kFInput}, {"その他", kFOther}};
    for (size_t i = 0; i < sizeof(chips) / sizeof(chips[0]); ++i)
    {
        const float cw = ImGui::CalcTextSize(chips[i].label).x + ui::Px(22.0f);
        if (i > 0)
        {
            if (ImGui::GetContentRegionAvail().x > cw + ui::Px(8.0f)) ImGui::SameLine();
        }
        const bool on = (s.filter.mask & chips[i].bit) != 0;
        if (ui::Chip((std::string("##plchip") + std::to_string(i)).c_str(), chips[i].label, on)) s.filter.mask ^= chips[i].bit;
    }
    ImGui::SetNextItemWidth(ui::Px(220.0f));
    if (ui::SearchField("##plsearch", s.query, sizeof(s.query), "イベントを検索")) s.filter.text = s.query;
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
    ImGui::Text("%zu / %zu 件", s.filtered.size(), s.cur.events.size());
    ImGui::PopStyleColor();
}

const char* KindLabel(const Ev& e, Lane* laneOut)
{
    Lane l;
    if (LaneOf(e, l)) { if (laneOut) *laneOut = l; return LaneName(l); }
    if (laneOut) *laneOut = Lane::Pause;
    if (e.k == "log") return "ログ";
    if (e.k == "input") return "入力";
    return e.k.c_str();
}

void DrawEventList(State& s, EditorContext& ctx, Scene* scene)
{
    DrawFilterBar(s);
    if (!ImGui::BeginTable("##plevents", 3, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("時刻", ImGuiTableColumnFlags_WidthFixed, ui::Px(72.0f));
    ImGui::TableSetupColumn("種別", ImGuiTableColumnFlags_WidthFixed, ui::Px(84.0f));
    ImGui::TableSetupColumn("内容", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();
    const float rowH = ImGui::GetTextLineHeight() + ui::Px(4.0f);
    const float stride = rowH + ImGui::GetStyle().CellPadding.y * 2.0f;
    if (s.scrollToEv >= 0)
    {
        const auto it = std::lower_bound(s.filtered.begin(), s.filtered.end(), static_cast<uint32_t>(s.scrollToEv));
        if (it != s.filtered.end() && *it == static_cast<uint32_t>(s.scrollToEv))
            ImGui::SetScrollY((std::max)(0.0f, static_cast<float>(it - s.filtered.begin()) * stride - ImGui::GetWindowHeight() * 0.4f));
        s.scrollToEv = -1;
    }
    ImGuiListClipper clip;
    clip.Begin(static_cast<int>(s.filtered.size()), stride);
    while (clip.Step())
    {
        for (int row = clip.DisplayStart; row < clip.DisplayEnd; ++row)
        {
            const int idx = static_cast<int>(s.filtered[static_cast<size_t>(row)]);
            const Ev& e = s.cur.events[static_cast<size_t>(idx)];
            Lane lane = Lane::Pause;
            const char* kind = KindLabel(e, &lane);
            ImGui::TableNextRow(ImGuiTableRowFlags_None, rowH);
            ImGui::TableSetColumnIndex(0);
            ImGui::PushID(idx);
            if (ImGui::Selectable(FormatClock(e.t).c_str(), idx == s.selEv, ImGuiSelectableFlags_SpanAllColumns, ImVec2(0, rowH)))
                Activate(s, ctx, scene, idx, true);
            ImGui::PopID();
            ImGui::TableSetColumnIndex(1);
            ImGui::PushStyleColor(ImGuiCol_Text, e.k == "log" || e.k == "input" || e.k == "scene_event" ? th::TextDim : LaneColor(lane));
            ImGui::TextUnformatted(kind);
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(2);
            std::string text = Describe(e);
            if (e.repeat > 0) text += "  （ほか " + std::to_string(e.repeat) + " 件）";
            ImGui::TextUnformatted(text.c_str());
        }
    }
    ImGui::EndTable();
}

void DrawGroups(State& s, EditorContext& ctx, Scene* scene)
{
    if (s.groups.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
        ImGui::Dummy(ImVec2(0, ui::Px(6.0f)));
        ImGui::TextUnformatted("エラー・異常はありません");
        ImGui::PopStyleColor();
        return;
    }
    const bool recording = playlog::Recorder().IsRecording() && playlog::Recorder().CurrentSessionId() == s.selId;
    if (!ImGui::BeginTable("##plgroups", 6, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("状態", ImGuiTableColumnFlags_WidthFixed, ui::Px(70.0f));
    ImGui::TableSetupColumn("回数", ImGuiTableColumnFlags_WidthFixed, ui::Px(52.0f));
    ImGui::TableSetupColumn("内容", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("位置", ImGuiTableColumnFlags_WidthFixed, ui::Px(170.0f));
    ImGui::TableSetupColumn("初出", ImGuiTableColumnFlags_WidthFixed, ui::Px(62.0f));
    ImGui::TableSetupColumn("##op", ImGuiTableColumnFlags_WidthFixed, ui::Px(74.0f));
    ImGui::TableHeadersRow();
    const float rowH = ImGui::GetTextLineHeight() + ui::Px(6.0f);
    for (size_t gi = 0; gi < s.groups.size(); ++gi)
    {
        const Group& g = s.groups[gi];
        ImGui::TableNextRow(ImGuiTableRowFlags_None, rowH);
        ImGui::TableSetColumnIndex(0);
        ImGui::PushID(static_cast<int>(gi));
        if (ImGui::Selectable("##g", static_cast<int>(gi) == s.selGroup, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap, ImVec2(0, rowH)))
        {
            s.selGroup = static_cast<int>(gi);
            for (size_t i = 0; i < s.cur.events.size(); ++i)
                if (s.cur.events[i].sig == g.sig) { s.scrollToEv = static_cast<int>(i); Activate(s, ctx, scene, static_cast<int>(i), true); break; }
        }
        ImGui::SameLine(0, 0);
        ImGui::PushStyleColor(ImGuiCol_Text, StatusColor(g.status));
        ImGui::TextUnformatted(LedgerStatusLabel(g.status).c_str());
        ImGui::PopStyleColor();
        ImGui::TableSetColumnIndex(1); ImGui::Text("%lld", static_cast<long long>(g.count));
        ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(g.msg.c_str());
        ImGui::TableSetColumnIndex(3);
        if (!g.script.empty()) ImGui::Text("%s:%d", g.script.c_str(), g.line); else ImGui::TextDisabled("%s", g.k.c_str());
        ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(FormatClock(g.firstT).c_str());
        ImGui::TableSetColumnIndex(5);
        const bool inLedger = s.ledger.count(g.sig) > 0;
        const bool ignored = g.status == "ignored";
        ImGui::BeginDisabled(!inLedger || recording);
        if (ImGui::SmallButton(ignored ? "戻す" : "無視"))
        {
            const std::string err = playlog::SetLedgerEntryStatus(s.baseDir, g.sig, ignored ? "open" : "ignored", std::string());
            if (!err.empty()) ctx.Notify(ui::ToastKind::Warn, err, 4.0f);
            Rescan(s, true);
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", !inLedger ? "台帳にまだありません（セッションが終わると載ります）" : recording ? "記録中は変えられません" : ignored ? "未解決に戻す" : "このエラーは気にしない（解決の条件から外す）");
        ImGui::PopID();
    }
    ImGui::EndTable();
}

void DrawDetail(State& s, EditorContext& ctx, Scene* scene)
{
    if (s.selEv < 0 || s.selEv >= static_cast<int>(s.cur.events.size()))
    {
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
        ImGui::TextWrapped("イベントやマーカーを選ぶと、ここに詳細が出ます。");
        ImGui::PopStyleColor();
        return;
    }
    const Ev& e = s.cur.events[static_cast<size_t>(s.selEv)];
    Lane lane = Lane::Pause;
    const char* kind = KindLabel(e, &lane);
    ui::PushBold();
    ImGui::PushStyleColor(ImGuiCol_Text, LaneColor(lane));
    ImGui::Text("%s  %s", kind, FormatClock(e.t).c_str());
    ImGui::PopStyleColor();
    ui::PopBold();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(Describe(e).c_str());
    ImGui::PopTextWrapPos();
    ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
    ImGui::Text("フレーム %llu", static_cast<unsigned long long>(e.f));
    if (!e.script.empty()) ImGui::Text("%s:%d", e.script.c_str(), e.line);
    if (!e.entity.empty()) ImGui::Text("エンティティ: %s", e.entity.c_str());
    if (e.repeat > 0) ImGui::Text("間引いた件数: %d", e.repeat);
    if (!e.sig.empty()) ImGui::Text("署名: %s", e.sig.c_str());
    ImGui::PopStyleColor();

    if (e.k == "lua_error" && e.d.is_object())
    {
        const std::string tb = e.d.value("traceback", std::string());
        if (!tb.empty())
            ImGui::InputTextMultiline("##pltb", const_cast<char*>(tb.c_str()), tb.size() + 1, ImVec2(-FLT_MIN, ui::Px(110.0f)), ImGuiInputTextFlags_ReadOnly);
    }
    if (e.k == "hitch" && e.d.is_object())
    {
        ImGui::Text("フレーム %.1f ms（中央値 %.1f ms）", e.d.value("frameMs", 0.0), e.d.value("medianMs", 0.0));
        if (e.d.contains("cpuScopeMs") && e.d["cpuScopeMs"].is_object())
        {
            std::vector<std::pair<double, std::string>> v;
            for (auto it = e.d["cpuScopeMs"].begin(); it != e.d["cpuScopeMs"].end(); ++it) if (it.value().is_number()) v.emplace_back(it.value().get<double>(), it.key());
            std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            for (size_t i = 0; i < v.size() && i < 5; ++i) ImGui::TextDisabled("CPU %s  %.1f ms", v[i].second.c_str(), v[i].first);
        }
    }
    if (e.k == "scene_load" && e.d.is_object()) ImGui::Text("読み込み %.0f ms", e.d.value("ms", 0.0));

    ImGui::Dummy(ImVec2(0, ui::Px(4.0f)));
    if (e.k == "lua_error" && !e.script.empty() && ui::v2::Button("エディタで開く")) OpenLuaLocation(ctx, e);
    if (!e.entity.empty())
    {
        if (e.k == "lua_error" && !e.script.empty()) ImGui::SameLine();
        if (ui::v2::Button("エンティティを選ぶ")) SelectEntityOf(ctx, scene, e);
    }

    if (e.k == "bookmark")
    {
        if (s.snapForEv != s.selEv) LoadSnapshot(s, s.selEv);
        ImGui::Separator();
        const std::string note = e.d.is_object() ? e.d.value("note", std::string()) : std::string();
        ImGui::PushTextWrapPos(0.0f);
        if (!note.empty()) ImGui::TextUnformatted(note.c_str()); else ImGui::TextDisabled("メモなし");
        ImGui::PopTextWrapPos();
        const std::string rel = BookmarkShotPath(e, s.shotFiles, [&](const std::string& r) { std::error_code ec; return fs::exists(Join(s.cur.dir, r), ec); });
        if (!rel.empty())
        {
            const ImTextureID tex = TexFor(s, Join(s.cur.dir, rel));
            const float iw = (std::min)(ImGui::GetContentRegionAvail().x, ui::Px(300.0f));
            if (tex) ImGui::Image(tex, ImVec2(iw, iw * 9.0f / 16.0f));
            else ImGui::TextDisabled("画像を読み込み中");
        }
        else ImGui::TextDisabled("スクショはありません");
        if (!s.snapErr.empty()) ImGui::TextDisabled("%s", s.snapErr.c_str());
        if (s.snap.ok)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, th::TextMid);
            ImGui::Text("シーン: %s", s.snap.scene.c_str());
            if (s.snap.hasPlayer) ImGui::Text("プレイヤー: %.1f, %.1f, %.1f", static_cast<double>(s.snap.player[0]), static_cast<double>(s.snap.player[1]), static_cast<double>(s.snap.player[2]));
            if (s.snap.hasCamera) ImGui::Text("カメラ: %.1f, %.1f, %.1f", static_cast<double>(s.snap.camPos[0]), static_cast<double>(s.snap.camPos[1]), static_cast<double>(s.snap.camPos[2]));
            ImGui::Text("近くのエンティティ: %d 体", s.snap.entityCount);
            if (!s.snap.selected.empty()) { std::string t; for (const auto& n : s.snap.selected) t += (t.empty() ? "" : ", ") + n; ImGui::TextWrapped("選択中: %s", t.c_str()); }
            ImGui::PopStyleColor();
            const bool can = !ctx.isPlaying && (s.snap.hasPlayer || s.snap.hasCamera);
            ImGui::BeginDisabled(!can);
            if (ui::PrimaryButton("この位置からテストプレイ")) RequestPlayFromBookmark(ctx, s.snap);
            vinput_gui::AnchorLastItem("button", "playlog.playFromHere");
            ImGui::EndDisabled();
            if (!can && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", ctx.isPlaying ? "Play を止めてから押してください" : "位置の記録がありません");
        }
    }
}

// ---------------------------------------------------------------- F8 のメモ入力

void RenderNote(EditorContext& ctx, State& s)
{
    if (ctx.playlogNoteRequest)
    {
        ctx.playlogNoteRequest = false;
        if (!s.noteOpen && ctx.isPlaying)
        {
            if (playlog::Recorder().IsRecording())
            {
                s.noteOpen = true; s.noteFocus = true; s.note[0] = '\0';
                s.notePausedBefore = ctx.paused;
                ctx.playlogNotePause = !s.notePausedBefore;   // F1 で既に止めているなら、停止の理由は F1 のまま
                ctx.paused = true;   // 入力中に WASD などがゲームへ入らないよう、時間を止める（確定で元に戻す）
            }
            else ctx.Notify(ui::ToastKind::Info, "プレイ記録が止まっています（プロジェクト設定 playlog.enabled）", 3.0f);
        }
    }
    if (!s.noteOpen) return;
    if (!ctx.isPlaying || !playlog::Recorder().IsRecording()) { s.noteOpen = false; ctx.playlogNotePause = false; return; }   // 入力中に Stop された

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + ui::Px(90.0f)), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowSize(ui::Px(440.0f, 0.0f));
    if (s.noteFocus) ImGui::SetNextWindowFocus();
    int result = 0;   // 1 = 確定（メモ付き）/ 2 = メモなし
    if (ImGui::Begin("しおり###PlayLogNote", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::TextUnformatted("ここにしおりを打ちます。メモは任意です。");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (s.noteFocus) { ImGui::SetKeyboardFocusHere(); s.noteFocus = false; }
        if (ui::InputTextWithHint("##plnote", "Enter で確定 / Esc でメモなし", s.note, sizeof(s.note), ImGuiInputTextFlags_EnterReturnsTrue)) result = 1;
        else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) result = 2;
    }
    ImGui::End();
    if (result == 0) return;
    const std::string id = playlog::Recorder().AddBookmark(result == 1 ? std::string(s.note) : std::string(), "human");
    ctx.paused = s.notePausedBefore;
    ctx.playlogNotePause = false;
    s.noteOpen = false;
    if (!id.empty()) ctx.Notify(ui::ToastKind::Success, "しおり " + id + " を打ちました", 2.5f);
}

} // namespace

// ---------------------------------------------------------------- 公開

void RenderPlayLogPanel(EditorContext& ctx, Scene* scene)
{
    State& s = St();
    RenderNote(ctx, s);   // 窓が閉じていても F8 は効く

    if (!ctx.showPlayLog)
    {
        if (s.curOpen || !s.shots.empty()) CloseSession(s);   // 閉じたら読み込んだ物とサムネイルを持ち続けない
        return;
    }
    ImGui::SetNextWindowSize(ui::Px(1120.0f, 700.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("プレイ記録###PlayLog", &ctx.showPlayLog))
    {
        ImGui::End();
        return;
    }
    Rescan(s, false);
    if (!s.curOpen && !s.sessions.empty())
    {
        // 初めて開いたときは、記録中のセッション（無ければ最新）を選ぶ
        const std::string act = playlog::Recorder().CurrentSessionId();
        OpenSession(s, FindSession(s, act) ? act : s.sessions.front().id);
    }
    UpdateCurrent(s);

    ImGui::BeginChild("##plList", ImVec2(ui::Px(270.0f), 0.0f), ImGuiChildFlags_None);
    DrawSessionList(s);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##plMain", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
    DrawHeader(s, ctx);
    if (s.curOpen)
    {
        ImGui::Dummy(ImVec2(0, ui::Px(2.0f)));
        DrawTimeline(s, ctx, scene);
        ImGui::Dummy(ImVec2(0, ui::Px(4.0f)));
        const float detailW = ui::Px(300.0f);
        ImGui::BeginChild("##plLeftArea", ImVec2(-detailW - ImGui::GetStyle().ItemSpacing.x, 0.0f), ImGuiChildFlags_None);
        if (ImGui::BeginTabBar("##pltabs"))
        {
            if (ImGui::BeginTabItem("イベント###plTabEv")) { DrawEventList(s, ctx, scene); ImGui::EndTabItem(); }
            const std::string gl = "エラーのまとめ (" + std::to_string(s.groups.size()) + ")###plTabGr";
            if (ImGui::BeginTabItem(gl.c_str())) { DrawGroups(s, ctx, scene); ImGui::EndTabItem(); }
            ImGui::EndTabBar();
        }
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##plDetail", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
        DrawDetail(s, ctx, scene);
        ImGui::EndChild();
    }
    ImGui::EndChild();
    DrawConfirm(s, ctx);
    ImGui::End();
}

void PumpPlayLogShots(GraphicsDevice* device, DescriptorHeap* heap, void* cmdListV)
{
    State& s = St();
    ++s.frame;
    s.heap = heap;
    while (!s.grave.empty() && s.frame - s.grave.front().frame >= kGraveFrames)
    {
        if (heap && s.grave.front().g.srv != 0xFFFFFFFFu) heap->Free(s.grave.front().g.srv);
        s.grave.pop_front();
    }
    while (!s.uploadKeep.empty() && s.frame - s.uploadKeep.front().first >= kGraveFrames) s.uploadKeep.pop_front();

    auto* cmdList = static_cast<ID3D12GraphicsCommandList*>(cmdListV);
    if (!device || !heap || !cmdList || s.wantShot.empty()) return;
    const std::string want = std::move(s.wantShot);
    s.wantShot.clear();
    for (const ShotTex& t : s.shots) if (t.path == want) return;

    // 1 フレームに 1 枚まで（JPEG 640px のデコードは数 ms）。失敗は覚えて、毎フレーム読み直さない。
    ShotTex t;
    t.path = want; t.last = s.frame;
    {
        using namespace DirectX;
        ScratchImage loaded, conv;
        const std::wstring wp = fs::path(want).wstring();
        const Image* img = nullptr;
        if (SUCCEEDED(LoadFromWICFile(wp.c_str(), WIC_FLAGS_NONE, nullptr, loaded))) img = loaded.GetImage(0, 0, 0);
        if (img && img->format != DXGI_FORMAT_R8G8B8A8_UNORM)
        {
            img = SUCCEEDED(Convert(*img, DXGI_FORMAT_R8G8B8A8_UNORM, TEX_FILTER_DEFAULT, TEX_THRESHOLD_DEFAULT, conv)) ? conv.GetImage(0, 0, 0) : nullptr;
        }
        if (img && img->width > 0 && img->height > 0 && img->width <= 4096 && img->height <= 4096)
        {
            const size_t w = img->width, h = img->height;
            std::vector<uint8_t> px(w * h * 4);
            for (size_t y = 0; y < h; ++y) std::memcpy(&px[y * w * 4], img->pixels + y * img->rowPitch, w * 4);
            ThumbGpu g;
            if (CreateThumbTexture(*device, *heap, cmdList, px.data(), static_cast<u32>(w), static_cast<u32>(h), g))
            {
                s.uploadKeep.emplace_back(s.frame, g.upload);
                g.upload.Reset();
                t.g = std::move(g);
            }
        }
        if (!t.g.Valid()) t.failed = true;
    }
    while (s.shots.size() >= kMaxShotTex)
    {
        size_t lru = 0;
        for (size_t i = 1; i < s.shots.size(); ++i) if (s.shots[i].last < s.shots[lru].last) lru = i;
        if (s.shots[lru].g.Valid()) s.grave.push_back({std::move(s.shots[lru].g), s.frame});
        s.shots.erase(s.shots.begin() + static_cast<std::ptrdiff_t>(lru));
    }
    s.shots.push_back(std::move(t));
}

void ShutdownPlayLogPanel()
{
    State& s = St();
    ReleaseShots(s);
    if (s.heap)
        for (Grave& g : s.grave) if (g.g.srv != 0xFFFFFFFFu) s.heap->Free(g.g.srv);
    s.grave.clear();
    s.uploadKeep.clear();
    s.heap = nullptr;
}

void ResetPlayLogPanelForTest()
{
    State& s = St();
    CloseSession(s);
    s.sessions.clear(); s.baseDir.clear(); s.nextScan = 0;
    s.filter = Filter{}; s.query[0] = '\0';
}

} // namespace dx12e
