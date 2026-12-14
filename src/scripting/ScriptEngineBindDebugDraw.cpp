// ScriptEngine::RegisterBindingsDebugDraw — D5: Lua の debug.line / sphere / box / arrow / text / text2d。
// 出力先は DebugDrawQueue（Application が持つ。無効なら何も溜まらない＝配布ゲーム・表示 OFF では呼んでも安全）。
// ★Lua 標準の debug ライブラリ（getinfo など）は開いていない（ScriptSandbox が nil にする）。ここで作る `debug` は描画専用の別物。
#include "scripting/ScriptEngineBindCommon.h"
#include "core/DebugDrawQueue.h"

namespace dx12e
{

void ScriptEngine::RegisterBindingsDebugDraw()
{
    auto& lua = *m_lua;
    sol::table dbg = lua.create_named_table("debug");

    // 既定色は黄。{r,g,b}（0..1）/ {x=,y=,z=} / Vec3 のどれでも良い。読めなければ既定色。
    auto readColor = [](const sol::object& o) -> DirectX::XMFLOAT3
    {
        DirectX::XMFLOAT3 c{ 1.0f, 0.9f, 0.2f };
        if (o.valid() && o.get_type() != sol::type::lua_nil) ReadVec3(o, c);
        return c;
    };
    auto readPos = [](const sol::object& o, DirectX::XMFLOAT3 def = { 0.0f, 0.0f, 0.0f }) -> DirectX::XMFLOAT3
    {
        DirectX::XMFLOAT3 p = def;
        if (o.valid() && o.get_type() != sol::type::lua_nil) ReadVec3(o, p);
        return p;
    };

    // debug.line(a, b, color?, sec?, depth?)
    dbg.set_function("line", [this, readColor, readPos](sol::object a, sol::object b, sol::object color, sol::optional<float> sec, sol::optional<bool> depth)
    {
        if (!m_debugDraw || !m_debugDraw->Enabled()) return;
        m_debugDraw->AddLine(readPos(a), readPos(b), readColor(color), sec.value_or(0.0f), depth.value_or(false));
    });
    // debug.sphere(center, radius, color?, sec?, depth?)
    dbg.set_function("sphere", [this, readColor, readPos](sol::object c, sol::optional<float> r, sol::object color, sol::optional<float> sec, sol::optional<bool> depth)
    {
        if (!m_debugDraw || !m_debugDraw->Enabled()) return;
        m_debugDraw->AddSphere(readPos(c), r.value_or(0.5f), readColor(color), sec.value_or(0.0f), depth.value_or(false));
    });
    // debug.box(center, half, rot?, color?, sec?, depth?)  rot = オイラー角（度。Transform と同じ）。half = 半分の大きさ {x,y,z}。
    dbg.set_function("box", [this, readColor, readPos](sol::object c, sol::object half, sol::object rot, sol::object color, sol::optional<float> sec, sol::optional<bool> depth)
    {
        if (!m_debugDraw || !m_debugDraw->Enabled()) return;
        m_debugDraw->AddBox(readPos(c), readPos(half, { 0.5f, 0.5f, 0.5f }), readPos(rot), readColor(color), sec.value_or(0.0f), depth.value_or(false));
    });
    // debug.arrow(from, to, color?, sec?, depth?)
    dbg.set_function("arrow", [this, readColor, readPos](sol::object a, sol::object b, sol::object color, sol::optional<float> sec, sol::optional<bool> depth)
    {
        if (!m_debugDraw || !m_debugDraw->Enabled()) return;
        m_debugDraw->AddArrow(readPos(a), readPos(b), readColor(color), sec.value_or(0.0f), depth.value_or(false));
    });
    // debug.text(pos, "文字", color?, sec?)  ワールド位置に文字（カメラ後方では出さない）
    dbg.set_function("text", [this, readColor, readPos](sol::object p, sol::object msg, sol::object color, sol::optional<float> sec)
    {
        if (!m_debugDraw || !m_debugDraw->Enabled()) return;
        std::string s = msg.is<std::string>() ? msg.as<std::string>() : std::string();
        if (s.empty() && msg.valid() && msg.get_type() == sol::type::number) s = std::to_string(msg.as<double>());
        m_debugDraw->AddText(readPos(p), s, readColor(color), sec.value_or(0.0f), /*screen=*/false);
    });
    // debug.text2d(x, y, "文字", color?, sec?)  ゲーム画面の左上からの px
    dbg.set_function("text2d", [this, readColor](sol::optional<float> x, sol::optional<float> y, sol::object msg, sol::object color, sol::optional<float> sec)
    {
        if (!m_debugDraw || !m_debugDraw->Enabled()) return;
        std::string s = msg.is<std::string>() ? msg.as<std::string>() : std::string();
        if (s.empty() && msg.valid() && msg.get_type() == sol::type::number) s = std::to_string(msg.as<double>());
        m_debugDraw->AddText({ x.value_or(0.0f), y.value_or(0.0f), 0.0f }, s, readColor(color), sec.value_or(0.0f), /*screen=*/true);
    });
}

} // namespace dx12e

// ===========================================================================
// D5 ウォッチ用: self.<prop> の読み取り（Lua は走らせない。テーブルの raw 読みだけ）。
// ===========================================================================
namespace dx12e
{

bool ScriptEngine::ReadScriptSelfNumber(entt::registry& reg, entt::entity e, const std::string& prop, double& out)
{
    if (e == entt::null || !reg.valid(e)) return false;
    const auto* ls = reg.try_get<LuaScript>(e);
    if (!ls || !ls->self || !ls->started) return false;
    const auto* self = static_cast<const sol::table*>(ls->self.get());
    if (!self || !self->valid()) return false;
    sol::object v = self->raw_get<sol::object>(prop);
    if (v.get_type() == sol::type::number) { out = v.as<double>(); return true; }
    if (v.get_type() == sol::type::boolean) { out = v.as<bool>() ? 1.0 : 0.0; return true; }
    return false;
}

} // namespace dx12e
