// ===========================================================================
// MCP: マニフェスト（method ごとのメタ情報）と引数の中央検査
// ---------------------------------------------------------------------------
// 設計は docs/MCP_ENHANCEMENT_DESIGN.md §4.2.2（マニフェスト）/ §4.3（エラー）。
//
//   McpDefine(names, McpMeta, fn)  … 新規 method はこちら。params を中央検査する（McpValidateMeta）。
//   ApplicationMcpManifestData.inc … 既存 174 method の meta を持つデータ表（生成物。一度きりの
//                                   ブートストラップで、以後は直接編集してよい）。
//   ApplyMcpManifest()             … 起動後の最初の MCP コマンドで表を組んだ直後に、表の内容を
//                                   Sub<McpJobState>().methods へ流し込む。表に無い method は paramSpec から自動導出
//                                   （derived。ctest McpManifestTests は 0 件を要求する）。
//   describe_mcp_manifest          … 全 method の meta を JSON で返す。TS サーバはこれを引いて
//                                   エンジンを再ビルドしても TS を再起動せずに新 method を呼ぶ。
//
// ★既存 174 method の名前・引数・成功時の応答形・error 文字列は 1 つも変えない。
//   データ表由来の引数は enforce=false（中央検査の対象外）＝既存クライアントを壊さない。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/mcp/McpRegistrar.h"
#include "core/sub/McpIoState.h"
#include "core/sub/McpJobState.h"
#include "ecs/components/Lights.h"
#include "ecs/components/VirtualGeometry.h"
#include "core/mcp/McpManifestBuild.h"
#include "core/mcp/McpCreateEntityValidate.h"
#include "scene/GiMigration.h"   // S5: migrate_gi
#include "core/mcp/McpSafety.h"   // M5: ガードトークン / 冪等ストア / プレビュー表 / ジャーナル
#include "resource/VgAutoCook.h"   // vg_cook（仮想ジオメトリの手動 cook）

#include <algorithm>
#include <chrono>
#include <map>
#include <unordered_map>

