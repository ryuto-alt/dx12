#include "resource/AssetPrefetch.h"

#include "core/Logger.h"
#include "core/PathResolver.h"
#include "core/vfs/Vfs.h"
#include "resource/ModelLoader.h"
#include "resource/TextureLoader.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <nlohmann/json.hpp>

namespace dx12e::prefetch
{

namespace
{

using Clock = std::chrono::steady_clock;

struct Job
{
    std::string   path;            // Scene::Spawn に渡る絶対パス（そのまま）
    std::atomic<int> state{0};     // 0 未着手 / 1 作業中 / 2 完了 / 3 引き取り済み・または本体が自分で読むので飛ばす
    ImportedScene result;
};

struct State
{
    std::mutex              m;
    std::condition_variable cv;
    std::vector<std::unique_ptr<Job>> jobs;
    std::unordered_map<std::string, size_t> index;   // 正規化したパス → jobs の添字
    std::vector<std::thread> threads;
    size_t next        = 0;     // 次に着手する添字
    size_t consumedEnd = 0;     // 本体が引き取り / 飛ばした添字の最大 + 1
    bool   stop        = false;
    bool   active      = false;
    std::unordered_set<std::string> claimedRefs;     // 先に読み始めた外部ファイル（テクスチャ・bin）
    // 計測
    std::atomic<int>    imported{0}, taken{0}, skipped{0}, waits{0};
    std::atomic<long long> waitUs{0};
    Clock::time_point   t0;
};

State g_s;
std::function<bool(const std::string&)> g_modelCachedQuery;   // SetModelCachedQuery

constexpr size_t kWindow = 48;                    // 本体が使った位置より先を読む個数の上限
constexpr size_t kMaxPrefetchBytes = 768ull << 20; // 先読みキャッシュの上限（超えたら本体が消費するまで待つ）

std::string LowerSlash(std::string s)
{
    for (char& c : s)
    {
        if (c == '\\') c = '/';
        else c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

// 絶対パス → assets からの相対パス（小文字・スラッシュ）。assets の外なら空。
std::string RelFromAbs(const std::string& abs)
{
    const std::string a = LowerSlash(abs);
    const std::string base = LowerSlash(PathResolver::AssetsDir());
    if (!base.empty() && a.size() > base.size() && a.compare(0, base.size(), base) == 0) return a.substr(base.size());
    return {};
}

std::string PercentDecode(const std::string& s)
{
    std::string o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] == '%' && i + 2 < s.size() + 0 && std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(s[i + 2])))
        {
            o.push_back(static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16)));
            i += 2;
        }
        else o.push_back(s[i]);
    }
    return o;
}

// glb が外部ファイルとして参照する画像 / バッファ（assets からの相対パス）。
std::vector<std::string> GlbExternalRefs(const std::vector<uint8_t>& b, const std::string& rel)
{
    std::vector<std::string> out;
    if (b.size() < 20 || std::memcmp(b.data(), "glTF", 4) != 0) return out;
    uint32_t n = 0;
    std::memcpy(&n, b.data() + 12, 4);
    if (20 + static_cast<size_t>(n) > b.size()) return out;
    nlohmann::json js = nlohmann::json::parse(b.data() + 20, b.data() + 20 + n, nullptr, false);
    if (!js.is_object()) return out;
    std::string dir = rel;
    const size_t slash = dir.find_last_of('/');
    dir = (slash == std::string::npos) ? std::string() : dir.substr(0, slash + 1);
    for (const char* key : { "images", "buffers" })
    {
        auto it = js.find(key);
        if (it == js.end() || !it->is_array()) continue;
        for (const auto& e : *it)
        {
            if (!e.is_object()) continue;
            auto u = e.find("uri");
            if (u == e.end() || !u->is_string()) continue;
            const std::string uri = u->get<std::string>();
            if (uri.empty() || uri.rfind("data:", 0) == 0) continue;
            out.push_back(dir + LowerSlash(PercentDecode(uri)));
        }
    }
    return out;
}

