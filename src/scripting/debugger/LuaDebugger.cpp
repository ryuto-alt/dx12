#include "scripting/debugger/LuaDebugger.h"
#include "scripting/ScriptBudget.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

extern "C"
{
#include <lua.h>
#include <lauxlib.h>
}

namespace dx12e::luadbg
{

namespace
{
constexpr int kMaxChildren   = 300;
constexpr int kMaxCount      = 1000;   // テーブルの要素数を数える上限
constexpr int kMaxValueChars = 160;
constexpr int kEvalTickLimit = 50;     // 評価 1 回の命令数の上限 = 100000 命令 × 50
constexpr int kEvalTickCount = 100000;

int g_evalTicks = 0;

void EvalLimitHook(lua_State* T, lua_Debug*)
{
    if (++g_evalTicks > kEvalTickLimit) luaL_error(T, "評価が長すぎるため中断しました");
}

std::string Lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool EndsWith(const std::string& s, const std::string& suf)
{
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

std::string SourceName(const lua_Debug& d)
{
    if (!d.source) return std::string();
    if (d.source[0] == '@' || d.source[0] == '=') return NormalizeChunkPath(d.source + 1);
    return "(string)";
}

int Depth(lua_State* L)
{
    lua_Debug d;
    int n = 0;
    while (lua_getstack(L, n, &d)) ++n;
    return n;
}

std::string Truncate(const std::string& s, size_t maxBytes)
{
    if (s.size() <= maxBytes) return s;
    size_t n = maxBytes;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;   // UTF-8 の途中で切らない
    return s.substr(0, n) + "...";
}

std::string Quote(const char* p, size_t len)
{
    std::string out = "\"";
    const size_t lim = std::min<size_t>(len, kMaxValueChars);
    for (size_t i = 0; i < lim; ++i)
    {
        const char c = p[i];
        switch (c)
        {
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) out += '?';
            else out += c;
        }
    }
    if (len > lim) out += "...";
    out += "\"";
    return out;
}

int ToStringC(lua_State* L)
{
    luaL_tolstring(L, 1, nullptr);
    return 1;
}

// 値の説明（type / 表示文字列 / 展開できるか / 子の数）。idx の値は変えない。
void Describe(lua_State* L, int idx, std::string& type, std::string& text, bool& expandable, int& count)
{
    idx = lua_absindex(L, idx);
    expandable = false;
    count = 0;
    const int t = lua_type(L, idx);
    type = lua_typename(L, t);
    char buf[64];
    switch (t)
    {
    case LUA_TNIL:     text = "nil"; break;
    case LUA_TBOOLEAN: text = lua_toboolean(L, idx) ? "true" : "false"; break;
    case LUA_TNUMBER:
        if (lua_isinteger(L, idx)) std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(lua_tointeger(L, idx)));
        else std::snprintf(buf, sizeof(buf), "%.14g", static_cast<double>(lua_tonumber(L, idx)));
        text = buf;
        break;
    case LUA_TSTRING:
    {
        size_t len = 0;
        const char* p = lua_tolstring(L, idx, &len);
        text = Quote(p ? p : "", len);
        break;
    }
    case LUA_TTABLE:
    {
        int n = 0;
        lua_pushnil(L);
        while (lua_next(L, idx) != 0)
        {
            lua_pop(L, 1);
            if (++n >= kMaxCount) { lua_pop(L, 1); break; }
        }
        const bool hasMt = lua_getmetatable(L, idx) != 0;
        if (hasMt) lua_pop(L, 1);
        count = n + (hasMt ? 1 : 0);
        expandable = count > 0;
        text = "table(" + std::to_string(n) + (n >= kMaxCount ? "+" : "") + ")";
        break;
    }
    case LUA_TFUNCTION:
    {
        lua_Debug d;
        lua_pushvalue(L, idx);
        if (lua_getinfo(L, ">S", &d))
        {
            if (d.what && std::strcmp(d.what, "C") == 0) text = "C function";
            else text = "function <" + SourceName(d) + ":" + std::to_string(d.linedefined) + ">";
        }
        else text = "function";
        break;
    }
    case LUA_TUSERDATA:
    {
        text.clear();
        if (luaL_getmetafield(L, idx, "__tostring") != LUA_TNIL)
        {
            lua_pop(L, 1);
            lua_pushcfunction(L, ToStringC);
            lua_pushvalue(L, idx);
            if (lua_pcall(L, 1, 1, 0) == LUA_OK)
            {
                const char* s = lua_tostring(L, -1);
                if (s) text = Truncate(s, kMaxValueChars);
            }
            lua_pop(L, 1);
        }
        if (text.empty())
        {
            const int nt = luaL_getmetafield(L, idx, "__name");
            if (nt == LUA_TSTRING) text = lua_tostring(L, -1);
            if (nt != LUA_TNIL) lua_pop(L, 1);
            if (text.empty()) text = "userdata";
        }
        break;
    }
    case LUA_TLIGHTUSERDATA: text = "lightuserdata"; break;
    case LUA_TTHREAD:        text = "thread"; break;
    default:                 text = type; break;
    }
}

Variable MakeVariable(lua_State* L, int idx, const std::string& name, int ord)
{
    Variable v;
    v.name = name;
    v.ord  = ord;
    Describe(L, idx, v.type, v.value, v.expandable, v.childCount);
    return v;
}

// 子の並べ替えキー（数値 → 文字列 → その他）
struct ChildSort
{
    int         group = 2;    // 0 = 数値キー 1 = 文字列キー 2 = その他
    double      num   = 0.0;
    std::string str;
};

std::string KeyName(lua_State* L, int keyIdx, ChildSort& cs)
{
    keyIdx = lua_absindex(L, keyIdx);
    const int t = lua_type(L, keyIdx);
    char buf[64];
    if (t == LUA_TSTRING)
    {
        cs.group = 1;
        cs.str = lua_tostring(L, keyIdx);
        bool ident = !cs.str.empty() && !std::isdigit(static_cast<unsigned char>(cs.str[0]));
        for (char c : cs.str) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) { ident = false; break; }
        return ident ? cs.str : "[" + Quote(cs.str.c_str(), cs.str.size()) + "]";
    }
    if (t == LUA_TNUMBER)
    {
        cs.group = 0;
        cs.num = static_cast<double>(lua_tonumber(L, keyIdx));
        if (lua_isinteger(L, keyIdx)) std::snprintf(buf, sizeof(buf), "[%lld]", static_cast<long long>(lua_tointeger(L, keyIdx)));
        else std::snprintf(buf, sizeof(buf), "[%.14g]", cs.num);
        return buf;
    }
    cs.group = 2;
    std::string ty, tx; bool ex; int c;
    Describe(L, keyIdx, ty, tx, ex, c);
    cs.str = tx;
    return "[" + tx + "]";
}

