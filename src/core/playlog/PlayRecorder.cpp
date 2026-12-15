#include "core/playlog/PlayRecorder.h"

#include "core/AtomicFile.h"
#include "core/AtomicFileJson.h"
#include "core/Logger.h"
#include "core/SafeRemove.h"
#include "core/loading/SceneLoadPipeline.h"
#include "core/mcp/McpImageEncode.h"
#include "core/playlog/PlaylogKeyNames.h"
#include "core/playlog/PlaylogLogic.h"
#include "core/playlog/PlaylogSig.h"
#include "engine/core/EventBus.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <algorithm>
#include <set>
#include <sstream>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>

namespace dx12e::playlog
{
namespace fs = std::filesystem;
using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

namespace {

constexpr size_t   kMaxQueue         = 4096;                 // キューに積める行の上限（超えたら優先でない行は捨てる）
constexpr uint64_t kMaxShotQueueBytes = 48ull * 1024 * 1024;  // 書き出し待ちの生ピクセルの上限
constexpr uint64_t kFileCap[3]       = { 16ull << 20, 8ull << 20, 2ull << 20 };   // events / samples / stats の上限
constexpr uint64_t kPriorityExtra    = 1ull << 20;           // 上限後も、しおり・クラッシュだけは書ける余裕
constexpr int      kLineEvents = 0, kLineSamples = 1, kLineStats = 2;
constexpr const char* kFileNames[3]  = { "events.ndjson", "samples.ndjson", "stats.ndjson" };

std::atomic<bool> g_gameDevRequested{false};

std::string IsoUtcNow()
{
    const std::time_t tt = std::time(nullptr);
    std::tm g{};
    gmtime_s(&g, &tt);
    char buf[40];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &g);
    return buf;
}

std::string ReadWhole(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::string Trim(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    return s;
}

// <root>/.git から HEAD のコミット（40 桁）を読む。取れなければ空。
std::string ReadGitHead(const std::string& root)
{
    if (root.empty()) return {};
    std::error_code ec;
    fs::path g = mcpimg::PathFromUtf8(root) / ".git";
    fs::path common = g;
    if (fs::is_regular_file(g, ec))
    {
        std::string t = Trim(ReadWhole(g));
        if (t.rfind("gitdir:", 0) != 0) return {};
        fs::path d = mcpimg::PathFromUtf8(Trim(t.substr(7)));
        if (d.is_relative()) d = mcpimg::PathFromUtf8(root) / d;
        g = d;
        const std::string cd = Trim(ReadWhole(g / "commondir"));
        common = cd.empty() ? g : (g / mcpimg::PathFromUtf8(cd)).lexically_normal();
    }
    const std::string head = Trim(ReadWhole(g / "HEAD"));
    if (head.rfind("ref: ", 0) != 0) return head.size() == 40 ? head : std::string();
    const std::string ref = head.substr(5);
    for (const fs::path& base : { g, common })
    {
        const std::string h = Trim(ReadWhole(base / mcpimg::PathFromUtf8(ref)));
        if (h.size() == 40) return h;
    }
    const std::string packed = ReadWhole(common / "packed-refs");
    std::istringstream is(packed);
    for (std::string line; std::getline(is, line);)
    {
        if (line.size() >= 42 && Trim(line.substr(41)) == ref)
            return line.substr(0, 40);
    }
    return {};
}

uint64_t DirBytes(const fs::path& d)
{
    uint64_t n = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(d, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
    {
        std::error_code e2;
        if (it->is_regular_file(e2)) n += static_cast<uint64_t>(it->file_size(e2));
    }
    return n;
}

json ReadJsonFile(const fs::path& p)
{
    const std::string t = ReadWhole(p);
    if (t.empty()) return json();
    return json::parse(t, nullptr, false);
}

bool WriteJsonAtomic(const fs::path& p, const json& j)
{
    const std::string text = j.dump(2, ' ', false, json::error_handler_t::replace);
    return static_cast<bool>(atomicfile::WriteFile(p, text, atomicfile::JsonVerifier()));
}

// ledger.json の排他（D2 の TS 側と同じ手順）:
//   <baseDir>/ledger.lock を排他作成（CREATE_NEW）→ 取れなければ 25ms 間隔で最大 2 秒再試行 →
//   更新時刻が 10 秒より古いロックは放棄されたものとして消して再試行 → 読み直し・合流 → tmp→rename → ロック削除。
//   2 秒待っても取れなければ false（呼び出し側は台帳の更新を諦める。記録そのものは失わない）。
class LedgerLock
{
public:
    explicit LedgerLock(const fs::path& baseDir) : m_path(baseDir / "ledger.lock")
    {
        const auto t0 = std::chrono::steady_clock::now();
        for (;;)
        {
            HANDLE h = CreateFileW(m_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE)
            {
                const DWORD pid = GetCurrentProcessId();
                DWORD w = 0;
                WriteFile(h, &pid, sizeof(pid), &w, nullptr);
                CloseHandle(h);
                m_held = true;
                return;
            }
            std::error_code ec;
            const auto mt = fs::last_write_time(m_path, ec);
            if (!ec && fs::file_time_type::clock::now() - mt > std::chrono::seconds(10))
            {
                fs::remove(m_path, ec);   // 放棄されたロック
                continue;
            }
            if (std::chrono::steady_clock::now() - t0 > std::chrono::seconds(2)) return;
            Sleep(25);
        }
    }
    ~LedgerLock() { if (m_held) { std::error_code ec; fs::remove(m_path, ec); } }
    LedgerLock(const LedgerLock&) = delete;
    LedgerLock& operator=(const LedgerLock&) = delete;
    bool Held() const { return m_held; }
private:
    fs::path m_path;
    bool m_held = false;
};

SessionSummary SummaryFromMeta(const json& m, const std::string& id)
{
    SessionSummary s;
    s.id = id;
    if (!m.is_object()) { s.status = "new"; return s; }
    s.status    = m.value("status", "new");
    s.startedAt = m.value("startedAt", "");
    s.endedAt   = m.contains("endedAt") && m["endedAt"].is_string() ? m["endedAt"].get<std::string>() : "";
    s.note      = m.value("note", "");
    s.endReason = m.contains("endReason") && m["endReason"].is_string() ? m["endReason"].get<std::string>() : "";
    s.mode      = m.value("mode", "");
    s.project   = m.value("project", "");
    s.durationSec = m.value("durationSec", 0.0);
    s.pinned    = m.value("pinned", false);
    if (m.contains("counts") && m["counts"].is_object())
    {
        const json& c = m["counts"];
        s.errors = c.value("errors", 0); s.warnings = c.value("warnings", 0); s.hitches = c.value("hitches", 0);
        s.bookmarks = c.value("bookmarks", 0); s.anomalies = c.value("anomalies", 0);
    }
    return s;
}

// ---- 書き出しスレッドへの仕事 ----
struct Job
{
    enum Type { Line, Text, Shot, Retention, Crash, Stop } type = Line;
    int         file = 0;
    bool        flush = false;
    bool        priority = false;
    std::string text;            // Line: 1 行（改行なし） / Text: ファイルの中身 / Crash: events に足す 1 行
    fs::path    path;            // Text / Shot: 出力先 / Retention: playlogs / Crash: meta.json
    std::vector<uint8_t> px;     // Shot: BGRA
    uint32_t    w = 0, h = 0;
    std::string activeId;        // Retention
    int         maxSessions = 30;
    uint64_t    maxBytes = 0;
};

} // namespace

// ===========================================================================
struct PlayRecorder::Impl
{
    // ---- 書き出しスレッド側と共有 ----
    std::mutex              qm;
    std::condition_variable qcv;
    std::deque<Job>         q;
    uint64_t                shotBytesQueued = 0;
    bool                    idle = true;
    std::thread             th;
    std::atomic<uint64_t>   linesQueued{0}, linesDropped{0}, bytesWritten{0};
    std::atomic<bool>       crashDone{false};

    // ---- メインスレッド専用 ----
    BeginInfo   info;
    fs::path    dir;                       // セッションのフォルダ
    std::string sessionId;
    Clock::time_point t0;
    uint64_t    frame = 0;
    json        meta;
    int         nErrors = 0, nWarnings = 0, nHitches = 0, nBookmarks = 0, nAnomalies = 0;
    int         bookmarkSeq = 0;
    std::set<std::string> scenes;
    WorldProbe  probe;

    SigThrottle luaThrottle{1.0};
    SigThrottle anomalyThrottle{10.0};
    SigThrottle logThrottle{1.0};
    RateWindow  busRate{20, 1.0};
    RateWindow  hitchRate{10, 10.0};
    RateWindow  shotRate{12, 60.0};
    double      lastAutoShotT = -100.0;
    FrameMedian median{120};

    std::map<std::string, LedgerHit> hits;      // 署名ごとの件数（台帳へ合流する）
    uint64_t    logCursor = 0;
    bool        prevKeys[256] = {};
    uint32_t    prevPad = 0;
    double      mouseAccum = 0;
    double      nextSampleT = 0, nextStatsT = 1.0, nextMetaT = 60.0;
    // 1 秒ぶんのフレーム集計
    double      accFrameMs = 0, maxFrameMs = 0;
    uint32_t    accFrames = 0;
    uint64_t    lastDropped = 0;
    // 動かない検知
    double      stuckSince = -1;
    float       stuckRef[3] = {};
    std::deque<ShotRequest> shotReqs;
    std::atomic<bool>* shotPendingFlag = nullptr;   // PlayRecorder::m_shotPending（メインスレッドが拾う合図）

    // 計測
    double      mainUsTotal = 0;
    uint64_t    updateCalls = 0;

    PauseTracker pause;   // 停止（Lua デバッガ / F1）の勘定。メインスレッド専用
    double Wall() const { return std::chrono::duration<double>(Clock::now() - t0).count(); }
    // プレイ時間（止まっていた時間は含めない）
    double Now() const { return pause.PlayTime(Wall()); }

    // ---- キュー ----
    void Enqueue(Job&& j)
    {
        {
            std::lock_guard<std::mutex> lk(qm);
            if (j.type == Job::Line && !j.priority && q.size() >= kMaxQueue) { linesDropped.fetch_add(1); return; }
            if (j.type == Job::Shot)
            {
                if (shotBytesQueued + j.px.size() > kMaxShotQueueBytes) return;
                shotBytesQueued += j.px.size();
            }
            if (j.type == Job::Line) linesQueued.fetch_add(1);
            idle = false;
            q.push_back(std::move(j));
        }
        qcv.notify_one();
    }

    void Line(int file, std::string text, bool priority, bool flush)
    {
        Job j;
        j.type = Job::Line; j.file = file; j.text = std::move(text); j.priority = priority; j.flush = flush;
        Enqueue(std::move(j));
    }

    void WriteTextFile(const fs::path& p, std::string text)
    {
        Job j;
        j.type = Job::Text; j.path = p; j.text = std::move(text); j.priority = true;
        Enqueue(std::move(j));
    }

    // ---- メタ ----
    void FlushMeta(bool ended, const char* reason)
    {
        meta["durationSec"] = Round2(Now());
        meta["counts"] = {{"errors", nErrors}, {"warnings", nWarnings}, {"hitches", nHitches},
                          {"bookmarks", nBookmarks}, {"anomalies", nAnomalies}};
        meta["scenes"] = json(scenes);
        if (ended) { meta["endedAt"] = IsoUtcNow(); meta["endReason"] = reason; }
        WriteTextFile(dir / "meta.json", meta.dump(2, ' ', false, json::error_handler_t::replace));
    }

    // ---- イベント ----
    void Emit(const std::string& k, const std::string& sev, const std::string& msg, const json& d,
              const std::string& sig, bool flushNow)
    {
        const std::string line = FormatEventLine(Now(), frame, k, sev, sig, msg, d);
        // 優先 = キューが満杯でも・ファイルが上限でも書く（しおり・クラッシュ・開始/終了だけ）。エラーは間引かれる側。
        const bool pri = k == "bookmark" || k == "crash" || k == "play_start" || k == "play_end";
        Line(kLineEvents, line, pri, flushNow || pri || sev == "error");
        if (sev == "error") ++nErrors;
        else if (sev == "warn") ++nWarnings;
        if (k == "hitch") ++nHitches;
        else if (k == "anomaly") ++nAnomalies;
    }

    void CountHit(const std::string& sig, const std::string& k, const std::string& msg, const std::string& script, int line)
    {
        if (sig.empty()) return;
        auto it = hits.find(sig);
        if (it != hits.end()) { ++it->second.count; return; }
        if (hits.size() >= 300) return;
        LedgerHit h;
        h.sig = sig; h.k = k; h.msg = msg.substr(0, 300); h.script = script; h.line = line; h.count = 1;
        hits.emplace(sig, std::move(h));
    }

    // スクショの依頼（間引き付き）。bookmark は必ず通す。
    // 戻り値 = 依頼したスクショのセッション相対パス（依頼しなかったら空）
    std::string RequestShot(const std::string& kind, bool force)
    {
        if (!info.settings.shots) return {};
        const double t = Now();
        if (!force)
        {
            if (t - lastAutoShotT < 5.0) return {};
            if (!shotRate.Allow(t)) return {};
            lastAutoShotT = t;
        }
        if (shotReqs.size() >= 4) return {};
        ShotRequest r;
        r.t = t; r.kind = kind;
        char nm[64];
        std::snprintf(nm, sizeof(nm), "%06.1f_%s.jpg", t, kind.c_str());
        r.relPath = std::string("shots/") + nm;
        r.absPath = dir / "shots" / nm;
        std::string rel = r.relPath;
        shotReqs.push_back(std::move(r));
        if (shotPendingFlag) shotPendingFlag->store(true, std::memory_order_relaxed);
        return rel;
    }

    void HandleLuaError(const LuaErrorLog& le, const std::string& stackFromLog)
    {
        const std::string sig = MakeSig("lua_error", le.script, le.line, le.message);
        std::string entityName;
        if (le.hasEntity && probe.entityName) entityName = probe.entityName(le.entity);
        CountHit(sig, "lua_error", le.message, le.script, le.line);
        uint32_t suppressed = 0;
        if (!luaThrottle.Allow(sig, Now(), &suppressed)) return;
        std::string tb = le.traceback.empty() ? stackFromLog : le.traceback;
        if (tb.size() > 4000) tb.resize(4000);
        json d = {{"script", le.script}, {"line", le.line}, {"entity", entityName}, {"func", le.func}, {"traceback", tb}};
        if (le.hasEntity) d["entityId"] = le.entity;
        if (suppressed) d["repeat"] = suppressed;
        std::string msg = "Lua エラー";
        if (!le.script.empty()) msg += " " + le.script + ":" + std::to_string(le.line);
        msg += " " + le.message;
        Emit("lua_error", "error", msg, d, sig, true);
        RequestShot("error", false);
    }

    void DrainLogs()
    {
        std::vector<LogEntry> fresh;
        logCursor = Logger::ReadBuffered(logCursor, fresh);
        for (const auto& e : fresh)
        {
            if (e.aux) continue;
            if (e.text.rfind("[playlog]", 0) == 0) continue;
            LuaErrorLog le;
            if (ParseLuaErrorLog(e.text, le))
            {
                HandleLuaError(le, e.stack);
                continue;
            }
            if (e.category == "asset" && e.level >= 3)
            {
                std::string path;
                std::istringstream is(e.text);
                for (std::string tok; is >> tok;)
                {
                    while (!tok.empty() && (tok.front() == '"' || tok.front() == '\'' || tok.front() == '(' || tok.front() == '[')) tok.erase(tok.begin());
                    while (!tok.empty() && (tok.back() == '"' || tok.back() == '\'' || tok.back() == ')' || tok.back() == ']' || tok.back() == ':' || tok.back() == ',')) tok.pop_back();
                    if (tok.find('.') != std::string::npos && (tok.find('/') != std::string::npos || tok.find('\\') != std::string::npos)) { path = tok; break; }
                }
                const std::string sig = MakeSig("asset_fail", path, 0, e.text);
                CountHit(sig, "asset_fail", e.text, path, 0);
                if (logThrottle.Allow(sig, Now()))
                    Emit("asset_fail", e.level >= 4 ? "error" : "warn", "アセットの読み込み失敗: " + e.text.substr(0, 200),
                         {{"path", path}, {"reason", e.text.substr(0, 400)}}, sig, e.level >= 4);
                continue;
            }
            if (e.level >= 3)
            {
                const std::string sig = MakeSig("log", "", 0, e.text);
                if (e.level >= 4) CountHit(sig, "log", e.text, "", 0);
                uint32_t sup = 0;
                if (!logThrottle.Allow(sig, Now(), &sup)) continue;
                json d = {{"level", e.level >= 4 ? "error" : "warn"}, {"src", e.category}};
                if (sup) d["repeat"] = sup;
                Emit("log", e.level >= 4 ? "error" : "warn", e.text.substr(0, 600), d, e.level >= 4 ? sig : std::string(), false);
                if (e.level >= 4) RequestShot("error", false);
            }
            else if (e.text.rfind("[Lua]", 0) == 0)
            {
                Emit("log", "info", e.text.substr(0, 600), {{"level", "info"}, {"src", "lua"}}, {}, false);
            }
        }
    }

    void Anomaly(const std::string& what, const std::string& entity)
    {
        const std::string sig = MakeSig("anomaly", "", 0, what + " " + entity);
        CountHit(sig, "anomaly", what + " " + entity, "", 0);
        if (!anomalyThrottle.Allow(sig, Now())) return;
        std::string jp = what == "fell_out_of_world" ? "落下" : what == "nan_transform" ? "座標が NaN" : "入力しているのに動かない";
        Emit("anomaly", "warn", jp + ": " + entity, {{"what", what}, {"entity", entity}}, sig, true);
        RequestShot("anomaly", false);
    }
};

// ===========================================================================
namespace {

// 書き出しスレッド。
void WriterMain(PlayRecorder::Impl* im, fs::path sessionDir)
{
    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    FILE* fp[3] = { nullptr, nullptr, nullptr };
    uint64_t written[3] = { 0, 0, 0 };
    bool capNoted[3] = { false, false, false };
    std::error_code ec;
    fs::create_directories(sessionDir / "shots", ec);
    fs::create_directories(sessionDir / "snapshots", ec);
    for (int i = 0; i < 3; ++i)
        if (_wfopen_s(&fp[i], (sessionDir / kFileNames[i]).c_str(), L"ab") != 0) fp[i] = nullptr;

    auto putLine = [&](int file, const std::string& text, bool priority)
    {
        FILE* f = fp[file];
        if (!f) return;
        const uint64_t need = text.size() + 1;
        const uint64_t cap = kFileCap[file] + (priority ? kPriorityExtra : 0);
        if (written[file] + need > cap)
        {
            if (!capNoted[file] && written[file] + 160 <= kFileCap[file] + kPriorityExtra)
            {
                capNoted[file] = true;
                const std::string note = std::string("{\"k\":\"truncated\",\"sev\":\"warn\",\"msg\":\"ファイルが上限に達したので以降は書きません\",\"d\":{\"file\":\"")
                                         + kFileNames[file] + "\"}}\n";
                std::fwrite(note.data(), 1, note.size(), f);
                written[file] += note.size();
            }
            im->linesDropped.fetch_add(1);
            return;
        }
        std::fwrite(text.data(), 1, text.size(), f);
        std::fputc('\n', f);
        written[file] += need;
        im->bytesWritten.fetch_add(need);
    };

    bool running = true;
    while (running)
    {
        std::deque<Job> batch;
        {
            std::unique_lock<std::mutex> lk(im->qm);
            im->qcv.wait(lk, [&] { return !im->q.empty(); });
            batch.swap(im->q);
        }
        for (Job& j : batch)
        {
            switch (j.type)
            {
            case Job::Line:
                putLine(j.file, j.text, j.priority);
                break;
            case Job::Text:
            {
                std::error_code e2;
                fs::create_directories(j.path.parent_path(), e2);
                atomicfile::WriteFile(j.path, j.text);
                break;
            }
            case Job::Shot:
            {
                mcpimg::EncodeParams p;
                p.quality = 80;
                p.maxEdge = 640;
                mcpimg::OutputSpec os;
                os.path = mcpimg::PathToUtf8(j.path);
                os.jpeg = true;
                mcpimg::OutputInfo oi;
                std::string err;
                std::error_code e2;
                fs::create_directories(j.path.parent_path(), e2);
                mcpimg::EncodeBgra(j.px.data(), j.w, j.h, p, os, oi, err);
                {
                    std::lock_guard<std::mutex> lk(im->qm);
                    im->shotBytesQueued -= (std::min)(im->shotBytesQueued, static_cast<uint64_t>(j.px.size()));
                }
                break;
            }
            case Job::Retention:
            {
                std::error_code e2;
                std::vector<SessionInfo> infos;
                std::map<std::string, SessionSummary> sums;
                for (fs::directory_iterator it(j.path, e2), end; !e2 && it != end; it.increment(e2))
                {
                    if (!it->is_directory(e2)) continue;
                    const std::string id = it->path().filename().string();
                    if (!IsSafeSessionId(id)) continue;
                    json m = ReadJsonFile(it->path() / "meta.json");
                    if (m.is_object() && id != j.activeId && (!m.contains("endedAt") || m["endedAt"].is_null()))
                    {
                        // 落ちた（または強制終了した）セッション。meta が 3 分以上更新されていなければ閉じた扱いにする。
                        const auto mt = fs::last_write_time(it->path() / "meta.json", e2);
                        if (!e2 && fs::file_time_type::clock::now() - mt > std::chrono::minutes(3))
                        {
                            m["endedAt"] = IsoUtcNow();
                            m["endReason"] = "crash";
                            WriteJsonAtomic(it->path() / "meta.json", m);
                        }
                    }
                    SessionSummary s = SummaryFromMeta(m, id);
                    SessionInfo si;
                    si.id = id; si.startedAt = s.startedAt.empty() ? id : s.startedAt; si.status = s.status;
                    si.pinned = s.pinned; si.bookmarks = s.bookmarks; si.bytes = DirBytes(it->path());
                    infos.push_back(std::move(si));
                }
                for (const auto& v : SelectRetentionVictims(infos, j.maxSessions, j.maxBytes, j.activeId))
                    saferm::RemoveAll(j.path / v, j.path);
                break;
            }
            case Job::Crash:
            {
                putLine(kLineEvents, j.text, true);
                json m = ReadJsonFile(j.path);
                if (m.is_object())
                {
                    m["endedAt"] = IsoUtcNow();
                    m["endReason"] = "crash";
                    WriteJsonAtomic(j.path, m);
                }
                im->crashDone.store(true);
                break;
            }
            case Job::Stop:
                running = false;
                break;
            }
        }
        for (int i = 0; i < 3; ++i) if (fp[i]) std::fflush(fp[i]);
        {
            std::lock_guard<std::mutex> lk(im->qm);
            if (im->q.empty()) im->idle = true;
        }
    }
    for (int i = 0; i < 3; ++i) if (fp[i]) std::fclose(fp[i]);
    if (SUCCEEDED(hrCo)) CoUninitialize();
}

} // namespace

// ===========================================================================
PlayRecorder::PlayRecorder() : m_impl(std::make_unique<Impl>()) { m_impl->shotPendingFlag = &m_shotPending; }
PlayRecorder::~PlayRecorder()
{
    if (m_active.load()) End("quit");
}

std::string PlayRecorder::CurrentSessionId() const { return m_active.load() ? m_impl->sessionId : std::string(); }
fs::path PlayRecorder::CurrentSessionDir() const { return m_active.load() ? m_impl->dir : fs::path(); }
void PlayRecorder::SetProbe(WorldProbe probe) { m_impl->probe = std::move(probe); }

bool PlayRecorder::Begin(const BeginInfo& info)
{
    if (m_active.load()) End("stop");
    if (!info.settings.enabled || info.baseDir.empty()) return false;
    Impl& im = *m_impl;
    const std::time_t tt = std::time(nullptr);
    std::tm lt{};
    localtime_s(&lt, &tt);
    std::string id = MakeSessionId(lt, info.scene);
    std::error_code ec;
    fs::create_directories(info.baseDir, ec);
    // 同じ秒に始めた別セッションとぶつからないように
    for (int n = 2; fs::exists(info.baseDir / id, ec) && n < 100; ++n) id = MakeSessionId(lt, info.scene) + "-" + std::to_string(n);
    fs::create_directories(info.baseDir / id, ec);
    if (ec || !fs::is_directory(info.baseDir / id)) return false;

    // 前のセッションの後始末（状態は全部作り直す）
    WorldProbe keepProbe = std::move(im.probe);
    {
        std::lock_guard<std::mutex> lk(im.qm);
        im.q.clear();
        im.shotBytesQueued = 0;
        im.idle = true;
    }
    im.info = info;
    im.dir = info.baseDir / id;
    im.sessionId = id;
    im.probe = std::move(keepProbe);
    im.t0 = Clock::now();
    im.pause.Reset();
    im.frame = 0;
    im.nErrors = im.nWarnings = im.nHitches = im.nBookmarks = im.nAnomalies = 0;
    im.bookmarkSeq = 0;
    im.scenes.clear();
    if (!info.scene.empty()) im.scenes.insert(info.scene);
    im.luaThrottle.Clear(); im.anomalyThrottle.Clear(); im.logThrottle.Clear();
    im.busRate.Clear(); im.hitchRate.Clear(); im.shotRate.Clear();
    im.lastAutoShotT = -100.0;
    im.median = FrameMedian(120);
    im.hits.clear();
    std::fill(std::begin(im.prevKeys), std::end(im.prevKeys), false);
    im.prevPad = 0; im.mouseAccum = 0;
    im.nextSampleT = 0; im.nextStatsT = 1.0; im.nextMetaT = 60.0;
    im.accFrameMs = im.maxFrameMs = 0; im.accFrames = 0;
    im.lastDropped = 0;
    im.stuckSince = -1;
    im.shotReqs.clear();
    im.linesQueued = 0; im.linesDropped = 0; im.bytesWritten = 0;
    im.mainUsTotal = 0; im.updateCalls = 0;
    im.crashDone = false;
    {
        std::vector<LogEntry> discard;
        im.logCursor = Logger::ReadBuffered(0, discard);   // Play 前のログは拾わない
    }

    const std::string commit = ReadGitHead(info.projectRoot);
    im.meta = json{
        {"version", 1}, {"sessionId", id}, {"engineVersion", info.engineVersion}, {"mode", info.mode},
        {"project", info.project}, {"projectCommit", commit.empty() ? json(nullptr) : json(commit)},
        {"scenes", json::array()}, {"startedAt", IsoUtcNow()}, {"endedAt", nullptr}, {"durationSec", 0},
        {"endReason", nullptr}, {"machine", {{"gpu", info.gpu}, {"cpu", info.cpu}, {"os", info.os}}},
        {"status", "new"}, {"pinned", false}, {"note", ""},
        {"counts", {{"errors", 0}, {"warnings", 0}, {"hitches", 0}, {"bookmarks", 0}, {"anomalies", 0}}}};

    im.th = std::thread(WriterMain, &im, im.dir);
    m_active.store(true);
    m_shotPending.store(false);
    im.FlushMeta(false, nullptr);
    {
        Job r;
        r.type = Job::Retention; r.path = info.baseDir; r.activeId = id; r.maxSessions = info.settings.maxSessions;
        r.maxBytes = static_cast<uint64_t>((std::max)(0, info.settings.maxMB)) << 20;
        r.priority = true;
        im.Enqueue(std::move(r));
    }
    im.Emit("play_start", "info", "記録を開始しました", {{"scene", info.scene}, {"mode", info.mode}}, {}, true);
    return true;
}

void PlayRecorder::End(const char* reason)
{
    if (!m_active.exchange(false)) return;
    Impl& im = *m_impl;
    m_shotPending.store(false);
    im.DrainLogs();
    im.Emit("play_end", "info", "記録を終了しました", {{"reason", reason ? reason : "stop"}}, {}, true);
    im.FlushMeta(true, reason ? reason : "stop");
    {
        Job s;
        s.type = Job::Stop; s.priority = true;
        im.Enqueue(std::move(s));
    }
    if (im.th.joinable()) im.th.join();

    const double dur = im.Now();
    const bool trivial = dur < 5.0 && im.nErrors == 0 && im.nWarnings == 0 && im.nBookmarks == 0 && im.nAnomalies == 0 && im.nHitches == 0;
    if (trivial)
    {
        // すぐ止めただけの空の記録は残さない（上限の枠を食うだけ）。
        saferm::RemoveAll(im.dir, im.info.baseDir);
        return;
    }

    // 台帳へ合流（読み直してから書く・原子的）。
    if (!im.hits.empty())
    {
        const fs::path lp = im.info.baseDir / "ledger.json";
        LedgerLock lock(im.info.baseDir);
        if (!lock.Held())
        {
            Logger::Warn("[playlog] ledger.lock を 2 秒待っても取れず、台帳の更新を見送りました");
            return;
        }
        json ledger = ReadJsonFile(lp);
        if (!ledger.is_object())
        {
            std::error_code ec;
            if (fs::exists(lp, ec)) fs::rename(lp, im.info.baseDir / "ledger.json.bad", ec);
            ledger = NewLedger();
        }
        std::vector<LedgerHit> v;
        for (auto& kv : im.hits) v.push_back(kv.second);
        const auto regressed = MergeLedger(ledger, v, im.sessionId, IsoUtcNow());
        WriteJsonAtomic(lp, ledger);
        if (!regressed.empty())
            Logger::Warn("[playlog] 直したはずのエラーが再発しました（{} 件）: .uno/playlogs/ledger.json の status=regressed", regressed.size());
    }
}

void PlayRecorder::Update(const FrameInput& in)
{
    const float fps = in.fps;
    if (!m_active.load(std::memory_order_relaxed)) return;
    const auto tA = Clock::now();
    Impl& im = *m_impl;
    ++im.frame;
    const double t = im.Now();

    // ---- 入力のエッジ ----
    for (int vk = 0; vk < 256; ++vk)
    {
        const bool down = in.keys[vk];
        if (down == im.prevKeys[vk]) continue;
        im.prevKeys[vk] = down;
        // F8（しおり）はここで拾う: ゲームランタイムはこの口で note 無しのしおり。エディタは D3 が打つ。
        if (vk == VK_F8 && down && in.gameDevMode) { AddBookmark("", "human"); continue; }
        im.Emit("input", "info", "", {{"key", KeyName(vk)}, {"down", down}}, {}, false);
    }
    if (in.padConnected)
    {
        const uint32_t pad = in.padBits;
        const uint32_t diff = pad ^ im.prevPad;
        if (diff)
        {
            for (size_t i = 0;; ++i)
            {
                uint32_t bit = 0;
                const char* nm = PadBitName(i, bit);
                if (!nm) break;
                if (diff & bit) im.Emit("input", "info", "", {{"pad", nm}, {"down", (pad & bit) != 0}}, {}, false);
            }
            im.prevPad = pad;
        }
    }
    im.mouseAccum += std::fabs(static_cast<double>(in.mouseDx)) + std::fabs(static_cast<double>(in.mouseDy));

    // ---- 10Hz: サンプル・ログ・動かない検知 ----
    if (t >= im.nextSampleT)
    {
        im.nextSampleT = t + 0.1;
        json s = {{"t", Round2(t)}, {"f", im.frame}, {"fps", Round2(static_cast<double>(fps))}, {"mouse", Round2(im.mouseAccum)}};
        im.mouseAccum = 0;
        if (in.hasCam)
        {
            s["cam"] = json::array({Round2(static_cast<double>(in.camPos[0])), Round2(static_cast<double>(in.camPos[1])), Round2(static_cast<double>(in.camPos[2]))});
            s["yaw"] = Round2(static_cast<double>(in.camYaw));
            s["pitch"] = Round2(static_cast<double>(in.camPitch));
        }
        float pp[3] = {};
        const bool havePlayer = im.probe.player && im.probe.player(pp);
        if (havePlayer) s["player"] = json::array({Round2(static_cast<double>(pp[0])), Round2(static_cast<double>(pp[1])), Round2(static_cast<double>(pp[2]))});
        im.Line(kLineSamples, FormatJsonLine(s), false, false);

        const bool moveInput = in.keys['W'] || in.keys['A'] || in.keys['S'] || in.keys['D']
                            || in.keys[VK_UP] || in.keys[VK_DOWN] || in.keys[VK_LEFT] || in.keys[VK_RIGHT];
        if (!moveInput || !havePlayer) im.stuckSince = -1;
        else if (im.stuckSince < 0) { im.stuckSince = t; std::copy(pp, pp + 3, im.stuckRef); }
        else
        {
            const double dx = static_cast<double>(pp[0] - im.stuckRef[0]), dy = static_cast<double>(pp[1] - im.stuckRef[1]), dz = static_cast<double>(pp[2] - im.stuckRef[2]);
            if (dx * dx + dy * dy + dz * dz > 0.05 * 0.05) { im.stuckSince = t; std::copy(pp, pp + 3, im.stuckRef); }
            else if (t - im.stuckSince >= 3.0) { im.Anomaly("stuck", "player"); im.stuckSince = t; }
        }
        im.DrainLogs();
    }

    // ---- 1Hz: stats・異常の走査・メタ ----
    if (t >= im.nextStatsT)
    {
        im.nextStatsT = t + 1.0;
        json st = {{"t", Round2(t)}, {"f", im.frame}, {"fps", Round2(static_cast<double>(fps))},
                   {"frameMsAvg", Round2(im.accFrames ? im.accFrameMs / im.accFrames : 0.0)}, {"frameMsMax", Round2(im.maxFrameMs)}};
        if (im.probe.entityCount) st["entities"] = im.probe.entityCount();
        const uint64_t dropped = im.linesDropped.load();
        st["dropped"] = dropped;
        im.accFrameMs = im.maxFrameMs = 0; im.accFrames = 0;
        im.Line(kLineStats, FormatJsonLine(st), false, false);
        if (dropped != im.lastDropped)
        {
            im.Emit("dropped", "warn", "書き出しが追いつかず行を捨てました", {{"total", dropped}}, {}, false);
            im.lastDropped = dropped;
        }
        if (im.probe.scanAnomalies)
        {
            std::vector<std::pair<std::string, std::string>> out;
            im.probe.scanAnomalies(out);
            for (const auto& a : out) im.Anomaly(a.first, a.second);
        }
    }
    if (t >= im.nextMetaT) { im.nextMetaT = t + 60.0; im.FlushMeta(false, nullptr); }

    im.mainUsTotal += std::chrono::duration<double, std::micro>(Clock::now() - tA).count();
    ++im.updateCalls;
}

void PlayRecorder::OnFrameEnd(double frameMs, const std::function<void(json&)>& detail)
{
    if (!m_active.load(std::memory_order_relaxed) || frameMs <= 0.0) return;
    const auto tA = Clock::now();
    Impl& im = *m_impl;
    // 止まっている間と再開直後の 1 フレームは、ヒッチ判定・中央値・平均から外す（停止ぶんが長いフレームに見えるため）
    if (im.pause.ConsumeFrameSkip()) return;
    im.accFrameMs += frameMs; ++im.accFrames;
    im.maxFrameMs = (std::max)(im.maxFrameMs, frameMs);
    const double med = im.median.Median();
    const bool enough = im.median.Size() >= 30;
    im.median.Push(frameMs);
    if (enough && IsHitch(frameMs, med) && im.hitchRate.Allow(im.Now()))
    {
        json d = {{"frameMs", Round2(frameMs)}, {"medianMs", Round2(med)}};
        if (detail) detail(d);
        char m[96];
        std::snprintf(m, sizeof(m), "ヒッチ %.1f ms（通常 %.1f ms）", frameMs, med);
        im.Emit("hitch", "warn", m, d, {}, false);
        im.RequestShot("hitch", false);
    }
    im.mainUsTotal += std::chrono::duration<double, std::micro>(Clock::now() - tA).count();
}

void PlayRecorder::OnEngineEvent(const EngineEvent& e)
{
    if (!m_active.load(std::memory_order_relaxed)) return;
    Impl& im = *m_impl;
    if (!im.busRate.Allow(im.Now())) return;
    std::string args;
    for (const auto& kv : e.data)
    {
        if (!args.empty()) args += ",";
        args += kv.key + "=";
        if (auto* d = std::get_if<double>(&kv.val)) { char b[32]; std::snprintf(b, sizeof(b), "%g", *d); args += b; }
        else if (auto* s = std::get_if<std::string>(&kv.val)) args += *s;
        else if (auto* b2 = std::get_if<bool>(&kv.val)) args += *b2 ? "true" : "false";
        if (args.size() > 200) break;
    }
    im.Emit("scene_event", "info", e.name, {{"name", e.name}, {"args", args}}, {}, false);
}

void PlayRecorder::AddEvent(const std::string& k, const std::string& sev, const std::string& msg, const json& d, const std::string& sig)
{
    if (!m_active.load(std::memory_order_relaxed)) return;
    if (!sig.empty() && sev != "info") m_impl->CountHit(sig, k, msg, d.is_object() ? d.value("script", std::string()) : std::string(), d.is_object() ? d.value("line", 0) : 0);
    m_impl->Emit(k, sev, msg, d, sig, sev != "info");
}

void PlayRecorder::Note(const std::string& kind, const std::string& msg, const json& data)
{
    AddEvent(kind, "info", msg, data);
}

void PlayRecorder::NotePause(const std::string& reason)
{
    if (!m_active.load(std::memory_order_relaxed)) return;
    Impl& im = *m_impl;
    // 先に書く（t は止まる直前のプレイ時間）。数えるのは書いた後
    im.Emit("pause", "info", reason == "lua_break" ? "Lua デバッガで停止" : "一時停止", {{"reason", reason}}, {}, false);
    im.pause.Begin(im.Wall());
}

void PlayRecorder::NoteResume(const std::string& reason)
{
    if (!m_active.load(std::memory_order_relaxed)) return;
    Impl& im = *m_impl;
    if (!im.pause.Paused()) return;   // 対になっていない再開は書かない
    const double stopped = im.pause.End(im.Wall());
    im.Emit("resume", "info", reason == "lua_break" ? "Lua デバッガから再開" : "再開",
            {{"reason", reason}, {"stoppedMs", Round2(stopped * 1000.0)}}, {}, false);
}

std::string PlayRecorder::AddBookmark(const std::string& note, const std::string& by)
{
    if (!m_active.load(std::memory_order_relaxed)) return {};
    Impl& im = *m_impl;
    const std::string id = "b" + std::to_string(++im.bookmarkSeq);
    ++im.nBookmarks;
    json snap = {{"id", id}, {"t", Round2(im.Now())}, {"scene", im.info.scene}, {"note", note}, {"by", by}};
    if (im.probe.snapshot) im.probe.snapshot(snap);
    const std::string snapRel = "snapshots/" + id + ".json";
    im.WriteTextFile(im.dir / "snapshots" / (id + ".json"), snap.dump(2, ' ', false, json::error_handler_t::replace));
    json d = {{"id", id}, {"note", note}, {"snapshot", snapRel}, {"by", by}};
    if (im.info.settings.shots)
    {
        // 依頼した名前でそのまま保存される（SubmitShot は req.absPath へ書く）。依頼が通らなかったとき（キュー満杯）は d.shot を付けない
        const std::string planned = im.RequestShot("bookmark", true);
        if (!planned.empty()) { d["shot"] = planned; m_shotPending.store(true); }
    }
    im.Emit("bookmark", "info", note.empty() ? "しおり" : "しおり: " + note, d, {}, true);
    im.FlushMeta(false, nullptr);
    return id;
}

void PlayRecorder::NotifyCrash(const std::string& reportPath)
{
    if (!m_active.load()) return;
    Impl& im = *m_impl;
    // クラッシュハンドラ内: 待たずにキューへ積む（ロックが取れなければ諦める）。
    Job j;
    j.type = Job::Crash;
    j.priority = true;
    j.path = im.dir / "meta.json";
    j.text = FormatEventLine(std::chrono::duration<double>(Clock::now() - im.t0).count(), im.frame, "crash", "error", "", "クラッシュしました",
                             {{"report", reportPath}});
    {
        std::unique_lock<std::mutex> lk(im.qm, std::try_to_lock);
        for (int i = 0; i < 50 && !lk.owns_lock(); ++i) { Sleep(2); (void)lk.try_lock(); }
        if (!lk.owns_lock()) return;
        im.idle = false;
        im.q.push_back(std::move(j));
    }
    im.qcv.notify_one();
    for (int i = 0; i < 100 && !im.crashDone.load(); ++i) Sleep(10);
}

bool PlayRecorder::PollShotRequest(ShotRequest& out)
{
    if (!m_active.load(std::memory_order_relaxed)) { m_shotPending.store(false); return false; }
    Impl& im = *m_impl;
    if (im.shotReqs.empty()) { m_shotPending.store(false); return false; }
    out = std::move(im.shotReqs.front());
    im.shotReqs.pop_front();
    if (im.shotReqs.empty()) m_shotPending.store(false);
    return true;
}

void PlayRecorder::SubmitShot(const ShotRequest& req, std::vector<uint8_t>&& bgra, uint32_t w, uint32_t h)
{
    if (!m_active.load(std::memory_order_relaxed) || bgra.empty()) return;
    Job j;
    j.type = Job::Shot; j.path = req.absPath; j.px = std::move(bgra); j.w = w; j.h = h; j.priority = true;
    m_impl->Enqueue(std::move(j));
}

PlayRecorder::Stats PlayRecorder::GetStats() const
{
    Stats s;
    s.linesQueued = m_impl->linesQueued.load();
    s.linesDropped = m_impl->linesDropped.load();
    s.bytesWritten = m_impl->bytesWritten.load();
    s.mainThreadUsTotal = m_impl->mainUsTotal;
    s.updateCalls = m_impl->updateCalls;
    return s;
}

bool PlayRecorder::PatchActiveMeta(const std::string* status, const std::string* note, const bool* pinned)
{
    if (!m_active.load()) return false;
    Impl& im = *m_impl;
    if (status && !status->empty()) im.meta["status"] = *status;
    if (note) im.meta["note"] = *note;
    if (pinned) im.meta["pinned"] = *pinned;
    im.FlushMeta(false, nullptr);
    return true;
}

// ===========================================================================
// シーン切替（SceneLoadPipeline の段の ms）
namespace {
class LoadListener : public loading::ILoadListener
{
public:
    void OnBeginLoading(const loading::LoadRequest& req) override
    {
        m_scene = req.scene;
        m_t0 = Clock::now();
        for (double& v : m_enter) v = -1;
        m_enter[0] = 0;
        m_last = 0;
    }
    void OnStageChanged(loading::LoadState /*from*/, loading::LoadState to) override
    {
        const int i = static_cast<int>(static_cast<uint8_t>(to));
        if (i < 0 || i >= 7) return;
        m_enter[i] = std::chrono::duration<double, std::milli>(Clock::now() - m_t0).count();
        m_last = i;
    }
    void OnEndLoading(const loading::LoadRequest& /*req*/, bool ok) override
    {
        PlayRecorder& r = Recorder();
        if (!r.IsRecording()) return;
        const double total = std::chrono::duration<double, std::milli>(Clock::now() - m_t0).count();
        json stages = json::object();
        for (int i = 0; i < 7; ++i)
        {
            if (m_enter[i] < 0) continue;
            double next = total;
            for (int k = i + 1; k < 7; ++k) if (m_enter[k] >= 0) { next = m_enter[k]; break; }
            stages["S" + std::to_string(i)] = Round2(next - m_enter[i]);
        }
        r.AddEvent("scene_load", ok ? "info" : "warn", "シーン切替 " + m_scene + (ok ? "" : "（失敗）"),
                   {{"scene", m_scene}, {"ms", Round2(total)}, {"stages", stages}, {"ok", ok}});
        r.NoteScene(m_scene);
    }
private:
    std::string m_scene;
    Clock::time_point m_t0{};
    double m_enter[7] = {};
    int m_last = 0;
};
} // namespace

void PlayRecorder::NoteScene(const std::string& scene)
{
    if (!m_active.load() || scene.empty()) return;
    m_impl->scenes.insert(scene);
}

loading::ILoadListener* LoadListenerInstance()
{
    static LoadListener l;
    return &l;
}

PlayRecorder& Recorder()
{
    static PlayRecorder r;
    return r;
}

void SetGameDevRequested(bool on) { g_gameDevRequested.store(on); }
bool GameDevRequested() { return g_gameDevRequested.load(); }
void NotifyCrash(const char* reportPath)
{
    PlayRecorder& r = Recorder();
    if (r.IsRecording()) r.NotifyCrash(reportPath ? reportPath : "");
}

// ===========================================================================
std::vector<SessionSummary> ListSessions(const fs::path& baseDir)
{
    std::vector<SessionSummary> out;
    std::error_code ec;
    for (fs::directory_iterator it(baseDir, ec), end; !ec && it != end; it.increment(ec))
    {
        std::error_code e2;
        if (!it->is_directory(e2)) continue;
        const std::string id = it->path().filename().string();
        if (!IsSafeSessionId(id)) continue;
        const json m = ReadJsonFile(it->path() / "meta.json");
        if (!m.is_object()) continue;
        SessionSummary s = SummaryFromMeta(m, id);
        s.bytes = DirBytes(it->path());
        out.push_back(std::move(s));
    }
    std::sort(out.begin(), out.end(), [](const SessionSummary& a, const SessionSummary& b) {
        const std::string& ka = a.startedAt.empty() ? a.id : a.startedAt;
        const std::string& kb = b.startedAt.empty() ? b.id : b.startedAt;
        if (ka != kb) return ka > kb;
        return a.id > b.id;
    });
    return out;
}

std::string SetSessionStatus(const fs::path& baseDir, const std::string& sessionId, const std::string& status,
                             const std::string* note, const bool* pinned, bool& deleted, const std::string& activeId)
{
    deleted = false;
    if (!IsSafeSessionId(sessionId)) return "セッション ID が不正です";
    const fs::path dir = baseDir / sessionId;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return "セッションが見つかりません";
    static const std::set<std::string> kOk = {"", "new", "reviewing", "resolved", "discarded"};
    if (!kOk.count(status)) return "status は new / reviewing / resolved / discarded のどれかです";
    const bool destroy = status == "resolved" || status == "discarded";
    const bool active = sessionId == activeId && !activeId.empty();

    json m = ReadJsonFile(dir / "meta.json");
    if (!m.is_object()) return "meta.json を読めません";
    bool isPinned = m.value("pinned", false);
    if (pinned) isPinned = *pinned;
    if (destroy)
    {
        if (active) return "記録中のセッションは消せません（先に Stop してください）";
        if (isPinned) return "ピン留めされています（先にピンを外してください）";
        if (status == "resolved")
        {
            // 消す前に、このセッションの署名を台帳で resolved にする（regressed の検出に台帳の記録が要る）。
            std::vector<std::string> sigs;
            {
                std::istringstream is(ReadWhole(dir / "events.ndjson"));
                for (std::string line; std::getline(is, line);)
                {
                    if (line.find("\"sig\"") == std::string::npos) continue;
                    const json ev = json::parse(line, nullptr, false);
                    if (ev.is_object() && ev.contains("sig") && ev["sig"].is_string()) sigs.push_back(ev["sig"].get<std::string>());
                }
                std::sort(sigs.begin(), sigs.end());
                sigs.erase(std::unique(sigs.begin(), sigs.end()), sigs.end());
            }
            if (!sigs.empty())
            {
                LedgerLock lock(baseDir);
                if (!lock.Held()) return "ledger.lock を取れませんでした（あとでもう一度）";
                json ledger = ReadJsonFile(baseDir / "ledger.json");
                if (MarkLedgerResolved(ledger, sigs, IsoUtcNow()) > 0 && !WriteJsonAtomic(baseDir / "ledger.json", ledger))
                    return "ledger.json を書けませんでした";
            }
        }
        deleted = saferm::RemoveAll(dir, baseDir) > 0 || !fs::exists(dir, ec);
        return deleted ? std::string() : "フォルダを消せませんでした";
    }
    if (active)
    {
        Recorder().PatchActiveMeta(&status, note, pinned);
        return {};
    }
    if (!status.empty()) m["status"] = status;
    if (note) m["note"] = *note;
    if (pinned) m["pinned"] = *pinned;
    return WriteJsonAtomic(dir / "meta.json", m) ? std::string() : "meta.json を書けませんでした";
}

std::string SetLedgerEntryStatus(const fs::path& baseDir, const std::string& sig, const std::string& status, const std::string& note)
{
    if (sig.empty() || sig.size() > 64) return "署名が不正です";
    if (status != "open" && status != "resolved" && status != "ignored") return "status は open / resolved / ignored のどれかです";
    LedgerLock lock(baseDir);
    if (!lock.Held()) return "ledger.lock を取れませんでした（あとでもう一度）";
    json ledger = ReadJsonFile(baseDir / "ledger.json");
    if (!ledger.is_object() || !ledger.contains("entries") || !ledger["entries"].is_array()) return "台帳が見つかりません";
    bool found = false;
    for (json& e : ledger["entries"])
    {
        if (!e.is_object() || e.value("sig", std::string()) != sig) continue;
        e["status"] = status;
        if (status == "resolved") { e["resolvedAt"] = IsoUtcNow(); e["resolvedNote"] = note; }
        else if (status == "open") { e["resolvedAt"] = nullptr; e["resolvedNote"] = ""; }
        found = true;
    }
    if (!found) return "台帳にこの署名がありません";
    return WriteJsonAtomic(baseDir / "ledger.json", ledger) ? std::string() : "ledger.json を書けませんでした";
}

Settings SettingsFromValues(double enabled, double maxSessions, double maxMB, double shots)
{
    Settings s;
    s.enabled = enabled != 0.0;
    s.maxSessions = (std::max)(1, static_cast<int>(maxSessions));
    s.maxMB = (std::max)(16, static_cast<int>(maxMB));
    s.shots = shots != 0.0;
    return s;
}

} // namespace dx12e::playlog
