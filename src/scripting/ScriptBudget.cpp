#include "scripting/ScriptBudget.h"

#include <chrono>
#include <string>

extern "C"
{
#include <lua.h>
}

namespace dx12e::scriptbudget
{

namespace
{
using Clock = std::chrono::steady_clock;

// Lua はシングルスレッド（メインスレッドだけが呼ぶ）前提。
int                g_limitMs   = kDefaultLimitMs;
int                g_depth     = 0;
bool               g_tripped   = false;   // 現在のいちばん外側の Guard の間に中断したか
Clock::time_point  g_deadline{};
const std::string* g_label     = nullptr;

void Hook(lua_State* L, lua_Debug* ar)
{
    // 中断で count=1 へ絞られたスレッド（止まったコルーチンなど。メインスレッドだけでなく、
    // 実際に止まったスレッドも）は、次に動いた最初の命令で通常の間隔へ戻す。
    // Guard の外（g_depth == 0）で動いたときも戻す。これが無いと、pcall で中断を握りつぶして
    // yield したコルーチンが、以後ずっと全命令でフックを呼ぶ遅いまま残る。
    if (g_depth == 0 || Clock::now() < g_deadline)
    {
        if (lua_gethookcount(L) != kCheckEvery)
            lua_sethook(L, Hook, LUA_MASKCOUNT, kCheckEvery);
        return;   // Guard の外は監視対象外 / 期限内
    }

    g_tripped = true;
    // pcall で握りつぶして続行されないよう、以後は命令ごとに中断する
    lua_sethook(L, Hook, LUA_MASKCOUNT, 1);

    std::string where;
    if (g_label && !g_label->empty())
    {
        where = *g_label;
    }
    else if (lua_getinfo(L, "Sl", ar) != 0 && ar->short_src[0] != '\0')
    {
        where = ar->short_src;
        if (ar->currentline > 0) where += ":" + std::to_string(ar->currentline);
    }
    else
    {
        where = "(不明)";
    }
    // 文字列を積むと longjmp で抜けるので、std::string のデストラクタが走らない形にしてから投げる
    lua_pushfstring(L, "スクリプトが長時間戻らないため止めました: %s", where.c_str());
    where.clear();
    where.shrink_to_fit();
    lua_error(L);
}
} // namespace

void Install(lua_State* L)
{
    lua_sethook(L, Hook, LUA_MASKCOUNT, kCheckEvery);
}

void SetLimitMs(int ms) { g_limitMs = ms < 1 ? 1 : ms; }
int  LimitMs() { return g_limitMs; }

Guard::Guard(lua_State* L, const std::string* label)
    : m_L(L), m_outermost(g_depth == 0), m_prevLabel(g_label)
{
    if (m_outermost)
    {
        g_deadline = Clock::now() + std::chrono::milliseconds(g_limitMs);
        g_tripped  = false;
    }
    if (label) g_label = label;
    ++g_depth;
}

Guard::~Guard()
{
    --g_depth;
    g_label = m_prevLabel;
    if (m_outermost && g_tripped && m_L)
        lua_sethook(m_L, Hook, LUA_MASKCOUNT, kCheckEvery);   // 通常の間隔へ戻す
}

bool Guard::Tripped() const { return g_tripped; }

} // namespace dx12e::scriptbudget