struct EvalGuard
{
    bool& flag; bool prev;
    explicit EvalGuard(bool& f) : flag(f), prev(f) { flag = true; }
    ~EvalGuard() { flag = prev; }
};

} // namespace

const char* StopReasonName(StopReason r)
{
    switch (r)
    {
    case StopReason::Breakpoint: return "breakpoint";
    case StopReason::Step:       return "step";
    case StopReason::Pause:      return "pause";
    case StopReason::Error:      return "error";
    }
    return "?";
}

std::string NormalizeChunkPath(const std::string& p)
{
    std::string s = p;
    for (char& c : s) if (c == '\\') c = '/';
    size_t start = 0;
    while (start < s.size() && (s[start] == '@' || s[start] == '=')) ++start;
    s = s.substr(start);
    while (s.size() >= 2 && s[0] == '.' && s[1] == '/') s = s.substr(2);
    return s;
}

bool FileMatches(const std::string& bpFile, const std::string& srcFile)
{
    const std::string a = Lower(NormalizeChunkPath(bpFile));
    const std::string b = Lower(NormalizeChunkPath(srcFile));
    if (a.empty() || b.empty()) return false;
    if (a == b) return true;
    return EndsWith(b, "/" + a) || EndsWith(a, "/" + b);
}

Debugger& Debugger::Instance()
{
    static Debugger d;
    return d;
}

void Debugger::ResetForTest()
{
    scriptbudget::SetSharedHook(nullptr, 0);
    m_host = nullptr;
    m_bps.clear();
    m_watches.clear();
    m_seenErrors.clear();
    m_lineHas.clear();
    m_bpVersion = 0;
    m_cacheVersion = -1;
    m_breakOnError = true;
    m_errorOnce = true;
    m_stopped = m_inStop = m_evalActive = m_pauseRequested = false;
    m_stopL = nullptr;
    m_levelBase = 0;
    m_stop = StopInfo{};
    m_pending = Pending::None;
    m_step = StepMode::None;
    m_stepL = nullptr;
    m_stepThreadRef = -1;
    m_stepMain = nullptr;
    m_mainL = nullptr;
    m_hookEvents = 0;
}

