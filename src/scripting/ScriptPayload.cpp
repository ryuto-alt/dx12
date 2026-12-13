// sol のヘッダを先に読む（ScriptPayload.h の約束）
#pragma warning(push)
#pragma warning(disable: 4100 4189 4244 4267 4996)
#define SOL_ALL_SAFETIES_ON 1
#include <sol/sol.hpp>
#pragma warning(pop)
static_assert(SOL_IS_ON(SOL_SAFE_FUNCTION_CALLS), "sol2 の安全チェックが ON であること（他の TU と揃える）");

#include "scripting/ScriptPayload.h"

#include "scene/Entity.h"

namespace dx12e::payload
{

bool Capture(const sol::object& o, Value& out, std::string& why, bool allowTable)
{
    switch (o.get_type())
    {
    case sol::type::boolean:
        out.kind = Value::Kind::Bool;   out.b = o.as<bool>();      return true;
    case sol::type::number:
        out.kind = Value::Kind::Number; out.num = o.as<double>();
        o.push();
        out.isInt = lua_isinteger(o.lua_state(), -1) != 0;
        if (out.isInt) out.inum = static_cast<long long>(lua_tointeger(o.lua_state(), -1));
        lua_pop(o.lua_state(), 1);
        return true;
    case sol::type::string:
        out.kind = Value::Kind::String; out.str = o.as<std::string>(); return true;
    case sol::type::userdata:
        if (o.is<Entity>())
        {
            out.kind = Value::Kind::Entity;
            out.ent  = static_cast<std::uint32_t>(entt::to_integral(o.as<Entity>().GetHandle()));
            return true;
        }
        if (o.is<DirectX::XMFLOAT3>())
        {
            out.kind = Value::Kind::Vec3;
            out.vec  = o.as<DirectX::XMFLOAT3>();
            return true;
        }
        why = "対応しない userdata（Entity と Vec3 だけ送れる）";
        return false;
    case sol::type::table:
    {
        if (!allowTable) { why = "テーブルの中にテーブルは入れられない（浅いテーブルだけ）"; return false; }
        out.kind = Value::Kind::Table;
        out.table.clear();
        const sol::table t = o.as<sol::table>();
        std::size_t n = 0;
        for (const auto& kv : t)
        {
            if (n >= kMaxTableEntries)
            {
                why = "テーブルが大きい（先頭 " + std::to_string(kMaxTableEntries) + " 件だけ運んだ）";
                break;
            }
            Entry en;
            if (kv.first.get_type() == sol::type::string)      { en.s = kv.first.as<std::string>(); }
            else if (kv.first.get_type() == sol::type::number) { en.isInt = true; en.n = kv.first.as<double>(); }
            else { why = "テーブルのキーは文字列か数値だけ"; continue; }
            std::string inner;
            if (!Capture(kv.second, en.val, inner, /*allowTable*/ false))
            {
                why = "テーブルの値が運べない: " + inner;   // その項目だけ飛ばす
                continue;
            }
            out.table.push_back(std::move(en));
            ++n;
        }
        return true;
    }
    default:
        why = "対応しない型（数値・真偽・文字列・Entity・Vec3・浅いテーブルだけ送れる）";
        return false;
    }
}

sol::object Push(sol::state_view L, const Value& v, entt::registry* reg)
{
    switch (v.kind)
    {
    case Value::Kind::Number:
        if (v.isInt) return sol::make_object(L, static_cast<lua_Integer>(v.inum));
        return sol::make_object(L, v.num);
    case Value::Kind::Bool:   return sol::make_object(L, v.b);
    case Value::Kind::String: return sol::make_object(L, v.str);
    case Value::Kind::Vec3:   return sol::make_object(L, v.vec);
    case Value::Kind::Entity:
        return sol::make_object(L, Entity(static_cast<entt::entity>(v.ent), reg));
    case Value::Kind::Table:
    {
        sol::table t = L.create_table();
        for (const Entry& e : v.table)
        {
            sol::object val = Push(L, e.val, reg);
            if (e.isInt) t[e.n] = val;
            else         t[e.s] = val;
        }
        return sol::object(t);
    }
    }
    return sol::make_object(L, sol::lua_nil);
}

} // namespace dx12e::payload
