#pragma once
// ===========================================================================
// プレイ記録の純ロジック（docs/DEBUG_TOOLS_DESIGN.md §2）。標準ライブラリ + nlohmann だけ。
// tests/playlog_test.cpp が直接叩く。
//   - セッション ID / 安全な名前
//   - 間引き（同じ署名は 1 秒に 1 回、events バスは 1 秒 20 件、スクショは 1 分 12 枚）
//   - events.ndjson の 1 行の書式
//   - 保持と破棄の選び方
//   - 台帳（ledger.json）への合流（resolved の署名がまた出たら regressed）
// ===========================================================================
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

namespace dx12e::playlog
{

// ---- Lua エラーのログ行の解析 ----
// ScriptEngine は全部のエラーを次の形でログへ出す（Logger::Error）。ここから script / line / entity / func を取る。
//   Luaエラー（OnUpdate, entity=12）: components/Door.lua:12: attempt to ...
//   Luaエラー（スクリプト読み込み, entity=12 path=components/Door.lua）: ...
//   Luaエラー（timer, scripts/x.lua）: ...        （非同期。kind, script）
//   Luaエラー（OnUpdate）: ...                    （game.lua。entity なし）
struct LuaErrorLog
{
    std::string func;        // OnUpdate / OnStart / スクリプト読み込み / timer ...
    std::string script;      // 相対パス（ヘッダか、エラー文の位置から。無ければ空）
    std::string message;     // 1 行目（先頭の "path:line: " は除く）
    std::string traceback;   // "stack traceback:" 以降（無ければ空）
    uint32_t    entity = 0;
    bool        hasEntity = false;
    int         line = 0;
};

// "xxx.lua:12" の最初の出現を探す。見つかれば file / line / 位置の終わり（": " の次）を返す。
inline bool FindLuaLocation(const std::string& s, std::string& file, int& line, size_t& endPos)
{
    size_t from = 0;
    while (true)
    {
        const size_t p = s.find(".lua:", from);
        if (p == std::string::npos) return false;
        size_t q = p + 5, d = q;
        while (d < s.size() && s[d] >= '0' && s[d] <= '9') ++d;
        if (d > q)
        {
            size_t b = p;
            while (b > 0 && s[b - 1] != ' ' && s[b - 1] != '\t' && s[b - 1] != '\n' && s[b - 1] != '(' && s[b - 1] != '<' && s[b - 1] != '"' && s[b - 1] != '\'') --b;
            file = s.substr(b, p + 4 - b);
            line = std::atoi(s.substr(q, d - q).c_str());
            endPos = d;
            if (endPos < s.size() && s[endPos] == ':') ++endPos;
            while (endPos < s.size() && s[endPos] == ' ') ++endPos;
            return true;
        }
        from = p + 5;
    }
}

inline bool ParseLuaErrorLog(const std::string& text, LuaErrorLog& out)
{
    static const std::string kHead = "Luaエラー（";
    static const std::string kClose = "）: ";
    if (text.compare(0, kHead.size(), kHead) != 0) return false;
    const size_t hb = kHead.size();
    const size_t he = text.find(kClose, hb);
    if (he == std::string::npos) return false;
    out = LuaErrorLog{};
    const std::string header = text.substr(hb, he - hb);
    std::string body = text.substr(he + kClose.size());

    // header: "<func>[, <rest>]"
    const size_t comma = header.find(',');
    out.func = header.substr(0, comma);
    std::string rest = comma == std::string::npos ? std::string() : header.substr(comma + 1);
    while (!rest.empty() && rest.front() == ' ') rest.erase(rest.begin());
    const size_t ep = rest.find("entity=");
    if (ep != std::string::npos)
    {
        size_t d = ep + 7, b = d;
        while (d < rest.size() && rest[d] >= '0' && rest[d] <= '9') ++d;
        if (d > b) { out.entity = static_cast<uint32_t>(std::strtoul(rest.substr(b, d - b).c_str(), nullptr, 10)); out.hasEntity = true; }
    }
    const size_t pp = rest.find("path=");
    if (pp != std::string::npos)
    {
        size_t e = rest.find(' ', pp);
        out.script = rest.substr(pp + 5, e == std::string::npos ? std::string::npos : e - pp - 5);
    }
    else if (ep == std::string::npos && rest.find('=') == std::string::npos)
        out.script = rest;   // 非同期: "kind, script"

    // body: 1 行目 + traceback
    const size_t tb = body.find("stack traceback:");
    if (tb != std::string::npos) { out.traceback = body.substr(tb); body.erase(tb); }
    const size_t nl = body.find('\n');
    std::string first = body.substr(0, nl);
    while (!first.empty() && (first.back() == ' ' || first.back() == '\r')) first.pop_back();
    std::string file; int line = 0; size_t endPos = 0;
    if (FindLuaLocation(first, file, line, endPos))
    {
        out.line = line;
        if (out.script.empty()) out.script = file;
        if (first.rfind(file + ":", 0) == 0) first = first.substr(endPos);
    }
    else if (out.traceback.size())
    {
        // メッセージに位置が無ければ traceback の最初の Lua 行から
        if (FindLuaLocation(out.traceback, file, line, endPos)) { out.line = line; if (out.script.empty()) out.script = file; }
    }
    out.message = first;
    return true;
}

// ---- 名前 ----
// シーン名（パスでも可）から、フォルダ名に使える短い安全な名前を作る。拡張子とディレクトリは落とす。
inline std::string SafeSceneName(const std::string& scene)
{
    std::string base = scene;
    const size_t sl = base.find_last_of("/\\");
    if (sl != std::string::npos) base.erase(0, sl + 1);
    const size_t dot = base.find_last_of('.');
    if (dot != std::string::npos && dot > 0) base.erase(dot);
    std::string out;
    bool lastReplaced = false;
    for (unsigned char c : base)
    {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (ok) { out += static_cast<char>(c); lastReplaced = false; }
        else if (!lastReplaced) { out += '_'; lastReplaced = true; }   // 使えない文字の連なりは _ 1 つ
        if (out.size() >= 32) break;
    }
    if (out.empty()) out = "scene";
    return out;
}

// 20261215-143012-main
inline std::string MakeSessionId(const std::tm& local, const std::string& scene)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d%02d%02d", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
                  local.tm_hour, local.tm_min, local.tm_sec);
    return std::string(buf) + "-" + SafeSceneName(scene);
}

