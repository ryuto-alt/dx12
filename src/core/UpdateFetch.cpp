#include "core/UpdateFetch.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

#pragma comment(lib, "winhttp.lib")

namespace fs = std::filesystem;
namespace ud = dx12e::updatedelta;

namespace dx12e::updatefetch
{
namespace
{
struct Target
{
    std::wstring  host;
    std::wstring  path;   // パス + クエリ
    INTERNET_PORT port = 443;
    bool          secure = true;
};

bool Crack(const std::wstring& url, Target& t)
{
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t path[4096] = {};
    wchar_t extra[4096] = {};
    uc.lpszHostName = host;  uc.dwHostNameLength = _countof(host);
    uc.lpszUrlPath  = path;  uc.dwUrlPathLength  = _countof(path);
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = _countof(extra);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;
    t.host = host;
    t.path = std::wstring(path) + extra;
    t.port = uc.nPort;
    t.secure = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    return !t.host.empty();
}

bool IsLoopback(const std::wstring& host) { return host == L"127.0.0.1" || host == L"localhost" || host == L"::1"; }

struct Resp
{
    int         status = 0;
    std::wstring location;
    std::wstring contentRange;
    uint64_t    contentLength = 0;
    uint64_t    got = 0;
    DWORD       winErr = 0;
};

// 1 本の接続（セッション + 接続）。スレッドごとに 1 つ持つ。
class Conn
{
public:
    ~Conn() { Close(); }
    bool Open(const Target& t)
    {
        Close();
        t_ = t;
        s_ = WinHttpOpen(L"DX12Engine-Updater/1.0",
                         IsLoopback(t.host) ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!s_) return false;
        WinHttpSetTimeouts(s_, 4000, 8000, 15000, 30000);
        c_ = WinHttpConnect(s_, t.host.c_str(), t.port, 0);
        if (!c_) { Close(); return false; }
        return true;
    }
    void Close()
    {
        if (c_) { WinHttpCloseHandle(c_); c_ = nullptr; }
        if (s_) { WinHttpCloseHandle(s_); s_ = nullptr; }
    }
    bool IsOpen() const { return c_ != nullptr; }

    // GET。hasRange なら Range ヘッダーを付ける。本文は dst へ（cap まで。超えた分は捨てる）。
    // counter: 読むたびに足す（進捗用）。stop が立ったら中断。
    Resp Get(const std::wstring& path, bool follow, bool hasRange, uint64_t off, uint64_t len,
             uint8_t* dst, uint64_t cap, std::atomic<uint64_t>* counter, const std::atomic<bool>* stop)
    {
        Resp r;
        if (!c_) { r.winErr = ERROR_INVALID_HANDLE; return r; }
        HINTERNET req = WinHttpOpenRequest(c_, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           t_.secure ? WINHTTP_FLAG_SECURE : 0);
        if (!req) { r.winErr = GetLastError(); return r; }
        if (!follow)
        {
            DWORD noRedirect = WINHTTP_DISABLE_REDIRECTS;
            WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &noRedirect, sizeof(noRedirect));
        }
        std::wstring hdr;
        if (hasRange)
        {
            hdr = L"Range: bytes=" + std::to_wstring(off) + L"-" + std::to_wstring(off + (len ? len - 1 : 0)) + L"\r\n";
        }
        BOOL ok = WinHttpSendRequest(req, hdr.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdr.c_str(),
                                     hdr.empty() ? 0 : static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
        if (ok) ok = WinHttpReceiveResponse(req, nullptr);
        if (!ok) { r.winErr = GetLastError(); WinHttpCloseHandle(req); return r; }

        DWORD status = 0, sz = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz,
                            WINHTTP_NO_HEADER_INDEX);
        r.status = static_cast<int>(status);
        wchar_t buf[2048] = {};
        DWORD bsz = sizeof(buf);
        if (WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, buf, &bsz, WINHTTP_NO_HEADER_INDEX))
            r.location = buf;
        bsz = sizeof(buf);
        buf[0] = 0;
        if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX, buf, &bsz, WINHTTP_NO_HEADER_INDEX))
            r.contentRange = buf;
        bsz = sizeof(buf);
        buf[0] = 0;
        if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, buf, &bsz, WINHTTP_NO_HEADER_INDEX))
            r.contentLength = _wcstoui64(buf, nullptr, 10);

        const bool wantBody = (r.status == 200 || r.status == 206) && dst && cap > 0;
        if (wantBody)
        {
            while (r.got < cap)
            {
                if (stop && stop->load()) { r.winErr = ERROR_CANCELLED; break; }
                const DWORD want = static_cast<DWORD>(std::min<uint64_t>(cap - r.got, 1u << 20));
                DWORD n = 0;
                if (!WinHttpReadData(req, dst + r.got, want, &n)) { r.winErr = GetLastError(); break; }
                if (n == 0) break;
                r.got += n;
                if (counter) counter->fetch_add(n);
            }
        }
        WinHttpCloseHandle(req);   // 読み残した本文は接続ごと捨てられる（次の要求は新しい接続になる）
        return r;
    }

