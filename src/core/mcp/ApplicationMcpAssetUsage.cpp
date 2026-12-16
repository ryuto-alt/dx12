// ===========================================================================
// 参照元と未使用アセット（E2）の MCP: find_asset_users / list_unused_assets。
//   判定はエディタの窓と同じ editor/AssetUsageLogic.h（クックの依存解析と同じ式）。読み取りだけでファイルは触らない。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/mcp/McpRegistrar.h"
#include "core/PathResolver.h"
#include "core/mcp/McpManifestBuild.h"
#include "editor/AssetUsageLogic.h"

namespace dx12e
{
namespace
{
namespace fs = std::filesystem;

std::string TrimSlash(std::string s)
{
    while (!s.empty() && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    return s;
}

assetusage::Index BuildProjectIndex()
{
    std::vector<fs::path> extra;
    const fs::path base = TrimSlash(PathResolver::BaseDir());
    for (const char* n : { "project.json", "settings.json" })
    {
        std::error_code ec;
        if (fs::is_regular_file(base / n, ec)) extra.push_back(base / n);
    }
    return assetusage::Build(fs::path(TrimSlash(PathResolver::AssetsDir())), extra, fs::path(TrimSlash(PathResolver::ScriptsDir())));
}
} // namespace

void McpRegistrar::RegisterAssetUsage(Application& app, McpContext& ctx)
{
    using mcpdata::P;
    namespace McpErr = appdetail::McpErr;
    using appdetail::McpError;
    using json = nlohmann::json;
    (void)ctx;

    McpMeta fu;
    fu.summary  = "アセットを参照しているファイル（シーン・.prefab・.dxmat・.animfsm など）と、シーンならエンティティ名を返す。"
                  "削除・改名の前の影響確認に使う。データに書かれた参照だけ（Lua がパスを組み立てる場合は出ない）";
    fu.keywords = "asset users references 参照元 参照 使われている 影響 削除前";
    fu.category = "asset"; fu.group = "asset"; fu.target = "users";
    fu.effect = McpEffect::Read; fu.timeoutMs = 60000; fu.idempotent = true;
    fu.params = {P("path", "string", true, nullptr, nullptr, nullptr, nullptr, "assets からの相対パス（例 \"models/a.glb\"）")};
    app.McpDefine("find_asset_users", McpMeta(fu), MCP_REG_HANDLER
        {
            const std::string path = params.value("path", std::string());
            if (path.empty()) throw McpError(McpErr::InvalidParam, "path が必要です", "assets からの相対パスを渡す");
            const assetusage::Index idx = BuildProjectIndex();
            json arr = json::array();
            for (const auto& r : assetusage::UsersOf(idx, path)) arr.push_back(assetusage::ToJson(r));
            resp["ok"] = true;
            resp["result"] = {{"path", path}, {"users", std::move(arr)}, {"holdersScanned", idx.holdersScanned},
                              {"note", "データに書かれた参照だけ。Lua がパスを組み立てて読む場合は含まれない"}};
        });

    McpMeta lu;
    lu.summary  = "どこからも参照されていないアセットを種類別・大きい順に返す。class は 未使用 / Lua から参照の可能性 / モデルの付属の可能性。"
                  "削除はしない（エディタの「未使用アセット」窓からごみ箱へ）";
    lu.keywords = "unused assets 未使用 アセット 掃除 容量 整理";
    lu.category = "asset"; lu.group = "asset"; lu.target = "unused";
    lu.effect = McpEffect::Read; lu.timeoutMs = 60000; lu.idempotent = true;
    lu.params = {P("limit", "int", false, nullptr, "1", "5000", "200", "返す件数の上限"),
                 P("includeMaybe", "bool", false, nullptr, nullptr, nullptr, "true", "false にすると確実な未使用だけ")};
    app.McpDefine("list_unused_assets", McpMeta(lu), MCP_REG_HANDLER
        {
            const int limit = (std::max)(1, (std::min)(5000, params.value("limit", 200)));
            const bool maybe = params.value("includeMaybe", true);
            const assetusage::Index idx = BuildProjectIndex();
            json arr = json::array();
            uint64_t bytes = 0; size_t total = 0;
            for (const auto& u : assetusage::FindUnused(idx))
            {
                if (!maybe && u.cls != assetusage::UnusedClass::Unused) continue;
                ++total; bytes += u.size;
                if (static_cast<int>(arr.size()) < limit) arr.push_back(assetusage::ToJson(u));
            }
            resp["ok"] = true;
            resp["result"] = {{"assets", std::move(arr)}, {"total", total}, {"totalBytes", bytes},
                              {"truncated", static_cast<int>(total) > limit}, {"truncatedScan", idx.truncated}};
        });
}

} // namespace dx12e