// セッション ID として安全か（MCP から渡された値の検査。パス区切りや ".." を通さない）。
inline bool IsSafeSessionId(const std::string& id)
{
    if (id.empty() || id.size() > 96) return false;
    for (unsigned char c : id)
    {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

// ---- 間引き ----
// 同じ署名は interval 秒に 1 回だけ通し、通さなかった件数を数える。
class SigThrottle
{
public:
    explicit SigThrottle(double intervalSec = 1.0) : m_interval(intervalSec) {}
    // 通すなら true。通したとき、それまでに止めた件数を suppressed へ返す（無ければ 0）。
    bool Allow(const std::string& sig, double tSec, uint32_t* suppressed = nullptr)
    {
        auto& e = m_map[sig];
        if (!e.seen || tSec - e.last >= m_interval)
        {
            if (suppressed) *suppressed = e.suppressed;
            e.suppressed = 0;
            e.last = tSec;
            e.seen = true;
            return true;
        }
        ++e.suppressed;
        if (suppressed) *suppressed = 0;
        return false;
    }
    uint32_t Suppressed(const std::string& sig) const
    {
        auto it = m_map.find(sig);
        return it == m_map.end() ? 0 : it->second.suppressed;
    }
    void Clear() { m_map.clear(); }
private:
    struct E { double last = 0; uint32_t suppressed = 0; bool seen = false; };
    double m_interval;
    std::unordered_map<std::string, E> m_map;
};

// 窓 windowSec のあいだに max 件まで。
class RateWindow
{
public:
    RateWindow(int maxCount, double windowSec) : m_max(maxCount), m_window(windowSec) {}
    bool Allow(double tSec)
    {
        while (!m_times.empty() && tSec - m_times.front() >= m_window) m_times.pop_front();
        if (static_cast<int>(m_times.size()) >= m_max) { ++m_dropped; return false; }
        m_times.push_back(tSec);
        return true;
    }
    uint64_t Dropped() const { return m_dropped; }
    void Clear() { m_times.clear(); m_dropped = 0; }
private:
    int m_max;
    double m_window;
    std::deque<double> m_times;
    uint64_t m_dropped = 0;
};

// ---- ヒッチ判定 ----
// 直近 N フレームの中央値。
class FrameMedian
{
public:
    explicit FrameMedian(size_t n = 120) : m_n(n) {}
    void Push(double ms)
    {
        m_buf.push_back(ms);
        if (m_buf.size() > m_n) m_buf.pop_front();
    }
    size_t Size() const { return m_buf.size(); }
    double Median() const
    {
        if (m_buf.empty()) return 0.0;
        std::vector<double> v(m_buf.begin(), m_buf.end());
        std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
        return v[v.size() / 2];
    }
private:
    size_t m_n;
    std::deque<double> m_buf;
};

// フレーム時間 > max(2 x 中央値, 33ms)
inline bool IsHitch(double frameMs, double medianMs)
{
    return frameMs > (std::max)(2.0 * medianMs, 33.0);
}

// ---- 停止の勘定（Lua デバッガの停止 / F1 一時停止）----
// 止まっていた時間は「プレイ時間」から引く（t は止まっている間進まない）。止まっている間と、再開後の最初の 1 フレームは
// ヒッチ判定から外す（再開直後のフレームは停止ぶん長く見えるため）。入れ子（F1 中にデバッガで止まる等）は深さで数える。
class PauseTracker
{
public:
    // 戻り値 = 最初の停止（深さ 0→1）なら true
    bool Begin(double wallNow)
    {
        if (m_depth++ > 0) return false;
        m_since = wallNow;
        return true;
    }
    // 戻り値 = 停止していた秒（最後の再開でだけ非 0。入れ子の途中や未停止は 0）
    double End(double wallNow)
    {
        if (m_depth <= 0) return 0.0;
        if (--m_depth > 0) return 0.0;
        const double dur = (std::max)(0.0, wallNow - m_since);
        m_total += dur;
        m_skipFrames = 1;
        return dur;
    }
    bool Paused() const { return m_depth > 0; }
    // 壁時計 → プレイ時間（止まっている間は止まった時点で固定）
    double PlayTime(double wallNow) const
    {
        const double stopped = m_total + (m_depth > 0 ? (std::max)(0.0, wallNow - m_since) : 0.0);
        return wallNow - stopped;
    }
    double TotalStopped() const { return m_total; }
    // フレームの終わりごとに 1 回。true ならそのフレームはヒッチ判定・中央値・平均から外す
    bool ConsumeFrameSkip()
    {
        if (m_depth > 0) return true;
        if (m_skipFrames > 0) { --m_skipFrames; return true; }
        return false;
    }
    void Reset() { *this = PauseTracker(); }
private:
    int    m_depth = 0;
    double m_since = 0, m_total = 0;
    int    m_skipFrames = 0;
};

// ---- ndjson 1 行 ----
inline double Round2(double v) { return std::round(v * 100.0) / 100.0; }

// {"t":12.34,"f":740,"k":"..","sev":"info","sig":"..","msg":"..","d":{..}}（キー順は設計書どおり。sig / msg / d は空なら省く）
inline std::string FormatEventLine(double t, uint64_t frame, const std::string& k, const std::string& sev,
                                   const std::string& sig, const std::string& msg, const nlohmann::json& d)
{
    nlohmann::ordered_json j;
    j["t"] = Round2(t);
    j["f"] = frame;
    j["k"] = k;
    j["sev"] = sev;
    if (!sig.empty()) j["sig"] = sig;
    if (!msg.empty()) j["msg"] = msg;
    if (!d.is_null() && !(d.is_object() && d.empty())) j["d"] = d;
    return j.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
}

// 10Hz のサンプル 1 行 / 1Hz の統計 1 行は、呼び出し側が json を組んで次で文字列化する。
inline std::string FormatJsonLine(const nlohmann::json& j)
{
    return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

// ---- 保持と破棄 ----
struct SessionInfo
{
    std::string id;
    std::string startedAt;     // 並べ替え用（ISO8601 か ID の先頭）。小さいほど古い
    std::string status = "new";
    bool        pinned = false;
    int         bookmarks = 0;
    uint64_t    bytes = 0;
};

// 上限（件数・バイト数）を超えている分を、古い順に選ぶ。
//   消さない: pinned / 記録中のセッション(activeId)
//   最後に回す: status=="new" でしおりがあるもの
// 戻り値は消す id（消す順）。
inline std::vector<std::string> SelectRetentionVictims(std::vector<SessionInfo> all, int maxSessions, uint64_t maxBytes,
                                                       const std::string& activeId = {})
{
    uint64_t total = 0;
    size_t count = 0;
    for (const auto& s : all) { total += s.bytes; ++count; }
    std::vector<const SessionInfo*> cand;
    for (const auto& s : all)
        if (!s.pinned && s.id != activeId) cand.push_back(&s);
    std::stable_sort(cand.begin(), cand.end(), [](const SessionInfo* a, const SessionInfo* b) {
        const int ta = (a->status == "new" && a->bookmarks > 0) ? 1 : 0;
        const int tb = (b->status == "new" && b->bookmarks > 0) ? 1 : 0;
        if (ta != tb) return ta < tb;
        return a->startedAt < b->startedAt;
    });
    std::vector<std::string> out;
    for (const SessionInfo* s : cand)
    {
        const bool overCount = maxSessions > 0 && count > static_cast<size_t>(maxSessions);
        const bool overBytes = maxBytes > 0 && total > maxBytes;
        if (!overCount && !overBytes) break;
        out.push_back(s->id);
        --count;
        total -= (std::min)(total, s->bytes);
    }
    return out;
}

// ---- 台帳 ----
struct LedgerHit
{
    std::string sig, k, msg, script;
    int         line = 0;
    uint32_t    count = 1;
};

inline nlohmann::json NewLedger() { return {{"version", 1}, {"entries", nlohmann::json::array()}}; }

// セッションを resolved にするとき、そのセッションが含む署名を台帳で resolved にする（resolvedAt を記録）。
//   ignored はそのまま。台帳に無い署名は作らない。戻り値 = 更新した件数。
inline int MarkLedgerResolved(nlohmann::json& ledger, const std::vector<std::string>& sigs, const std::string& nowIso)
{
    if (!ledger.is_object() || !ledger.contains("entries") || !ledger["entries"].is_array()) return 0;
    int n = 0;
    for (auto& e : ledger["entries"])
    {
        if (!e.is_object()) continue;
        const std::string s = e.value("sig", std::string());
        bool hit = false;
        for (const auto& x : sigs) if (x == s) { hit = true; break; }
        if (!hit) continue;
        const std::string st = e.value("status", std::string("open"));
        if (st == "ignored") continue;
        e["status"] = "resolved";
        e["resolvedAt"] = nowIso;
        ++n;
    }
    return n;
}

// 1 セッション分の署名を台帳へ合流させる。戻り値 = regressed になった署名。
//   同じセッションを二度合流させても数えない（entry.sessions に居れば無視）。
//   resolved の署名が出たら regressed（ignored / open / regressed はそのまま）。
inline std::vector<std::string> MergeLedger(nlohmann::json& ledger, const std::vector<LedgerHit>& hits,
                                            const std::string& sessionId, const std::string& nowIso)
{
    using nlohmann::json;
    if (!ledger.is_object() || !ledger.contains("entries") || !ledger["entries"].is_array()) ledger = NewLedger();
    if (!ledger.contains("version")) ledger["version"] = 1;
    json& entries = ledger["entries"];
    std::vector<std::string> regressed;
    for (const auto& h : hits)
    {
        json* e = nullptr;
        for (auto& x : entries)
            if (x.is_object() && x.value("sig", "") == h.sig) { e = &x; break; }
        if (!e)
        {
            entries.push_back({{"sig", h.sig}, {"k", h.k}, {"msg", h.msg}, {"script", h.script}, {"line", h.line},
                               {"count", h.count}, {"sessions", json::array({sessionId})},
                               {"firstSeen", nowIso}, {"lastSeen", nowIso}, {"status", "open"},
                               {"resolvedAt", nullptr}, {"resolvedNote", ""}, {"commit", ""}});
            continue;
        }
        json& ss = (*e)["sessions"];
        if (!ss.is_array()) ss = json::array();
        bool already = false;
        for (const auto& s : ss) if (s.is_string() && s.get<std::string>() == sessionId) { already = true; break; }
        if (already) continue;
        ss.push_back(sessionId);
        while (ss.size() > 50) ss.erase(ss.begin());
        (*e)["count"] = e->value("count", 0u) + h.count;
        (*e)["lastSeen"] = nowIso;
        if (e->value("status", "open") == "resolved")
        {
            (*e)["status"] = "regressed";
            regressed.push_back(h.sig);
        }
    }
    return regressed;
}

} // namespace dx12e::playlog
