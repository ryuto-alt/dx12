#include "scripting/ScriptBudget.h"
#include "scripting/ScriptProfile.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C"
{
#include <lua.h>
#include <lauxlib.h>
}

namespace dx12e::scriptbudget
{

namespace
{
using Clock = std::chrono::steady_clock;

// Guard の出入りと監視スレッドの設定は g_mu で整合させる（世代の取り違えを防ぐ）。
std::mutex              g_mu;
std::condition_variable g_cv;
int                     g_limitMs = kDefaultLimitMs;
int                     g_depth   = 0;
bool                    g_active  = false;            // いちばん外側の Guard が開いている
Clock::time_point       g_deadline{};
std::vector<lua_State*> g_guardLs;                    // Guard を開いた state（外側から順）

std::vector<lua_State*> g_resumeStack;                // resume で入れ子になっている実行中の state（外側から順）
std::atomic<bool>       g_fired{ false };             // 現在の Guard の期限が切れて、中断中
std::atomic<bool>       g_tripped{ false };           // 現在のいちばん外側の Guard の間に中断したか
const std::string*      g_label = nullptr;            // Lua を動かすスレッド（メイン）だけが触る

// 監視スレッド
std::thread             g_thread;
int                     g_refs = 0;
bool                    g_stop = false;

// ---- デバッガとのフック共有 / 時計の一時停止 / 強制中断（Lua を動かすスレッド = メインだけが触る。時計は g_mu の中）----
SharedHookFn            g_shared     = nullptr;
int                     g_sharedMask = 0;
lua_State*              g_mainL      = nullptr;
int                     g_suspendDepth = 0;                    // g_mu
Clock::time_point       g_suspendStart{};                      // g_mu
std::atomic<std::int64_t>  g_pausedNs{ 0 };
std::atomic<std::uint64_t> g_serial{ 0 };
std::string             g_abortMessage;                        // g_mu。空でなければ強制中断（上限切れではない）

constexpr int kHookMask = LUA_MASKCALL | LUA_MASKRET | LUA_MASKLINE | LUA_MASKCOUNT;

void Hook(lua_State* L, lua_Debug* ar);

// 上限切れの中断を解いたあと、共有フックがあれば張り直し、無ければフックを外す。
void RestoreHook(lua_State* L)
{
    if (g_shared && g_sharedMask != 0) lua_sethook(L, Hook, g_sharedMask, 0);
    else lua_sethook(L, nullptr, 0, 0);
}

// 中断中なら Lua エラーで止める。中断中でなければ（古い期限の残り）共有フックへ配る（無ければ自分を外す）。
void Hook(lua_State* L, lua_Debug* ar)
{
    if (!g_fired.load())
    {
        if (g_shared && (g_sharedMask & (1 << ar->event)) != 0)   // LUA_HOOKCALL..COUNT は 0..4。mask のビットと event は同じ並び
        {
            g_shared(L, ar);
            return;
        }
        if (!g_shared) lua_sethook(L, nullptr, 0, 0);   // 古いフック（止まったコルーチンに残った分）。次の正常な呼び出しを止めない
        return;
    }

    // デバッガからの強制中断（上限切れとは別。メッセージはそのまま出す）
    if (!g_abortMessage.empty())
    {
        lua_pushfstring(L, "%s", g_abortMessage.c_str());
        lua_error(L);
    }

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

void WatchLoop()
{
    std::unique_lock<std::mutex> lk(g_mu);
    while (!g_stop)
    {
        g_cv.wait_for(lk, std::chrono::milliseconds(kWatchIntervalMs));
        if (g_stop) break;
        if (!g_active || g_suspendDepth > 0) continue;   // デバッガが止めている間は期限を見ない
        if (!g_fired.load())
        {
            if (Clock::now() < g_deadline) continue;
            g_fired.store(true);
            g_tripped.store(true);
        }

        // 期限切れ（中断中）。Guard を開いた state と、いま実行中の state へフックを設定する。
        // 中断中は毎回やり直す: 外側のコルーチン A が、止まった内側の B から戻って走り続けても、
        // 次の巡回で A（そのとき実行中の state）にもフックが付く。
        // （lua_sethook だけを呼ぶ。state の中身には触らない。mutex を持っている間は Guard は出入りできない）
        // resume で入れ子になっている実行中の state は、いちばん内側だけでなく全部へ張る
        // （内側の B が止まって外側の A へ戻り、A がまた新しい B を回し続ける形でも A に届く）。
        for (lua_State* L : g_guardLs) lua_sethook(L, Hook, kHookMask, 1);
        for (lua_State* L : g_resumeStack) lua_sethook(L, Hook, kHookMask, 1);
    }
}

// ---- coroutine.resume / wrap（lcorolib.c の auxresume / auxwrap と同じ。resume の前後で、実行中の
//      state の積み重ね g_resumeStack を出し入れする）----
// 出し入れを C の関数の中で済ませるので、間にフックのエラーが割り込んで積み残すことはない。
// mutex は longjmp をまたがない範囲だけで持つ。
void PushResume(lua_State* co)
{
    std::lock_guard<std::mutex> lk(g_mu);
    g_resumeStack.push_back(co);
}

void PopResume()
{
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_resumeStack.empty()) g_resumeStack.pop_back();
}

// 戻り値: 結果の数。失敗は -1（エラーオブジェクトを L の天辺に積む）
int AuxResume(lua_State* L, lua_State* co, int narg)
{
    if (!lua_checkstack(co, narg))
    {
        lua_pushliteral(L, "too many arguments to resume");
        return -1;
    }
    lua_xmove(L, co, narg);
    if (g_shared && g_sharedMask != 0 && (lua_gethook(co) != Hook || lua_gethookmask(co) != g_sharedMask))
        lua_sethook(co, Hook, g_sharedMask, 0);   // デバッガ: 既存のコルーチンにも共有フックを配る
    int nres = 0;
    PushResume(co);
    const int status = lua_resume(co, L, narg, &nres);
    PopResume();
    if (status == LUA_OK || status == LUA_YIELD)
    {
        if (!lua_checkstack(L, nres + 1))
        {
            lua_pop(co, nres);
            lua_pushliteral(L, "too many results to resume");
            return -1;
        }
        lua_xmove(co, L, nres);
        return nres;
    }
    lua_xmove(co, L, 1);   // エラーオブジェクト
    return -1;
}

int L_Resume(lua_State* L)
{
    lua_State* co = lua_tothread(L, 1);
    luaL_argexpected(L, co, 1, "coroutine");
    const int r = AuxResume(L, co, lua_gettop(L) - 1);
    if (r < 0)
    {
        lua_pushboolean(L, 0);
        lua_insert(L, -2);
        return 2;   // false, エラーオブジェクト
    }
    lua_pushboolean(L, 1);
    lua_insert(L, -(r + 1));
    return r + 1;   // true, 結果...
}

int L_AuxWrap(lua_State* L)
{
    lua_State* co = lua_tothread(L, lua_upvalueindex(1));
    const int r = AuxResume(L, co, lua_gettop(L));
    if (r < 0)
    {
        int stat = lua_status(co);
        if (stat != LUA_OK && stat != LUA_YIELD)
        {
#if LUA_VERSION_RELEASE_NUM >= 504006
            stat = lua_closethread(co, L);
#else
            stat = lua_resetthread(co);
#endif
            lua_xmove(co, L, 1);
        }
        if (stat != LUA_ERRMEM && lua_type(L, -1) == LUA_TSTRING)
        {
            luaL_where(L, 1);   // エラー位置を前に付ける（標準の wrap と同じ）
            lua_insert(L, -2);
            lua_concat(L, 2);
        }
        return lua_error(L);
    }
    return r;
}

int L_Wrap(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_State* co = lua_newthread(L);
    lua_pushvalue(L, 1);
    lua_xmove(L, co, 1);
    lua_pushcclosure(L, L_AuxWrap, 1);
    return 1;
}
} // namespace

void Install(lua_State* L)
{
    g_mainL = L;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_refs++ == 0)
        {
            g_stop = false;
            g_thread = std::thread(WatchLoop);
        }
    }

    // coroutine の resume / wrap を包む（coroutine ライブラリが開いている state だけ）
    lua_getglobal(L, "coroutine");
    const bool hasCo = lua_istable(L, -1);
    lua_pop(L, 1);
    if (hasCo)
    {
        lua_getglobal(L, "coroutine");
        lua_pushcfunction(L, L_Resume);
        lua_setfield(L, -2, "resume");
        lua_pushcfunction(L, L_Wrap);
        lua_setfield(L, -2, "wrap");
        lua_pop(L, 1);
    }
}

