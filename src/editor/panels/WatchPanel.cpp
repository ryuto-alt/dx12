#include "editor/panels/WatchPanel.h"

#include "editor/panels/WatchLogic.h"
#include "editor/EditorContext.h"
#include "editor/EditorIcons.h"
#include "editor/EditorTheme.h"
#include "editor/UiWidgets.h"
#include "editor/PropertyGrid.h"   // pg::Watch()（Inspector の右クリックメニューの受け口）
#include "core/SequencerApply.h"   // seqhost::ResolveFieldRef / FindCompHandle（部品のフィールドを名前で読む。シーケンサーと同じ道）
#include "ecs/Components.h"
#include "scripting/ScriptEngine.h"

#pragma warning(push)
#pragma warning(disable: 4201)
#include <imgui.h>
#pragma warning(pop)

#include <nlohmann/json.hpp>

#include <DirectXMath.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace dx12e
{

namespace
{

namespace th = dx12e::theme;

struct Item
{
    int         id = 0;
    std::string label;          // 一覧の見出し（"Player · Transform.position.y"）
    std::string entName;        // 追加したときの NameTag（消えたあと探し直す手がかり）
    entt::entity entity = entt::null;

    // 部品のフィールド
    bool        isScript = false;
    std::string comp, field;
    int         sub = -1;
    seqhost::FieldRef ref;
    // Lua self
    std::string prop;

    watch::Series    series;
    watch::RangeCond range;
    bool   hasValue = false;
    double value = 0.0;
    bool   gone = false;        // エンティティが無い（消えた）
};

struct State
{
    std::vector<Item> items;
    int  nextId = 1;
    u64  lastFrames = 0;
    u64  lastPlayStartFrames = 0;
    bool wasPlaying = false;
    int  reacquireTick = 0;
    char addPath[96] = "Transform.position.y";
};

State& St() { static State s; return s; }

bool EntityAlive(entt::registry& reg, const Item& it)
{
    if (it.entity == entt::null || !reg.valid(it.entity)) return false;
    const auto* nt = reg.try_get<NameTag>(it.entity);
    return !nt || it.entName.empty() || nt->name == it.entName;   // 同じ番号が別物に使い回された場合を弾く
}

// 消えたあと（Play をやり直した等）に、同じ名前の最初のエンティティへ付け替える。
void Reacquire(entt::registry& reg, Item& it)
{
    if (it.entName.empty()) return;
    auto view = reg.view<NameTag>();
    for (auto e : view)
    {
        if (view.get<NameTag>(e).name != it.entName) continue;
        if (!it.isScript)
        {
            seqhost::FieldRef f; std::string err;
            if (!seqhost::ResolveFieldRef(reg, e, it.comp, it.field, f, err)) continue;
            it.ref = f;
        }
        else if (!reg.all_of<LuaScript>(e)) continue;
        it.entity = e;
        return;
    }
}

bool ReadComponent(entt::registry& reg, const Item& it, double& out)
{
    const seqhost::CompHandleFn fn = seqhost::FindCompHandle(it.ref.comp);
    if (!fn) return false;
    entt::meta_any h = fn(reg, it.entity);
    if (!h) return false;
    entt::meta_any v = it.ref.data.get(h);
    if (!v) return false;
    using K = seqhost::FieldRef::Kind;
    const int s = it.sub < 0 ? 0 : it.sub;
    switch (it.ref.kind)
    {
    case K::Float: if (const float* p = v.try_cast<float>()) { out = *p; return true; } return false;
    case K::Bool:  if (const bool* p = v.try_cast<bool>()) { out = *p ? 1.0 : 0.0; return true; } return false;
    case K::Int:
        if (const std::int32_t* p = v.try_cast<std::int32_t>()) { out = *p; return true; }
        if (const std::uint32_t* p = v.try_cast<std::uint32_t>()) { out = *p; return true; }
        return false;
    case K::Enum:  { entt::meta_any a = v; if (a.allow_cast<int>()) { out = a.cast<int>(); return true; } return false; }
    case K::Vec2:  if (const DirectX::XMFLOAT2* p = v.try_cast<DirectX::XMFLOAT2>()) { out = s == 0 ? p->x : p->y; return true; } return false;
    case K::Vec3:  if (const DirectX::XMFLOAT3* p = v.try_cast<DirectX::XMFLOAT3>()) { out = s == 0 ? p->x : s == 1 ? p->y : p->z; return true; } return false;
    case K::Vec4:  if (const DirectX::XMFLOAT4* p = v.try_cast<DirectX::XMFLOAT4>()) { out = s == 0 ? p->x : s == 1 ? p->y : s == 2 ? p->z : p->w; return true; } return false;
    default: return false;
    }
}

std::string NameOf(entt::registry& reg, entt::entity e)
{
    if (const auto* nt = reg.try_get<NameTag>(e)) return nt->name;
    return std::string("#") + std::to_string(static_cast<unsigned>(entt::to_integral(e)));
}

void DrawGraph(const watch::Series& s, const watch::RangeCond& rc, ImVec2 size)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + size.x, p0.y + size.y);
    ImGui::Dummy(size);
    dl->AddRectFilled(p0, p1, ImGui::GetColorU32(th::Bg2), ui::PxF(2.0f));
    double lo = 0.0, hi = 1.0;
    if (!s.MinMax(lo, hi) || s.Size() < 2) return;
    // 範囲指定があるときは範囲の線も引けるよう、縦軸へ含める
    if (rc.enabled) { lo = (std::min)(lo, rc.lo); hi = (std::max)(hi, rc.hi); if (hi - lo < 1e-9) { lo -= 0.5; hi += 0.5; } }
    const double tEnd = s.samples().back().t;
    auto X = [&](double t) { return p0.x + static_cast<float>((t - (tEnd - watch::kWindowSec)) / watch::kWindowSec) * size.x; };
    auto Y = [&](double v) { return p1.y - ui::PxF(2.0f) - static_cast<float>((v - lo) / (hi - lo)) * (size.y - ui::PxF(4.0f)); };
    dl->PushClipRect(p0, p1, true);
    if (rc.enabled)
    {
        const ImU32 c = ImGui::GetColorU32(ImVec4(th::Warn.x, th::Warn.y, th::Warn.z, 0.55f));
        dl->AddLine(ImVec2(p0.x, Y(rc.lo)), ImVec2(p1.x, Y(rc.lo)), c);
        dl->AddLine(ImVec2(p0.x, Y(rc.hi)), ImVec2(p1.x, Y(rc.hi)), c);
    }
    const ImU32 lc = ImGui::GetColorU32(th::Accent);
    const auto& v = s.samples();
    for (std::size_t i = 1; i < v.size(); ++i)
        dl->AddLine(ImVec2(X(v[i - 1].t), Y(v[i - 1].v)), ImVec2(X(v[i].t), Y(v[i].v)), lc, ui::PxF(1.5f));
    dl->PopClipRect();
}