private:
    HINTERNET s_ = nullptr, c_ = nullptr;
    Target    t_;
};

enum class ChunkOutcome { Ok, RangeUnsupported, Failed };

// off から len バイトを dst へ。206 で Content-Range が一致し、len バイトそろったときだけ Ok。
ChunkOutcome GetChunk(Conn& conn, const Target& t, bool follow, uint64_t off, uint64_t len, uint64_t knownTotal, uint8_t* dst,
                      std::atomic<uint64_t>* counter, const std::atomic<bool>* stop, std::string& err)
{
    const Resp r = conn.Get(t.path, follow, true, off, len, dst, len, counter, stop);
    if (r.status == 200) { err = "サーバーが Range に対応していません"; return ChunkOutcome::RangeUnsupported; }
    if (r.status != 206)
    {
        err = r.status ? "http_status=" + std::to_string(r.status) : "winhttp_error=" + std::to_string(r.winErr);
        return ChunkOutcome::Failed;
    }
    uint64_t s = 0, e = 0, tot = 0;
    std::string cr;
    for (wchar_t c : r.contentRange) cr.push_back(static_cast<char>(c));
    if (!ud::ParseContentRange(cr, s, e, tot) || s != off || e != off + len - 1 || (knownTotal && tot != knownTotal))
    {
        err = "Content-Range が合いません";
        return ChunkOutcome::Failed;
    }
    if (r.got != len)
    {
        err = "受信が途中で切れました（" + std::to_string(r.got) + "/" + std::to_string(len) + "）";
        return ChunkOutcome::Failed;
    }
    return ChunkOutcome::Ok;
}

void Log(const Options& o, const std::string& s) { if (o.log) o.log(s); }
} // namespace

// ---------------------------------------------------------------- PrepareRemote
bool PrepareRemote(const std::wstring& url, Remote& out, const Options& opt)
{
    out = Remote{};
    std::wstring cur = url;
    for (int hop = 0; hop < 6; ++hop)
    {
        Target t;
        if (!Crack(cur, t)) return false;
        Conn c;
        if (!c.Open(t)) return false;
        uint8_t one[2] = {};
        const Resp r = c.Get(t.path, false, true, 0, 1, one, 1, nullptr, nullptr);
        out.status = r.status;
        if (r.status >= 300 && r.status < 400 && !r.location.empty())
        {
            cur = r.location;
            continue;
        }
        if (r.status == 206)
        {
            uint64_t s = 0, e = 0, tot = 0;
            std::string cr;
            for (wchar_t ch : r.contentRange) cr.push_back(static_cast<char>(ch));
            if (!ud::ParseContentRange(cr, s, e, tot) || tot == 0) return false;
            out.finalUrl = cur; out.size = tot; out.rangeOk = true;
            Log(opt, "更新の取得先を決めました（Range 対応、" + std::to_string(tot) + " バイト、リダイレクト " + std::to_string(hop) + " 回）");
            return true;
        }
        if (r.status == 200)
        {
            out.finalUrl = cur; out.size = r.contentLength; out.rangeOk = false;
            return true;
        }
        return false;
    }
    return false;
}

