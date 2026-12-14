#include "core/save/PlayerFiles.h"

#include "core/AtomicFile.h"
#include "core/save/UserData.h"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>

namespace dx12e::save
{
using json = nlohmann::json;

namespace
{
template <class T> void Put(std::string& out, T v) { out.append(reinterpret_cast<const char*>(&v), sizeof(v)); }
void PutStr(std::string& out, const std::string& s) { Put<uint32_t>(out, static_cast<uint32_t>(s.size())); out.append(s); }

template <class T> bool Get(std::string_view in, size_t& pos, T& v)
{
    if (in.size() - pos < sizeof(T)) return false;
    std::memcpy(&v, in.data() + pos, sizeof(T));
    pos += sizeof(T);
    return true;
}
bool GetStr(std::string_view in, size_t& pos, std::string& s)
{
    uint32_t n = 0;
    if (!Get(in, pos, n) || in.size() - pos < n) return false;
    s.assign(in.data() + pos, n);
    pos += n;
    return true;
}

uint32_t Fnv1a(std::string_view s)
{
    uint32_t h = 2166136261u;
    for (unsigned char c : s) { h ^= c; h *= 16777619u; }
    return h;
}

void Seal(std::string& out) { Put<uint32_t>(out, Fnv1a(out)); }

// 先頭 4 バイトが magic、末尾 4 バイトが FNV。中身の範囲 [8, size-4) を返す
bool Unseal(std::string_view bytes, const char magic[4], std::string_view& payload)
{
    if (bytes.size() < 8 + 4 + 4 || std::memcmp(bytes.data(), magic, 4) != 0) return false;
    uint32_t sum = 0;
    std::memcpy(&sum, bytes.data() + bytes.size() - 4, 4);
    if (sum != Fnv1a(bytes.substr(0, bytes.size() - 4))) return false;
    uint16_t ver = 0, flags = 0;
    std::memcpy(&ver, bytes.data() + 4, 2);
    std::memcpy(&flags, bytes.data() + 6, 2);
    if (ver != 1 || flags != 0) return false;
    payload = bytes.substr(8, bytes.size() - 8 - 4);
    return true;
}

bool ReadAll(const std::filesystem::path& p, std::string& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool WriteAtomic(const std::filesystem::path& p, const std::string& bytes, std::string* err)
{
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    const atomicfile::Result r = atomicfile::WriteFile(p, bytes);
    if (!r.ok && err) *err = r.error;
    return r.ok;
}

bool RenameToMigrated(const std::filesystem::path& legacy)
{
    const std::filesystem::path to = legacy.wstring() + L".migrated";
    return MoveFileExW(legacy.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}
} // namespace

std::filesystem::path SettingsBinPath() { return UserDataDir() / L"settings.bin"; }
std::filesystem::path InputBinPath()    { return UserDataDir() / L"input.bin"; }

std::string EncodeSettings(const std::map<std::string, double>& values)
{
    std::string out("UNST");
    Put<uint16_t>(out, 1);
    Put<uint16_t>(out, 0);
    Put<uint32_t>(out, static_cast<uint32_t>(values.size()));
    for (const auto& [k, v] : values)
    {
        PutStr(out, k);
        out.push_back(1);   // 型 1 = f64
        Put<double>(out, v);
    }
    Seal(out);
    return out;
}

bool DecodeSettings(std::string_view bytes, std::map<std::string, double>& out)
{
    std::string_view pl;
    if (!Unseal(bytes, "UNST", pl) || pl.size() < 4) return false;
    size_t pos = 0;
    uint32_t n = 0;
    if (!Get(pl, pos, n) || static_cast<uint64_t>(n) * 13 > pl.size() - pos) return false;   // 1 件 >= 4+0+1+8
    std::map<std::string, double> tmp;
    for (uint32_t i = 0; i < n; ++i)
    {
        std::string k;
        uint8_t t = 0;
        double v = 0;
        if (!GetStr(pl, pos, k) || !Get(pl, pos, t) || t != 1 || !Get(pl, pos, v)) return false;
        tmp[std::move(k)] = v;
    }
    if (pos != pl.size()) return false;
    out = std::move(tmp);
    return true;
}

std::string EncodeInputBindings(const json& root)
{
    std::string out("UNIN");
    Put<uint16_t>(out, 1);
    Put<uint16_t>(out, 0);
    uint32_t actions = 0;
    std::string body;
    if (root.is_object())
        for (auto it = root.begin(); it != root.end(); ++it)
        {
            if (!it.value().is_array()) continue;
            std::string list;
            uint32_t n = 0;
            for (const auto& b : it.value())
            {
                if (!b.is_object() || !b.contains("key") || !b["key"].is_number_integer()) continue;
                float c[3] = {1.0f, 0.0f, 0.0f};
                if (b.contains("c") && b["c"].is_array() && b["c"].size() == 3)
                    for (int i = 0; i < 3; ++i) if (b["c"][i].is_number()) c[i] = b["c"][i].get<float>();
                Put<int32_t>(list, b["key"].get<int32_t>());
                for (float f : c) Put<float>(list, f);
                ++n;
            }
            PutStr(body, it.key());
            Put<uint32_t>(body, n);
            body += list;
            ++actions;
        }
    Put<uint32_t>(out, actions);
    out += body;
    Seal(out);
    return out;
}

bool DecodeInputBindings(std::string_view bytes, json& root)
{
    std::string_view pl;
    if (!Unseal(bytes, "UNIN", pl)) return false;
    size_t pos = 0;
    uint32_t actions = 0;
    if (!Get(pl, pos, actions) || static_cast<uint64_t>(actions) * 8 > pl.size() - pos) return false;
    json out = json::object();
    for (uint32_t a = 0; a < actions; ++a)
    {
        std::string name;
        uint32_t n = 0;
        if (!GetStr(pl, pos, name) || !Get(pl, pos, n) || static_cast<uint64_t>(n) * 16 > pl.size() - pos) return false;
        json arr = json::array();
        for (uint32_t i = 0; i < n; ++i)
        {
            int32_t key = 0;
            float c[3];
            if (!Get(pl, pos, key) || !Get(pl, pos, c[0]) || !Get(pl, pos, c[1]) || !Get(pl, pos, c[2])) return false;
            arr.push_back({{"key", key}, {"c", json::array({c[0], c[1], c[2]})}});
        }
        out[std::move(name)] = std::move(arr);
    }
    if (pos != pl.size()) return false;
    root = std::move(out);
    return true;
}

bool WriteSettingsFile(const std::filesystem::path& p, const std::map<std::string, double>& values, std::string* err)
{
    return WriteAtomic(p, EncodeSettings(values), err);
}
bool ReadSettingsFile(const std::filesystem::path& p, std::map<std::string, double>& out)
{
    std::string b;
    return ReadAll(p, b) && DecodeSettings(b, out);
}
bool WriteInputFile(const std::filesystem::path& p, const json& root, std::string* err)
{
    return WriteAtomic(p, EncodeInputBindings(root), err);
}
bool ReadInputFile(const std::filesystem::path& p, json& root)
{
    std::string b;
    return ReadAll(p, b) && DecodeInputBindings(b, root);
}

MigrateResult MigrateLegacySettings(const std::filesystem::path& legacyJson, const std::filesystem::path& bin,
                                    std::map<std::string, double>& out)
{
    std::error_code ec;
    if (std::filesystem::exists(bin, ec) || !std::filesystem::exists(legacyJson, ec)) return MigrateResult::NoLegacy;
    std::map<std::string, double> vals;
    try
    {
        std::ifstream f(legacyJson, std::ios::binary);
        const json j = json::parse(f);
        if (!j.is_object()) return MigrateResult::Failed;
        for (auto& [k, v] : j.items())
            if (v.is_number()) vals[k] = v.get<double>();
    }
    catch (const std::exception&) { return MigrateResult::Failed; }
    out = vals;
    if (!WriteSettingsFile(bin, vals)) return MigrateResult::Failed;
    if (!RenameToMigrated(legacyJson)) return MigrateResult::Failed;
    return MigrateResult::Migrated;
}

MigrateResult MigrateLegacyInput(const std::filesystem::path& legacyJson, const std::filesystem::path& bin, json& root)
{
    std::error_code ec;
    if (std::filesystem::exists(bin, ec) || !std::filesystem::exists(legacyJson, ec)) return MigrateResult::NoLegacy;
    json j;
    try
    {
        std::ifstream f(legacyJson, std::ios::binary);
        j = json::parse(f);
        if (!j.is_object()) return MigrateResult::Failed;
    }
    catch (const std::exception&) { return MigrateResult::Failed; }
    // 新形式を経由して読み戻した値を返す（保存される内容と同じにする）
    const std::string bytes = EncodeInputBindings(j);
    if (!DecodeInputBindings(bytes, root)) return MigrateResult::Failed;
    if (!WriteAtomic(bin, bytes, nullptr)) return MigrateResult::Failed;
    if (!RenameToMigrated(legacyJson)) return MigrateResult::Failed;
    return MigrateResult::Migrated;
}

} // namespace dx12e::save