// ---------------------------------------------------------------------------------------------
// state の出入り・ブレークポイント
// ---------------------------------------------------------------------------------------------
void Debugger::AttachState(lua_State* L)
{
    m_mainL = L;
    m_step = StepMode::None;
    m_stepL = nullptr;
    m_stepThreadRef = -1;   // 古い state の参照は state ごと消えた
    m_stepMain = nullptr;
    m_pauseRequested = false;
    m_stopped = m_inStop = m_evalActive = false;
    m_stopL = nullptr;
    m_seenErrors.clear();
    for (Breakpoint& b : m_bps) b.hits = 0;
    RebuildLineIndex();
    UpdateHook();
}

void Debugger::DetachState(lua_State* L)
{
    if (m_mainL != L) return;
    m_mainL = nullptr;
    m_step = StepMode::None;
    m_stepL = nullptr;
    m_stepThreadRef = -1;
    m_stepMain = nullptr;
    m_pauseRequested = false;
    scriptbudget::SetSharedHook(nullptr, 0);
}

void Debugger::RebuildLineIndex()
{
    int maxLine = 0;
    for (const Breakpoint& b : m_bps)
        if (b.enabled && b.line > maxLine) maxLine = b.line;
    m_lineHas.assign(static_cast<size_t>(std::min(maxLine, 1 << 20)) + 1, 0);
    if (maxLine == 0) { m_lineHas.clear(); return; }
    for (const Breakpoint& b : m_bps)
        if (b.enabled && b.line > 0 && static_cast<size_t>(b.line) < m_lineHas.size()) m_lineHas[b.line] = 1;
}

bool Debugger::NeedHook() const
{
    return m_host && (m_pauseRequested || m_step != StepMode::None || !m_lineHas.empty());
}

void Debugger::UpdateHook()
{
    if (!m_mainL) return;
    if (NeedHook()) scriptbudget::SetSharedHook(&Debugger::HookFn, LUA_MASKLINE);
    else scriptbudget::SetSharedHook(nullptr, 0);
}

bool Debugger::HookInstalled() const { return scriptbudget::HasSharedHook(); }

void Debugger::SetBreakpoints(const std::string& file, const std::vector<Breakpoint>& bps)
{
    const std::string key = Lower(NormalizeChunkPath(file));
    m_bps.erase(std::remove_if(m_bps.begin(), m_bps.end(),
                    [&](const Breakpoint& b) { return Lower(NormalizeChunkPath(b.file)) == key; }), m_bps.end());
    for (Breakpoint b : bps)
    {
        b.file = NormalizeChunkPath(file);
        if (b.line > 0) m_bps.push_back(b);
    }
    ++m_bpVersion;
    RebuildLineIndex();
    UpdateHook();
}

bool Debugger::ToggleBreakpoint(const std::string& file, int line)
{
    const std::string key = Lower(NormalizeChunkPath(file));
    for (size_t i = 0; i < m_bps.size(); ++i)
    {
        if (m_bps[i].line == line && Lower(NormalizeChunkPath(m_bps[i].file)) == key)
        {
            m_bps.erase(m_bps.begin() + static_cast<std::ptrdiff_t>(i));
            ++m_bpVersion; RebuildLineIndex(); UpdateHook();
            return false;
        }
    }
    Breakpoint b;
    b.file = NormalizeChunkPath(file);
    b.line = line;
    m_bps.push_back(b);
    ++m_bpVersion; RebuildLineIndex(); UpdateHook();
    return true;
}

bool Debugger::RemoveBreakpoint(const std::string& file, int line)
{
    const std::string key = Lower(NormalizeChunkPath(file));
    for (size_t i = 0; i < m_bps.size(); ++i)
    {
        if (m_bps[i].line == line && Lower(NormalizeChunkPath(m_bps[i].file)) == key)
        {
            m_bps.erase(m_bps.begin() + static_cast<std::ptrdiff_t>(i));
            ++m_bpVersion; RebuildLineIndex(); UpdateHook();
            return true;
        }
    }
    return false;
}

