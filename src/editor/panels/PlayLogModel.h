#pragma once
// ===========================================================================
// プレイ記録パネルの純ロジック（docs/DEBUG_TOOLS_DESIGN.md §2・§4 D3）。標準ライブラリ + nlohmann だけ（ImGui / D3D 非依存）。
// tests/playlog_panel_test.cpp が直接叩く。
//   - events.ndjson / samples.ndjson の「追いかけ読み」: 壊れた行・途中（書きかけ）の行に強く、1 回に読む時間に予算を置く
//     （大きいセッションでも UI が固まらない。続きは次のフレームで読む）
//   - 1 行 → Ev（種別・署名・Lua の位置・しおりの参照を取り出す）。入力イベントは d を持たない（数が多いので軽くする）
//   - タイムラインのレーン分け・一時停止の区間・fps の折れ線（ビンごとの最小 / 平均）
//   - エラーの重複まとめ（署名ごと。台帳の状態つき）
//   - 解決してよいかの判定（未解決の署名が残るセッションと、しおりのある new のセッションは解決（＝削除）しない）
//   - イベント一覧のフィルタ・検索
// ===========================================================================
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

namespace dx12e::playlogui
{

using json = nlohmann::json;

// ---- 1 イベント ----
struct Ev
{
    double      t = 0;
    uint64_t    f = 0;
    std::string k, sev, sig, msg;
    std::string script;      // lua_error: d.script
    int         line = 0;    // lua_error: d.line
    std::string entity;      // lua_error / anomaly: d.entity（名前）
    std::string shot;        // bookmark: d.shot（セッションからの相対）
    std::string snapshot;    // bookmark: d.snapshot
    std::string bmId;        // bookmark: d.id
    std::string reason;      // pause / resume: d.reason（"lua_break" / "f1" / "note"）
    int         repeat = 0;  // d.repeat（間引いた件数）
    json        d;           // input 以外だけ持つ
};

struct Sample { float t = 0, fps = 0; };

// ---- 1 行の解析 ----
// 壊れた行・必須の項目（t: 数値 / k: 文字列）が無い行は false。
inline bool ParseEventLine(const std::string& line, Ev& out)
{
    if (line.empty() || line[0] != '{') return false;
    const json j = json::parse(line, nullptr, /*allow_exceptions=*/false);
    if (!j.is_object()) return false;
    const auto t = j.find("t"); const auto k = j.find("k");
    if (t == j.end() || !t->is_number() || k == j.end() || !k->is_string()) return false;
    out = Ev{};
    out.t = t->get<double>();
    out.k = k->get<std::string>();
    auto str = [&](const char* key, std::string& dst) { const auto it = j.find(key); if (it != j.end() && it->is_string()) dst = it->get<std::string>(); };
    str("sev", out.sev); str("sig", out.sig); str("msg", out.msg);
    if (out.sev.empty()) out.sev = "info";
    if (const auto f = j.find("f"); f != j.end() && f->is_number_unsigned()) out.f = f->get<uint64_t>();
    const auto d = j.find("d");
    if (d != j.end() && d->is_object())
    {
        auto dstr = [&](const char* key, std::string& dst) { const auto it = d->find(key); if (it != d->end() && it->is_string()) dst = it->get<std::string>(); };
        dstr("script", out.script); dstr("entity", out.entity); dstr("shot", out.shot); dstr("snapshot", out.snapshot);
        dstr("id", out.bmId); dstr("reason", out.reason);
        if (const auto ln = d->find("line"); ln != d->end() && ln->is_number()) out.line = ln->get<int>();
        if (const auto rp = d->find("repeat"); rp != d->end() && rp->is_number()) out.repeat = rp->get<int>();
        if (out.k == "input")
        {
            // 入力は件数が多いので d を持たず、メッセージへ畳む
            std::string key;
            dstr("key", key);
            if (key.empty()) dstr("pad", key);
            const auto dn = d->find("down");
            out.msg = key + ((dn != d->end() && dn->is_boolean() && dn->get<bool>()) ? " 押す" : " 離す");
        }
        else out.d = *d;
    }
    return true;
}

inline bool ParseSampleLine(const std::string& line, Sample& out)
{
    if (line.empty() || line[0] != '{') return false;
    const json j = json::parse(line, nullptr, false);
    if (!j.is_object()) return false;
    const auto t = j.find("t"); const auto fps = j.find("fps");
    if (t == j.end() || !t->is_number() || fps == j.end() || !fps->is_number()) return false;
    out.t = t->get<float>(); out.fps = fps->get<float>();
    return true;
}

// ---- 追いかけ読み ----
// ファイルを offset から読み、改行までそろった行だけを onLine へ渡す。書きかけの末尾（改行無し）は carry に残して次回へ。
// 1 回の Pump は budgetMs で打ち切る（読み込み済みの offset は進む）。ファイルが短くなったら（作り直し）先頭から読み直す。
class NdjsonTail
{
public:
    void Open(const std::filesystem::path& p) { m_path = p; m_off = 0; m_carry.clear(); m_atEof = false; m_open = true; }
    bool IsOpen() const { return m_open; }
    bool AtEof() const { return m_atEof; }
    uint64_t Offset() const { return m_off; }
    const std::filesystem::path& Path() const { return m_path; }