bool EndsWith(const std::string& s, const char* suf)
{
    const size_t n = std::strlen(suf);
    return s.size() >= n && s.compare(s.size() - n, n, suf) == 0;
}

void WaitForRoom()
{
    // キャッシュが大きすぎるときは本体が消費するのを少し待つ（長くは待たない）
    for (int i = 0; i < 200 && vfs::PrefetchBytes() > kMaxPrefetchBytes; ++i)
    {
        { std::lock_guard<std::mutex> lk(g_s.m); if (g_s.stop) return; }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

void ProcessJob(Job& job)
{
    const std::string rel = RelFromAbs(job.path);
    const std::string lower = LowerSlash(job.path);
    if (!rel.empty() && EndsWith(lower, ".glb"))
    {
        std::vector<uint8_t> bytes = vfs::ReadAssetNoPrefetch(rel);
        if (!bytes.empty())
        {
            for (const std::string& ref : GlbExternalRefs(bytes, rel))
            {
                {
                    std::lock_guard<std::mutex> lk(g_s.m);
                    if (g_s.stop) break;
                    if (!g_s.claimedRefs.insert(ref).second) continue;   // 別のスレッドが読んだ / 読んでいる
                }
                WaitForRoom();
                std::vector<uint8_t> b = vfs::ReadAssetNoPrefetch(ref);
                if (b.empty()) continue;
                if (EndsWith(ref, ".dds")) TextureLoader::PrefetchAnalysis(b.data(), b.size());
                vfs::PrefetchPut(ref, std::move(b), 1);
            }
            // glb 本体: Assimp が開く（CanRead + 読み込みで最大 2 回）+ 本体の ParseGltfShading の 1 回
            vfs::PrefetchPut(rel, std::move(bytes), 4);
        }
    }
    ModelLoader::PrefetchImport(std::filesystem::path(job.path), job.result);
}

void WorkerMain()
{
    for (;;)
    {
        Job* job = nullptr;
        {
            std::unique_lock<std::mutex> lk(g_s.m);
            g_s.cv.wait(lk, [] { return g_s.stop || g_s.next >= g_s.jobs.size() || g_s.next < g_s.consumedEnd + kWindow; });
            if (g_s.stop || g_s.next >= g_s.jobs.size()) return;
            Job& j = *g_s.jobs[g_s.next++];
            int expect = 0;
            if (!j.state.compare_exchange_strong(expect, 1)) continue;   // 本体が自分で読むと決めた
            job = &j;
        }
        try { ProcessJob(*job); }
        catch (...) { job->result = ImportedScene{}; }
        {
            std::lock_guard<std::mutex> lk(g_s.m);
            job->state.store(2);
            g_s.imported.fetch_add(job->result.scene ? 1 : 0);
        }
        g_s.cv.notify_all();
    }
}

} // namespace

void SetModelCachedQuery(std::function<bool(const std::string&)> query)
{
    g_modelCachedQuery = std::move(query);
}

void BeginScene(const std::vector<std::string>& modelAbsPaths)
{
    if (!vfs::InGameMode() || modelAbsPaths.empty()) return;
    EndScene();
    // 読み込み済みのモデルは先読みしない（warm の切替で全部が無駄になる）。重複の除去は下のループが行う。
    std::vector<std::string> wanted;
    if (g_modelCachedQuery)
    {
        wanted.reserve(modelAbsPaths.size());
        std::unordered_set<std::string> seenCached;
        for (const std::string& p : modelAbsPaths)
        {
            if (seenCached.count(p)) continue;
            if (g_modelCachedQuery(p)) { seenCached.insert(p); continue; }
            wanted.push_back(p);
        }
        if (wanted.empty()) return;
    }
    const std::vector<std::string>& paths = g_modelCachedQuery ? wanted : modelAbsPaths;
    {
        std::lock_guard<std::mutex> lk(g_s.m);
        g_s.jobs.clear();
        g_s.index.clear();
        g_s.claimedRefs.clear();
        g_s.next = g_s.consumedEnd = 0;
        g_s.stop = false;
        g_s.imported = g_s.taken = g_s.skipped = g_s.waits = 0;
        g_s.waitUs = 0;
        for (const std::string& p : paths)
        {
            const std::string key = LowerSlash(p);
            if (key.empty() || key.rfind("__primitive_", 0) == 0 || EndsWith(key, ".vgeo")) continue;
            if (!g_s.index.emplace(key, g_s.jobs.size()).second) continue;
            auto j = std::make_unique<Job>();
            j->path = p;
            g_s.jobs.push_back(std::move(j));
        }
        if (g_s.jobs.empty()) return;
        g_s.active = true;
        g_s.t0 = Clock::now();
    }
    const unsigned hc = std::max(2u, std::thread::hardware_concurrency());
    const unsigned n  = std::clamp(hc > 2 ? hc - 2 : 2u, 2u, 8u);
    for (unsigned i = 0; i < n; ++i) g_s.threads.emplace_back(WorkerMain);
    Logger::Info("起動の先読み: モデル {} 個を {} スレッドで先回りして読み込みます", g_s.jobs.size(), n);
}

bool TakeImported(const std::string& modelAbsPath, unsigned int flags, ImportedScene& out)
{
    if (!g_s.active) return false;
    const std::string key = LowerSlash(modelAbsPath);
    std::unique_lock<std::mutex> lk(g_s.m);
    auto it = g_s.index.find(key);
    if (it == g_s.index.end()) return false;
    const size_t idx = it->second;
    Job& j = *g_s.jobs[idx];
    g_s.consumedEnd = std::max(g_s.consumedEnd, idx + 1);
    g_s.cv.notify_all();

    int st = j.state.load();
    if (st == 0)
    {
        int expect = 0;
        if (j.state.compare_exchange_strong(expect, 3)) { g_s.skipped.fetch_add(1); return false; }
        st = j.state.load();
    }
    if (st == 1)
    {
        const auto t0 = Clock::now();
        g_s.cv.wait(lk, [&] { return j.state.load() != 1; });
        g_s.waits.fetch_add(1);
        g_s.waitUs.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count());
        st = j.state.load();
    }
    if (st != 2 || !j.result.scene) { j.state.store(3); return false; }
    if (j.result.flags != flags) { j.state.store(3); j.result = ImportedScene{}; return false; }
    out = std::move(j.result);
    j.result = ImportedScene{};
    j.state.store(3);
    g_s.taken.fetch_add(1);
    return true;
}

void EndScene()
{
    std::vector<std::thread> ths;
    {
        std::lock_guard<std::mutex> lk(g_s.m);
        if (!g_s.active && g_s.threads.empty()) return;
        g_s.stop = true;
        ths.swap(g_s.threads);
    }
    g_s.cv.notify_all();
    for (auto& t : ths) if (t.joinable()) t.join();
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - g_s.t0).count();
    {
        std::lock_guard<std::mutex> lk(g_s.m);
        Logger::Info("起動の先読み: 終了（{:.0f} ms）。解析済みを引き継いだ {} / 先読みできた {} / 本体が自分で読んだ {} / 待った {} 回（計 {:.0f} ms）",
                     ms, g_s.taken.load(), g_s.imported.load(), g_s.skipped.load(), g_s.waits.load(),
                     static_cast<double>(g_s.waitUs.load()) / 1000.0);
        g_s.jobs.clear();   // 引き取られなかった解析結果もここで解放される
        g_s.index.clear();
        g_s.claimedRefs.clear();
        g_s.active = false;
    }
    vfs::PrefetchClear();
    TextureLoader::ClearPrefetchedAnalysis();
}

bool IsActive() { return g_s.active; }

} // namespace dx12e::prefetch
