#include "editor/undo/ScriptPropertyUndo.h"
#include "ecs/components/EntityRefs.h"
#include "ecs/components/LuaScript.h"
#include "editor/undo/GuidIndex.h"   // 線形走査の FindEntityByGuid の代わり（W2-A3）
#include <nlohmann/json.hpp>

namespace dx12e
{

bool ScriptPropValueEquals(const ScriptProp& a, const ScriptProp& b)
{
    // NaN どうしは等しいとみなす（そうしないと NaN の既定値で毎フレーム Undo が積まれる）
    const auto eq = [](double x, double y) { return x == y || (x != x && y != y); };
    return eq(a.num, b.num) && a.b == b.b && a.str == b.str && a.guid == b.guid
        && eq(a.vec.x, b.vec.x) && eq(a.vec.y, b.vec.y) && eq(a.vec.z, b.vec.z);
}

namespace
{
// metafield.cpp の PropToJson と同じ表現（Scene だけをリンクするテストでも使えるようここに置く）。
std::string PropJsonText(const ScriptProp& p)
{
    nlohmann::json j;
    switch (p.type)
    {
    case ScriptPropType::Float:
    case ScriptPropType::Int: j = p.num; break;
    case ScriptPropType::Bool: j = p.b; break;
    case ScriptPropType::String:
    case ScriptPropType::Entity: j = p.str; break;
    case ScriptPropType::Vec3:
    case ScriptPropType::Color: j = nlohmann::json::array({ p.vec.x, p.vec.y, p.vec.z }); break;
    }
    return j.dump();
}

entt::entity Resolve(entt::registry& reg, const ScriptPropertyChange& c)
{
    if (c.entityGuid != 0)
    {
        const entt::entity f = GuidIndex::Find(reg, c.entityGuid);
        if (f != entt::null) return f;
        return entt::null;   // GUID が引けない = 消えたエンティティ。ハンドルは再利用されうるので使わない
    }
    return reg.valid(c.entityHandle) ? c.entityHandle : entt::null;
}
} // namespace

void ScriptPropertyUndo::DescribePlayEdit(IPlayEditSink& sink) const
{
    if (m_change.entityGuid == 0) return;
    sink.OnField(m_change.entityGuid, "LuaScript", m_change.propName,
                 PropJsonText(m_change.oldValue), PropJsonText(m_change.newValue));
}

void ScriptPropertyUndo::Apply(const ScriptProp& v)
{
    if (!m_reg) return;
    const entt::entity e = Resolve(*m_reg, m_change);
    if (e == entt::null || !m_reg->all_of<LuaScript>(e)) return;
    auto& ls = m_reg->get<LuaScript>(e);
    for (auto& p : ls.props)
    {
        if (p.name != m_change.propName) continue;
        if (p.type != v.type) return;   // ホットリロードで型が変わった: 何もしない
        p.num = v.num; p.b = v.b; p.str = v.str; p.vec = v.vec; p.guid = v.guid;
        return;
    }
    // 名前が無い（ホットリロードで消えた）: 何もしない
}

bool MakeScriptPropertyChange(entt::registry& reg, entt::entity e, const std::string& name,
                              const ScriptProp& before, const ScriptProp& after,
                              ScriptPropertyChange& out)
{
    if (!reg.valid(e) || !reg.all_of<LuaScript>(e)) return false;
    if (ScriptPropValueEquals(before, after)) return false;
    out = {};
    out.entityGuid = GuidIndex::Ensure(reg, e);   // 無ければここで確定させる（保存しないエンティティは 0 のまま）
    out.entityHandle = e;
    out.propName = name;
    out.oldValue = before;
    out.newValue = after;
    return true;
}

std::unique_ptr<IUndoCommand> MakeScriptPropertiesResetCommand(entt::registry& reg, entt::entity e,
                                                               const std::vector<ScriptProp>& before)
{
    if (!reg.valid(e) || !reg.all_of<LuaScript>(e)) return nullptr;
    const auto& props = reg.get<LuaScript>(e).props;
    auto comp = std::make_unique<CompositeCommand>("Reset Script Properties");
    for (const auto& b : before)
    {
        for (const auto& a : props)
        {
            if (a.name != b.name || a.type != b.type) continue;
            ScriptPropertyChange c;
            if (MakeScriptPropertyChange(reg, e, a.name, b, a, c))
                comp->Add(std::make_unique<ScriptPropertyUndo>(&reg, std::move(c)));
            break;
        }
    }
    if (comp->Empty()) return nullptr;
    return comp;
}

} // namespace dx12e
