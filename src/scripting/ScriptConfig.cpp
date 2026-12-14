#include "scripting/ScriptConfig.h"
#include "core/DataDoc.h"

#include "core/AssetRelPath.h"

#include <nlohmann/json.hpp>

namespace dx12e
{

bool ParseScriptingConfig(const std::string& jsonText, ScriptingConfig& out, std::string& err)
{
    out = ScriptingConfig{};
    err.clear();

    const nlohmann::json root = dx12e::datadoc::Parse(jsonText, /*allow_exceptions*/ false);
    if (root.is_discarded() || !root.is_object())
    {
        err = "scripting.json が JSON のオブジェクトとして読めない";
        return false;
    }
    const nlohmann::json* sc = &root;
    if (const auto it = root.find("scripting"); it != root.end() && it->is_object()) sc = &*it;

    bool ok = true;
    if (const auto it = sc->find("hotReload"); it != sc->end())
    {
        if (it->is_string() && it->get<std::string>() == "preserve")      out.hotReloadPreserve = true;
        else if (it->is_string() && it->get<std::string>() == "restart")  out.hotReloadPreserve = false;
        else
        {
            err += "hotReload は \"preserve\" か \"restart\"（restart として扱う）。";
            ok = false;
        }
    }
    if (const auto it = sc->find("modulePaths"); it != sc->end())
    {
        if (!it->is_array())
        {
            err += "modulePaths は文字列の配列。";
            ok = false;
        }
        else
        {
            for (const auto& v : *it)
            {
                std::string norm;
                if (!v.is_string() || ValidateAssetRelPath(v.get<std::string>(), &norm, /*strict*/ true) != AssetRelPathError::None)
                {
                    err += "modulePaths に使えない項目を飛ばした。";
                    ok = false;
                    continue;
                }
                if (norm.empty()) continue;
                if (out.modulePaths.size() >= kMaxModulePaths)
                {
                    err += "modulePaths は最大 " + std::to_string(kMaxModulePaths) + " 件（残りを飛ばした）。";
                    ok = false;
                    break;
                }
                if (norm.back() != '/') norm.push_back('/');
                out.modulePaths.push_back(std::move(norm));
            }
        }
    }
    return ok;
}

} // namespace dx12e