namespace dx12e
{
using namespace appdetail;

namespace appdetail
{
// プロセス起動時刻（epoch ms）。この TU の静的初期化で 1 度だけ取る（ping.engineStartedAtMs）。
static const long long kProcessStartedAtMs = std::chrono::duration_cast<std::chrono::milliseconds>(
    std::chrono::system_clock::now().time_since_epoch()).count();
long long McpEngineStartedAtMs() { return kProcessStartedAtMs; }

// ---------------------------------------------------------------------------
// 中央検査
// ---------------------------------------------------------------------------
namespace
{
const char* JsonTypeWord(const nlohmann::json& v)
{
    if (v.is_boolean()) return "bool";
    if (v.is_number_integer()) return "int";
    if (v.is_number()) return "number";
    if (v.is_string()) return "string";
    if (v.is_array()) return "array";
    if (v.is_object()) return "object";
    return "null";
}

bool IsIntegral(const nlohmann::json& v)
{
    if (v.is_number_integer()) return true;
    if (v.is_number_float()) { const double d = v.get<double>(); return d == static_cast<double>(static_cast<long long>(d)); }
    return false;
}

bool AllNumbers(const nlohmann::json& v, size_t n)
{
    if (!v.is_array() || v.size() != n) return false;
    return std::all_of(v.begin(), v.end(), [](const nlohmann::json& x) { return x.is_number(); });
}

// 型が合っていれば true。合わないときは期待する型の説明を expected へ入れる。
bool TypeMatches(const nlohmann::json& v, const McpParam& p, std::string& expected)
{
    const std::string& t = p.type;
    expected = t;
    if (t == "bool")   return v.is_boolean();
    if (t == "int")    return IsIntegral(v);
    if (t == "number") return v.is_number();
    if (t == "string" || t == "assetPath" || t == "enum") return v.is_string();
    if (t == "vec2")   { expected = "vec2 ([x,y])";     return AllNumbers(v, 2); }
    if (t == "vec3")   { expected = "vec3 ([x,y,z])";   return AllNumbers(v, 3); }
    if (t == "vec4")   { expected = "vec4 ([x,y,z,w])"; return AllNumbers(v, 4); }
    if (t == "entityRef") { expected = "entityRef (int id or string name)"; return IsIntegral(v) || v.is_string(); }
    if (t == "object") return v.is_object();
    if (t == "array")  return v.is_array();
    return true;   // any
}
} // namespace

void McpValidateMeta(const McpMeta& meta, const nlohmann::json& params, const std::string& method)
{
    using json = nlohmann::json;
    for (const McpParam& p : meta.params)
    {
        if (!p.enforce) continue;
        const auto it = params.find(p.name);
        const bool present = it != params.end() && !it->is_null();
        if (!present)
        {
            if (!p.required) continue;
            McpError err(McpErr::InvalidParam, method + ": missing required param '" + p.name + "'",
                         "'" + p.name + "' (" + p.type + ") を渡す" + (p.desc.empty() ? std::string() : "。" + p.desc));
            err.name  = "E_MISSING_PARAM";
            err.cause = "必須の引数 '" + p.name + "' が渡されていない";
            err.details = {{"param", p.name}, {"type", p.type}};
            throw err;
        }

        std::string expected;
        if (!TypeMatches(*it, p, expected))
        {
            McpError err(McpErr::InvalidParam,
                         method + ": '" + p.name + "' must be " + expected + " (got " + JsonTypeWord(*it) + ")",
                         "'" + p.name + "' は " + expected + " で渡す" + (p.desc.empty() ? std::string() : "。" + p.desc));
            err.name  = "E_BAD_TYPE";
            err.cause = "引数 '" + p.name + "' の型が違う";
            err.details = {{"param", p.name}, {"expected", expected}, {"got", JsonTypeWord(*it)}};
            throw err;
        }

        if (p.type == "enum" && !p.enumValues.empty())
        {
            const std::string got = it->get<std::string>();
            if (std::find(p.enumValues.begin(), p.enumValues.end(), got) == p.enumValues.end())
            {
                McpError err(McpErr::InvalidParam,
                             method + ": '" + p.name + "' has no value '" + got + "'",
                             "'" + p.name + "' は有効値のどれかで渡す（error_values を参照）",
                             p.enumValues);
                err.name       = "E_BAD_ENUM";
                err.cause      = "'" + p.name + "' は列挙値。渡された '" + got + "' は候補に無い";
                err.didYouMean = McpSuggest(got, p.enumValues, 3);
                err.details    = {{"param", p.name}, {"got", got}};
                throw err;
            }
        }

        if ((p.type == "int" || p.type == "number") && it->is_number())
        {
            const double v = it->get<double>();
            if ((p.hasMin && v < p.min) || (p.hasMax && v > p.max))
            {
                json range = json::object();
                if (p.hasMin) range["min"] = p.min;
                if (p.hasMax) range["max"] = p.max;
                McpError err(McpErr::InvalidParam,
                             method + ": '" + p.name + "' is out of range (" + McpNumberText(v) + ")",
                             "'" + p.name + "' は範囲内の値で渡す（error_details の min / max を参照）");
                err.name  = "E_OUT_OF_RANGE";
                err.cause = "引数 '" + p.name + "' が許される範囲を出ている";
                err.details = {{"param", p.name}, {"value", v}, {"range", range}};
                throw err;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// データ表（既存 method の meta）
// ---------------------------------------------------------------------------
namespace
{
using namespace mcpdata;   // ManifestRows / P / M（core/mcp/McpManifestBuild.h）

// ★生成物。tools/mcp-server/scripts/gen_engine_manifest.mjs が一度きりのブートストラップとして吐いた。
//   以後は直接編集してよい（再生成すると手編集が消える）。
//   ここでは ManifestRows へ全 method の行を積む FillGeneratedManifestRows(rows) が定義される。
#include "core/mcp/ApplicationMcpManifestData.inc"

// ---------------------------------------------------------------------------
// 表に無い method の自動導出（paramSpec から。型だけ・category は "uncategorized"）
// ---------------------------------------------------------------------------
McpMeta DeriveMeta(const std::string& name, const char* paramSpec)
{
    McpMeta m;
    m.summary  = name;
    m.category = "uncategorized";
    m.effect   = (name.rfind("get_", 0) == 0 || name.rfind("list_", 0) == 0 || name.rfind("describe_", 0) == 0)
                 ? McpEffect::Read : McpEffect::WriteScene;
    m.params   = McpParseParamSpec(paramSpec ? paramSpec : "");
    return m;
}

// ---------------------------------------------------------------------------
// JSON 化
// ---------------------------------------------------------------------------
nlohmann::json ParamToJson(const McpParam& p)
{
    using json = nlohmann::json;
    json j = {{"name", p.name}, {"type", p.type}, {"required", p.required}};
    if (!p.enumValues.empty()) j["enum"] = p.enumValues;
    if (p.hasMin) j["min"] = p.min;
    if (p.hasMax) j["max"] = p.max;
    if (p.hasDefault)
    {
        json d = json::parse(p.defaultJson, nullptr, /*allow_exceptions=*/false);
        j["default"] = d.is_discarded() ? json(p.defaultJson) : d;
    }
    if (!p.desc.empty()) j["desc"] = p.desc;
    if (p.enforce) j["enforce"] = true;
    return j;
}

nlohmann::json MetaToJson(const std::string& name, const McpMeta& m, bool derived, bool brief)
{
    using json = nlohmann::json;
    json j = {{"name", name},
              {"category", m.category},
              {"summary", m.summary},
              {"keywords", m.keywords},
              {"effect", McpEffectName(m.effect)},
              {"mode", m.mode},
              {"timeoutMs", m.timeoutMs},
              {"idempotent", m.idempotent},
              {"deferred", m.deferred},
              {"dryRun", m.dryRun},
              {"dryRunSupported", m.dryRun != "none"}};   // V2: 対応表。false の method に dryRun:true を送ると E_UNSUPPORTED
    if (!m.group.empty())  j["group"]  = m.group;
    if (!m.target.empty()) j["target"] = m.target;
    j["aliases"] = m.aliases;
    if (!m.expose.empty()) j["expose"] = m.expose;
    if (m.journal) j["journal"] = true;   // M5: ファイル書き込みジャーナル対応
    if (!brief)
    {
        json params = json::array();
        for (const McpParam& p : m.params) params.push_back(ParamToJson(p));
        j["params"] = std::move(params);
        json next = json::array();
        for (const McpNext& n : m.next) next.push_back({{"tool", n.tool}, {"when", n.when}});
        j["next"] = std::move(next);
        json ex = json::array();
        for (const McpExample& e : m.examples)
        {
            json a = json::parse(e.argsJson, nullptr, /*allow_exceptions=*/false);
            ex.push_back({{"args", a.is_discarded() ? json::object() : a}, {"note", e.note}});
        }
        j["examples"] = std::move(ex);
    }
    j["source"] = derived ? "derived" : "meta";
    return j;
}
} // namespace
} // namespace appdetail

// ping.safety（M5）: guarded ゲート / 冪等ストア / ファイルジャーナルの状態。
nlohmann::json McpSafetyInfoJson()
{
    auto& idem = mcpsafety::Idempotency();
    auto& jr   = mcpjournal::Instance();
    return {{"guardedGate", true},
            {"idempotency", {{"entries", idem.Size()}, {"capacity", idem.Capacity()}, {"ttlSec", idem.TtlSec()}}},
            {"journal", {{"dir", mcpjournal::Utf8FromPath(jr.Root())}, {"entries", jr.EntryCount()}}}};
}

// ---------------------------------------------------------------------------
// ApplyMcpManifest — 表を組んだ直後に 1 度だけ呼ぶ
// ---------------------------------------------------------------------------
void Application::ApplyMcpManifest()
{
    mcpdata::ManifestRows rows;
    rows.reserve(200);
    FillGeneratedManifestRows(rows);

    std::unordered_map<std::string, size_t> byName;
    for (size_t i = 0; i < rows.size(); ++i)
        if (!byName.emplace(rows[i].name, i).second)
            Logger::Error("MCP manifest: duplicate row '{}' in the data table", rows[i].name);

    int fromTable = 0, direct = 0, derived = 0;
    for (auto& [name, entry] : Sub<McpJobState>().methods)
    {
        if (entry.hasMeta) { ++direct; continue; }   // McpDefine(names, McpMeta, fn) で直接渡された
        const auto it = byName.find(name);
        if (it != byName.end())
        {
            entry.meta    = rows[it->second].meta;
            McpApplySafetyFlags(name, entry.meta);   // M5: dryRun="preview" / journal=true
            entry.hasMeta = true;
            entry.derived = false;
            ++fromTable;
        }
        else
        {
            entry.meta    = DeriveMeta(name, entry.paramSpec);
            entry.hasMeta = true;   // meta は入れるが params は enforce=false なので中央検査は走らない
            entry.derived = true;
            ++derived;
        }
    }

    // manifestHash: 全 method（名前順）の meta をキー順固定の JSON にして FNV-1a 64。
    // unordered_map の走査順に依存しないよう、名前をソートしてから連結する。
    std::vector<const std::string*> names;
    names.reserve(Sub<McpJobState>().methods.size());
    for (const auto& kv : Sub<McpJobState>().methods) names.push_back(&kv.first);
    std::sort(names.begin(), names.end(), [](const std::string* a, const std::string* b) { return *a < *b; });
    uint64_t h = McpFnv1a64("mcp-manifest/1\n");
    for (const std::string* n : names)
    {
        const McpMethodEntry& e = Sub<McpJobState>().methods.at(*n);
        h = McpFnv1a64(McpMetaCanonical(*n, e.meta, e.paramSpec ? e.paramSpec : ""), h);
        h = McpFnv1a64("\n", h);
    }
    Sub<McpJobState>().manifestHash = McpHex16(h);
    Logger::Info("MCP manifest: {} methods (table {} / direct {} / derived {}) hash={}",
                 Sub<McpJobState>().methods.size(), fromTable, direct, derived, Sub<McpJobState>().manifestHash);
}

// ---------------------------------------------------------------------------
// 近い method 名（未知 method のエラーと describe_mcp_manifest が共有）
// ---------------------------------------------------------------------------
std::vector<std::string> Application::SuggestMcpMethodNames(const std::string& method) const
{
    // 候補: 全 method 名 + 別名（dx12_ を外した名前 → 持ち主の method）。並びは名前順で決定的にする。
    std::vector<std::string> names;
    names.reserve(Sub<McpJobState>().methods.size());
    for (const auto& kv : Sub<McpJobState>().methods) names.push_back(kv.first);
    std::sort(names.begin(), names.end());
    std::vector<std::string> cands;
    std::unordered_map<std::string, std::string> owner;
    auto add = [&](const std::string& cand, const std::string& ownerName)
    {
        if (owner.emplace(cand, ownerName).second) cands.push_back(cand);
    };
    for (const auto& n : names)
    {
        add(n, n);
        for (const auto& a : Sub<McpJobState>().methods.at(n).meta.aliases)
            add(a.rfind("dx12_", 0) == 0 ? a.substr(5) : a, n);
    }
    // dx12_ 接頭辞つきで渡された場合は外した名前も同じ目で探す（TS のツール名を撃ってしまう間違い）
    std::vector<std::string> queries{method};
    if (method.rfind("dx12_", 0) == 0) queries.push_back(method.substr(5));

    std::vector<std::string> out;
    auto pushUnique = [&](const std::string& n)
    {
        if (n != method && std::find(out.begin(), out.end(), n) == out.end()) out.push_back(n);
    };
    if (queries.size() > 1 && Sub<McpJobState>().methods.count(queries[1])) pushUnique(queries[1]);
    for (const auto& q : queries)
        for (const auto& hit : McpSuggest(q, cands, 5))
            pushUnique(owner[hit]);
    if (out.size() > 5) out.resize(5);
    return out;
}

// ---------------------------------------------------------------------------
// describe_mcp_manifest — meta を直接渡す最初の method（source:"meta"・中央検査の実例）
// ---------------------------------------------------------------------------
void McpRegistrar::RegisterManifest(Application& app, McpContext& ctx)
{
    using json = nlohmann::json;

    app.McpDefine("describe_mcp_manifest", McpMeta{
        /*summary*/    "全 method のカテゴリ・副作用・引数・タイムアウトなどのメタ情報（マニフェスト）を返す。"
                       "manifestHash が変われば method 表が変わった合図",
        /*keywords*/   "manifest マニフェスト method 一覧 メタ 引数 スキーマ describe capabilities",
        /*category*/   "meta",
        /*group*/      "",
        /*target*/     "",
        /*effect*/     McpEffect::Read,
        /*mode*/       "any",
        /*timeoutMs*/  8000,
        /*idempotent*/ true,
        /*deferred*/   false,
        /*dryRun*/     "none",
        /*aliases*/    {},
        /*params*/     {P("method", "string", false, nullptr, nullptr, nullptr, nullptr,
                          "1 件だけ返す method 名（省略で全件）"),
                        P("category", "string", false, nullptr, nullptr, nullptr, nullptr,
                          "このカテゴリの method だけ返す（例 render / entity）"),
                        P("brief", "bool", false, nullptr, nullptr, nullptr, "false",
                          "true で params / examples / next を省く軽量版")},
        /*next*/       {{"ping", "manifestHash の変化を軽く検知する"}},
        /*examples*/   {{"{\"brief\":true}", "全 method の名前と要約だけ"},
                        {"{\"method\":\"set_transform\"}", "1 件の引数まで詳しく"}},
    }, MCP_REG_HANDLER
        {
            const std::string only     = params.value("method", std::string());
            const std::string category = params.value("category", std::string());
            const bool        brief    = params.value("brief", false);

            std::vector<std::string> names;
            names.reserve(app.Sub<McpJobState>().methods.size());
            for (const auto& kv : app.Sub<McpJobState>().methods) names.push_back(kv.first);
            std::sort(names.begin(), names.end());

            if (!only.empty() && app.Sub<McpJobState>().methods.find(only) == app.Sub<McpJobState>().methods.end())
            {
                McpError err(McpErr::UnknownMethod, "unknown method: " + only,
                             "method を省くと全 method を返す。名前は dx12_ 接頭辞なし（例 set_transform）");
                err.name       = "E_UNKNOWN_TOOL";
                err.cause      = "この名前の method は無い";
                err.didYouMean = app.SuggestMcpMethodNames(only);
                err.fix.push_back(MakeMcpFix("describe_mcp_manifest", json{{"brief", true}},
                                             "全 method の名前・カテゴリ・要約を引いて正しい名前を探す"));
                throw err;
            }

            std::map<std::string, int> categoryCount;
            json methods = json::array();
            for (const std::string& n : names)
            {
                const McpMethodEntry& e = app.Sub<McpJobState>().methods.at(n);
                ++categoryCount[e.meta.category];
                if (!only.empty() && n != only) continue;
                if (!category.empty() && e.meta.category != category) continue;
                methods.push_back(MetaToJson(n, e.meta, e.derived, brief));
            }
            json categories = json::array();
            for (const auto& [id, count] : categoryCount) categories.push_back({{"id", id}, {"count", count}});

            resp["ok"] = true;
            resp["result"] = {{"protocol", 1},
                              {"manifestHash", app.Sub<McpJobState>().manifestHash},
                              {"engineVersion", kEngineVersion},
                              {"count", methods.size()},
                              {"total", app.Sub<McpJobState>().methods.size()},
                              {"categories", std::move(categories)},
                              {"methods", std::move(methods)}};
        });

    // -----------------------------------------------------------------------
    // 仮想ジオメトリ（Nanite 風）P2: GPU カリングの統計と設定。meta を直接渡す（中央検査・describe_mcp_manifest に載る）。
    // ★P2 は描かない。ON にしても VirtualGeometry を持つエンティティのプロキシが従来経路で描かれ、カリングの統計だけが出る。
    // -----------------------------------------------------------------------
    {
        McpMeta vs;
        vs.summary    = "仮想ジオメトリ(Nanite 風)の GPU カリング + ラスタ統計。{enabled, active, instances, sourceTrisInFrustum, nodesVisited, "
                        "clustersSelected, visibleClusters, phase2Clusters, trianglesDrawn, cullGpuMs, executeGpuMs, vramMB, overflow, levelHistogram, "
                        "raster{active, gpuMs, trianglesDrawn, trianglesHw/Sw, overdraw(measure 時), edgePxHistogram(measure 時)}, "
                        "resolve{active, gpuMs, gbufferGpuMs, …}(P4 材質 resolve), stableOrder{…}, vgGpuTotalMs, ineligible{count, entities[]}, assets[]}";
        vs.keywords   = "vg virtual geometry nanite 仮想ジオメトリ クラスタ カリング 統計 stats cull lod hzb vgeo";
        vs.category   = "render";
        vs.group      = "render_setting";
        vs.target     = "virtual_geometry";
        vs.effect     = McpEffect::Read;
        vs.timeoutMs  = 8000;
        vs.idempotent = true;
        vs.aliases    = {"dx12_vg_stats"};
        vs.next       = {{"set_virtual_geometry", "ON/OFF・τ(lodPixelError)・HZB・コーン棄却を切り替える"},
                         {"perf_stats", "gpuPassMs.vgCull が VG カリングの GPU 時間"}};
        vs.examples   = {{"{}", "現在の統計（1〜2 フレーム遅れ）"}};
        app.McpDefine("vg_stats", vs, MCP_REG_HANDLER
            {
                resp["ok"] = true;
                resp["result"] = app.VirtualGeometryStatsJson();
            });

        // 手動 cook: glb / gltf / fbx / obj → .vgeo（エンジンと同じ読み込み。assets/.modelcache/vg/）。読み込み済みのエンティティは
        //   cook が終わると自動でプロキシ + VG に差し替わる（ProcessVgAutoSwaps）。しきい値・材質数・import.json の off は見ない。
        McpMeta vck;
        vck.summary    = "モデル（glb / gltf / fbx / obj）を仮想ジオメトリ（.vgeo）へ裏で cook する（エンジンと同じ import 設定・座標変換。材質・テクスチャつき）。"
                         "置いてあるエンティティは cook が終わると VG に差し替わる。進み具合は vg_stats.autoCook。"
                         "20 万三角形以上の静的・不透明なモデルは読み込み時に自動で cook されるので、これは「しきい値未満でも VG にしたい」「作り直したい(force)」とき用";
        vck.keywords   = "vg virtual geometry nanite cook 仮想ジオメトリ 変換 glb fbx obj vgeo ハイポリ";
        vck.category   = "asset";
        vck.group      = "asset";
        vck.target     = "virtual_geometry";
        vck.effect     = McpEffect::WriteFile;
        vck.timeoutMs  = 8000;
        vck.aliases    = {"dx12_vg_cook"};
        vck.params     = {P("path", "string", true, nullptr, nullptr, nullptr, nullptr, "モデルの assets 相対パス（または絶対パス）"),
                          P("force", "bool", false, nullptr, nullptr, nullptr, nullptr, "cook 済みでも作り直す（既定 false）")};
        vck.next       = {{"vg_stats", "autoCook.active / recent で進み具合と結果（秒・三角形数・.vgeo のパス）"}};
        vck.examples   = {{"{\"path\":\"models/rock.glb\"}", "rock.glb を裏で cook する"}};
        app.McpDefine("vg_cook", vck, MCP_REG_HANDLER
            {
                std::string path = params.value("path", std::string());
                const bool force = params.value("force", false);
                std::filesystem::path fp(PathResolver::Utf8ToWide(path));
                if (!fp.is_absolute()) fp = std::filesystem::path(PathResolver::Utf8ToWide(PathResolver::AssetsDir() + path));
                std::string err;
                if (!vgauto::Cooker::Get().Request(fp, force, &err))
                    throw McpError(McpErr::InvalidParam, "vg_cook: " + err, "glb / gltf / fbx / obj の assets 相対パスを渡す");
                resp["ok"] = true;
                resp["result"] = {{"queued", true}, {"model", PathResolver::WideToUtf8(fp.lexically_normal().generic_wstring())},
                                  {"note", "裏で cook 中。vg_stats.autoCook で進み具合。終わると置いてあるエンティティが VG に差し替わる"}};
            });

        McpMeta vset;
        vset.summary    = "仮想ジオメトリ(Nanite 風)の設定。enabled で GPU カリング + メッシュシェーダ描画を ON/OFF（既定 OFF。P3: 対応 GPU では VG 本体が可視性バッファへ描かれ、プロキシは主ビューから外れる）。"
                          "lodPixelError=τ(レンダー px)。VirtualGeometry を持つエンティティ(.vgeo)が対象";
        vset.keywords   = "vg virtual geometry nanite 仮想ジオメトリ 設定 enabled lodPixelError hzb cone set";
        vset.category   = "render";
        vset.group      = "render_setting";
        vset.target     = "virtual_geometry";
        vset.effect     = McpEffect::WriteSetting;
        vset.timeoutMs  = 8000;
        vset.idempotent = true;
        vset.aliases    = {"dx12_set_virtual_geometry"};
        vset.params     = {P("enabled", "bool", false, nullptr, nullptr, nullptr, nullptr, "GPU カリングを ON/OFF（既定 OFF）"),
                           P("lodPixelError", "number", false, nullptr, "0.25", "8", nullptr, "LOD の画面空間誤差しきい値 τ（レンダー px。既定 1）"),
                           P("hzbCulling", "bool", false, nullptr, nullptr, nullptr, nullptr, "二段 HZB オクルージョン（既定 true）"),
                           P("coneCulling", "bool", false, nullptr, nullptr, nullptr, nullptr, "法線コーンの背面棄却（既定 true。両面材質は P4 で対応）"),
                           P("instanceMinPx", "number", false, nullptr, "0", "64", nullptr, "画面上の半径がこれ未満のインスタンスを棄却（0 で無効。既定 0.5）"),
                           P("vramBudgetMB", "int", false, nullptr, "64", "65536", nullptr, "アセット（ページ + BVH）の VRAM 予算。超える読込は構造化エラーで拒否（既定 3072）"),
                           P("raster", "bool", false, nullptr, nullptr, nullptr, nullptr, "P3: メッシュシェーダで VG 本体を描く（既定 true。false = 統計だけ・プロキシを描く。GPU 非対応なら自動で無効。シーンには保存されない）"),
                           P("rasterAs", "bool", false, nullptr, nullptr, nullptr, nullptr, "P3: 増幅シェーダ（32 クラスタ / グループ + 追加カリング）経由で描く（既定 false = MS のみ）"),
                           P("smallPrimCull", "bool", false, nullptr, nullptr, nullptr, nullptr, "P3: 画素中心を 1 つも覆わない三角形 / クラスタをメッシュシェーダ / 増幅シェーダで落とす（既定 false。5060 の実測では速くならない）"),
                           P("measure", "bool", false, nullptr, nullptr, nullptr, nullptr, "P3: 計測（断片数 / オーバードロー / 被覆画素 / 辺長ヒストグラムを vg_stats.raster へ）。少し遅い（既定 false）"),
                           P("forceLod0", "bool", false, nullptr, nullptr, nullptr, nullptr, "P3: 検証 / 計測用。LOD0 の葉クラスタだけを選ぶ（全 LOD0 の素朴な参照。三角形が桁違いに増える）"),
                           P("resolve", "bool", false, nullptr, nullptr, nullptr, nullptr, "P4: 材質 resolve（フォワードと同じライティングで VG 画素を塗る。既定 true）。false = P3 の暫定シェーディング（A/B 用。シーンには保存されない）"),
                           P("stableOrder", "bool", false, nullptr, nullptr, nullptr, nullptr, "P4: 決定論（可視リストをフェーズごとに安定ソート。同じ深さの面の先着が起動ごとに変わらない）。決定論キャプチャ中は自動で ON（既定 false）"),
                           P("hzbExactSphere", "bool", false, nullptr, nullptr, nullptr, nullptr, "HZB 判定に球の正確な画面矩形を使う（既定 true）。false = 旧（球を包む立方体の 8 隅の投影。ゆるい）。前後比較用・保存しない"),
                           P("lodOutputPixels", "bool", false, nullptr, nullptr, nullptr, nullptr, "τ を出力解像度の px で測る（DLSS で内部 720p → 出力 1080p なら 1.5 倍細かい LOD。既定 false = 内部解像度の px）。保存しない"),
                           P("shadows", "bool", false, nullptr, nullptr, nullptr, nullptr, "太陽の CSM へ VG の実ジオメトリを描く（既定 true。false = プロキシの影）。RT サン影が有効なフレームは CSM が静的物を描かないので効かない。シーンに保存"),
                           P("shadowLodTexels", "number", false, nullptr, "0.25", "8", nullptr, "影の LOD の誤差しきい値（影のテクセル。既定 0.5。画面の τ とは別）。シーンに保存"),
                           P("shadowTriBudgetM", "number", false, nullptr, "0", "1000", nullptr, "影: カスケード 1 枚に VG で描く三角形の目安（百万。既定 4）。超えそうなら遠い物からプロキシへ回す。0 = 上限なし。シーンに保存")};
        vset.next       = {{"vg_stats", "結果の統計を読む"}};
        vset.examples   = {{"{\"enabled\":true,\"lodPixelError\":1.0}", "VG カリングを ON にして統計を出す"}};
        app.McpDefine("set_virtual_geometry", vset, MCP_REG_HANDLER
            {
                auto& s = app.m_scene->GetVirtualGeometrySettings();
                s.enabled       = params.value("enabled",       s.enabled);
                s.lodPixelError = params.value("lodPixelError", s.lodPixelError);
                s.hzbCulling    = params.value("hzbCulling",    s.hzbCulling);
                s.coneCulling   = params.value("coneCulling",   s.coneCulling);
                s.instanceMinPx = params.value("instanceMinPx", s.instanceMinPx);
                s.vramBudgetMB  = params.value("vramBudgetMB",  s.vramBudgetMB);
                s.raster        = params.value("raster",        s.raster);
                s.rasterAs      = params.value("rasterAs",      s.rasterAs);
                s.smallPrimCull = params.value("smallPrimCull", s.smallPrimCull);
                s.measure       = params.value("measure",       s.measure);
                s.forceLod0     = params.value("forceLod0",     s.forceLod0);
                s.resolve       = params.value("resolve",       s.resolve);
                s.stableOrder   = params.value("stableOrder",   s.stableOrder);
                s.hzbExactSphere = params.value("hzbExactSphere", s.hzbExactSphere);
                s.lodOutputPixels = params.value("lodOutputPixels", s.lodOutputPixels);
                s.shadows         = params.value("shadows", s.shadows);
                s.shadowLodTexels = std::clamp(params.value("shadowLodTexels", s.shadowLodTexels), 0.25f, 8.0f);
                s.shadowTriBudgetM = std::clamp(params.value("shadowTriBudgetM", s.shadowTriBudgetM), 0.0f, 1000.0f);
                resp["ok"] = true;
                resp["result"] = app.VirtualGeometryStatsJson();
            });
    }

    // -----------------------------------------------------------------------
    // GI モード（シーン単位）。legacy = 従来（キーが無い既存シーン。絵は 1 ビットも変わらない）/
    // new = 空の遮蔽つき GI。JSON は root["gi"]["mode"]。Undo は McpUndo のシーン設定スロットで戻る。
    // -----------------------------------------------------------------------
    {
        McpMeta gget;
        gget.summary    = "シーンの GI モードを返す。{mode:\"legacy\"|\"new\", ddgiEnabled, ddgiActive}。"
                          "legacy = 従来の見た目（既存シーン。DDGI も環境光も変わらない）/ new = 空の遮蔽つき GI"
                          "（DDGI のプローブ分類・再配置・空の可視率・フォワードの環境光置換・鏡面遮蔽・SSGI のミスは DDGI）";
        gget.keywords   = "gi mode モード グローバルイルミネーション legacy new 空の遮蔽 ddgi 環境光";
        gget.category   = "render";
        gget.group      = "render_setting";
        gget.target     = "gi_mode";
        gget.effect     = McpEffect::Read;
        gget.timeoutMs  = 5000;
        gget.idempotent = true;
        gget.aliases    = {"dx12_get_gi_mode"};
        gget.next       = {{"set_gi_mode", "モードを切り替える"},
                           {"get_dxr", "new は DDGI ON（set_dxr ddgiEnabled）と TLAS が前提"}};
        gget.examples   = {{"{}", "現在のモード"}};
        app.McpDefine("get_gi_mode", gget, MCP_REG_HANDLER
            {
                const auto& g = app.m_scene->GetGiSettings();
                resp["ok"] = true;
                resp["result"] = {{"mode", g.mode == GiMode::New ? "new" : "legacy"},
                                  {"debugStage", app.m_giDebugStage},
                                  {"ddgiEnabled", app.m_scene->GetDdgiSettings().enabled},
                                  {"ddgiActive", app.m_ddgiActiveThisFrame}};
            });

        McpMeta gset;
        gset.summary    = "シーンの GI モードを切り替える。legacy = 従来どおり（絵は 1 ビットも変わらない）/ new = 空の遮蔽つき GI。"
                          "new でも DDGI の ON（set_dxr ddgiEnabled）と格子の配置は別に要る（定数 ambient 0・多重バウンス ON が前提の設計）。"
                          "シーン JSON の gi.mode に保存され Undo で戻る";
        gset.keywords   = "gi mode モード 切り替え legacy new 新しいGI 空の遮蔽 ddgi 環境光 set";
        gset.category   = "render";
        gset.group      = "render_setting";
        gset.target     = "gi_mode";
        gset.effect     = McpEffect::WriteSetting;
        gset.timeoutMs  = 8000;
        gset.idempotent = true;
        gset.aliases    = {"dx12_set_gi_mode"};
        gset.params     = {P("mode", "string", true, "legacy|new", nullptr, nullptr, nullptr,
                             "legacy = 従来 / new = 空の遮蔽つき GI（DDGI 分類・再配置・空の可視率・フォワードの環境光置換）"),
                           P("debugStage", "int", false, nullptr, "0", "255", "0",
                             "検証用ビット（保存しない）。bit0 = 旧の空の項 / bit1 = 再配置なし / bit2 = 全プローブ有効（分類なし）/ bit3 = 最寄りプローブの状態を色で表示（赤 = 無効 / 緑 = 有効 / 青 = オフセット）/ bit4 = ヒット点の点光源をライトグリッドでなく総当たり（S4 の数値比較）/ bit5-7 = フォワードの項を 1 つだけ出す（値 32×k。k: 1 直接光 / 2 拡散の環境光 / 3 鏡面の環境光 / 4 拡散の irradiance / 5 DDGI の irradiance / 6 IBL の irradiance / 7 (AO, DDGI conf, SSGI conf)。シーンの単位のまま）。S2 の段階ごとの数値と切り分けのため")};
        gset.next       = {{"get_gi_mode", "読み返す"}, {"set_dxr", "DDGI の ON と格子（ddgiEnabled / ddgiProbeCount* / ddgiOrigin* / ddgiSpacing）"}};
        gset.examples   = {{"{\"mode\":\"new\"}", "新しい GI へ"}, {"{\"mode\":\"legacy\"}", "従来へ戻す"}};
        app.McpDefine("set_gi_mode", gset, MCP_REG_HANDLER
            {
                const std::string mode = params.value("mode", std::string());
                if (mode != "legacy" && mode != "new")
                    throw McpError(McpErr::InvalidParam, "mode must be \"legacy\" or \"new\"",
                                   "mode は \"legacy\"（従来）か \"new\"（空の遮蔽つき GI）");
                if (params.contains("debugStage"))
                {
                    const u32 st = static_cast<u32>(std::clamp(params.value("debugStage", 0), 0, 255));
                    if (st != app.m_giDebugStage && app.m_ddgi) app.m_ddgi->InvalidateHistory();
                    app.m_giDebugStage = st;
                }
                auto& g = app.m_scene->GetGiSettings();
                const GiMode want = (mode == "new") ? GiMode::New : GiMode::Legacy;
                if (g.mode != want)
                {
                    app.McpUndo().TrackSceneValue(g);
                    g.mode = want;
                    // モードが変わるとプローブが持つ値の意味が変わる（空の項 / 可視率）。履歴は捨てる。
                    if (app.m_ddgi) app.m_ddgi->InvalidateHistory();
                }
                resp["ok"] = true;
                resp["result"] = {{"mode", mode}, {"applied", true}, {"debugStage", app.m_giDebugStage},
                                  {"ddgiEnabled", app.m_scene->GetDdgiSettings().enabled}};
            });

        // S5: 旧 ⇄ 新の「まとめて切り替え」。エディタの「新しい GI に切り替える / 旧に戻す」ボタン・新規シーンと同じ関数
        // （scene/GiMigration.h）を通る。set_gi_mode は「モードだけ」の低レベル口のまま（GI 評価ハーネスが構成を自前で組むので、既定を変えない）。
        McpMeta gmig;
        gmig.summary    = "GI を旧 ⇄ 新へまとめて切り替える（エディタの「新しい GI に切り替える」と同じ）。"
                          "to:\"new\" = gi.mode=new + DDGI ON（格子を動かない物のバウンディングボックスへ自動フィット・間隔 1.0m・4096 個以内・多重バウンス 1.0）"
                          " + 太陽の ambient=0 + SSGI ON + RT 影 ON。to:\"legacy\" = gi.mode=legacy + DDGI OFF + ambient が 0 の太陽は 0.25。"
                          "Undo 1 回で全部戻る。DXR 非対応 GPU の new は何も変えず applied:false と理由を返す";
        gmig.keywords   = "gi migrate 移行 切り替え 新しいGI 旧 legacy new ddgi 自動フィット 格子 ambient ssgi rt影 新規シーン";
        gmig.category   = "render";
        gmig.group      = "render_setting";
        gmig.target     = "gi_mode";
        gmig.effect     = McpEffect::WriteSetting;
        gmig.timeoutMs  = 8000;
        gmig.idempotent = true;
        gmig.aliases    = {"dx12_migrate_gi"};
        gmig.params     = {P("to", "string", true, "new|legacy", nullptr, nullptr, nullptr,
                             "new = 新しい GI の既定構成へ / legacy = 旧へ戻す"),
                           P("autoFit", "bool", false, nullptr, nullptr, nullptr, "true",
                             "to:new のとき DDGI の格子をシーンへ合わせるか。true（既定）= 毎回フィット / false = DDGI が既に ON なら今の格子（手置き）を残す"
                             "（DDGI が OFF なら false でもフィットする）"),
                           P("volume", "string", false, "follow|scene", nullptr, nullptr, "follow",
                             "to:new で格子を置くとき: follow（既定）= カメラ追従のスクロール格子 + 2 カスケード / scene = シーンの AABB へ合わせた固定ボリューム")};
        gmig.next       = {{"get_gi_mode", "結果を読み返す"}, {"get_dxr", "DDGI の格子（ddgiProbeCount* / ddgiOrigin* / ddgiSpacing）"},
                           {"undo", "切り替えを 1 回で戻す"}};
        gmig.examples   = {{"{\"to\":\"new\"}", "新しい GI へ（格子は自動）"}, {"{\"to\":\"new\",\"autoFit\":false}", "手置きの格子を残して新へ"},
                           {"{\"to\":\"legacy\"}", "旧へ戻す"}};
        app.McpDefine("migrate_gi", gmig, MCP_REG_HANDLER
            {
                const std::string to = params.value("to", std::string());
                if (to != "legacy" && to != "new")
                    throw McpError(McpErr::InvalidParam, "to must be \"legacy\" or \"new\"",
                                   "to は \"new\"（新しい GI へ）か \"legacy\"（旧へ戻す）");
                // Undo: 触る値を書き換える前に全部申告する（呼び出し 1 回 = Undo 1 エントリ）
                app.McpUndo().TrackSceneValue(app.m_scene->GetGiSettings());
                app.McpUndo().TrackSceneValue(app.m_scene->GetDdgiSettings());
                app.McpUndo().TrackSceneValue(app.m_scene->GetSsgiSettings());
                app.McpUndo().TrackSceneValue(app.m_scene->GetRtSettings());
                for (auto e : app.m_scene->GetRegistry().view<DirectionalLight>())
                    app.McpUndo().Track<DirectionalLight>(e);

                gi::Result r;
                if (to == "new")
                {
                    gi::Options o;
                    o.dxrSupported = app.m_dxrEnabled && app.m_ddgi && app.m_ddgi->SupportsGiNew();
                    o.whyNot = app.m_dxrEnabled ? "DDGI（新モード）を初期化できなかったため、旧のままです"
                                            : "この GPU はレイトレーシング（DXR 1.1）に対応していないため、旧のままです";
                    o.refitGrid = params.value("autoFit", true);
                    o.fitToScene = params.value("volume", std::string("follow")) == "scene";
                    r = gi::ApplyNew(*app.m_scene, o);
                }
                else
                {
                    r = gi::ApplyLegacy(*app.m_scene);
                }
                if (r.applied && app.m_ddgi) app.m_ddgi->InvalidateHistory();
                const auto& d = app.m_scene->GetDdgiSettings();
                resp["ok"] = true;
                resp["result"] = {
                    {"to", to}, {"applied", r.applied}, {"reason", r.reason},
                    {"mode", app.m_scene->GetGiSettings().mode == GiMode::New ? "new" : "legacy"},
                    {"gridFitted", r.fitted}, {"gridFromGeometry", r.fromGeometry},
                    {"ambientChanged", r.ambientChanged},
                    {"ddgi", {{"enabled", d.enabled}, {"followCamera", d.followCamera}, {"spacing1", d.spacing1},
                              {"probeCount", {d.probeCountX, d.probeCountY, d.probeCountZ}},
                              {"probeTotal", d.probeCountX * d.probeCountY * d.probeCountZ},
                              {"spacing", d.spacing},
                              {"origin", {d.originX, d.originY, d.originZ}},
                              {"bounceIntensity", d.bounceIntensity}}},
                    {"ssgiEnabled", app.m_scene->GetSsgiSettings().enabled},
                    {"rtShadowEnabled", app.m_scene->GetRtSettings().shadowEnabled},
                };
            });
    }

    // -----------------------------------------------------------------------
    // 動的登録の実機確認用のダミー method（環境変数 DX12_MCP_DEV_PROBE=1 のときだけ登録される）。
    // 通常起動では存在しない。エンジンを「method が増えた版」として起動し直したときに、MCP サーバ(TS)が
    // 再起動なしで dx12_tool_search / dx12_call / (expose:"core" なので) tools/list へ反映するかを確かめる。
    // -----------------------------------------------------------------------
    {
        char*  probeEnv = nullptr;
        size_t probeLen = 0;
        const bool probe = _dupenv_s(&probeEnv, &probeLen, "DX12_MCP_DEV_PROBE") == 0 && probeEnv && probeEnv[0] == '1';
        if (probeEnv) free(probeEnv);
        if (probe)
        {
            McpMeta pm;
            pm.summary    = "動的登録の確認用ダミー(DX12_MCP_DEV_PROBE=1 のときだけ存在)。message をそのまま返す";
            pm.keywords   = "dev probe dummy 動的登録 ダミー 確認用 manifest 再起動なし";
            pm.category   = "meta";
            pm.effect     = McpEffect::Read;
            pm.timeoutMs  = 5000;
            pm.idempotent = true;
            pm.expose     = "core";
            pm.params     = {P("message", "string", false, nullptr, nullptr, nullptr, "\"hello\"", "そのまま返す文字列")};
            pm.examples   = {{"{\"message\":\"hi\"}", "疎通確認"}};
            app.McpDefine("dev_probe", pm, MCP_REG_HANDLER
                {
                    resp["ok"]     = true;
                    resp["result"] = {{"probe", true}, {"message", params.value("message", std::string("hello"))},
                                      {"methodCount", app.Sub<McpJobState>().methods.size()}};
                });
        }
    }

    // M5: 副作用の安全性の method（guard_token / journal_* / cancel）と dryRun プレビュー表。
    // 本体は Application のメンバを使うので、この関数の中に取り込む（Application.h を触らない）。
#include "core/mcp/ApplicationMcpSafety.inc"
}

} // namespace dx12e