void Debugger::ClearBreakpoints()
{
    m_bps.clear();
    ++m_bpVersion;
    RebuildLineIndex();
    UpdateHook();
}

void Debugger::ReplaceSettings(std::vector<Breakpoint> bps, std::vector<std::string> watches, bool breakOnError, bool breakOnce)
{
    for (Breakpoint& b : bps) { b.file = NormalizeChunkPath(b.file); b.hits = 0; }
    m_cacheVersion = -1;
    m_bps = std::move(bps);
    m_watches = std::move(watches);
    m_breakOnError = breakOnError;
    m_errorOnce = breakOnce;
    RebuildLineIndex();
    UpdateHook();
}

void Debugger::AddWatch(const std::string& expr)
{
    if (expr.empty()) return;
    if (std::find(m_watches.begin(), m_watches.end(), expr) != m_watches.end()) return;
    m_watches.push_back(expr);
    ++m_bpVersion;
}

void Debugger::RemoveWatch(int index)
{
    if (index < 0 || static_cast<size_t>(index) >= m_watches.size()) return;
    m_watches.erase(m_watches.begin() + index);
    ++m_bpVersion;
}

// ---------------------------------------------------------------------------------------------
// 実行制御
// ---------------------------------------------------------------------------------------------
bool Debugger::Continue() { if (!m_stopped) return false; m_pending = Pending::Continue; return true; }
bool Debugger::StepOver() { if (!m_stopped) return false; m_pending = Pending::Over; return true; }
bool Debugger::StepIn()   { if (!m_stopped) return false; m_pending = Pending::In; return true; }
bool Debugger::StepOut()  { if (!m_stopped) return false; m_pending = Pending::Out; return true; }

void Debugger::Pause()
{
    if (m_stopped) return;
    m_pauseRequested = true;
    UpdateHook();
}

void Debugger::CancelPause()
{
    m_pauseRequested = false;
    UpdateHook();
}

// ---------------------------------------------------------------------------------------------
// フック
// ---------------------------------------------------------------------------------------------
void Debugger::HookFn(lua_State* L, lua_Debug* ar)
{
    if (ar->event == LUA_HOOKLINE) Instance().OnLine(L, ar);
}

void Debugger::OnLine(lua_State* L, lua_Debug* ar)
{
    ++m_hookEvents;
    if (m_evalActive || m_inStop) return;

    StopReason reason = StopReason::Pause;
    bool stop = false;
    int bpIdx = -1;
    std::string msg;

    const int line = ar->currentline;
    if (line > 0 && static_cast<size_t>(line) < m_lineHas.size() && m_lineHas[static_cast<size_t>(line)])
    {
        bpIdx = CheckBreakpoint(L, ar, msg);
        if (bpIdx >= 0) { stop = true; reason = StopReason::Breakpoint; }
    }
    if (!stop && m_pauseRequested) { stop = true; reason = StopReason::Pause; }
    if (!stop && m_step != StepMode::None)
    {
        bool hit = false;
        if (m_step == StepMode::In) hit = true;
        else
        {
            const bool sameCall = scriptbudget::OutermostSerial() == m_stepSerial;
            const bool isCo = m_stepL != m_stepMain;
            if (L == m_stepL && (sameCall || isCo))
            {
                const int depth = Depth(L);
                hit = (m_step == StepMode::Over) ? depth <= m_stepDepth : depth < m_stepDepth;
            }
            else if (sameCall) hit = false;                                           // 同じ呼び出しの中の別スレッド（見送る）
            else if (isCo && lua_status(m_stepL) == LUA_YIELD) hit = false;           // yield 中のコルーチンの続きを待つ
            else hit = true;                                                          // 元の呼び出しは終わった。次に実行される行で止まる
        }
        if (hit) { stop = true; reason = StopReason::Step; }
    }
    if (!stop) return;
    EnterStop(L, reason, msg, bpIdx, 0);
}