    // 戻り値: 今回新しく読んだバイト数。onLine(const std::string&)。
    template <class F>
    uint64_t Pump(double budgetMs, F&& onLine)
    {
        if (!m_open) return 0;
        const auto t0 = std::chrono::steady_clock::now();
        std::ifstream f(m_path, std::ios::binary);
        if (!f) { m_atEof = true; return 0; }
        f.seekg(0, std::ios::end);
        const uint64_t size = static_cast<uint64_t>(f.tellg());
        if (size < m_off) { m_off = 0; m_carry.clear(); }   // 作り直された
        f.seekg(static_cast<std::streamoff>(m_off), std::ios::beg);
        uint64_t total = 0;
        std::string buf(256 * 1024, '\0');
        while (m_off < size)
        {
            f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            const std::streamsize n = f.gcount();
            if (n <= 0) break;
            m_off += static_cast<uint64_t>(n); total += static_cast<uint64_t>(n);
            m_carry.append(buf.data(), static_cast<size_t>(n));
            size_t start = 0;
            for (;;)
            {
                const size_t nl = m_carry.find('\n', start);
                if (nl == std::string::npos) break;
                std::string line = m_carry.substr(start, nl - start);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                start = nl + 1;
                onLine(line);
            }
            m_carry.erase(0, start);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (ms >= budgetMs) break;
        }
        m_atEof = m_off >= size;
        return total;
    }
    // 終わったセッション向け: 改行の無い最後の行が成立する JSON ならそれも渡す。
    template <class F>
    void FlushCarry(F&& onLine)
    {
        if (!m_carry.empty()) { std::string l = std::move(m_carry); m_carry.clear(); onLine(l); }
    }

private:
    std::filesystem::path m_path;
    uint64_t m_off = 0;
    std::string m_carry;
    bool m_atEof = false, m_open = false;
};

// ---- 開いている 1 セッション ----
struct SessionData
{
    static constexpr size_t kMaxEvents = 200000;     // 超えた分は捨てる（件数だけ数える）
    static constexpr size_t kMaxInputs = 40000;      // 入力は先に頭打ち
    static constexpr size_t kMaxSamples = 72000;     // 10Hz で 2 時間

    std::string id;
    std::filesystem::path dir;
    std::vector<Ev> events;
    std::vector<Sample> samples;
    double duration = 0;              // 最後のイベント / サンプルの時刻
    size_t badLines = 0, droppedEvents = 0, inputCount = 0;
    NdjsonTail evTail, smTail;
    bool flushed = false;

    void Open(const std::string& sessionId, const std::filesystem::path& sessionDir)
    {
        *this = SessionData{};
        id = sessionId; dir = sessionDir;
        evTail.Open(dir / "events.ndjson");
        smTail.Open(dir / "samples.ndjson");
    }
    bool Loading() const { return !(evTail.AtEof() && smTail.AtEof()); }
    uint64_t BytesRead() const { return evTail.Offset() + smTail.Offset(); }