bool FetchRange(const Remote& r, uint64_t offset, uint64_t length, std::vector<uint8_t>& out, std::string& err)
{
    Target t;
    if (!Crack(r.finalUrl, t)) { err = "URL が不正です"; return false; }
    Conn c;
    if (!c.Open(t)) { err = "接続できませんでした"; return false; }
    out.assign(static_cast<size_t>(length), 0);
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        const ChunkOutcome o = GetChunk(c, t, r.autoRedirect, offset, length, r.size, out.data(), nullptr, nullptr, err);
        if (o == ChunkOutcome::Ok) return true;
        if (o == ChunkOutcome::RangeUnsupported) return false;
        c.Open(t);
        Sleep(200u * static_cast<DWORD>(attempt + 1));
    }
    return false;
}

// ---------------------------------------------------------------- DownloadParallel
namespace
{
bool WriteAt(HANDLE h, uint64_t offset, const uint8_t* p, uint64_t len)
{
    LARGE_INTEGER li;
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
    while (len > 0)
    {
        const DWORD n = static_cast<DWORD>(std::min<uint64_t>(len, 1u << 24));
        DWORD w = 0;
        if (!WriteFile(h, p, n, &w, nullptr) || w == 0) return false;
        p += w; len -= w;
    }
    return true;
}

std::string ReadAllText(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
} // namespace

DownloadResult DownloadParallel(const Remote& r, const fs::path& dest, const std::string& resumeKey, const Options& opt)
{
    DownloadResult res;
    if (!r.rangeOk || r.size == 0) { res.rangeUnsupported = true; res.err = "Range に対応していません"; return res; }
    Target t;
    if (!Crack(r.finalUrl, t)) { res.err = "URL が不正です"; return res; }

    std::error_code ec;
    fs::create_directories(dest.parent_path(), ec);
    const fs::path part = fs::path(dest.native() + L".part");
    const fs::path statePath = fs::path(dest.native() + L".part.state");
    const uint64_t chunk = std::max<uint64_t>(opt.chunkBytes, 256 * 1024);

    ud::ChunkProgress prog(r.size, chunk);
    bool resumed = false;
    {
        const auto sz = fs::is_regular_file(part, ec) ? fs::file_size(part, ec) : 0;
        ud::ChunkProgress saved;
        if (!ec && sz == r.size && ud::ChunkProgress::Parse(ReadAllText(statePath), resumeKey, r.size, chunk, saved))
        {
            prog = std::move(saved);
            resumed = true;
        }
    }
    if (!resumed)
    {
        fs::remove(statePath, ec);
        HANDLE h = CreateFileW(part.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) { res.err = "保存先を作れません（winerr=" + std::to_string(GetLastError()) + "）"; return res; }
        LARGE_INTEGER li; li.QuadPart = static_cast<LONGLONG>(r.size);
        const bool okAlloc = SetFilePointerEx(h, li, nullptr, FILE_BEGIN) && SetEndOfFile(h);
        CloseHandle(h);
        if (!okAlloc) { res.err = "保存先の空き容量が足りません"; return res; }
    }
    res.resumedBytes = prog.DoneBytes();
    if (resumed) Log(opt, "前回の続きから取得します（" + std::to_string(res.resumedBytes) + " / " + std::to_string(r.size) + " バイト済み）");

    const std::vector<size_t> pending = prog.Pending();
    std::atomic<size_t> next{0};
    std::atomic<uint64_t> received{0};
    std::atomic<bool> stop{false}, rangeBad{false}, failed{false};
    std::atomic<int> alive{0};
    std::mutex mu;
    std::string firstErr;
    int sinceSave = 0;

    auto saveState = [&] { std::ofstream f(statePath, std::ios::binary | std::ios::trunc); f << prog.Serialize(resumeKey); };

    auto worker = [&] {
        Conn conn;
        std::vector<uint8_t> buf(static_cast<size_t>(chunk));
        HANDLE h = CreateFileW(part.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
        {
            std::lock_guard<std::mutex> lk(mu);
            if (firstErr.empty()) firstErr = "保存先を開けません";
            failed = true; stop = true;
            --alive;
            return;
        }
        for (;;)
        {
            if (stop.load()) break;
            const size_t k = next.fetch_add(1);
            if (k >= pending.size()) break;
            const size_t idx = pending[k];
            const ud::ByteRange br = prog.RangeOf(idx);
            bool done = false;
            std::string err;
            for (int attempt = 0; attempt < 4 && !stop.load(); ++attempt)
            {
                if (!conn.IsOpen() && !conn.Open(t)) { err = "接続できませんでした"; Sleep(300u * static_cast<DWORD>(attempt + 1)); continue; }
                std::atomic<uint64_t> got{0};
                const ChunkOutcome o = GetChunk(conn, t, r.autoRedirect, br.offset, br.length, r.size, buf.data(), &got, &stop, err);
                if (o == ChunkOutcome::Ok) { received.fetch_add(got.load()); done = true; break; }
                if (o == ChunkOutcome::RangeUnsupported) { rangeBad = true; stop = true; break; }
                conn.Close();
                Sleep(300u * static_cast<DWORD>(attempt + 1));
            }
            if (!done)
            {
                if (!rangeBad.load() && !stop.load())
                {
                    std::lock_guard<std::mutex> lk(mu);
                    if (firstErr.empty()) firstErr = err.empty() ? "取得に失敗しました" : err;
                    failed = true; stop = true;
                }
                break;
            }
            if (!WriteAt(h, br.offset, buf.data(), br.length))
            {
                std::lock_guard<std::mutex> lk(mu);
                if (firstErr.empty()) firstErr = "ファイルへ書けません（ディスクの空き容量を確認してください）";
                failed = true; stop = true;
                break;
            }
            std::lock_guard<std::mutex> lk(mu);
            prog.MarkDone(idx);
            if (++sinceSave >= 8) { sinceSave = 0; saveState(); }
        }
        CloseHandle(h);
        --alive;
    };

    const int n = std::max(1, std::min<int>(opt.connections, static_cast<int>(pending.size())));
    std::vector<std::thread> threads;
    alive = n;
    for (int i = 0; i < n; ++i) threads.emplace_back(worker);
    while (alive.load() > 0)
    {
        Sleep(50);
        if (opt.progress) opt.progress(std::min<uint64_t>(r.size, res.resumedBytes + received.load()), r.size);
        if (opt.cancelled && opt.cancelled()) { res.cancelled = true; stop = true; }
    }
    for (auto& th : threads) th.join();
    {
        std::lock_guard<std::mutex> lk(mu);
        saveState();
    }
    if (opt.progress) opt.progress(std::min<uint64_t>(r.size, res.resumedBytes + received.load()), r.size);

    if (rangeBad.load()) { res.rangeUnsupported = true; res.err = "サーバーが Range に対応していません"; return res; }
    if (res.cancelled) { res.err = "中止しました"; return res; }
    if (failed.load() || !prog.AllDone()) { res.err = firstErr.empty() ? "ダウンロードに失敗しました" : firstErr; return res; }

    fs::remove(statePath, ec);
    if (!MoveFileExW(part.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING)) { res.err = "ダウンロードしたファイルを確定できません"; return res; }
    res.ok = true;
    return res;
}

// ---------------------------------------------------------------- 差分
DeltaPlan PlanDelta(const Remote& r, const std::vector<ud::FileEntry>& need)
{
    DeltaPlan plan;
    if (!r.rangeOk || r.size < 22) { plan.err = "Range に対応していません"; return plan; }
    const uint64_t tailLen = std::min<uint64_t>(r.size, 128 * 1024);
    std::vector<uint8_t> tail;
    if (!FetchRange(r, r.size - tailLen, tailLen, tail, plan.err)) return plan;
    ud::EocdInfo eo;
    if (!ud::FindEocd(tail.data(), tail.size(), eo)) { plan.err = "zip の末尾を読めません"; return plan; }
    if (eo.cdOffset + eo.cdSize > r.size) { plan.err = "zip の中央ディレクトリの位置が不正です"; return plan; }
    std::vector<uint8_t> cd;
    if (eo.cdOffset >= r.size - tailLen) cd.assign(tail.begin() + static_cast<ptrdiff_t>(eo.cdOffset - (r.size - tailLen)),
                                                   tail.begin() + static_cast<ptrdiff_t>(eo.cdOffset - (r.size - tailLen) + eo.cdSize));
    else if (!FetchRange(r, eo.cdOffset, eo.cdSize, cd, plan.err)) return plan;
    std::vector<ud::ZipEntry> all;
    if (!ud::ParseCentralDirectory(cd.data(), cd.size(), eo.count, all, plan.err)) return plan;
    std::unordered_map<std::string, size_t> byName;
    for (size_t i = 0; i < all.size(); ++i) byName[all[i].name] = i;

    std::vector<ud::ByteRange> ranges;
    for (const ud::FileEntry& f : need)
    {
        const auto it = byName.find(f.path);
        if (it == byName.end()) { plan.err = "zip に一覧のファイルがありません: " + f.path; return plan; }
        const ud::ZipEntry& z = all[it->second];
        if (z.size != f.size || (z.method != 0 && z.method != 8) || (z.flags & 1)) { plan.err = "zip と一覧が合いません: " + f.path; return plan; }
        plan.entries.push_back(z);
        ranges.push_back(ud::EntryFetchRange(z, r.size));
    }
    for (const auto& g : ud::CoalesceRanges(ranges, 32 * 1024, 8ull << 20)) plan.fetchBytes += g.range.length;
    plan.ok = true;
    return plan;
}

DeltaResult FetchDeltaFiles(const Remote& r, const DeltaPlan& plan, const std::vector<ud::FileEntry>& need, const fs::path& stageDir,
                            const Options& opt)
{
    DeltaResult res;
    if (!plan.ok || plan.entries.size() != need.size()) { res.err = "計画が不正です"; return res; }
    Target t;
    if (!Crack(r.finalUrl, t)) { res.err = "URL が不正です"; return res; }

    std::vector<ud::ByteRange> ranges;
    for (const auto& z : plan.entries) ranges.push_back(ud::EntryFetchRange(z, r.size));
    const std::vector<ud::RangeGroup> groups = ud::CoalesceRanges(ranges, 32 * 1024, 8ull << 20);

    struct Group
    {
        std::mutex           m;
        std::vector<uint8_t> buf;
        std::atomic<int>     remaining{0};
    };
    struct Task { size_t g; uint64_t off, len; };
    std::vector<std::unique_ptr<Group>> gs;
    std::vector<Task> tasks;
    const uint64_t chunk = std::max<uint64_t>(opt.chunkBytes, 256 * 1024);
    for (size_t gi = 0; gi < groups.size(); ++gi)
    {
        gs.push_back(std::make_unique<Group>());
        const size_t before = tasks.size();
        for (const ud::ByteRange& c : ud::PlanChunks(groups[gi].range.length, chunk))
            tasks.push_back({gi, groups[gi].range.offset + c.offset, c.length});
        gs.back()->remaining = static_cast<int>(tasks.size() - before);
    }
    res.totalBytes = 0;
    for (const auto& g : groups) res.totalBytes += g.range.length;

    std::atomic<size_t> next{0};
    std::atomic<uint64_t> received{0};
    std::atomic<bool> stop{false}, failed{false};
    std::atomic<int> alive{0};
    std::mutex mu;
    std::string firstErr;
    auto fail = [&](const std::string& e) {
        std::lock_guard<std::mutex> lk(mu);
        if (firstErr.empty()) firstErr = e;
        failed = true; stop = true;
    };

    auto processGroup = [&](size_t gi) {
        Group& g = *gs[gi];
        for (size_t mi : groups[gi].members)
        {
            const ud::ByteRange& er = ranges[mi];
            const ud::FileEntry& f = need[mi];
            std::vector<uint8_t> data;
            std::string err;
            if (!ud::ExtractEntry(plan.entries[mi], g.buf.data() + (er.offset - groups[gi].range.offset), static_cast<size_t>(er.length), data, err))
            {
                fail(f.path + ": " + err);
                return;
            }
            if (data.size() != f.size || ud::Sha256Hex(data.data(), data.size()) != f.sha256)
            {
                fail(f.path + ": 展開した内容が一覧の sha256 と合いません");
                return;
            }
            const fs::path out = stageDir / fs::path(std::u8string(f.path.begin(), f.path.end()));
            std::error_code ec;
            fs::create_directories(out.parent_path(), ec);
            std::ofstream of(out, std::ios::binary | std::ios::trunc);
            of.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
            of.close();
            if (!of) { fail(f.path + ": 書き出せません（ディスクの空き容量を確認してください）"); return; }
        }
        std::vector<uint8_t>().swap(g.buf);
    };

    auto worker = [&] {
        Conn conn;
        for (;;)
        {
            if (stop.load()) break;
            const size_t k = next.fetch_add(1);
            if (k >= tasks.size()) break;
            const Task& tk = tasks[k];
            Group& g = *gs[tk.g];
            {
                std::lock_guard<std::mutex> lk(g.m);
                if (g.buf.empty()) g.buf.assign(static_cast<size_t>(groups[tk.g].range.length), 0);
            }
            bool done = false;
            std::string err;
            for (int attempt = 0; attempt < 4 && !stop.load(); ++attempt)
            {
                if (!conn.IsOpen() && !conn.Open(t)) { err = "接続できませんでした"; Sleep(300u * static_cast<DWORD>(attempt + 1)); continue; }
                std::atomic<uint64_t> got{0};
                const ChunkOutcome o = GetChunk(conn, t, r.autoRedirect, tk.off, tk.len, r.size,
                                                g.buf.data() + (tk.off - groups[tk.g].range.offset), &got, &stop, err);
                if (o == ChunkOutcome::Ok) { received.fetch_add(got.load()); done = true; break; }
                conn.Close();
                if (o == ChunkOutcome::RangeUnsupported) break;
                Sleep(300u * static_cast<DWORD>(attempt + 1));
            }
            if (!done) { if (!stop.load()) fail(err.empty() ? "取得に失敗しました" : err); break; }
            if (g.remaining.fetch_sub(1) == 1) processGroup(tk.g);
        }
        --alive;
    };

    const int n = std::max(1, std::min<int>(opt.connections, static_cast<int>(tasks.size())));
    std::vector<std::thread> threads;
    alive = n;
    for (int i = 0; i < n; ++i) threads.emplace_back(worker);
    while (alive.load() > 0)
    {
        Sleep(50);
        if (opt.progress) opt.progress(std::min<uint64_t>(res.totalBytes, received.load()), res.totalBytes);
        if (opt.cancelled && opt.cancelled()) { res.cancelled = true; stop = true; }
    }
    for (auto& th : threads) th.join();
    if (opt.progress) opt.progress(std::min<uint64_t>(res.totalBytes, received.load()), res.totalBytes);
    res.downloadedBytes = received.load();
    if (res.cancelled) { res.err = "中止しました"; return res; }
    if (failed.load()) { res.err = firstErr; return res; }
    res.ok = true;
    return res;
}

} // namespace dx12e::updatefetch