// game.state の木。値の種類で色を分けず、葉は「キー  値」の 1 行。0.25 秒ごとに取り直す（Lua → JSON の変換が毎フレームは重いので）。
void DrawJsonNode(const nlohmann::json& j, const std::string& key)
{
    if (j.is_object() || j.is_array())
    {
        const std::string head = key + (j.is_array() ? "  [" + std::to_string(j.size()) + "]" : "  {" + std::to_string(j.size()) + "}");
        if (ImGui::TreeNodeEx((head + "###" + key).c_str(), ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth))
        {
            if (j.is_array())
            {
                int i = 0;
                for (const auto& v : j) DrawJsonNode(v, std::to_string(i++));
            }
            else
            {
                for (auto it = j.begin(); it != j.end(); ++it) DrawJsonNode(it.value(), it.key());
            }
            ImGui::TreePop();
        }
        return;
    }
    std::string text = j.is_string() ? "\"" + j.get<std::string>() + "\"" : j.dump();
    if (text.size() > 120) text = text.substr(0, 117) + "...";
    ImGui::TextUnformatted(key.c_str());
    ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.4f);
    ImGui::TextColored(th::TextDim, "%s", text.c_str());
}

void DrawGameStateTree(ScriptEngine* scriptEngine, bool playing)
{
    static nlohmann::json cached = nlohmann::json::object();
    static std::string    cachedErr;
    static double         lastAt = -1.0;
    if (!playing || !scriptEngine)
    {
        ImGui::TextColored(th::TextFaint, "Play 中だけ表示します");
        lastAt = -1.0;
        return;
    }
    const double now = ImGui::GetTime();
    if (lastAt < 0.0 || now - lastAt > 0.25)
    {
        lastAt = now;
        std::string text;
        cachedErr.clear();
        if (scriptEngine->GameStateJsonText(text, cachedErr))
        {
            cached = nlohmann::json::parse(text, nullptr, false);
            if (cached.is_discarded()) cached = nlohmann::json::object();
        }
    }
    if (!cachedErr.empty()) ImGui::TextColored(th::Warn, "%s", cachedErr.c_str());
    if (cached.empty()) { ImGui::TextColored(th::TextFaint, "game.state は空です"); return; }
    for (auto it = cached.begin(); it != cached.end(); ++it) DrawJsonNode(it.value(), it.key());
}

} // namespace

