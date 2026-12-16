// ===========================================================================
// verify_scene（V1）: 作ったシーンが壊れていないかを 1 回で見る静的な検査。
//   参照切れ / Lua の読み込みエラー / 物理（地面なし・初期の重なり・スケール 0）/ カメラ。
//   各項目は pass / warn / fail ＋ fix 案。先頭に summary（fail 件数と最初に直す 1 件）。
//   数フレーム回したときの Lua の実行時エラー・到達性・見た目は TS の dx12_verify_scene が足す
//   （このメソッドは Play せず何も変えない）。純ロジックは core/mcp/McpVerifyScene.h。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/PathResolver.h"
#include "core/mcp/McpManifestBuild.h"
#include "core/mcp/McpRegistrar.h"
#include "core/mcp/McpVerifyScene.h"

namespace dx12e
{

void McpRegistrar::RegisterVerify(Application& app, McpContext& ctx)
{
    using mcpdata::P;
    using json = nlohmann::json;

    McpMeta vm;
    vm.summary  = "作ったシーンが壊れていないかを 1 回で検査する（静的）。参照切れ・Lua の読み込みエラー・物理（地面なし/初期の重なり/スケール 0）・カメラを "
                  "pass / warn / fail ＋ fix で返し、先頭の summary に fail 件数と最初に直す 1 件を載せる。何も変えない。"
                  "Lua の実行時エラー・到達性・見た目まで見るなら TS の dx12_verify_scene";
    vm.keywords = "verify scene 検証 検査 壊れていないか 参照切れ 物理 カメラ 作った後 確認";
    vm.category = "validate"; vm.group = "validate"; vm.target = "scene";
    vm.effect = McpEffect::Read; vm.mode = "any"; vm.timeoutMs = 20000; vm.idempotent = true;
    vm.params = {P("maxListed", "int", false, nullptr, "1", "200", "20", "1 項目に並べる最大件数")};
    app.McpDefine("verify_scene", McpMeta(vm), MCP_REG_HANDLER
        {
            auto& reg = app.m_scene->GetRegistry();
            mcpverify::Options opt;
            opt.maxListed = static_cast<size_t>((std::clamp)(params.value("maxListed", 20), 1, 200));
            opt.assetExists = [](const std::string& rel)
            {
                std::error_code ec;
                namespace fs = std::filesystem;
                return fs::exists(fs::path(PathResolver::AssetsDir()) / rel, ec)
                    || fs::exists(fs::path(PathResolver::EngineAssetsDir()) / rel, ec);
            };
            opt.aabbOf = [](const entt::registry& r, entt::entity e, float mn[3], float mx[3])
            {
                DirectX::XMFLOAT3 a, b;
                bool hasMesh = false;
                if (!appdetail::McpWorldAabb(r, e, a, b, hasMesh) || !hasMesh) return false;
                mn[0] = a.x; mn[1] = a.y; mn[2] = a.z; mx[0] = b.x; mx[1] = b.y; mx[2] = b.z;
                return true;
            };
            json out = mcpverify::RunStatic(reg, opt);
            out["mode"] = app.m_engineMode == Application::EngineMode::Playing ? "Playing" : "Editor";
            resp["ok"] = true;
            resp["result"] = std::move(out);
        });
}

} // namespace dx12e