void Uninstall()
{
    std::thread t;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_refs <= 0) return;
        if (--g_refs > 0) return;
        g_mainL = nullptr;   // state は捨てられる。共有フックの配り先から外す
        g_stop = true;
        t = std::move(g_thread);
    }
    g_cv.notify_all();
    if (t.joinable()) t.join();
}

void SetLimitMs(int ms)
{
    std::lock_guard<std::mutex> lk(g_mu);
    g_limitMs = ms < 1 ? 1 : ms;
}

int LimitMs()
{
    std::lock_guard<std::mutex> lk(g_mu);
    return g_limitMs;
}

// ★label / profileScript は呼び出し側の所有物（LuaScript::scriptPath など）を指すことが多い。Guard の途中で所有者が消える
//   （OnUpdate の中で自分を破棄する）と、デストラクタや中断メッセージが解放済みの領域を読む。
//   そこでコンストラクタの時点で名前を「安定した文字列」へ確定させ（scriptprofile::Intern）、以後はそのポインタだけを持つ。
Guard::Guard(lua_State* L, const std::string* label, const char* callback, const std::string* profileScript)
    : m_L(L), m_outermost(false), m_prevLabel(g_label),
      m_profileScript(nullptr), m_callback(callback), m_startNs(0)
{
    label = label ? scriptprofile::Intern(*label) : nullptr;
    m_profileScript = profileScript ? scriptprofile::Intern(*profileScript) : label;

    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_depth == 0)
        {
            m_outermost = true;
            const Clock::time_point now = Clock::now();
            m_startNs = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
            g_deadline = now + std::chrono::milliseconds(g_limitMs);
            g_tripped.store(false);
            g_fired.store(false);
            g_abortMessage.clear();
            g_serial.fetch_add(1);
            m_pausedAtStartNs = g_pausedNs.load();
            g_active = true;
            g_guardLs.clear();
            g_resumeStack.clear();
        }
        g_guardLs.push_back(L);
        ++g_depth;
    }
    if (label) g_label = label;
}