bool WatchAddComponentField(entt::registry& reg, EditorContext& ctx, entt::entity e, const std::string& path, std::string* err)
{
    auto fail = [&](const std::string& m) { if (err) *err = m; return false; };
    if (e == entt::null || !reg.valid(e)) return fail("エンティティが無い");
    const watch::ParsedPath pp = watch::ParsePath(path);
    if (!pp.ok) return fail("道筋は 部品.フィールド（例: Transform.position.y）で書く");
    Item it;
    std::string rerr;
    if (!seqhost::ResolveFieldRef(reg, e, pp.comp, pp.field, it.ref, rerr)) return fail(rerr);
    it.comp = it.ref.comp; it.field = pp.field; it.sub = pp.sub;
    if (it.ref.Components() > 1 && it.sub < 0) return fail("ベクトルは .x .y .z で成分を指定する（例: " + pp.comp + "." + pp.field + ".y）");
    it.entity = e;
    it.entName = NameOf(reg, e);
    it.label = it.entName + " · " + path;
    State& st = St();
    for (const Item& o : st.items)
        if (!o.isScript && o.entity == e && o.comp == it.comp && o.field == it.field && o.sub == it.sub) { ctx.showWatch = true; return true; }   // 重複は無視
    it.id = st.nextId++;
    st.items.push_back(std::move(it));
    ctx.showWatch = true;
    return true;
}

bool WatchAddScriptProp(entt::registry& reg, EditorContext& ctx, entt::entity e, const std::string& prop)
{
    if (e == entt::null || !reg.valid(e) || !reg.all_of<LuaScript>(e) || prop.empty()) return false;
    State& st = St();
    for (const Item& o : st.items)
        if (o.isScript && o.entity == e && o.prop == prop) { ctx.showWatch = true; return true; }
    Item it;
    it.isScript = true;
    it.prop = prop;
    it.entity = e;
    it.entName = NameOf(reg, e);
    it.label = it.entName + " · self." + prop;
    it.id = st.nextId++;
    st.items.push_back(std::move(it));
    ctx.showWatch = true;
    return true;
}

void WatchInstallInspectorHook(entt::registry& reg, EditorContext& ctx)
{
    pg::Watch().add = [&reg, &ctx](const std::string& path)
    {
        const entt::entity e = ctx.selectedEntity;
        if (path.rfind("self.", 0) == 0)
        {
            if (!WatchAddScriptProp(reg, ctx, e, path.substr(5)))
                ctx.Notify(ui::ToastKind::Warn, "ウォッチに追加できません: Lua スクリプトが無い");
            return;
        }
        std::string err;
        if (!WatchAddComponentField(reg, ctx, e, path, &err))
            ctx.Notify(ui::ToastKind::Warn, "ウォッチに追加できません: " + err);
    };
}

int WatchItemCountForTest() { return static_cast<int>(St().items.size()); }
void WatchClearForTest() { St() = State{}; }