    // active = 記録中（書きかけの末尾を確定させない。次回また読む）。
    void Pump(double budgetMs, bool active)
    {
        const auto onEv = [this](const std::string& line)
        {
            if (line.empty()) return;
            Ev e;
            if (!ParseEventLine(line, e)) { ++badLines; return; }
            duration = (std::max)(duration, e.t);
            if (e.k == "input") { if (++inputCount > kMaxInputs) { ++droppedEvents; return; } }
            else if (events.size() >= kMaxEvents) { ++droppedEvents; return; }
            events.push_back(std::move(e));
        };
        const auto onSm = [this](const std::string& line)
        {
            if (line.empty()) return;
            Sample s;
            if (!ParseSampleLine(line, s)) { ++badLines; return; }
            duration = (std::max)(duration, static_cast<double>(s.t));
            if (samples.size() < kMaxSamples) samples.push_back(s);
        };
        evTail.Pump(budgetMs * 0.6, onEv);
        smTail.Pump(budgetMs * 0.4, onSm);
        if (!active && !flushed && evTail.AtEof() && smTail.AtEof())
        {
            flushed = true;
            evTail.FlushCarry(onEv);
            smTail.FlushCarry(onSm);
        }
    }
};

// ---- レーン ----
enum class Lane : int { Error = 0, Warn, Hitch, Scene, Bookmark, Anomaly, Pause, kCount };
inline const char* LaneName(Lane l)
{
    switch (l)
    {
    case Lane::Error: return "エラー";   case Lane::Warn: return "警告";   case Lane::Hitch: return "ヒッチ";
    case Lane::Scene: return "シーン";   case Lane::Bookmark: return "しおり"; case Lane::Anomaly: return "異常";
    case Lane::Pause: return "一時停止"; default: return "";
    }
}
inline bool LaneOf(const Ev& e, Lane& out)
{
    if (e.k == "bookmark") { out = Lane::Bookmark; return true; }
    if (e.k == "hitch")    { out = Lane::Hitch; return true; }
    if (e.k == "anomaly")  { out = Lane::Anomaly; return true; }
    if (e.k == "scene_load") { out = Lane::Scene; return true; }
    if (e.k == "pause" || e.k == "resume") { out = Lane::Pause; return true; }
    if (e.k == "crash" || e.sev == "error") { out = Lane::Error; return true; }
    if (e.sev == "warn")   { out = Lane::Warn; return true; }
    return false;
}

// 一時停止の区間（pause から次の resume まで。resume が無ければ duration まで）。reason は pause 側の d.reason。
struct PauseSpan { double t0 = 0, t1 = 0; std::string reason; };
inline std::vector<PauseSpan> PauseSpans(const std::vector<Ev>& ev, double duration)
{
    std::vector<PauseSpan> out;
    bool open = false; PauseSpan cur;
    for (const Ev& e : ev)
    {
        if (e.k == "pause" && !open) { open = true; cur = PauseSpan{e.t, duration, e.reason}; }
        else if (e.k == "resume" && open) { cur.t1 = e.t; out.push_back(cur); open = false; }
    }
    if (open) { cur.t1 = (std::max)(duration, cur.t0); out.push_back(cur); }
    return out;
}
inline const char* PauseReasonLabel(const std::string& r)
{
    if (r == "lua_break") return "Lua デバッガ";
    if (r == "f1") return "F1";
    if (r == "note") return "しおりのメモ入力";
    return r.empty() ? "" : r.c_str();
}

// ---- fps の折れ線 ----
struct FpsBin { float minFps = 0, avgFps = 0; bool has = false; };
// 範囲 t0..t1 をビンに分ける（拡大中も使う）。サンプルは時刻順なので範囲の先頭へ二分探索で飛ぶ。
inline std::vector<FpsBin> BinFps(const std::vector<Sample>& s, double t0, double t1, int bins)
{
    std::vector<FpsBin> out(static_cast<size_t>((std::max)(bins, 1)));
    if (t1 <= t0 || s.empty()) return out;
    std::vector<double> sum(out.size(), 0.0); std::vector<int> cnt(out.size(), 0);
    auto it = std::lower_bound(s.begin(), s.end(), static_cast<float>(t0), [](const Sample& a, float v) { return a.t < v; });
    for (; it != s.end() && static_cast<double>(it->t) <= t1; ++it)
    {
        int i = static_cast<int>((static_cast<double>(it->t) - t0) / (t1 - t0) * static_cast<double>(out.size()));
        i = (std::min)((std::max)(i, 0), static_cast<int>(out.size()) - 1);
        FpsBin& b = out[static_cast<size_t>(i)];
        b.minFps = b.has ? (std::min)(b.minFps, it->fps) : it->fps; b.has = true;
        sum[static_cast<size_t>(i)] += it->fps; ++cnt[static_cast<size_t>(i)];
    }
    for (size_t i = 0; i < out.size(); ++i) if (cnt[i] > 0) out[i].avgFps = static_cast<float>(sum[i] / cnt[i]);
    return out;
}

// ---- 台帳 ----
struct LedgerEntry { std::string status; int64_t count = 0; };
using Ledger = std::unordered_map<std::string, LedgerEntry>;
inline Ledger ParseLedger(const json& j)
{
    Ledger out;
    if (!j.is_object() || !j.contains("entries") || !j["entries"].is_array()) return out;
    for (const json& e : j["entries"])
    {
        if (!e.is_object() || !e.contains("sig") || !e["sig"].is_string()) continue;
        LedgerEntry le;
        le.status = e.value("status", std::string("open"));
        le.count = e.value("count", static_cast<int64_t>(0));
        out[e["sig"].get<std::string>()] = le;
    }
    return out;
}
inline std::string LedgerStatusLabel(const std::string& s)
{
    if (s == "resolved") return "解決済み";
    if (s == "regressed") return "再発";
    if (s == "ignored") return "無視";
    return "未解決";
}

// ---- エラーの重複まとめ ----
struct Group
{
    std::string sig, k, msg, script, entity;
    int         line = 0;
    int64_t     count = 0;       // イベント数 + 間引いた件数（d.repeat）
    double      firstT = 0, lastT = 0;
    std::string status = "open"; // 台帳の状態（台帳に無ければ open）
};
inline std::vector<Group> MakeGroups(const std::vector<Ev>& ev, const Ledger& ledger)
{
    std::vector<Group> out;
    std::unordered_map<std::string, size_t> idx;
    for (const Ev& e : ev)
    {
        if (e.sig.empty() || e.sev == "info") continue;
        auto it = idx.find(e.sig);
        if (it == idx.end())
        {
            Group g; g.sig = e.sig; g.k = e.k; g.msg = e.msg; g.script = e.script; g.line = e.line; g.entity = e.entity;
            g.firstT = g.lastT = e.t;
            idx[e.sig] = out.size(); out.push_back(std::move(g));
            it = idx.find(e.sig);
        }
        Group& g = out[it->second];
        g.count += 1 + (std::max)(e.repeat, 0);
        g.lastT = (std::max)(g.lastT, e.t);
    }
    for (Group& g : out)
        if (auto l = ledger.find(g.sig); l != ledger.end() && !l->second.status.empty()) g.status = l->second.status;
    // 未解決（再発→未解決）を先頭、その中は回数の多い順
    std::stable_sort(out.begin(), out.end(), [](const Group& a, const Group& b) {
        auto rank = [](const std::string& s) { return s == "regressed" ? 0 : s == "open" ? 1 : 2; };
        if (rank(a.status) != rank(b.status)) return rank(a.status) < rank(b.status);
        return a.count > b.count;
    });
    return out;
}

// ---- 解決（= 生データの削除）してよいか ----
// 空文字 = よい。そうでなければ理由（ボタンの下に出す）。
//   ・未解決（open / regressed）の署名が 1 つでも残るセッションは消さない
//   ・しおりのある new のセッションは消さない（「確認中」にしてから）
//   ・pinned は消さない・記録中は消さない・読み込み途中は判定できないので消さない
inline std::string ResolveBlockReason(bool loaded, bool pinned, bool active, const std::string& status, int bookmarks,
                                      const std::vector<Group>& groups)
{
    if (active) return "記録中のセッションは解決できません";
    if (pinned) return "ピン留めされています";
    if (!loaded) return "読み込み中です";
    int open = 0;
    for (const Group& g : groups) if (g.status != "resolved" && g.status != "ignored") ++open;
    if (open > 0) return std::to_string(open) + " 件のエラーが未解決です";
    if (status == "new" && bookmarks > 0) return "しおりがあります。先に「確認中」にしてください";
    return {};
}

// ---- イベント一覧のフィルタ ----
enum FilterBit : uint32_t
{
    kFError = 1u << 0, kFWarn = 1u << 1, kFHitch = 1u << 2, kFScene = 1u << 3, kFBookmark = 1u << 4,
    kFAnomaly = 1u << 5, kFPause = 1u << 6, kFLog = 1u << 7, kFInput = 1u << 8, kFOther = 1u << 9,
    kFDefault = kFError | kFWarn | kFHitch | kFScene | kFBookmark | kFAnomaly | kFPause | kFLog,
};
inline uint32_t FilterBitOf(const Ev& e)
{
    Lane l;
    if (LaneOf(e, l))
        switch (l)
        {
        case Lane::Error: return kFError;   case Lane::Warn: return kFWarn;     case Lane::Hitch: return kFHitch;
        case Lane::Scene: return kFScene;   case Lane::Bookmark: return kFBookmark; case Lane::Anomaly: return kFAnomaly;
        case Lane::Pause: return kFPause;   default: break;
        }
    if (e.k == "log") return kFLog;
    if (e.k == "input") return kFInput;
    return kFOther;
}
struct Filter { uint32_t mask = kFDefault; std::string text; };

inline std::string LowerAscii(std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a'); return s; }
inline bool Matches(const Ev& e, const Filter& f, const std::string& lowerQuery)
{
    if ((FilterBitOf(e) & f.mask) == 0) return false;
    if (lowerQuery.empty()) return true;
    for (const std::string* s : {&e.msg, &e.k, &e.script, &e.entity, &e.sig})
        if (!s->empty() && LowerAscii(*s).find(lowerQuery) != std::string::npos) return true;
    return false;
}
inline std::vector<uint32_t> FilterEvents(const std::vector<Ev>& ev, const Filter& f)
{
    std::vector<uint32_t> out;
    const std::string q = LowerAscii(f.text);
    for (size_t i = 0; i < ev.size(); ++i) if (Matches(ev[i], f, q)) out.push_back(static_cast<uint32_t>(i));
    return out;
}

// ---- 表示用 ----
inline std::string FormatClock(double sec)
{
    if (sec < 0) sec = 0;
    const int m = static_cast<int>(sec / 60.0);
    char b[48];
    std::snprintf(b, sizeof(b), "%d:%04.1f", m, sec - m * 60.0);
    return b;
}
// 1 行の説明（イベント一覧・ホバーに出す）
inline std::string Describe(const Ev& e)
{
    if (!e.msg.empty()) return e.msg;
    if (e.k == "hitch" && e.d.is_object() && e.d.contains("frameMs")) { char b[64]; std::snprintf(b, sizeof(b), "ヒッチ %.1f ms", e.d.value("frameMs", 0.0)); return b; }
    if (e.k == "pause") return std::string("一時停止") + (e.reason.empty() ? "" : "（" + std::string(PauseReasonLabel(e.reason)) + "）");
    if (e.k == "resume") return std::string("再開") + (e.reason.empty() ? "" : "（" + std::string(PauseReasonLabel(e.reason)) + "）");
    return e.k;
}

// ---- スクショ ----
// ファイル名 "000123.4_bookmark.jpg" の先頭の時刻（秒）。読めなければ -1。
inline double ShotTimeOf(const std::string& fileName)
{
    const size_t us = fileName.find('_');
    if (us == std::string::npos || us == 0) return -1;
    for (size_t i = 0; i < us; ++i) if (!((fileName[i] >= '0' && fileName[i] <= '9') || fileName[i] == '.')) return -1;
    return std::atof(fileName.substr(0, us).c_str());
}
// shots/ のファイル名の一覧から、時刻 t に一番近いもの（maxGapSec 以内）の添字。無ければ -1。files は ShotTimeOf で並べ済みでなくてもよい。
inline int NearestShot(const std::vector<std::string>& files, double t, double maxGapSec)
{
    int best = -1; double bd = maxGapSec;
    for (size_t i = 0; i < files.size(); ++i)
    {
        const double st = ShotTimeOf(files[i]);
        if (st < 0) continue;
        const double d = std::fabs(st - t);
        if (d <= bd) { bd = d; best = static_cast<int>(i); }
    }
    return best;
}

// しおりのスクショ（D2 の TS と同じ規則）: d.shot が実在すればそれ。無い / 実在しないなら、しおりの時刻から maxGapSec 秒以内で
// 一番近い "_bookmark" の画像（D1 のファイル名の時刻は数コマずれることがある）。戻り値はセッションからの相対（"shots/…"）、無ければ空。
// exists(相対パス) -> bool はファイルの実在の確認（テストでは差し替える）。
template <class Exists>
inline std::string BookmarkShotPath(const Ev& e, const std::vector<std::string>& shotFiles, Exists&& exists, double maxGapSec = 3.0)
{
    if (!e.shot.empty() && exists(e.shot)) return e.shot;
    int best = -1; double bd = maxGapSec;
    for (size_t i = 0; i < shotFiles.size(); ++i)
    {
        if (shotFiles[i].find("_bookmark") == std::string::npos) continue;
        const double st = ShotTimeOf(shotFiles[i]);
        if (st < 0) continue;
        const double d = std::fabs(st - e.t);
        if (d <= bd) { bd = d; best = static_cast<int>(i); }
    }
    return best < 0 ? std::string() : "shots/" + shotFiles[static_cast<size_t>(best)];
}

// ---- しおりのスナップショット ----
struct SnapshotView
{
    bool ok = false;
    std::string scene, note, by, playerName;
    double t = 0;
    bool hasPlayer = false, hasCamera = false;
    float player[3] = {}, camPos[3] = {}, camYaw = 0, camPitch = 0;
    int entityCount = 0;
    std::vector<std::string> selected;
};
inline SnapshotView ReadSnapshot(const json& j)
{
    SnapshotView v;
    if (!j.is_object()) return v;
    v.ok = true;
    v.scene = j.value("scene", std::string()); v.note = j.value("note", std::string()); v.by = j.value("by", std::string());
    v.t = j.value("t", 0.0);
    auto vec3 = [](const json& a, float* o) { if (a.is_array() && a.size() >= 3) for (int i = 0; i < 3; ++i) o[i] = a[static_cast<size_t>(i)].is_number() ? a[static_cast<size_t>(i)].get<float>() : 0.0f; };
    if (j.contains("player") && j["player"].is_object())
    {
        const json& p = j["player"];
        if (p.contains("position")) { vec3(p["position"], v.player); v.hasPlayer = true; }
        v.playerName = p.value("name", std::string());
    }
    if (j.contains("camera") && j["camera"].is_object())
    {
        const json& c = j["camera"];
        if (c.contains("position")) { vec3(c["position"], v.camPos); v.hasCamera = true; }
        v.camYaw = c.value("yaw", 0.0f); v.camPitch = c.value("pitch", 0.0f);
    }
    if (j.contains("entities") && j["entities"].is_array()) v.entityCount = static_cast<int>(j["entities"].size());
    if (j.contains("selected") && j["selected"].is_array())
        for (const json& s : j["selected"]) if (s.is_string()) v.selected.push_back(s.get<std::string>());
    return v;
}

// ---- セッション一覧の表示用 ----
inline const char* StatusLabel(const std::string& s)
{
    if (s == "reviewing") return "確認中";
    if (s == "resolved") return "解決済み";
    if (s == "discarded") return "破棄";
    return "新規";
}

// ---- タイムラインの座標（純関数）----
inline double TimeToX(double t, double view0, double view1, double x0, double x1)
{
    const double span = (std::max)(view1 - view0, 1e-9);
    return x0 + (t - view0) / span * (x1 - x0);
}
inline double XToTime(double x, double view0, double view1, double x0, double x1)
{
    const double w = (std::max)(x1 - x0, 1e-9);
    return view0 + (x - x0) / w * (view1 - view0);
}
// マウスの位置 mouseT に一番近い、レーン lane のイベントの添字（pxPerSec で max px 以内）。無ければ -1。
inline int NearestMarker(const std::vector<Ev>& ev, Lane lane, double mouseT, double pxPerSec, double maxPx)
{
    int best = -1; double bd = maxPx;
    for (size_t i = 0; i < ev.size(); ++i)
    {
        Lane l;
        if (!LaneOf(ev[i], l) || l != lane) continue;
        const double d = std::fabs(ev[i].t - mouseT) * pxPerSec;
        if (d <= bd) { bd = d; best = static_cast<int>(i); }
    }
    return best;
}

} // namespace dx12e::playlogui