Guard::~Guard()
{
    g_label = m_prevLabel;
    // 処理時間の集計。いちばん外側だけ（入れ子の時間は外側に含まれる）。開始時刻は ctor が取った 1 回の差分。
    if (m_outermost && scriptprofile::Enabled())
    {
        const std::int64_t endNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch()).count();
        const std::int64_t paused = g_pausedNs.load() - m_pausedAtStartNs;   // デバッガの停止中の時間は引く
        scriptprofile::Record(m_profileScript, m_callback, static_cast<double>(endNs - m_startNs - paused) * 1.0e-6);
    }
    std::lock_guard<std::mutex> lk(g_mu);
    --g_depth;
    auto it = std::find(g_guardLs.rbegin(), g_guardLs.rend(), m_L);
    if (it != g_guardLs.rend()) g_guardLs.erase(std::next(it).base());
    if (m_outermost)
    {
        g_active = false;
        g_guardLs.clear();
        g_resumeStack.clear();
        // 中断していたら、Guard の state のフックを外して中断の状態を解除する（mutex の中なので、
        // 監視スレッドの設定とは重ならない）。ほかのスレッドに残った分は次に動いたとき自分で外れる。
        const bool wasFired = g_fired.exchange(false);
        g_abortMessage.clear();
        if (wasFired) RestoreHook(m_L);
    }
}

bool Guard::Tripped() const { return g_tripped.load(); }

// ---- デバッガ連携 ----
void SetSharedHook(SharedHookFn fn, int mask)
{
    g_shared     = fn;
    g_sharedMask = fn ? mask : 0;
    if (g_mainL && !g_fired.load())
    {
        if (g_shared && g_sharedMask != 0) lua_sethook(g_mainL, Hook, g_sharedMask, 0);
        else lua_sethook(g_mainL, nullptr, 0, 0);
    }
}

bool HasSharedHook() { return g_shared != nullptr && g_sharedMask != 0; }

void SuspendClock()
{
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_suspendDepth++ == 0) g_suspendStart = Clock::now();
}

void ResumeClock()
{
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_suspendDepth <= 0) return;
    if (--g_suspendDepth == 0)
    {
        const auto d = Clock::now() - g_suspendStart;
        g_deadline += d;
        g_pausedNs.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(d).count());
    }
}

bool ClockSuspended()
{
    std::lock_guard<std::mutex> lk(g_mu);
    return g_suspendDepth > 0;
}

void RequestAbort(const char* message)
{
    std::lock_guard<std::mutex> lk(g_mu);
    g_abortMessage = (message && message[0]) ? message : "デバッガにより中断しました";
    g_fired.store(true);   // g_tripped は立てない（上限切れではない）
    for (lua_State* L : g_guardLs) lua_sethook(L, Hook, kHookMask, 1);
    for (lua_State* L : g_resumeStack) lua_sethook(L, Hook, kHookMask, 1);
    if (g_mainL) lua_sethook(g_mainL, Hook, kHookMask, 1);
}

bool Aborting()
{
    return g_fired.load() && !g_abortMessage.empty();
}

std::uint64_t OutermostSerial() { return g_serial.load(); }
std::int64_t  PausedNs() { return g_pausedNs.load(); }

} // namespace dx12e::scriptbudget
