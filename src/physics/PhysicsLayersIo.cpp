#include "physics/PhysicsLayersIo.h"

#include <filesystem>
#include <fstream>
#include <iterator>

#include "core/AtomicFile.h"
#include "core/AtomicFileJson.h"
#include "core/Logger.h"
#include "core/vfs/Vfs.h"

#pragma warning(push)
#pragma warning(disable: 4189 4456 4458 4267 4996)
#include <nlohmann/json.hpp>
#pragma warning(pop)

namespace dx12e::physlayers
{
using json = nlohmann::json;

bool ParseLayersJson(const std::string& text, LayerTable& out, std::vector<std::string>* warnings)
{
    json j;
    try { j = json::parse(text); }
    catch (const std::exception& e)
    {
        if (warnings) warnings->push_back(std::string("physics_layers.json を読めません: ") + e.what());
        return false;
    }
    if (!j.is_object())
    {
        if (warnings) warnings->push_back("physics_layers.json の最上位がオブジェクトではありません");
        return false;
    }

    LayerTable t;   // 既定から始める。書かれているものだけ上書き
    if (auto it = j.find("layers"); it != j.end())
    {
        if (it->is_array())
        {
            for (int i = 0; i < kLayerCount; ++i) t.SetName(i, std::string());
            for (size_t i = 0; i < it->size() && i < static_cast<size_t>(kLayerCount); ++i)
            {
                const json& v = (*it)[i];
                if (v.is_string()) t.SetName(static_cast<int>(i), v.get<std::string>());
                else if (warnings) warnings->push_back("layers[" + std::to_string(i) + "] が文字列ではありません");
            }
        }
        else if (warnings) warnings->push_back("layers が配列ではありません");
    }
    if (auto it = j.find("noCollide"); it != j.end())
    {
        if (it->is_array())
        {
            for (const json& p : *it)
            {
                if (p.is_array() && p.size() == 2 && p[0].is_number_integer() && p[1].is_number_integer())
                {
                    const int a = p[0].get<int>(), b = p[1].get<int>();
                    if (ValidLayer(a) && ValidLayer(b)) { t.SetCollides(a, b, false); continue; }
                }
                if (warnings) warnings->push_back("noCollide の組が不正です（0〜31 の整数 2 つ）");
            }
        }
        else if (warnings) warnings->push_back("noCollide が配列ではありません");
    }
    out = t;
    return true;
}

std::string SerializeLayersJson(const LayerTable& t)
{
    json j;
    j["version"] = 1;
    json names = json::array();
    for (int i = 0; i < kLayerCount; ++i) names.push_back(t.Name(i));
    j["layers"] = std::move(names);
    json pairs = json::array();
    for (int a = 0; a < kLayerCount; ++a)
        for (int b = a; b < kLayerCount; ++b)
            if (!t.Collides(a, b)) pairs.push_back(json::array({a, b}));
    j["noCollide"] = std::move(pairs);
    return j.dump(2) + "\n";
}

bool LoadLayersFile(const std::string& assetsDir, LayerTable& out, std::string* error)
{
    std::string text;
    bool found = false;
    const std::vector<std::uint8_t> bytes = vfs::ReadAsset("physics_layers.json");
    if (!bytes.empty()) { text.assign(bytes.begin(), bytes.end()); found = true; }
    else if (!assetsDir.empty())
    {
        std::error_code ec;
        const std::filesystem::path p = std::filesystem::path(assetsDir) / "physics_layers.json";
        if (std::filesystem::exists(p, ec))
        {
            std::ifstream f(p, std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
            found = true;
        }
    }
    if (!found) { out.Reset(); out.Touch(); return true; }
    std::vector<std::string> warnings;
    LayerTable t;
    if (!ParseLayersJson(text, t, &warnings))
    {
        if (error && !warnings.empty()) *error = warnings.front();
        return false;
    }
    for (const auto& w : warnings) Logger::Warn("physics_layers.json: {}", w);
    const uint32_t rev = out.Revision();
    out = t;
    while (out.Revision() <= rev) out.Touch();
    return true;
}

bool SaveLayersFile(const std::string& assetsDir, const LayerTable& t, std::string* error)
{
    const std::filesystem::path p = std::filesystem::path(assetsDir) / "physics_layers.json";
    std::error_code ec;
    if (t.IsDefault() && !std::filesystem::exists(p, ec)) return true;
    const auto wr = atomicfile::WriteFile(p, SerializeLayersJson(t), atomicfile::JsonVerifier());
    if (!wr)
    {
        if (error) *error = wr.error;
        return false;
    }
    return true;
}

} // namespace dx12e::physlayers
