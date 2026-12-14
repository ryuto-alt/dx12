#include "core/vfs/Vfs.h"
#include "core/vfs/PakArchive.h"
#include "core/vfs/PakFormat.h"
#include "core/vfs/ShippedSettings.h"
#include "core/PathResolver.h"
#include "core/DataDoc.h"   // __manifest__ はクック済み（UNOB）

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <thread>
#include <optional>
#include <fstream>
#include <cctype>
#include <atomic>
#include <mutex>
#include <unordered_map>

namespace dx12e::vfs
{

namespace
{
std::optional<PakArchive> g_pak;

// ディスクからファイル全体を読む（バイト等価。narrow パス = 既存ローダと同じ）。
std::vector<uint8_t> ReadFileBytes(const std::string& path)
{
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in.is_open())
        return {};
    const std::streamoff size = in.tellg();
    if (size < 0)
        return {};
    std::vector<uint8_t> bytes(static_cast<std::size_t>(size));
    in.seekg(0);
    if (size > 0)
        in.read(reinterpret_cast<char*>(bytes.data()), size);
    return bytes;
}

// プレフィックス比較用に小文字化 + バックスラッシュ -> スラッシュ。
std::string ToLowerSlash(const std::string& s)
{
    std::string r = s;
    for (char& c : r)
    {
        if (c == '\\')
            c = '/';
        else
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return r;
}

// 絶対パス中の "/./" "//" "x/../" を畳む（文字列だけで処理。非 ASCII を含む UTF-8 も壊さない）。
// assimp が "…/assets/models/arch/../tex/a.png" のようなパスで開いてくる場合や、
// "…/assets/../scripts/x.lua" のように AssetsDir の外へ出て BaseDir 側へ戻る参照を、
// プレフィックス判定の前に正規化しておく。先頭の "//"（UNC）と "c:" は保つ。
std::string CollapseDots(const std::string& s)
{
    std::size_t lead = 0;
    while (lead < s.size() && s[lead] == '/') ++lead;
    std::string out(lead > 2 ? 2 : lead, '/');   // 先頭スラッシュ: UNC("//") までは保つ
    const std::size_t floor = out.size();        // これより前は畳まない
    std::size_t depth = 0;                       // 畳める（".." 以外の）セグメント数
    std::size_t pos = lead;
    while (pos <= s.size())
    {
        std::size_t end = s.find('/', pos);
        if (end == std::string::npos) end = s.size();
        const std::string_view seg(s.data() + pos, end - pos);
        if (seg.empty() || seg == ".")
        {
            // 捨てる
        }
        else if (seg == ".." && depth > 0)
        {
            const std::size_t cut = out.find_last_of('/');
            out.erase((cut == std::string::npos || cut < floor) ? floor : cut);
            --depth;
        }
        else
        {
            if (!out.empty() && out.back() != '/') out += '/';
            out.append(seg);
            if (seg != "..") ++depth;
        }
        pos = end + 1;
    }
    return out;
}

std::string WideToUtf8(const std::wstring& w)
{
    if (w.empty())
        return std::string();
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                           nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        s.data(), needed, nullptr, nullptr);
    return s;
}

// 簡易 JSON 抽出（manifest は自前生成で構造既知）。
bool ExtractJsonString(const std::string& json, const std::string& key, std::string& out)
{
    const std::string needle = "\"" + key + "\"";
    std::size_t p = json.find(needle);
    if (p == std::string::npos)
        return false;
    p = json.find(':', p + needle.size());
    if (p == std::string::npos)
        return false;
    p = json.find('"', p + 1);
    if (p == std::string::npos)
        return false;
    ++p;
    std::string v;
    while (p < json.size())
    {
        const char c = json[p];
        if (c == '\\' && p + 1 < json.size())
        {
            const char n = json[p + 1];
            v.push_back(n == 'n' ? '\n' : (n == 't' ? '\t' : n));
            p += 2;
            continue;
        }
        if (c == '"')
            break;
        v.push_back(c);
        ++p;
    }
    out = v;
    return true;
}

bool ExtractJsonInt(const std::string& json, const std::string& key, int& out)
{
    const std::string needle = "\"" + key + "\"";
    std::size_t p = json.find(needle);
    if (p == std::string::npos)
        return false;
    p = json.find(':', p + needle.size());
    if (p == std::string::npos)
        return false;
    ++p;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t'))
        ++p;
    std::size_t start = p;
    if (p < json.size() && (json[p] == '-' || json[p] == '+'))
        ++p;
    bool any = false;
    while (p < json.size() && std::isdigit(static_cast<unsigned char>(json[p])))
    {
        ++p;
        any = true;
    }
    if (!any)
        return false;
    out = std::atoi(json.substr(start, p - start).c_str());
    return true;
}
} // namespace

namespace { std::string g_mountError; }

bool MountPak(const std::string& pakPath)
{
    return MountPak(pakPath, EmbeddedGameSecret());
}