int Debugger::CheckBreakpoint(lua_State* L, lua_Debug* ar, std::string& condError)
{
    if (!lua_getinfo(L, "S", ar)) return -1;
    const int line = ar->currentline;
    // ファイル名の照合は重い（正規化・小文字化）ので、直前と同じチャンクなら結果を使い回す（ホットなループでの計測用）
    const char* rawSrc = ar->source ? ar->source : "";
    if (m_cacheVersion != m_bpVersion || m_cacheSrc != rawSrc || m_cacheMatch.size() != m_bps.size())
    {
        m_cacheVersion = m_bpVersion;
        m_cacheSrc = rawSrc;
        const std::string src = SourceName(*ar);
        m_cacheMatch.assign(m_bps.size(), 0);
        for (size_t i = 0; i < m_bps.size(); ++i) m_cacheMatch[i] = FileMatches(m_bps[i].file, src) ? 1 : 0;
    }
    for (size_t i = 0; i < m_bps.size(); ++i)
    {
        Breakpoint& b = m_bps[i];
        if (!b.enabled || b.line != line || !m_cacheMatch[i]) continue;
        if (!b.condition.empty())
        {
            std::string err;
            if (EvalToStack(L, 0, b.condition, false, err))
            {
                const bool truthy = lua_toboolean(L, -1) != 0;
                lua_pop(L, 1);
                if (!truthy) continue;
            }
            else
            {
                condError = "条件式のエラー: " + err;   // エラーのときは止めて知らせる
            }
        }
        ++b.hits;
        if (b.hitCount > 0 && b.hits < b.hitCount) continue;
        return static_cast<int>(i);
    }
    return -1;
}

// ---------------------------------------------------------------------------------------------
// 停止 / 再開
// ---------------------------------------------------------------------------------------------
bool Debugger::EnterStop(lua_State* L, StopReason reason, const std::string& message, int bpIndex, int levelBase)
{
    if (m_inStop || !m_host) return false;
    if (!m_host->CanStop()) return false;

    // 前のステップの錨を外す
    if (m_stepThreadRef >= 0 && m_stepMain) luaL_unref(m_stepMain, LUA_REGISTRYINDEX, m_stepThreadRef);
    m_stepThreadRef = -1;
    m_step = StepMode::None;

    m_inStop = true;
    m_stopped = true;
    m_stopL = L;
    m_levelBase = levelBase;
    m_pending = Pending::None;
    m_pauseRequested = false;

    m_stop = StopInfo{};
    m_stop.reason = reason;
    m_stop.message = message;
    m_stop.breakpoint = bpIndex;
    m_stop.serial = ++m_stopCounter;
    {
        lua_Debug d;
        if (lua_getstack(L, levelBase, &d) && lua_getinfo(L, "Sl", &d))
        {
            m_stop.file = SourceName(d);
            m_stop.line = d.currentline;
        }
    }

    scriptbudget::SuspendClock();
    m_host->OnStopped(m_stop);
    bool aborted = false;
    while (m_pending == Pending::None)
    {
        bool ok = false;
        try { ok = m_host->Pump(); } catch (...) { ok = false; }
        if (!ok) { aborted = true; break; }
    }
    scriptbudget::ResumeClock();

    const Pending pending = m_pending;
    m_stopped = false;
    m_stopL = nullptr;
    m_host->OnResumed(aborted);
    m_inStop = false;

    if (aborted)
    {
        m_step = StepMode::None;
        scriptbudget::RequestAbort("デバッグ中に停止・シーン切替・終了の要求があったため、実行中のスクリプトを中断しました");
    }
    else if (pending == Pending::Over || pending == Pending::In || pending == Pending::Out)
    {
        if (reason == StopReason::Error)
        {
            m_step = StepMode::None;   // エラーは伝播中なので 1 行ずつは進められない。続行として扱う
        }
        else
        {
            m_step = (pending == Pending::Over) ? StepMode::Over : (pending == Pending::In ? StepMode::In : StepMode::Out);
            m_stepL = L;
            m_stepDepth = Depth(L);
            m_stepSerial = scriptbudget::OutermostSerial();
            lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
            m_stepMain = lua_tothread(L, -1);
            lua_pop(L, 1);
            if (L != m_stepMain)
            {
                lua_pushthread(L);
                m_stepThreadRef = luaL_ref(L, LUA_REGISTRYINDEX);   // コルーチンを GC させない
            }
        }
    }
    UpdateHook();
    return true;
}