void RenderWatchPanel(entt::registry& reg, ScriptEngine* scriptEngine, EditorContext& ctx)
{
    State& st = St();

    // ---- 採取（窓が閉じていても続ける。シミュレーションが 1 フレーム進んだときだけ）----
    if (ctx.isPlaying && !st.wasPlaying)
        for (Item& it : st.items) it.series.Clear();   // Play のやり直しで履歴を捨てる（時間軸が 0 に戻るため）
    st.wasPlaying = ctx.isPlaying;
    const bool advanced = ctx.isPlaying && ctx.playSimFrames != st.lastFrames;
    st.lastFrames = ctx.playSimFrames;
    const bool reacq = ++st.reacquireTick >= 30;
    if (reacq) st.reacquireTick = 0;
    for (Item& it : st.items)
    {
        if (!EntityAlive(reg, it))
        {
            it.gone = true; it.hasValue = false;
            if (reacq && ctx.isPlaying) { Reacquire(reg, it); it.gone = !EntityAlive(reg, it); }
            if (it.gone) continue;
        }
        it.gone = false;
        double v = 0.0;
        const bool ok = it.isScript ? (scriptEngine && scriptEngine->ReadScriptSelfNumber(reg, it.entity, it.prop, v))
                                    : ReadComponent(reg, it, v);
        it.hasValue = ok;
        if (!ok) continue;
        it.value = v;
        if (advanced)
        {
            it.series.Push(ctx.playSimSec, v);
            if (it.range.Update(v))
            {
                ctx.paused = true;
                ctx.Notify(ui::ToastKind::Warn, "ウォッチ: " + it.label + " = " + watch::FormatValue(v) + " が範囲外のため一時停止");
            }
        }
    }

    if (!ctx.showWatch) return;
    if (!ImGui::Begin("ウォッチ###Watch", &ctx.showWatch)) { ImGui::End(); return; }

    if (!ImGui::BeginTabBar("##watchTabs")) { ImGui::End(); return; }

    const auto drawValues = [&]()
    {
    // ---- 追加（選択中のエンティティの部品の値）----
    {
        const bool canAdd = ctx.selectedEntity != entt::null && reg.valid(ctx.selectedEntity);
        ImGui::SetNextItemWidth(-ui::Px(70.0f));
        ImGui::InputTextWithHint("##watchPath", "部品.フィールド（例: Transform.position.y）", st.addPath, sizeof(st.addPath));
        ImGui::SameLine();
        ImGui::BeginDisabled(!canAdd);
        if (ui::v2::Button("追加##watchAdd"))
        {
            std::string err;
            if (!WatchAddComponentField(reg, ctx, ctx.selectedEntity, st.addPath, &err))
                ctx.Notify(ui::ToastKind::Warn, "ウォッチに追加できません: " + err);
        }
        ImGui::EndDisabled();
        if (!canAdd && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("先にエンティティを選んでください");
    }
    ImGui::TextColored(th::TextDim, "Inspector の値を右クリック > ウォッチに追加、でも入ります。");
    ImGui::Separator();

    if (st.items.empty())
    {
        ImGui::TextColored(th::TextFaint, "ウォッチはまだありません");
        return;
    }

    int removeId = 0;
    for (Item& it : st.items)
    {
        ImGui::PushID(it.id);
        ImGui::BeginGroup();
        ImGui::TextUnformatted(it.label.c_str());
        ImGui::SameLine(ImGui::GetContentRegionMax().x - ui::Px(24.0f));
        if (ImGui::SmallButton(ICON_CLOSE)) removeId = it.id;
        if (it.gone)
            ImGui::TextColored(th::Warn, "（消えた）");
        else if (!it.hasValue)
            ImGui::TextColored(th::TextFaint, "—（値を読めない。Play 中の数値だけ）");
        else
            ImGui::Text("%s", watch::FormatValue(it.value).c_str());
        DrawGraph(it.series, it.range, ImVec2((std::max)(ui::Px(60.0f), ImGui::GetContentRegionAvail().x), ui::Px(44.0f)));

        ImGui::Checkbox("範囲外で一時停止", &it.range.enabled);
        if (it.range.enabled)
        {
            float lo = static_cast<float>(it.range.lo), hi = static_cast<float>(it.range.hi);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ui::Px(70.0f));
            if (ImGui::DragFloat("##lo", &lo, 0.1f)) it.range.lo = lo;
            ImGui::SameLine(); ImGui::TextUnformatted("〜"); ImGui::SameLine();
            ImGui::SetNextItemWidth(ui::Px(70.0f));
            if (ImGui::DragFloat("##hi", &hi, 0.1f)) it.range.hi = hi;
            if (it.range.lo > it.range.hi) std::swap(it.range.lo, it.range.hi);
        }
        ImGui::EndGroup();
        ImGui::Separator();
        ImGui::PopID();
    }
    if (removeId != 0)
        st.items.erase(std::remove_if(st.items.begin(), st.items.end(), [&](const Item& i) { return i.id == removeId; }), st.items.end());
    };

    if (ImGui::BeginTabItem("値###watchTabValues"))
    {
        drawValues();
        ImGui::EndTabItem();
    }
    // ---- game.state の木（Play 中のスクリプトが持つシーンをまたぐ状態。読み取りだけ）----
    if (ImGui::BeginTabItem("game.state###watchTabState"))
    {
        DrawGameStateTree(scriptEngine, ctx.isPlaying);
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
    ImGui::End();
}

} // namespace dx12e