bool MountPak(const std::string& pakPath, const GameSecret& secret)
{
    g_pak.emplace();
    g_mountError.clear();
    if (!g_pak->Mount(pakPath, secret))
    {
        g_mountError = g_pak->Error();
        g_pak.reset();
        return false;
    }
    return true;
}

const std::string& LastMountError() { return g_mountError; }

void Unmount()
{
    g_pak.reset();
}

bool InGameMode()
{
    return g_pak.has_value();
}

namespace
{
// 起動時の先読みキャッシュ（ゲームモードだけ。resource/AssetPrefetch が裏のスレッドで pak を読んで入れ、
// ReadAsset が 1 度だけ引き取る。引き取られなかった分は PrefetchClear で捨てる）。
std::mutex                                        g_prefMutex;
struct PrefEntry { std::vector<uint8_t> bytes; int uses = 1; };
std::unordered_map<std::string, PrefEntry>        g_prefMap;
std::atomic<size_t>                               g_prefCount{0};   // ミスのときに mutex を取らないための目安
std::atomic<size_t>                               g_prefBytes{0};
std::string PrefetchKey(const std::string& rel) { return CollapseDots(ToLowerSlash(rel)); }
}

void PrefetchPut(const std::string& relPath, std::vector<uint8_t>&& bytes, int uses)
{
    if (bytes.empty()) return;
    const size_t n = bytes.size();
    std::lock_guard<std::mutex> lk(g_prefMutex);
    auto [it, inserted] = g_prefMap.emplace(PrefetchKey(relPath), PrefEntry{});
    if (inserted)
    {
        it->second.bytes = std::move(bytes);
        it->second.uses  = uses < 1 ? 1 : uses;
        g_prefCount.fetch_add(1);
        g_prefBytes.fetch_add(n);
    }
}

bool PrefetchContains(const std::string& relPath)
{
    if (g_prefCount.load() == 0) return false;
    std::lock_guard<std::mutex> lk(g_prefMutex);
    return g_prefMap.find(PrefetchKey(relPath)) != g_prefMap.end();
}

size_t PrefetchBytes() { return g_prefBytes.load(); }

void PrefetchClear()
{
    std::lock_guard<std::mutex> lk(g_prefMutex);
    g_prefMap.clear();
    g_prefCount.store(0);
    g_prefBytes.store(0);
}

std::vector<uint8_t> ReadAssetNoPrefetch(const std::string& relPath)
{
    std::vector<uint8_t> out;
    if (g_pak && g_pak->Read(relPath, out)) return out;
    return {};
}

std::vector<uint8_t> ReadAsset(const std::string& relPath)
{
    if (g_pak)
    {
        if (g_prefCount.load() != 0)
        {
            std::lock_guard<std::mutex> lk(g_prefMutex);
            auto it = g_prefMap.find(PrefetchKey(relPath));
            if (it != g_prefMap.end())
            {
                if (it->second.uses > 1)
                {
                    --it->second.uses;
                    return it->second.bytes;   // まだ読まれる予定がある: 写しを返す
                }
                std::vector<uint8_t> out = std::move(it->second.bytes);
                g_prefBytes.fetch_sub(out.size());
                g_prefMap.erase(it);
                g_prefCount.fetch_sub(1);
                return out;
            }
        }
        std::vector<uint8_t> out;
        if (g_pak->Read(relPath, out))
            return out;
        return {};
    }
    // ディスクモード: AssetsDir() + relPath
    return ReadFileBytes(PathResolver::AssetsDir() + relPath);
}

std::vector<uint8_t> ReadEngineAsset(const std::string& relPath)
{
    std::vector<uint8_t> bytes = ReadAsset(relPath);
    if (!bytes.empty() || g_pak) return bytes;   // ゲームでは pak だけ（ディスクの assets は無い）
    const std::string& engineDir = PathResolver::EngineAssetsDir();
    if (engineDir.empty() || engineDir == PathResolver::AssetsDir()) return bytes;
    return ReadFileBytes(engineDir + relPath);
}

std::vector<uint8_t> ReadAssetAbs(const std::string& absPath)
{
    const std::string a    = CollapseDots(ToLowerSlash(absPath));
    const std::string base = ToLowerSlash(PathResolver::AssetsDir());

    if (!base.empty() && a.size() >= base.size() && a.compare(0, base.size(), base) == 0)
    {
        // AssetsDir プレフィックスを剥がして相対キーを復元（hash 側で再 Normalize される）。
        return ReadAsset(a.substr(base.size()));
    }

    // assets/ の外の絶対パス。
    if (g_pak)
    {
        // ゲームモード: BaseDir(=exe フォルダ) 相対のキーで pak を引く。
        // scripts/game.lua や shaders/Foo.cso は assets/ の外に在るが、pak には
        // "scripts/"・"shaders/" プレフィックス付きで封入されている（BuildGame 参照）。
        const std::string root = ToLowerSlash(PathResolver::BaseDir());
        if (!root.empty() && a.size() >= root.size() && a.compare(0, root.size(), root) == 0)
            return ReadAsset(a.substr(root.size()));
        return {}; // ゲームモードで未知のパス
    }
    return ReadFileBytes(absPath); // ディスクモードは生読み（エディタ挙動維持）
}