// ---------------------------------------------------------------------------------------------
// エラーで止まる
// ---------------------------------------------------------------------------------------------
int Debugger::ErrorHandler(lua_State* L)
{
    std::string msg;
    if (const char* m = lua_tostring(L, 1))
    {
        msg = m;
    }
    else if (luaL_callmeta(L, 1, "__tostring") && lua_type(L, -1) == LUA_TSTRING)
    {
        msg = lua_tostring(L, -1);
        lua_pop(L, 1);
    }
    else
    {
        msg = std::string("(error object is a ") + luaL_typename(L, 1) + " value)";
    }

    Debugger& d = Instance();
    static const char* kBudgetPrefix = "スクリプトが長時間戻らない";
    if (d.m_breakOnError && d.m_host && !d.m_inStop && !d.m_evalActive && !scriptbudget::Aborting()
        && msg.compare(0, std::strlen(kBudgetPrefix), kBudgetPrefix) != 0)
    {
        lua_checkstack(L, 40);
        // 最初の Lua のフレーム（error() などの C 関数は飛ばす）を「止まった位置」にする
        int base = 1;
        lua_Debug fr;
        std::string key = msg.substr(0, msg.find('\n'));
        while (lua_getstack(L, base, &fr))
        {
            lua_getinfo(L, "Sl", &fr);
            if (fr.what && fr.what[0] != 'C') { key = SourceName(fr) + ":" + std::to_string(fr.currentline) + ":" + key; break; }
            ++base;
        }
        const bool seen = d.m_errorOnce && std::find(d.m_seenErrors.begin(), d.m_seenErrors.end(), key) != d.m_seenErrors.end();
        if (!seen)
        {
            if (d.m_seenErrors.size() > 256) d.m_seenErrors.clear();
            d.m_seenErrors.push_back(key);
            d.EnterStop(L, StopReason::Error, msg, -1, base);
        }
    }

    luaL_traceback(L, L, msg.c_str(), 1);
    return 1;
}

// ---------------------------------------------------------------------------------------------
// 問い合わせ
// ---------------------------------------------------------------------------------------------
std::vector<FrameInfo> Debugger::Stack(int maxFrames)
{
    std::vector<FrameInfo> out;
    if (!m_stopped || !m_stopL) return out;
    lua_State* L = m_stopL;
    lua_Debug d;
    for (int i = 0; i < maxFrames && lua_getstack(L, m_levelBase + i, &d); ++i)
    {
        lua_getinfo(L, "nSl", &d);
        FrameInfo f;
        f.index = i;
        f.what  = d.what ? d.what : "";
        f.isLua = f.what != "C";
        f.name  = d.name ? d.name : (f.what == "main" ? "main chunk" : (f.isLua ? "?" : "[C]"));
        if (f.isLua) { f.file = SourceName(d); f.line = d.currentline; }
        // C（sol2）から呼ばれた関数（OnUpdate など）は名前が取れない。Lua の traceback と同じく定義行で示す
        if (!d.name && f.isLua && f.what != "main") f.name = "function <" + f.file + ":" + std::to_string(d.linedefined) + ">";
        out.push_back(std::move(f));
    }
    return out;
}

std::vector<Variable> Debugger::Locals(int frame)
{
    std::vector<Variable> out;
    if (!m_stopped || !m_stopL) return out;
    lua_State* L = m_stopL;
    lua_Debug d;
    if (!lua_getstack(L, FrameLevel(frame), &d)) return out;
    lua_checkstack(L, 20);
    for (int n = 1;; ++n)
    {
        const char* name = lua_getlocal(L, &d, n);
        if (!name) break;
        if (name[0] != '(') out.push_back(MakeVariable(L, -1, name, n));
        lua_pop(L, 1);
    }
    return out;
}

std::vector<Variable> Debugger::Upvalues(int frame)
{
    std::vector<Variable> out;
    if (!m_stopped || !m_stopL) return out;
    lua_State* L = m_stopL;
    lua_Debug d;
    if (!lua_getstack(L, FrameLevel(frame), &d)) return out;
    lua_checkstack(L, 20);
    if (!lua_getinfo(L, "f", &d)) return out;
    const int f = lua_gettop(L);
    for (int n = 1;; ++n)
    {
        const char* name = lua_getupvalue(L, f, n);
        if (!name) break;
        if (name[0] != '\0' && std::strcmp(name, "_ENV") != 0) out.push_back(MakeVariable(L, -1, name, n));
        lua_pop(L, 1);
    }
    lua_settop(L, f - 1);
    return out;
}

