// ===========================================================================
// レーン B の MCP 登録口（W05-01b。EnsureMcpMethodTable() が呼ぶ）。
// 中身は各レーンが書く。Application.h は変えない（W7 まで凍結）。
// Application の private に触れる処理は core/AppAccess.h のレーン B のブロックへ宣言する。
//
// W1-BD4（UnoFX）: vfx_place / vfx_seek / vfx_stats と、アセットブラウザの .uvfx のダブルクリック（pendingVfxPlace）の消化。
// ===========================================================================
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include "core/sub/McpIoState.h"
#include "core/sub/PlayState.h"
#include <iterator>
#include <set>

#include "core/ApplicationInternal.h"
#include "core/mcp/McpRegistrar.h"
#include "core/sub/BuildState.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"
#include "core/AppAccess.h"
#include "core/AtomicFile.h"   // PathFromUtf8
#include "core/PathResolver.h"
#include "core/BuildJob.h"   // W2-BD-B6b: BsMockBuildSucceeded
#include "core/QualityPresetApply.h"
#include "core/SplashControl.h"
#include "core/SplashMaterialLayer.h"
#include "editor/EditorSfxControl.h"   // W2-BD-B6
#include "core/SplashSequencer.h"
#include "core/vfs/Vfs.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/VfxComponent.h"
#include "graphics/PsoCache.h"
#include "ecs/components/PhysicalCamera.h"   // W3-B6
#include "renderer/PhysicalCameraMath.h"      // W3-B6
#include "editor/UndoSystem.h"
#include "renderer/QualityPreset.h"
#include "renderer/ReactiveMaskFeature.h"
#include "renderer/TaaPass.h"
#include "renderer/TaauMath.h"
#include "graphics/GpuTimer.h"
#include "renderer/ParticleSystem.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/RenderTarget.h"
#include "renderer/vfx/VfxAsset.h"
#include "renderer/vfx/VfxAssetPath.h"
#include "renderer/vfx/VfxRuntime.h"