std::vector<uint8_t> ReadAssetAbs(const std::wstring& absPath)
{
    return ReadAssetAbs(WideToUtf8(absPath));
}

bool Exists(const std::string& relPath)
{
    if (g_pak)
        return g_pak->Has(relPath);
    std::ifstream in(PathResolver::AssetsDir() + relPath, std::ios::binary);
    return in.is_open();
}

bool Size(const std::string& relPath, uint64_t& outSize)
{
    if (g_pak)
        return g_pak->Size(relPath, outSize);
    std::error_code ec;
    const auto sz = std::filesystem::file_size(std::filesystem::path(PathResolver::AssetsDir() + relPath), ec);
    if (ec) return false;
    outSize = static_cast<uint64_t>(sz);
    return true;
}

bool List(const std::string& folder, std::vector<std::string>& out)
{
    out.clear();
    if (g_pak)
        return g_pak->List(folder, out);
    namespace fs = std::filesystem;
    std::string f = Normalize(folder);
    while (!f.empty() && f.back() == '/') f.pop_back();
    const std::string root = PathResolver::AssetsDir();
    std::error_code ec;
    const fs::path dir = fs::path(root) / f;
    if (!fs::is_directory(dir, ec)) return false;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    {
        if (!it->is_regular_file(ec)) continue;
        out.push_back(Normalize(it->path().lexically_relative(root).generic_string()));
    }
    std::sort(out.begin(), out.end());
    return true;
}

bool ReadHandle::IsDone() const
{
    if (!m_job.Valid()) return true;
    return m_job.IsDone();
}

const std::vector<uint8_t>& ReadHandle::Get() const
{
    static const std::vector<uint8_t> kEmpty;
    if (!m_job.Valid()) return kEmpty;
    m_job.Wait();
    if (!m_job.Succeeded()) return kEmpty;   // 失敗・取り消し（JobSystem 停止後）は空
    return m_job.Get();
}

std::vector<uint8_t> ReadHandle::Take()
{
    if (!m_job.Valid()) return {};
    m_job.Wait();
    std::vector<uint8_t> v;
    if (m_job.Succeeded()) v = m_job.Take();
    m_job = {};
    return v;
}

ReadHandle ReadAsync(const std::string& relPath)
{
    // ワーカーで読む。ハンドルの破棄は待たない（JobHandle は共有状態を持つだけ）。
    ReadHandle h;
    h.m_job = jobs::JobSystem::Global().Submit([relPath]() -> std::vector<uint8_t> {
        try { return ReadAsset(relPath); }
        catch (...) { return {}; }
    });
    return h;
}

bool ReadShippedSettings(std::map<std::string, double>& out)
{
    if (!g_pak) return false;
    std::vector<uint8_t> bytes;
    if (!g_pak->Read(kShippedSettingsEntry, bytes) || bytes.empty()) return false;
    return UnpackShippedSettings(bytes, out);
}

std::vector<uint8_t> ReadShippedInputBindings()
{
    if (!g_pak) return {};
    std::vector<uint8_t> bytes;
    if (!g_pak->Read(kShippedInputEntry, bytes)) return {};
    return bytes;
}

bool ExistsAbs(const std::string& absPath)
{
    const std::string a    = CollapseDots(ToLowerSlash(absPath));
    const std::string base = ToLowerSlash(PathResolver::AssetsDir());

    if (!base.empty() && a.size() >= base.size() && a.compare(0, base.size(), base) == 0)
        return Exists(a.substr(base.size()));

    if (g_pak)
    {
        const std::string root = ToLowerSlash(PathResolver::BaseDir());
        if (!root.empty() && a.size() >= root.size() && a.compare(0, root.size(), root) == 0)
            return Exists(a.substr(root.size()));
        return false; // ゲームモードで未知のパス
    }

    std::ifstream in(absPath, std::ios::binary);
    return in.is_open();
}

bool ExistsAbs(const std::wstring& absPath)
{
    return ExistsAbs(WideToUtf8(absPath));
}

bool ReadBootConfig(BootConfig& out)
{
    if (!g_pak)
        return false;
    std::vector<uint8_t> bytes;
    if (!g_pak->Read("__manifest__", bytes) || bytes.empty())
        return false;
    std::string json(bytes.begin(), bytes.end());
    // クック済み（UNOB。ビルドは __manifest__ を JSON テキストのまま出荷しない）なら、JSON テキストへ戻して同じ走査器で読む
    if (datadoc::IsUnob(json))
    {
        nlohmann::json doc;
        if (!datadoc::DecodeUnob(json.data(), json.size(), doc) || !doc.is_object()) return false;
        json = doc.dump();
    }
    ExtractJsonString(json, "title", out.title);
    ExtractJsonString(json, "startScene", out.startScene);
    ExtractJsonInt(json, "windowWidth", out.windowWidth);
    ExtractJsonInt(json, "windowHeight", out.windowHeight);
    ExtractJsonString(json, "uiFont", out.uiFont);
    return true;
}

} // namespace dx12e::vfs