bool Debugger::PushValue(lua_State* L, const VarRef& ref)
{
    lua_checkstack(L, 24);
    const int top0 = lua_gettop(L);
    lua_Debug d;
    switch (ref.root)
    {
    case VarRef::Root::Local:
        if (!lua_getstack(L, FrameLevel(ref.frame), &d)) return false;
        if (!lua_getlocal(L, &d, ref.index)) return false;
        break;
    case VarRef::Root::Upvalue:
        if (!lua_getstack(L, FrameLevel(ref.frame), &d)) return false;
        if (!lua_getinfo(L, "f", &d)) return false;
        if (!lua_getupvalue(L, -1, ref.index)) { lua_settop(L, top0); return false; }
        lua_remove(L, -2);
        break;
    case VarRef::Root::Expr:
    {
        std::string err;
        if (!EvalToStack(L, FrameLevel(ref.frame), ref.expr, false, err)) return false;
        break;
    }
    }
    for (int ord : ref.path)
    {
        if (ord == -1)
        {
            if (!lua_getmetatable(L, -1)) { lua_settop(L, top0); return false; }
            lua_remove(L, -2);
            continue;
        }
        if (!lua_istable(L, -1)) { lua_settop(L, top0); return false; }
        const int tbl = lua_gettop(L);
        int n = 0;
        bool found = false;
        lua_pushnil(L);
        while (lua_next(L, tbl) != 0)
        {
            if (n++ == ord)
            {
                lua_remove(L, -2);   // キーを外して値だけ残す
                lua_remove(L, tbl);  // 親のテーブルを外す
                found = true;
                break;
            }
            lua_pop(L, 1);
        }
        if (!found) { lua_settop(L, top0); return false; }
    }
    return true;
}

std::vector<Variable> Debugger::Children(const VarRef& ref)
{
    std::vector<Variable> out;
    if (!m_stopped || !m_stopL) return out;
    lua_State* L = m_stopL;
    const int top0 = lua_gettop(L);
    if (!PushValue(L, ref)) { lua_settop(L, top0); return out; }
    if (lua_istable(L, -1))
    {
        const int tbl = lua_gettop(L);
        struct Item { Variable v; ChildSort s; };
        std::vector<Item> items;
        int n = 0;
        lua_pushnil(L);
        while (lua_next(L, tbl) != 0)
        {
            if (n < kMaxChildren)
            {
                Item it;
                it.v = MakeVariable(L, -1, KeyName(L, -2, it.s), n);
                items.push_back(std::move(it));
            }
            ++n;
            lua_pop(L, 1);
            if (n >= kMaxCount) { lua_pop(L, 1); break; }
        }
        std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
            if (a.s.group != b.s.group) return a.s.group < b.s.group;
            if (a.s.group == 0) return a.s.num < b.s.num;
            return a.s.str < b.s.str;
        });
        for (Item& it : items) out.push_back(std::move(it.v));
        if (lua_getmetatable(L, tbl))
        {
            Variable mt = MakeVariable(L, -1, "(metatable)", -1);
            lua_pop(L, 1);
            out.push_back(std::move(mt));
        }
    }
    lua_settop(L, top0);
    return out;
}

EvalResult Debugger::ValueOf(const VarRef& ref)
{
    EvalResult r;
    if (!m_stopped || !m_stopL) { r.error = "停止中ではありません"; return r; }
    lua_State* L = m_stopL;
    const int top0 = lua_gettop(L);
    if (!PushValue(L, ref)) { lua_settop(L, top0); r.error = "値を取得できません"; return r; }
    r.ok = true;
    Describe(L, -1, r.type, r.value, r.expandable, r.childCount);
    lua_settop(L, top0);
    return r;
}

EvalResult Debugger::Evaluate(const std::string& expr, int frame)
{
    EvalResult r;
    if (!m_stopped || !m_stopL) { r.error = "停止中ではありません"; return r; }
    lua_State* L = m_stopL;
    const int top0 = lua_gettop(L);
    std::string err;
    if (!EvalToStack(L, FrameLevel(frame), expr, true, err)) { lua_settop(L, top0); r.error = err; return r; }
    r.ok = true;
    Describe(L, -1, r.type, r.value, r.expandable, r.childCount);
    lua_settop(L, top0);
    return r;
}