namespace dx12e
{
namespace
{
// プロジェクトの assets に無ければ、エンジン同梱の assets（開発 = ソースツリー、インストール版 = exe の隣）から読む。
std::vector<u8> ReadVfxAssetBytes(const std::string& rel)
{
    return rel.find("..") == std::string::npos ? vfs::ReadEngineAsset(rel) : vfs::ReadAsset(rel);
}
std::string ResolveVfxAsset(const std::string& presetOrAsset)
{
    return vfx::ResolveAssetPath(presetOrAsset, ReadVfxAssetBytes);
}

// ---- vfx_list ----
// シェーダーの先頭のコメント（格子・p0〜p7・色の意味）。ソース（開発 = shaders/、インストール版 = shaders-src/）から読むので、表を別に持たない。
std::vector<std::string> VfxShaderDoc(const std::string& shader)
{
    std::vector<std::string> out;
    std::ifstream in(std::filesystem::path(PathResolver::ShaderSourceDirW()) / "vfx" / "fx" / ("Fx" + shader + ".hlsl"), std::ios::binary);
    for (std::string line; std::getline(in, line);)
    {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind("//", 0) != 0) break;
        if (line.find("http") != std::string::npos) continue;   // 出典の行は要らない
        const size_t b = line.find_first_not_of("/ ");
        if (b != std::string::npos) out.push_back(line.substr(b));
    }
    return out;
}

// 使える .uvfx の assets 相対パス（エンジン同梱 → プロジェクトの順。名前順）
std::vector<std::string> ListVfxAssets()
{
    namespace fs = std::filesystem;
    std::vector<std::string> out;
    const auto scan = [&](const std::string& root, const char* sub)
    {
        std::error_code ec;
        const fs::path base = atomicfile::PathFromUtf8(root);
        std::vector<std::string> found;
        for (fs::recursive_directory_iterator it(base / sub, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
        {
            if (it.depth() > 8) it.disable_recursion_pending();
            std::error_code fec;
            if (!it->is_regular_file(fec) || it->path().extension() != ".uvfx") continue;
            const std::u8string rel = it->path().lexically_relative(base).generic_u8string();
            found.emplace_back(rel.begin(), rel.end());
        }
        std::sort(found.begin(), found.end());
        for (std::string& f : found) if (std::find(out.begin(), out.end(), f) == out.end()) out.push_back(std::move(f));
    };
    scan(PathResolver::EngineAssetsDir(), "engine");
    scan(PathResolver::AssetsDir(), "");
    return out;
}

nlohmann::json VfxNums(const float* v, int n)   // 桁を詰めた配列（float の誤差の桁を出さない）
{
    nlohmann::json a = nlohmann::json::array();
    for (int i = 0; i < n; ++i) a.push_back(std::round(static_cast<double>(v[i]) * 1000.0) / 1000.0);
    return a;
}
double VfxNum(float v) { return std::round(static_cast<double>(v) * 1000.0) / 1000.0; }

nlohmann::json VfxAssetJson(const vfx::VfxAsset& a, bool full)
{
    nlohmann::json j = { {"duration", VfxNum(a.duration)}, {"loop", a.loop} };
    if (!a.emitters.empty())
    {
        nlohmann::json e = nlohmann::json::array();
        for (const vfx::EmitterDesc& em : a.emitters) e.push_back(em.name);
        j["particles"] = std::move(e);
    }
    for (const vfx::LayerDesc& l : a.layers)
    {
        static const char* const kBlend[] = { "add", "alpha", "solid", "distort" };
        nlohmann::json o = { {"name", l.name}, {"shader", l.shader}, {"start", VfxNum(l.start)}, {"duration", VfxNum(l.duration)},
                             {"colorA", VfxNums(l.colorA, 3)}, {"colorB", VfxNums(l.colorB, 3)}, {"colorC", VfxNums(l.colorC, 3)} };
        if (full)
        {
            o["blend"] = kBlend[static_cast<int>(l.blend)];
            o["intensity"] = VfxNum(l.intensity);
            if (!l.volume.empty()) o["volume"] = l.volume;
            o["offset"] = VfxNums(l.offset, 3); o["rotate"] = VfxNums(l.rotate, 3); o["scale"] = VfxNums(l.scale, 3);
            nlohmann::json p = nlohmann::json::object();
            for (int i = 0; i < 8; ++i)
                if (l.params[i][0] != 0.0f || l.params[i][1] != 0.0f || l.params[i][2] != 0.0f || l.params[i][3] != 0.0f)
                    p["p" + std::to_string(i)] = VfxNums(l.params[i], 4);
            o["params"] = std::move(p);
        }
        j["layers"].push_back(std::move(o));
    }
    for (const vfx::LightDesc& l : a.lights)
        j["lights"].push_back({ {"color", VfxNums(l.color, 3)}, {"intensity", VfxNum(l.intensity)}, {"range", VfxNum(l.range)}, {"radius", VfxNum(l.radius)}, {"specular", VfxNum(l.specular)}, {"start", VfxNum(l.start)}, {"duration", VfxNum(l.duration)}, {"castShadow", l.castShadow} });
    for (const vfx::EventDesc& e : a.events)
        j["hits"].push_back({ {"t", VfxNum(e.t)}, {"name", e.name}, {"offset", VfxNums(e.offset, 3)}, {"radius", VfxNum(e.radius)} });
    for (const vfx::ScreenDesc& s : a.screen)
    {
        static const char* const kTypes[] = { "shake", "flash", "radialBlur", "chroma", "darken", "timeScale" };
        j["screen"].push_back({ {"type", kTypes[static_cast<int>(s.type)]}, {"t", VfxNum(s.t)}, {"duration", VfxNum(s.duration)}, {"amount", VfxNum(s.amount)}, {"radius", VfxNum(s.radius)} });
    }
    return j;
}

nlohmann::json VfxListJson(const std::string& only)
{
    nlohmann::json list = nlohmann::json::array(), shaders = nlohmann::json::object();
    for (const std::string& path : ListVfxAssets())
    {
        const std::string name = vfx::AssetStem(path);
        if (!only.empty() && only != name && only != path) continue;
        const std::vector<u8> bytes = ReadVfxAssetBytes(path);
        const vfx::ParseResult pr = vfx::ParseUvfx(std::string(bytes.begin(), bytes.end()));
        nlohmann::json j = pr.ok ? VfxAssetJson(pr.asset, !only.empty()) : nlohmann::json{ {"error", pr.error} };
        j["name"] = name;
        j["asset"] = path;
        if (pr.ok)
            for (const vfx::LayerDesc& l : pr.asset.layers)
                if (!shaders.contains(l.shader)) shaders[l.shader] = VfxShaderDoc(l.shader);
        list.push_back(std::move(j));
    }
    return { {"presets", std::move(list)}, {"shaders", std::move(shaders)} };
}

nlohmann::json VfxStatsJson()
{
    const vfx::Stats& st = vfx::Runtime::Get().GetStats();
    nlohmann::json j = nlohmann::json::object();
    j["gpuReady"] = st.gpuReady;
    j["gpuFailed"] = st.gpuFailed;
    j["poolUsed"] = st.poolUsed;
    j["poolCapacity"] = st.poolCapacity;
    j["instances"] = st.instances;
    j["vramBytes"] = st.vramBytes;
    j["sorted"] = st.sorted;
    j["sortOverflow"] = st.sortOverflow;
    j["halfInstances"] = st.halfInstances;
    j["lowResActive"] = st.lowResActive;
    j["lowResEdgePct"] = st.lowResEdgePct;
    j["lowResSize"] = { st.lowResWidth, st.lowResHeight };
    j["lowResFallback"] = st.lowResFallback;
    j["velocityInstances"] = st.velocityInstances;
    j["sortCapacity"] = st.sortCapacity;
    if (!st.lastError.empty()) j["lastError"] = st.lastError;
    j["list"] = nlohmann::json::array();
    for (const vfx::InstanceStat& s : st.list)
        j["list"].push_back({ {"entity", s.entity}, {"emitter", s.emitter}, {"cap", s.cap}, {"spawned", s.spawned},
                              {"alive", s.alive}, {"time", s.time}, {"paused", s.paused}, {"finished", s.finished} });
    if (!st.fx.empty())   // layers / lights / events を持つエフェクトがあるときだけ
    {
        j["layersDrawn"] = st.layersDrawn;
        j["layersActive"] = st.layersActive;
        j["layersWaiting"] = st.layersWaiting;
        j["psoPending"] = st.psoPending;
        j["preloading"] = vfx::Runtime::Get().PreloadBusy();
        j["volumeQuality"] = st.volumeQuality;
        j["layersHalf"] = st.layersHalf;
        j["fx"] = nlohmann::json::array();
        for (const vfx::FxStat& s : st.fx) j["fx"].push_back({ {"entity", s.entity}, {"time", s.time}, {"paused", s.paused}, {"finished", s.finished} });
    }
    return j;
}

nlohmann::json TaaV2Json(const TaaV2& v)
{
    return { {"quality", v.quality}, {"reactiveEnabled", v.reactiveEnabled}, {"rcasEnabled", v.rcasEnabled},
             {"disocclusionMode", v.disocclusionMode}, {"reactiveScale", v.reactiveScale},
             {"reactiveThreshold", v.reactiveThreshold}, {"reactiveMax", v.reactiveMax},
             {"disoccRelDepth", v.disoccRelDepth}, {"velFeedbackPx", v.velFeedbackPx},
             {"stableGammaMin", v.stableGammaMin}, {"stableFrames", v.stableFrames},
             {"mipBiasOffset", v.mipBiasOffset}, {"taauScale", v.taauScale}, {"rcasSharpness", v.rcasSharpness} };
}
} // namespace

void AppAccess::VfxBindHost(Application& app)
{
    vfx::Host h;
    h.user = &app;
    h.registry = [](void* u) -> entt::registry*
    {
        Application* a = static_cast<Application*>(u);
        return a->m_scene ? &a->m_scene->GetRegistry() : nullptr;
    };
    h.frameDt = [](void* u) -> float
    {
        Application* a = static_cast<Application*>(u);
        if (a->Sub<PlayState>().deterministicCapture) return 0.0f;                      // 決定論キャプチャ中は進めない（#31）
        if (a->m_editorCtx && a->m_editorCtx->paused) return 0.0f;       // F1 の一時停止
        return a->m_gameClock.GetDeltaTime();
    };
    h.quality = [](void* u, float& mul, u32& maxParticles)
    {
        Application* a = static_cast<Application*>(u);
        const QualityPreset& p = GetPreset(GetQualityPreset(*a));
        mul = p.emissionMultiplier;
        maxParticles = p.hasBudget ? p.maxParticles : 0;   // 0 = 上限なし
    };
    h.qualityEx = [](void* u, vfx::QualityEx& out)
    {
        Application* a = static_cast<Application*>(u);
        const QualityPresetId id = GetQualityPreset(*a);
        out.halfRes = false;
        out.physicalLights = a->m_scene && a->m_scene->GetPostSettings().lightingUnits == 1;
        // QualityPresetTable.inc の UNO_QP_VFX_EXT（preset, halfRes, sortMax, collision）。vfx に書いたプリセットだけ true になりうる（Low / Medium は行が無い = false）
#define UNO_QP_VFX_EXT(preset, halfRes_, sortMax_, collision_) \
        if (id == qualitydetail::IdFromKey(#preset)) out.halfRes = (halfRes_) != 0;
#include "renderer/QualityPresetTable.inc"
#undef UNO_QP_VFX_EXT
    };
    h.readAsset = [](void*, const std::string& rel) { return ReadVfxAssetBytes(rel); };
    h.mustWait = [](void* u)
    {
        Application* a = static_cast<Application*>(u);
        const McpIoState& io = a->Sub<McpIoState>();
        return a->Sub<PlayState>().deterministicCapture || io.stepFixedDt || io.finalShot.pending || io.finalShot.reply.client != 0 || io.finalShot.Accumulating();
    };
    h.pollPending = [](void* u)
    {
        Application* a = static_cast<Application*>(u);
        if (!a->m_editorCtx || a->m_editorCtx->pendingVfxPlace.empty() || !a->m_scene || !a->m_camera) return;
        const std::string rel = a->m_editorCtx->pendingVfxPlace;
        a->m_editorCtx->pendingVfxPlace.clear();
        // Editor モードだけ（Play 中に置いても Stop で消え、Undo の項目だけが残る。vfx_place の busyPlaying と同じ判断）
        if (a->m_engineMode != Application::EngineMode::Editor || a->m_modeChangeRequested)
        {
            Logger::Info("UnoFX: Play 中なので .uvfx の配置は見送った: {}", rel);
            return;
        }
        // ビューポートの注視点: カメラの前方。下向きなら床（y=0）との交点（50m まで）、そうでなければ前方 8m
        const DirectX::XMFLOAT3 cp = a->m_camera->GetPosition(), cf = a->m_camera->GetForward();
        float dist = 8.0f;
        if (cf.y < -0.05f) dist = std::min(50.0f, -cp.y / cf.y);
        const DirectX::XMFLOAT3 pos{cp.x + cf.x * dist, cp.y + cf.y * dist, cp.z + cf.z * dist};
        entt::entity e = entt::null; std::string asset, err;
        if (!VfxPlace(*a, rel, pos, entt::null, std::string(), e, asset, err))
        {
            Logger::Warn("UnoFX: .uvfx を置けなかった: {}", err);
            return;
        }
        if (a->m_editorCtx)
        {
            a->m_editorCtx->Select(e);
            a->m_editorCtx->revealInHierarchy = true;
        }
    };
    vfx::Runtime::Get().SetHost(h);
}

// 場面が使うエフェクトの PSO を、裏で先に作り始める。場面が変わったときと Play を始めたときに 1 回。
//   見るもの: 置いてある .uvfx、スクリプト（LuaScript と game.lua）の文に書いてある名前、スクリプトの文字列プロパティ
void AppAccess::VfxPreloadScene(Application& app)
{
    static int s_key = -1;
    const int key = (app.m_sceneGeneration + app.m_psoPrewarmGeneration) * 2 + (app.m_engineMode == Application::EngineMode::Playing ? 1 : 0);
    if (key == s_key || !app.m_scene || app.SceneBuilding()) return;
    s_key = key;
    if (const PsoCache* c = PsoCache::Active(); c && !c->PrewarmAllowed()) return;   // --no-pso-cache / --no-pso-prewarm
    std::set<std::string> names, scripts;
    const entt::registry& reg = app.m_scene->GetRegistry();
    for (const auto [e, v] : reg.view<const VfxComponent>().each()) if (!v.asset.empty()) names.insert(v.asset);
    for (const auto [e, s] : reg.view<const LuaScript>().each())
    {
        if (!s.enabled || s.scriptPath.empty()) continue;
        scripts.insert(s.scriptPath);
        for (const ScriptProp& p : s.props) if (p.type == ScriptPropType::String && p.str.ends_with(".uvfx")) names.insert(p.str);
    }
    const auto scan = [&](const std::vector<u8>& b) { for (std::string& n : vfx::ScriptEffects(std::string(b.begin(), b.end()))) names.insert(std::move(n)); };
    for (const std::string& s : scripts) scan(vfs::ReadAsset(s));
    if (vfs::InGameMode()) scan(vfs::ReadAsset("scripts/game.lua"));
    else
    {
        std::ifstream in(std::filesystem::path(PathResolver::Utf8ToWide(PathResolver::ScriptsDir() + "game.lua")), std::ios::binary);
        scan(std::vector<u8>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()));
    }
    for (const std::string& n : names)
        if (const std::string path = n.find("..") == std::string::npos ? ResolveVfxAsset(n) : std::string(); !path.empty())
            vfx::Runtime::Get().RequestPreload({ path, false });
}

void AppAccess::VfxTick(Application& app)
{
    vfx::Runtime& rt = vfx::Runtime::Get();
    ReactiveBindHost(app);                 // W2-BD-B2: リアクティブマスクの問い合わせ口（初回だけ結線）
    if (!rt.HasHost()) VfxBindHost(app);   // 起動時の結線（MCP の初回コマンドを待たない）
    rt.SetTickDriven(true);
    VfxPreloadScene(app);
    // 保留中の配置は、フレームの更新（コマンド記録の外）で消化する
    if (rt.GetHost().pollPending) rt.GetHost().pollPending(rt.GetHost().user);
}

bool AppAccess::VfxPlace(Application& app, const std::string& presetOrAsset, const DirectX::XMFLOAT3& worldPos, entt::entity parent,
                         const std::string& nameIn, entt::entity& outEntity, std::string& outAsset, std::string& err)
{
    if (!app.m_scene) { err = "シーンが無い"; return false; }
    const std::string asset = ResolveVfxAsset(presetOrAsset);
    if (asset.empty())
    {
        err = "preset / asset が見つからない: '" + presetOrAsset + "'（preset 名か、assets 相対の .uvfx のパス）";
        return false;
    }
    const std::vector<u8> bytes = ReadVfxAssetBytes(asset);
    if (bytes.empty()) { err = "ファイルを読めない: " + asset; return false; }
    const vfx::ParseResult pr = vfx::ParseUvfx(std::string(bytes.begin(), bytes.end()));
    if (!pr.ok) { err = asset + ": " + pr.error; return false; }

    auto& reg = app.m_scene->GetRegistry();
    if (parent != entt::null && !reg.valid(parent)) { err = "parent のエンティティが無い"; return false; }

    std::string stem = nameIn;
    if (stem.empty()) stem = vfx::AssetStem(asset);
    auto exists = [&](const std::string& q)
    {
        for (auto [e, tag] : reg.view<const NameTag>().each()) if (tag.name == q) return true;
        return false;
    };
    std::string name = stem;
    for (int i = 1; exists(name) && i < 1000; ++i) name = stem + " (" + std::to_string(i) + ")";

    const entt::entity e = reg.create();
    reg.emplace<NameTag>(e, NameTag{name});
    Transform t{};
    t.position = worldPos;
    if (parent != entt::null)
    {
        // ワールド位置を保つ: 親のワールド行列の逆で局所へ
        const DirectX::XMMATRIX inv = DirectX::XMMatrixInverse(nullptr, ComputeWorldMatrix(reg, parent));
        DirectX::XMStoreFloat3(&t.position, DirectX::XMVector3Transform(DirectX::XMLoadFloat3(&worldPos), inv));
        t.parent = parent;
    }
    reg.emplace<Transform>(e, t);
    VfxComponent vc;
    vc.asset = asset;
    vc.seed = (static_cast<u32>(entt::to_integral(e)) + 1u) * 0x85EBCA6Bu;   // 同じ preset を並べても粒子が揃わないよう、エンティティごとに固定（保存される）
    vc.screen = true;   // 画面の反応も同じ
    vc.lights = true;   // 新しく置くものは周りを照らす（古いシーンはキーが無いので OFF のまま）
    reg.emplace<VfxComponent>(e, std::move(vc));

    // Undo: 生成 1 件（MCP の呼び出し中は「AI: vfx_place」の 1 エントリへ取り込まれる）
    if (app.m_editorCtx)
        app.m_editorCtx->undoSystem.PushCommand(std::make_unique<SpawnEntityCommand>(app.m_scene.get(), PathResolver::AssetsDir(), e));
    vfx::Runtime::Get().BumpAssetGeneration();   // 置き直し = 編集した .uvfx の再読み込みと、失敗したものの再試行の合図
    Logger::Info("UnoFX: 置いた: {} ({})", name, asset);
    outEntity = e;
    outAsset = asset;
    return true;
}

void McpRegistrar::RegisterLaneB(Application& app, McpContext& ctx)
{
    using namespace appdetail;
    AppAccess::VfxBindHost(app);

    app.McpDefine("vfx_place", "asset:string,name:string,parent:any,parentName:any,position:any,preset:string", MCP_REG_HANDLER
        {
            if (busyPlaying)
                throw McpError(McpErr::ModeConflict, "cannot place VFX while Playing; call dx12_stop first",
                    "dx12_stop で Editor へ戻してから置く（Play 中に置いても Stop で消える）");
            if (params.contains("preset") && params.contains("asset"))
                throw McpError(McpErr::InvalidParam, "preset と asset は同時に指定できない", "どちらか 1 つだけ渡す（preset 名か assets 相対の .uvfx のパス）");
            if ((params.contains("preset") && !params["preset"].is_string()) || (params.contains("asset") && !params["asset"].is_string()))
                throw McpError(McpErr::InvalidParam, "preset / asset は文字列", "例: preset:\"p_campfire\"");
            const std::string target = params.contains("preset") ? params["preset"].get<std::string>()
                                     : params.contains("asset")  ? params["asset"].get<std::string>() : std::string();
            if (target.empty())
                throw McpError(McpErr::InvalidParam, "preset か asset が要る",
                    "例: preset:\"p_campfire\"（engine/vfx2/presets/ の名前）か asset:\"engine/vfx2/presets/p_campfire.uvfx\"");
            std::vector<float> p{0.0f, 0.0f, 0.0f};
            if (params.contains("position"))
            {
                const auto& pj = params["position"];
                bool okPos = pj.is_array() && pj.size() == 3;
                if (okPos) for (const auto& c : pj) if (!c.is_number()) okPos = false;
                if (!okPos)
                    throw McpError(McpErr::InvalidParam, "position must be [x,y,z]", "例: position:[0, 0, 0]（ワールド座標の 3 要素の数値）");
                p = { pj[0].get<float>(), pj[1].get<float>(), pj[2].get<float>() };
            }
            entt::entity parent = entt::null;
            auto& reg = app.m_scene->GetRegistry();
            if (params.contains("parent") && params.contains("parentName"))
                throw McpError(McpErr::InvalidParam, "parent と parentName は同時に指定できない", "どちらか 1 つだけ渡す（entityId か名前）");
            if (params.contains("parent"))
            {
                if (!params["parent"].is_number_integer() || params["parent"].get<long long>() < 0)
                    throw McpError(McpErr::InvalidParam, "parent は entityId（整数）", "dx12_list_entities で取った entityId を渡す。名前で指すなら parentName");
                parent = static_cast<entt::entity>(params["parent"].get<u32>());
                if (!reg.valid(parent))
                    throw McpError(McpErr::NotFound, "invalid parent entity id", "parent は既存エンティティの entityId（dx12_list_entities で取り直す）");
            }
            else if (params.contains("parentName"))
            {
                if (!params["parentName"].is_string())
                    throw McpError(McpErr::InvalidParam, "parentName は文字列", "既存エンティティの名前を渡す");
                const std::string pn = params["parentName"].get<std::string>();
                for (auto [pe, tag] : reg.view<const NameTag>().each())
                    if (tag.name == pn) { parent = pe; break; }
                if (parent == entt::null)
                    throw McpError(McpErr::NotFound, "parentName not found: " + pn, "parentName は既存の名前と完全一致が要る");
            }
            entt::entity e = entt::null; std::string asset, err;
            if (!AppAccess::VfxPlace(app, target, DirectX::XMFLOAT3{p[0], p[1], p[2]}, parent, params.value("name", std::string()), e, asset, err))
                throw McpError(McpErr::InvalidParam, err, "preset 名か assets 相対の .uvfx のパスを確かめる。中身の検査は読み込み時のエラーに場所つきで出る");
            resp["ok"] = true;
            resp["result"] = { {"entityId", static_cast<u32>(e)}, {"name", reg.get<NameTag>(e).name}, {"asset", asset},
                               {"position", {p[0], p[1], p[2]}},
                               {"note", "置いた。粒子は次のフレームから出る。決定論で撮るなら dx12_vfx_seek（t を指定）してから決定論スクリーンショット"} };
        });

    app.McpDefine("vfx_seek", "entity:any,name:string,resume:bool,t:number", MCP_REG_HANDLER
        {
            if (!params.contains("t") || !params["t"].is_number())
                throw McpError(McpErr::InvalidParam, "t（秒）が要る", "例: t:2.0（エフェクトの 2 秒目の状態へ決定論で移る）");
            const double t = params["t"].get<double>();
            if (!(t >= 0.0) || t > 60.0)
                throw McpError(McpErr::InvalidParam, "t は 0〜60 秒", "60 秒より先は固定ステップの再シミュレーションが重くなるので断る");
            vfx::SeekRequest r;
            r.t = t;
            r.resume = params.value("resume", false);
            auto& reg = app.m_scene->GetRegistry();
            if (params.contains("entity") || params.contains("name"))
            {
                r.entity = ResolveMcpEntity(*app.m_scene, params);
                if (!reg.all_of<VfxComponent>(r.entity))
                    throw McpError(McpErr::NotFound, "そのエンティティに VfxComponent が無い", "dx12_vfx_place で置いたエンティティの entityId を渡す");
            }
            u32 targets = 0;
            for (auto e : reg.view<VfxComponent>()) if (r.entity == entt::null || r.entity == e) ++targets;
            if (targets == 0)
                throw McpError(McpErr::NotFound, "VFX のエンティティが無い", "先に dx12_vfx_place で置く");
            if (vfx::Runtime::Get().GetStats().gpuFailed)
                throw McpError(McpErr::Unsupported, "UnoFX の GPU 初期化に失敗している: " + vfx::Runtime::Get().DescribeGpuFailure(),
                               "dx12_vfx_stats の lastError とログを確認。シェーダの .cso（ビルドの Shaders）が無い可能性");
            vfx::Runtime::Get().RequestSeek(r);
            resp["ok"] = true;
            resp["result"] = { {"t", t}, {"targets", targets}, {"paused", !r.resume},
                               {"note", "次のフレームで巻き戻して固定ステップ(1/60s)で t まで再シミュレーションし、resume:false なら止める。撮るのは 1 フレーム以上回した後"} };
        });

    // W2-D1: 粒子の位置・速度・flags の読み戻し（読み取りだけ）。seek のたびに自動で記録され、数フレーム後に読める。
    app.McpDefine("vfx_probe", "entity:any,name:string,emitter:int,maxCount:int", MCP_REG_HANDLER
        {
            vfx::Runtime& rt = vfx::Runtime::Get();
            const int maxCount = params.value("maxCount", 4096);
            if (maxCount < 1 || maxCount > static_cast<int>(vfx::kProbeMaxParticles))
                throw McpError(McpErr::InvalidParam, "maxCount は 1〜" + std::to_string(vfx::kProbeMaxParticles), "既定は 4096");
            entt::entity want = entt::null;
            if (params.contains("entity") || params.contains("name")) want = ResolveMcpEntity(*app.m_scene, params);
            const int wantEmitter = params.contains("emitter") ? params["emitter"].get<int>() : -1;
            const vfx::ProbeSnapshot& snap = rt.GetProbe();
            const vfx::Stats& st = rt.GetStats();
            if (!snap.valid)
            {
                rt.RequestProbe();   // 要求だけ積む（次のフレームで読み戻しを積み、数フレーム後に読める）
                resp["ok"] = true;
                resp["result"] = { {"ready", false}, {"note", "まだ記録が無い。要求を積んだので、4 フレーム以上回してからもう一度呼ぶ（vfx_seek の直後は自動で記録される）"} };
                return;
            }
            nlohmann::json out = nlohmann::json::array();
            for (const vfx::ProbeInstance& pi : snap.list)
            {
                if (want != entt::null && pi.entity != static_cast<u32>(entt::to_integral(want))) continue;
                if (wantEmitter >= 0 && pi.emitter != static_cast<u32>(wantEmitter)) continue;
                u32 collided = 0, resting = 0;
                for (const vfx::ProbeParticle& p : pi.alive)
                {
                    if (p.flags & vfx::kFlagCollided) ++collided;
                    if (p.flags & vfx::kFlagResting) ++resting;
                }
                nlohmann::json j = { {"entity", pi.entity}, {"emitter", pi.emitter}, {"cap", pi.cap}, {"alive", pi.alive.size()},
                                     {"collided", collided}, {"resting", resting}, {"truncatedRead", pi.truncated} };
                // 列: [x, y, z, vx, vy, vz, age, life, flags, id]。slot の順（同じ入力なら同じバイト列）
                nlohmann::json rows = nlohmann::json::array();
                const size_t n = std::min<size_t>(pi.alive.size(), static_cast<size_t>(maxCount));
                for (size_t i = 0; i < n; ++i)
                {
                    const vfx::ProbeParticle& p = pi.alive[i];
                    rows.push_back({ p.pos[0], p.pos[1], p.pos[2], p.vel[0], p.vel[1], p.vel[2], p.age, p.life, p.flags, p.id });
                }
                j["returned"] = n;
                j["particles"] = std::move(rows);
                out.push_back(std::move(j));
            }
            if (out.empty()) throw McpError(McpErr::NotFound, "該当する VFX のインスタンスが記録に無い", "entity / name / emitter を確かめる。dx12_vfx_stats で一覧");
            resp["ok"] = true;
            resp["result"] = { {"ready", true}, {"settled", snap.computeSerial == st.computeSerial},
                               {"columns", {"x","y","z","vx","vy","vz","age","life","flags","id"}},
                               {"flagBits", {{"resting", 1}, {"collided", 2}}}, {"instances", out} };
        });

    app.McpDefine("vfx_list", "name:string", MCP_REG_HANDLER
        {
            const std::string only = params.contains("name") && params["name"].is_string() ? params["name"].get<std::string>() : std::string();
            nlohmann::json r = VfxListJson(only);
            if (!only.empty() && r["presets"].empty())
                throw McpError(McpErr::NotFound, "その名前の .uvfx が無い: " + only, "name を省いて dx12_vfx_list を呼ぶと、使える名前が全部出る");
            r["note"] = "置く: dx12_vfx_place{preset:name}。Lua で 1 回再生: fx:spawn{asset=name, x=, y=, z=, yaw=, onEvent=function(hit) end}（hit = 当たりの名前・位置・半径）。"
                        "duration は秒（0 = 終わりなし）、hits は当たりの時刻と、エフェクトの中での位置。shaders は params（p0〜p7）と色の意味。name を渡すと、そのエフェクトの params の値も返す";
            resp["ok"] = true;
            resp["result"] = std::move(r);
        });

    app.McpDefine("vfx_stats", "", MCP_REG_HANDLER
        {
            resp["ok"] = true;
            resp["result"] = VfxStatsJson();
        });

    // ---- W2-BD-B2: TAA v2 / リアクティブマスク ----
    app.McpDefine("get_taa_v2", "", MCP_REG_HANDLER
        {
            resp["ok"] = true;
            resp["result"] = TaaV2Json(app.m_scene->GetTaaSettings().v2);
        });

    app.McpDefine("set_taa_v2", "disoccRelDepth:any,disocclusionMode:any,mipBiasOffset:any,quality:any,rcasEnabled:any,rcasSharpness:any,"
              "reactiveEnabled:any,reactiveMax:any,reactiveScale:any,reactiveThreshold:any,stableFrames:any,stableGammaMin:any,"
              "taauScale:any,velFeedbackPx:any,vfxCoverage:any", MCP_REG_HANDLER
        {
            if (params.contains("vfxCoverage"))   // W2-D3: VFX の被覆の opt-in（セッション限り。Undo の対象外）
            {
                if (!params["vfxCoverage"].is_boolean()) throw McpError(McpErr::InvalidParam, "vfxCoverage must be a bool", "true か false を渡す");
                vfx::Runtime::Get().SetReactiveCoverage(params["vfxCoverage"].get<bool>());
            }
            app.McpUndo().TrackSceneValue(app.m_scene->GetTaaSettings());   // Undo 1 件（McpUndoTrack の汎用経路）
            TaaV2 v = app.m_scene->GetTaaSettings().v2;
            auto boolParam = [&](const char* k, bool& dst)
            {
                if (!params.contains(k)) return;
                if (!params[k].is_boolean()) throw McpError(McpErr::InvalidParam, std::string(k) + " must be a bool", "true か false を渡す");
                dst = params[k].get<bool>();
            };
            boolParam("reactiveEnabled", v.reactiveEnabled);
            boolParam("rcasEnabled", v.rcasEnabled);
            v.quality          = static_cast<u8>(McpIntParam(params, "quality", v.quality, 0, 1));
            v.disocclusionMode = static_cast<u8>(McpIntParam(params, "disocclusionMode", v.disocclusionMode, 0, 1));
            v.reactiveScale     = McpFloatParam(params, "reactiveScale",     v.reactiveScale,     0.0f, 16.0f);
            v.reactiveThreshold = McpFloatParam(params, "reactiveThreshold", v.reactiveThreshold, 0.0f, 1.0f);
            v.reactiveMax       = McpFloatParam(params, "reactiveMax",       v.reactiveMax,       0.0f, 1.0f);
            v.disoccRelDepth    = McpFloatParam(params, "disoccRelDepth",    v.disoccRelDepth,    0.0f, 1.0f);
            v.velFeedbackPx     = McpFloatParam(params, "velFeedbackPx",     v.velFeedbackPx,     0.1f, 256.0f);
            v.stableGammaMin    = McpFloatParam(params, "stableGammaMin",    v.stableGammaMin,    0.1f, 4.0f);
            v.stableFrames      = McpFloatParam(params, "stableFrames",      v.stableFrames,      1.0f, 256.0f);
            v.mipBiasOffset     = McpFloatParam(params, "mipBiasOffset",     v.mipBiasOffset,     -2.0f, 1.0f);
            v.taauScale         = McpFloatParam(params, "taauScale",         v.taauScale,         0.33f, 1.0f);
            v.rcasSharpness     = McpFloatParam(params, "rcasSharpness",     v.rcasSharpness,     0.0f, 2.0f);
            const bool qualityChanged = v.quality != app.m_scene->GetTaaSettings().v2.quality;
            app.m_scene->GetTaaSettings().v2 = v;
            if (qualityChanged) app.InvalidateTemporalHistory(/*includeDdgi*/ false);   // v1 <-> v2 で履歴の中身が違う
            resp["ok"] = true;
            resp["result"] = TaaV2Json(v);
            resp["result"]["note"] = "quality=1 の v2 は TAA が有効（dx12_set_taa enabled:true）で、速度プリパスが走るフレームから効く。反映は次のフレームから";
        });

    app.McpDefine("get_reactive_stats", "", MCP_REG_HANDLER
        {
            const ReactiveStats st = ReactiveMaskFeature::Stats();
            const TaaV2& v = app.m_scene->GetTaaSettings().v2;
            resp["ok"] = true;
            resp["result"] = { {"quality", v.quality}, {"reactiveEnabled", v.reactiveEnabled},
                               {"recordedFrames", st.recordedFrames}, {"copyRecorded", st.copyRecorded},
                               {"width", st.width}, {"height", st.height}, {"vramBytes", st.vramBytes},
                               {"coverageDrawn", st.coverageDrawn},
                               {"v2HistoryActive", app.m_taaPass ? app.m_taaPass->V2Active() : false},
                               {"v2HistoryVramBytes", app.m_taaPass ? app.m_taaPass->V2VramBytes() : u64(0)},
                               {"particleDrawCount", AppAccess::ParticleDrawCount(app)} };
        });

    // ---- W2-BD-B7: TAAU ----
    app.McpDefine("get_taau_stats", "", MCP_REG_HANDLER
        {
            resp["ok"] = true;
            resp["result"] = AppAccess::TaauStats(app);
        });

    AppAccess::BsRegisterMcp(app);   // W2-BD-B4: get/set_startup_sound_mode（定義は lane-B:bs ブロック）
}

// ---- W2-BD-B7: TAAU の口（ApplicationRender.cpp / ApplicationPipeline.cpp / ApplicationMcpLaneC.cpp の TaauWanted が呼ぶ）----
//   TaauResolveCapable は TaauWanted の中で毎フレーム（内部解像度の計画・ジッタ・Resolve の前）に呼ばれる。ここで TaaPass へ
//   表示解像度（m_postW / m_postH。UpdateRenderResolution が確定済み）を渡す（Resize(w, h) は出力を触らないので、値が変わったときだけ履歴を作り直す）。
bool AppAccess::TaauResolveCapable(const Application& app)
{
    TaaPass* t = app.m_taaPass.get();
    if (!t || !t->TaauReady()) return false;
    if (app.m_postW > 0 && app.m_postH > 0) t->SetTaauOutput(app.m_postW, app.m_postH);
    return true;
}

// 直近の Resolve が TAAU で解いたときだけ表示解像度を返す（解けなかったフレームは pW / pH を触らせない = 内部解像度のまま後段へ）。
bool AppAccess::TaauOutputSize(const Application& app, u32& w, u32& h)
{
    const TaaPass* t = app.m_taaPass.get();
    if (!t || !t->LastResolveTaau()) return false;
    w = t->OutW(); h = t->OutH();
    return w > 0 && h > 0;
}

nlohmann::json AppAccess::TaauStats(const Application& app)
{
    const TaaSettings* ts = app.m_scene ? &app.m_scene->GetTaaSettings() : nullptr;
    const TaaV2 v = ts ? ts->v2 : TaaV2{};
    const bool asked = ts && ts->enabled && ts->upscaler == static_cast<int>(upscale::Kind::Taau);
    const bool wanted = AppAccess::TaauWanted(app);
    const u32 rW = app.m_renderW, rH = app.m_renderH, pW = app.m_postW > 0 ? app.m_postW : rW, pH = app.m_postH > 0 ? app.m_postH : rH;
    const TaaPass* t = app.m_taaPass.get();
    nlohmann::json j;
    j["requested"] = asked;
    j["active"] = wanted;                                   // TAAU で描くフレーム（内部解像度の計画が TAAU）
    j["resolvedByTaau"] = t ? t->LastResolveTaau() : false; // 直近の Resolve が TAAU の CS で解けた
    j["internal"] = { {"w", rW}, {"h", rH} };
    j["display"] = { {"w", pW}, {"h", pH} };
    j["taauScale"] = v.taauScale;
    j["phaseCount"] = upscale::JitterPhaseCount(rW, pW);
    j["mipBias"] = upscale::TaauMipBias(rW, pW, v.mipBiasOffset);
    j["dlssMipBias"] = upscale::TextureMipBias(rW, pW);     // 比べる用（差は 0.5）
    j["rcas"] = { {"enabled", v.rcasEnabled}, {"applied", t ? t->LastRcasApplied() : false}, {"sharpness", v.rcasSharpness},
                  {"ms", app.m_gpuTimer ? app.m_gpuTimer->GetMs(GpuTimer::Upscale) : 0.0f} };
    j["taaMs"] = app.m_gpuTimer ? app.m_gpuTimer->GetMs(GpuTimer::Taa) : 0.0f;
    j["historyVramBytes"] = t ? t->V2VramBytes() : u64(0);
    return j;
}

// ---- W2-BD-B2: リアクティブマスク / TAA v2 の口 ----
TaaPass* AppAccess::TaaPassOf(Application& app) { return app.m_taaPass.get(); }

int AppAccess::ParticleDrawCount(const Application& app)
{
    int n = app.m_particleSystem ? app.m_particleSystem->AliveCount() : 0;
    n += static_cast<int>(vfx::Runtime::Get().GetStats().poolUsed);   // UnoFX の生きている粒子（数フレーム遅れ）
    return n;
}

bool AppAccess::DistortionSrv(const Application& app, D3D12_GPU_DESCRIPTOR_HANDLE& out)
{
    if (!app.m_distortRT || !app.m_srvHeap || !app.m_particleSystem || !app.m_particleSystem->HasDistortion()) return false;
    out = app.m_srvHeap->GetGpuHandle(app.m_distortRT->GetSrvIndex());
    return true;
}

void AppAccess::ReactiveBindHost(Application& app)
{
    static const Application* s_bound = nullptr;
    if (s_bound == &app) return;
    s_bound = &app;
    ReactiveHost h;
    h.user = &app;
    h.query = [](void* u, ReactiveFrame& f) -> bool
    {
        Application* a = static_cast<Application*>(u);
        if (!a->m_scene || !a->m_taaPass || !a->m_camera) return false;
        const TaaSettings& t = a->m_scene->GetTaaSettings();
        f.taaEnabled = t.enabled && a->m_taaPass->IsReady() && !a->m_camera->IsOrthographic()
                    && !(a->m_editorCtx && a->m_editorCtx->view2D);
        f.dlss = a->m_dlssThisFrame;
        f.taau = AppAccess::TaauWanted(*a);
        f.v2 = t.v2;
        f.taa = a->m_taaPass.get();
        // layers だけのエフェクト（斬撃・閃光）も粒子と同じ段階で描かれるので、マスクの対象に入れる。layers が無ければ従来と同じ
        f.particlesAlive = AppAccess::ParticleDrawCount(*a) > 0 || vfx::Runtime::Get().GetStats().layersActive > 0;
        f.distortDrawn = AppAccess::DistortionSrv(*a, f.distortSrv);
        return true;
    };
    SetReactiveHost(h);
}

uint64_t AppAccess::ModelThumbHandle(Application& app, const std::string& path)
{
    return app.m_thumbRenderer ? app.m_thumbRenderer->GetCachedHandle(path) : 0;
}

// ==== lane-B:bs begin ====
// BS（W2 の副レーン）の MCP / AppAccess の定義はここへ足す（入れ子にしない）。

// W2-BD-B4: 起動音のモード。UI は W3 の RM-B5（エディタ設定の窓）。保存は %APPDATA%\DX12Engine\editor_state.json の startupSoundMode
// （古いキー startupSound も一緒に書く）。次の起動から効く。Application.h は凍結なので、登録は AppAccess 経由
// （RegisterMcpLaneBMethods の末尾から 1 行で呼ぶ）。ハンドラは this を使わない。
void AppAccess::BsRegisterMcp(Application& app)
{
    using namespace appdetail;
    app.McpDefine("get_startup_sound_mode", "",
        [](const nlohmann::json&, nlohmann::json& resp, const std::string&, McpDeferred&, bool&, bool)
        {
            const splash::StartupSoundMode m = splash::GetStartupSoundMode();
            resp["ok"] = true;
            resp["result"] = { {"mode", splash::StartupSoundModeName(m)}, {"modes", {"full", "always", "off"}} };
        });
    app.McpDefine("set_startup_sound_mode", "mode:string",
        [](const nlohmann::json& params, nlohmann::json& resp, const std::string&, McpDeferred&, bool&, bool)
        {
            const std::string name = params.contains("mode") && params["mode"].is_string() ? params["mode"].get<std::string>() : std::string();
            splash::StartupSoundMode m = splash::StartupSoundMode::Full;
            if (!splash::ParseStartupSoundMode(name.c_str(), m))
                throw McpError(McpErr::InvalidParam, "mode は full / always / off のどれか", "例: mode:\"off\"");
            splash::SetStartupSoundMode(m);
            resp["ok"] = true;
            resp["result"] = { {"mode", splash::StartupSoundModeName(m)}, {"appliesFrom", "next launch"} };
        });
    // W2-BD-B6: UI 効果音（editor バス）。判定の記録は --background / --headless でも残る（Submit は 0）。
    namespace sfx = ui::sfx;
    auto decisionJson = [](const sfx::logic::Decision& d)
    {
        return nlohmann::json{ {"play", d.play}, {"reason", d.reason}, {"gainDb", d.gainDb}, {"delayMs", d.delayMs},
                               {"pitchCents", d.pitchCents}, {"slot", d.slot}, {"stolenSlot", d.stolenSlot}, {"rm", d.rm} };
    };
    auto statsJson = []()
    {
        const sfx::logic::Stats s = sfx::GetStats();
        return nlohmann::json{ {"requested", s.requested}, {"played", s.played}, {"dropped", s.dropped}, {"submits", s.submits} };
    };
    app.McpDefine("editor_sfx_play", "cue:string,dryRun:bool",
        [decisionJson](const nlohmann::json& params, nlohmann::json& resp, const std::string&, McpDeferred&, bool&, bool)
        {
            const std::string name = params.contains("cue") && params["cue"].is_string() ? params["cue"].get<std::string>() : std::string();
            sfx::Cue cue{};
            if (!sfx::logic::ParseCue(name.c_str(), cue))
                throw McpError(McpErr::InvalidParam, "cue が不明", "例: cue:\"play.start\"（27 種。ID か列挙子名）");
            const bool dry = params.contains("dryRun") && params["dryRun"].is_boolean() && params["dryRun"].get<bool>();
            const sfx::logic::Decision d = dry ? sfx::Preview(cue) : sfx::PlayDecided(cue);
            resp["ok"] = true;
            resp["result"] = { {"cue", sfx::logic::Info(cue).id}, {"dryRun", dry}, {"headless", sfx::IsHeadless()}, {"decision", decisionJson(d)} };
        });
    app.McpDefine("editor_sfx_log", "since:number",
        [statsJson](const nlohmann::json& params, nlohmann::json& resp, const std::string&, McpDeferred&, bool&, bool)
        {
            const u64 since = params.contains("since") && params["since"].is_number() ? static_cast<u64>(params["since"].get<double>()) : 0u;
            std::vector<sfx::logic::LogEntry> es;
            sfx::LogSince(since, es);
            nlohmann::json arr = nlohmann::json::array();
            for (const auto& e : es)
                arr.push_back({ {"seq", e.seq}, {"tMs", e.tMs}, {"cue", sfx::logic::Info(e.cue).id}, {"mode", sfx::logic::ModeName(e.mode)},
                                {"play", e.play}, {"submitted", e.submitted}, {"reason", e.reason}, {"gainDb", e.gainDb},
                                {"delayMs", e.delayMs}, {"pitchCents", e.pitchCents}, {"slot", e.slot}, {"rm", e.rm}, {"gamePlaying", e.gamePlaying} });
            resp["ok"] = true;
            resp["result"] = { {"entries", arr}, {"lastSeq", sfx::GetStats().requested}, {"stats", statsJson()} };
        });
    app.McpDefine("get_editor_sfx", "",
        [statsJson](const nlohmann::json&, nlohmann::json& resp, const std::string&, McpDeferred&, bool&, bool)
        {
            resp["ok"] = true;
            resp["result"] = { {"mode", sfx::logic::ModeName(sfx::GetMode())}, {"modes", {"off", "subtle", "standard", "detailed"}},
                               {"avSyncDelayMs", sfx::GetAvSyncDelayMs()}, {"headless", sfx::IsHeadless()},
                               {"gamePlaying", sfx::GamePlaying()}, {"pcmLoaded", sfx::PcmLoadedCount()}, {"stats", statsJson()} };
        });
    app.McpDefine("set_editor_sfx", "mode:string,avSyncDelayMs:number",
        [](const nlohmann::json& params, nlohmann::json& resp, const std::string&, McpDeferred&, bool&, bool)
        {
            if (params.contains("mode"))
            {
                sfx::Mode m{};
                const std::string name = params["mode"].is_string() ? params["mode"].get<std::string>() : std::string();
                if (!sfx::logic::ParseMode(name.c_str(), m))
                    throw McpError(McpErr::InvalidParam, "mode は off / subtle / standard / detailed のどれか", "例: mode:\"standard\"");
                sfx::SetMode(m);
            }
            if (params.contains("avSyncDelayMs"))
            {
                if (!params["avSyncDelayMs"].is_number())
                    throw McpError(McpErr::InvalidParam, "avSyncDelayMs は数値（0〜60）", "例: avSyncDelayMs:25");
                sfx::SetAvSyncDelayMs(static_cast<int>(params["avSyncDelayMs"].get<double>()));
            }
            resp["ok"] = true;
            resp["result"] = { {"mode", sfx::logic::ModeName(sfx::GetMode())}, {"avSyncDelayMs", sfx::GetAvSyncDelayMs()} };
        });
    // W2-BD-B8: 起動画面の絵の質（rich = 質感の上乗せ層あり。既定 / standard = 従来の絵）。保存は editor_state.json の splashStyle。次の起動から効く。
    // UI は W3 の RM-B5。--splash-style rich|standard と環境変数 UNO_SPLASH_STYLE はこの設定より優先する（get は実効の値を返す）。
    app.McpDefine("get_splash_style", "",
        [](const nlohmann::json&, nlohmann::json& resp, const std::string&, McpDeferred&, bool&, bool)
        {
            resp["ok"] = true;
            resp["result"] = { {"style", splash::material::StyleName(splash::GetSplashStyle())}, {"styles", {"rich", "standard"}} };
        });
    app.McpDefine("set_splash_style", "style:string",
        [](const nlohmann::json& params, nlohmann::json& resp, const std::string&, McpDeferred&, bool&, bool)
        {
            const std::string name = params.contains("style") && params["style"].is_string() ? params["style"].get<std::string>() : std::string();
            splash::SplashStyle s = splash::SplashStyle::Rich;
            if (!splash::material::ParseStyleName(name.c_str(), s))
                throw McpError(McpErr::InvalidParam, "style は rich / standard のどちらか", "例: style:\"standard\"");
            splash::SetSplashStyle(s);
            resp["ok"] = true;
            resp["result"] = { {"style", splash::material::StyleName(s)}, {"appliesFrom", "next launch"} };
        });

    // ---- W3-B6: 物理カメラ（PhysicalCameraComponent）の読み書き ----
    auto pcToJson = [](const PhysicalCameraComponent& c) {
        nlohmann::json j = { {"enabled", c.enabled}, {"blades", c.blades}, {"bladeCurvature", c.bladeCurvature}, {"bladeRotationDeg", c.bladeRotationDeg},
                             {"anamorphic", c.anamorphic}, {"driveExposure", c.driveExposure}, {"driveDof", c.driveDof}, {"driveMotionBlur", c.driveMotionBlur},
                             {"focusEntityGuid", std::to_string(c.focusEntityGuid)} };
        for (std::size_t i = 0; i < kPhysicalCameraPropCount; ++i)
            j[kPhysicalCameraProps[i].name] = *reinterpret_cast<const float*>(reinterpret_cast<const char*>(&c) + kPhysicalCameraProps[i].offset);
        j["ev100"] = pcam::Ev100(c.fStop, c.shutterS, c.iso);
        j["vfovDeg"] = pcam::VFovRad(c.sensorH, c.focalMm) * 180.0 / pcam::kPi;
        return j;
    };
    app.McpDefine("get_physical_camera", "entity:any,name:string",
        [&app, pcToJson](const nlohmann::json& params, nlohmann::json& resp, const std::string&, McpDeferred&, bool&, bool)
        {
            const entt::entity e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            const auto* c = reg.try_get<PhysicalCameraComponent>(e);
            if (!c) throw McpError(McpErr::NotFound, "そのエンティティに PhysicalCameraComponent が無い", "dx12_set_physical_camera で付ける（enabled:true）");
            resp["ok"] = true;
            resp["result"] = pcToJson(*c);
        });
    app.McpDefine("set_physical_camera",
        "entity:any,name:string,enabled:bool,sensorW:number,sensorH:number,focalMm:number,fStop:number,shutterS:number,iso:number,focusDist:number,"
        "blades:number,bladeCurvature:number,bladeRotationDeg:number,anamorphic:number,driveExposure:bool,driveDof:bool,driveMotionBlur:bool",
        [&app, pcToJson](const nlohmann::json& params, nlohmann::json& resp, const std::string&, McpDeferred&, bool&, bool)
        {
            const entt::entity e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            PhysicalCameraComponent* c = reg.try_get<PhysicalCameraComponent>(e);
            if (!c) c = &reg.emplace<PhysicalCameraComponent>(e);
            for (std::size_t i = 0; i < kPhysicalCameraPropCount; ++i)
            {
                const auto& pr = kPhysicalCameraProps[i];
                if (!params.contains(pr.name)) continue;
                if (!params[pr.name].is_number())
                    throw McpError(McpErr::InvalidParam, std::string(pr.name) + " は数値", "例: fStop:2.8");
                const float v = params[pr.name].get<float>();
                if (!(v >= pr.lo && v <= pr.hi))
                    throw McpError(McpErr::InvalidParam, std::string(pr.name) + " の範囲外", "範囲 " + std::to_string(pr.lo) + " 〜 " + std::to_string(pr.hi));
                *reinterpret_cast<float*>(reinterpret_cast<char*>(c) + pr.offset) = v;
            }
            auto setB = [&](const char* k, bool& dst) { if (params.contains(k) && params[k].is_boolean()) dst = params[k].get<bool>(); };
            setB("enabled", c->enabled); setB("driveExposure", c->driveExposure); setB("driveDof", c->driveDof); setB("driveMotionBlur", c->driveMotionBlur);
            auto setF = [&](const char* k, float& dst) { if (params.contains(k) && params[k].is_number()) dst = params[k].get<float>(); };
            setF("bladeCurvature", c->bladeCurvature); setF("bladeRotationDeg", c->bladeRotationDeg); setF("anamorphic", c->anamorphic);
            if (params.contains("blades") && params["blades"].is_number()) c->blades = std::clamp(params["blades"].get<int>(), 3, 16);
            resp["ok"] = true;
            resp["result"] = pcToJson(*c);
        });
}

AudioSystem* AppAccess::BsAudio(Application& app) { return app.m_audioSystem.get(); }
ScriptEngine* AppAccess::BsScript(Application& app) { return app.m_scriptEngine.get(); }
void AppAccess::BsMockBuildSucceeded(Application& app)
{
    auto job = std::make_shared<BuildJob>();   // worker は空（joinable でない）。input.fromUi=false なので成果物フォルダは開かない
    job->progress.Begin("");
    job->progress.Finish(BuildProgress::Succeeded);
    app.Sub<BuildState>().buildJob = std::move(job);
}
// ==== lane-B:bs end ====
} // namespace dx12e