// 式の評価。成功したら結果 1 つを L の天辺に積む（失敗は何も残さない）。
// 評価は新しいスレッド（lua_newthread）の上で行う: フックの中では Lua の呼び出しにフックが掛からない（allowhook=0）ので、
// 無限ループを止める数え上げフックが効くよう、フックが有効な別スレッドを使う。
bool Debugger::EvalToStack(lua_State* L, int level, const std::string& expr, bool allowStatement, std::string& err)
{
    EvalGuard guard(m_evalActive);
    lua_checkstack(L, 32);
    lua_Debug d;
    if (!lua_getstack(L, level, &d)) { err = "フレームがありません"; return false; }

    const int top0 = lua_gettop(L);
    lua_State* T = lua_newthread(L);   // top0 + 1
    lua_newtable(L);                    // top0 + 2 = E
    const int E = top0 + 2;

    struct Cap { std::string name; int idx; };
    std::vector<Cap> locals, ups;

    // アップバリュー（ローカルより先に入れる＝ローカルが上書きする）
    int fIdx = 0;
    if (lua_getinfo(L, "f", &d))   // 関数が積まれる（top0 + 3）
    {
        fIdx = lua_gettop(L);
        for (int i = 1;; ++i)
        {
            const char* n = lua_getupvalue(L, fIdx, i);
            if (!n) break;
            if (n[0] == '\0') { lua_pop(L, 1); continue; }
            lua_setfield(L, E, n);
            ups.push_back({ n, i });
        }
    }
    for (int n = 1;; ++n)
    {
        const char* name = lua_getlocal(L, &d, n);
        if (!name) break;
        if (name[0] == '(') { lua_pop(L, 1); continue; }
        lua_setfield(L, E, name);
        locals.push_back({ name, n });
    }

    // 解決できなかった名前は、関数の _ENV（スクリプトごとの環境）→ 無ければグローバルへ
    lua_getfield(L, E, "_ENV");
    if (!lua_istable(L, -1)) { lua_pop(L, 1); lua_pushglobaltable(L); }
    lua_createtable(L, 0, 2);
    lua_pushvalue(L, -2); lua_setfield(L, -2, "__index");
    lua_pushvalue(L, -2); lua_setfield(L, -2, "__newindex");
    lua_setmetatable(L, E);
    lua_pop(L, 1);   // base

    auto fail = [&](const std::string& m) { err = m; lua_settop(L, top0); return false; };

    std::string code = "return " + expr;
    int st = luaL_loadbufferx(T, code.data(), code.size(), "=(debug)", "t");
    if (st != LUA_OK && allowStatement)
    {
        lua_pop(T, 1);
        st = luaL_loadbufferx(T, expr.data(), expr.size(), "=(debug)", "t");
    }
    if (st != LUA_OK)
    {
        const char* m = lua_tostring(T, -1);
        return fail(m ? m : "構文エラー");
    }
    lua_pushvalue(L, E);
    lua_xmove(L, T, 1);
    lua_setupvalue(T, -2, 1);

    g_evalTicks = 0;
    lua_sethook(T, EvalLimitHook, LUA_MASKCOUNT, kEvalTickCount);
    if (lua_pcall(T, 0, 1, 0) != LUA_OK)
    {
        const char* m = lua_tostring(T, -1);
        return fail(m ? m : "(エラー値)");
    }
    lua_xmove(T, L, 1);
    const int R = lua_gettop(L);

    // 代入の書き戻し: E の値が元と変わっていたら、ローカル / アップバリューへ戻す
    for (const Cap& c : locals)
    {
        lua_getfield(L, E, c.name.c_str());
        lua_getlocal(L, &d, c.idx);
        const bool same = lua_rawequal(L, -1, -2) != 0;
        lua_pop(L, 1);
        if (same) lua_pop(L, 1); else lua_setlocal(L, &d, c.idx);
    }
    if (fIdx != 0)
    {
        for (const Cap& c : ups)
        {
            bool shadowed = false;
            for (const Cap& l : locals) if (l.name == c.name) { shadowed = true; break; }
            if (shadowed) continue;
            lua_getfield(L, E, c.name.c_str());
            lua_getupvalue(L, fIdx, c.idx);
            const bool same = lua_rawequal(L, -1, -2) != 0;
            lua_pop(L, 1);
            if (same) lua_pop(L, 1); else lua_setupvalue(L, fIdx, c.idx);
        }
    }

    lua_copy(L, R, top0 + 1);
    lua_settop(L, top0 + 1);
    return true;
}

} // namespace dx12e::luadbg
