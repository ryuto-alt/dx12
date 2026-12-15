// ===========================================================================
// MCP: エンティティ / コンポーネント / シーン入出力
// ---------------------------------------------------------------------------
// Application.cpp から機械分割した実装 TU。分割の全体像は ApplicationInternal.h。
// method の足し方は本ファイル内 McpDefine の並びに倣う（作法は ApplicationInternal.h の MCP ディスパッチ表の節）。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/sub/LoadingState.h"
#include "core/mcp/McpRegistrar.h"
#include "core/sub/McpJobState.h"
#include "core/sub/McpIoState.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/EntityRefs.h"
#include "ecs/components/GridPlane.h"
#include "ecs/components/InstanceGroupComp.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/Tag.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include "ecs/components/UIAnimator.h"
#include "ecs/components/UIButton.h"
#include "ecs/components/UICanvas.h"
#include "ecs/components/UIImage.h"
#include "ecs/components/UILayout.h"
#include "ecs/components/UIRect.h"
#include "ecs/components/UIScrollView.h"
#include "ecs/components/UISlider.h"
#include "ecs/components/UIText.h"
#include "ecs/components/UIToggle.h"
#include "core/QualityPresetApply.h"
#include "core/mcp/McpScenePath.h"
#include "core/mcp/McpCreateEntityValidate.h"
#include "core/mcp/McpSafety.h"   // M5: ファイルジャーナル（書く直前に JournalBackup）
#include "core/AtomicFile.h"      // 原子的な保存（Lua / シェーダの書き出し）
#include "scene/ScenePartition.h"   // 分割保存のシーン（セルファイルの扱い）
#include "editor/HierarchyActions.h"   // フォルダの作成 / 解除（group_entities の folder / ungroup_folder）
#include "editor/FolderStyle.h"
#include "ecs/EditorFlags.h"
#include "scene/JsonArchive.h"      // §6.1: info.serialize/deserialize は Archive 越し

namespace dx12e { nlohmann::json McpSafetyInfoJson(); }   // ApplicationMcpManifest.cpp
#include "core/mcp/FleetGuard.h"   // ping の pid / uptime / idle / VRAM
#include "resource/ShaderDiagnostics.h"
#include "resource/ShaderTemplates.h"
#include "resource/ShadingExtJson.h"   // set_pbr の拡張シェーディング / get_entity の shadingOverride

#include <algorithm>
#include <cctype>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace dx12e
{
using namespace appdetail;

namespace
{
// 「id（数値）/ guid（16 桁 hex）/ 名前」のどれでもエンティティを引く（フォルダ操作用の共通口）。
entt::entity resolveFlexible(entt::registry& reg, const nlohmann::json& v, const char* what)
{
    if (v.is_number_integer() || v.is_number_unsigned())
    {
        const auto e = static_cast<entt::entity>(v.get<u32>());
        if (!reg.valid(e)) throw McpError(McpErr::NotFound,
            std::string("invalid ") + what + " id: " + std::to_string(v.get<u32>()),
            "今のシーンの entityId を渡す（Stop / シーン再読込で id は変わる。guid や名前でも指せる）");
        return e;
    }
    if (!v.is_string()) throw McpError(McpErr::InvalidParam, std::string(what) + ": id(数値) / guid / 名前 のいずれかを渡す",
        "数値（entityId）・16 桁 hex の guid・完全一致の名前のどれかで指す。dx12_list_entities で確かめられる");
    const std::string s = v.get<std::string>();
    if (const uint64_t g = ParseEntityGuidHex(s); g != 0 && s.size() == 16)
        if (const entt::entity e = FindEntityByGuid(reg, g); e != entt::null) return e;
    for (auto [oe, tag] : reg.view<NameTag>().each())
        if (tag.name == s) return oe;
    throw McpError(McpErr::NotFound, std::string(what) + " not found: " + s,
        "guid（16 桁 hex。dx12_list_entities の guid）か完全一致の名前を渡す");
}
}


// ---- エンティティ / コンポーネント / シーン入出力 ----
void McpRegistrar::RegisterEntity(Application& app, McpContext& ctx)
{
    using json = nlohmann::json;
    namespace fs = std::filesystem;

    app.McpDefine("list_entities", "component_type:string,limit:int,name_prefix:string,offset:int,verbose:bool", MCP_REG_HANDLER
        {
            const bool verbose = params.value("verbose", false);
            const std::string namePrefix = params.value("name_prefix", std::string());
            std::string typeFilter = params.value("component_type", std::string());
            // ページング: limit 省略 = 既定 10000 件（verbose は 1 件が大きいので 5000 件）で打ち切る（10 万体で 5〜10 MB の応答になるのを防ぐ）。limit:0 は無制限。
            // 一致した件数は total に常に入る。打ち切ったときだけ truncated:true と nextOffset を付ける（続きは offset=nextOffset）。
            const size_t kDefaultLimit = verbose ? 5000 : 10000;
            const long long limitIn  = params.value("limit", -1LL);
            const size_t offset      = static_cast<size_t>((std::max)(0LL, params.value("offset", 0LL)));
            const size_t limit       = limitIn < 0 ? kDefaultLimit : (limitIn == 0 ? (std::numeric_limits<size_t>::max)() : static_cast<size_t>(limitIn));
            json arr = json::array();
            auto& reg = app.m_scene->GetRegistry();
            auto view = reg.view<const NameTag>();
            size_t matched = 0;
            for (auto e : view)
            {
                const std::string& nm = view.get<const NameTag>(e).name;
                if (!namePrefix.empty() && nm.rfind(namePrefix, 0) != 0) continue;
                json types;   // verbose か component_type 指定時のみ計算（verbose だけなら返す範囲の分だけ）
                const bool inPage = matched >= offset && arr.size() < limit;
                if (!typeFilter.empty() || (verbose && inPage)) types = McpComponentTypesOf(reg, e);
                if (!typeFilter.empty())
                {
                    bool has = false;
                    for (auto& t : types) if (t.get<std::string>() == typeFilter) { has = true; break; }
                    if (!has) continue;
                }
                ++matched;
                if (!inPage) continue;
                json item{{"entityId", static_cast<u32>(e)}, {"id", static_cast<u32>(e)}, {"name", nm}};
                if (reg.all_of<EditorFolder>(e))
                {
                    item["isFolder"] = true;   // 整理用フォルダ（Transform は単位・ゲームの挙動に影響しない）
                    if (const auto* gd = reg.try_get<EntityGuid>(e)) item["guid"] = FormatEntityGuidHex(gd->value);
                }
                if (verbose) item["componentTypes"] = std::move(types);
                arr.push_back(std::move(item));
            }
            resp["ok"] = true;
            resp["result"] = {{"entities", arr}, {"count", arr.size()},
                              {"sceneGeneration", app.m_sceneGeneration},
                              {"total", matched}, {"offset", offset}};
            if (offset + arr.size() < matched)
            {
                resp["result"]["truncated"] = true;
                resp["result"]["nextOffset"] = offset + arr.size();
                resp["result"]["hint"] = "件数が多いので途中で打ち切った。続きは offset=nextOffset、全件が要るなら limit:0（応答が大きくなる）。絞るなら name_prefix / component_type";
            }
        });

    app.McpDefine("create_lua_component", "code:string,name:string", MCP_REG_HANDLER
        {
            const std::string name = params.value("name", std::string());
            const std::string code = params.value("code", std::string());
            if (name.empty()) throw std::runtime_error("missing 'name'");
            // ponytail: name はファイル名へ直結。パス区切り等を弾いて traversal を防ぐ。
            if (name.find_first_of("/\\:*?\"<>|") != std::string::npos)
                throw std::runtime_error("invalid component name");
            // 構文チェック(コンパイルのみ・実行しない)。不正なら書かずに AI へエラーを返す。
            std::string serr;
            if (!app.m_scriptEngine->CheckLuaSyntax(code, serr))
                throw std::runtime_error("Lua syntax error: " + serr);

            const std::string rel = "components/" + name + ".lua";
            const fs::path full = fs::path(PathResolver::AssetsDir()) / rel;
            fs::create_directories(full.parent_path());
            mcpsafety::JournalBackup(full);   // M5: 上書き前の内容を退避（無ければ「新規作成」を記録）
            const auto wr = atomicfile::WriteFile(full, code);   // 一時ファイル→flush→検証→置き換え（失敗しても元は無傷）
            if (!wr) throw std::runtime_error("cannot write " + full.string() + ": " + wr.error);
            resp["ok"] = true;
            resp["result"] = {{"path", rel}};
        });

    app.McpDefine("list_shader_templates", "", MCP_REG_HANDLER
        {
            // 同梱テンプレート(shaders-src/templates/*.hlsl)の一覧。
            // create_shader の template 引数にここの name を渡すと、その中身から作れる。
            // ★AI が「水を作って」と言われたときに、白紙から 200 行を書くのではなく
            //   動くものから始められるようにするための入口。
            json arr = json::array();
            for (const auto& t : shadertemplates::List())
                arr.push_back({{"name", t.name}, {"title", t.title}, {"summary", t.summary}});
            resp["ok"] = true;
            resp["result"] = {{"templates", arr},
                              {"hint", "create_shader に template=<name> を渡すと雛形から作れる。"
                                       "code を同時に渡した場合は code が優先される。"}};
        });

    app.McpDefine("describe_shader_contract", "kind:string", MCP_REG_HANDLER
        {
            // カスタムシェーダーが使える定数/テクスチャ/入出力の一覧を返す。
            // ★これが無いと、AI は cbuffer のオフセットを推測で書くことになる。
            //   cbuffer はオフセットで対応が決まるので、1 つズレても【エラーは出ず値だけ化ける】。
            //   共通ヘッダ UnoCustom.hlsli を include すれば宣言は要らない、も併せて返す。
            const std::string kind = params.value("kind", std::string("mesh"));
            resp["ok"] = true;
            resp["result"] = shadertemplates::DescribeContract(kind);
        });

    app.McpDefine("create_shader", "code:string,name:string,template:string", MCP_REG_HANDLER
        {
            // カスタムシェーダー(MeshRenderer::shaderPath 割当用)を assets/shaders/ に作成/上書きする。
            // Lua と違い、書く前の静的検証ができない(DXC はファイルからしかコンパイルできない)ため、
            // 先に書いてから即コンパイルを試み、成否をそのまま返す(失敗してもファイルは残す=
            // 反復修正前提。エンジン側も無効なカスタムシェーダーは既定 Forward へ安全にフォールバックする)。
            const std::string name = params.value("name", std::string());
            std::string code       = params.value("code", std::string());
            const std::string tmpl = params.value("template", std::string());
            if (name.empty()) throw McpError(McpErr::InvalidParam, "missing 'name'",
                "name にシェーダ名を渡す（例: name:\"water_ripple\" → assets/shaders/water_ripple.hlsl）");
            if (name.find_first_of("/\\:*?\"<>|") != std::string::npos)
                throw McpError(McpErr::InvalidParam, "invalid shader name",
                    "ファイル名に使えない文字（/ \\ : * ? \" < > |）を除く。英数字と _ だけにするのが安全");

            // code 未指定なら template から起こす。両方あれば code を優先（明示が勝つ）。
            if (code.empty())
            {
                if (tmpl.empty())
                    throw McpError(McpErr::InvalidParam, "missing 'code' (または template を指定する)",
                                   "使えるテンプレートは list_shader_templates で取得できる");
                if (!shadertemplates::Load(tmpl, code))
                {
                    std::vector<std::string> names;
                    for (const auto& t : shadertemplates::List()) names.push_back(t.name);
                    throw McpError(McpErr::NotFound, "unknown template: " + tmpl,
                                   "list_shader_templates を参照", names);
                }
            }

            const std::string rel = name + ".hlsl";
            const fs::path full = fs::path(PathResolver::ProjectShaderDir()) / rel;
            fs::create_directories(full.parent_path());
            mcpsafety::JournalBackup(full);   // M5
            {
                const auto wr = atomicfile::WriteFile(full, code);   // 一時ファイル→flush→検証→置き換え（失敗しても元は無傷）
                if (!wr) throw McpError(McpErr::Internal, "cannot write " + full.string() + ": " + wr.error,
                    "assets/shaders が書き込み可能か、同名ファイルがエディタ等で開かれていないか確かめる（dx12_get_log に OS のエラー）");
            }

            bool compiled = false;
            std::string error;
            if (app.m_shaderManager)
            {
                compiled = app.m_shaderManager->CompileCustomShader(rel);
                if (!compiled) error = app.m_shaderManager->GetCustomShaderError(rel);
            }
            resp["ok"] = true;
            resp["result"] = {{"path", rel}, {"compiled", compiled}};
            if (!tmpl.empty() && params.value("code", std::string()).empty())
                resp["result"]["fromTemplate"] = tmpl;
            if (!compiled) resp["result"]["error"] = error.empty() ? "shader manager unavailable" : error;
            // コンパイルが通っても PSO 生成で落ちることがある（ルートシグネチャに無い
            // register を宣言した等）。その診断文はここに出る＝AI も同じ理由を読める。
            const std::string issue = shaderdiag::GetIssue(rel);
            if (!issue.empty()) resp["result"]["issue"] = issue;
        });

    app.McpDefine("read_shader", "path:string", MCP_REG_HANDLER
        {
            const std::string rel = params.value("path", std::string());
            if (rel.empty()) throw McpError(McpErr::InvalidParam, "missing 'path'",
                "path に assets/shaders 相対のファイル名を渡す（例: water_ripple.hlsl）。一覧は dx12_list_shader_templates / dx12_list_assets");
            if (rel.front() == '/' || rel.find('\\') != std::string::npos ||
                rel.find(':') != std::string::npos || rel.find("..") != std::string::npos)
                throw McpError(McpErr::InvalidParam, "invalid path (assets/shaders 相対のみ)",
                    "path は assets/shaders 相対（例: water_ripple.hlsl）。絶対パス・..・バックスラッシュは不可");

            const fs::path full = fs::path(PathResolver::ProjectShaderDir()) / rel;
            if (!fs::exists(full)) throw McpError(McpErr::NotFound, "shader not found: " + rel,
                "dx12_list_assets で shaders/ 以下の実在と綴りを確かめる。新しく作るなら dx12_create_shader");
            std::ifstream ifs(full, std::ios::binary);
            if (!ifs) throw McpError(McpErr::Internal, "cannot open " + full.string(),
                "ファイルが他のプログラムで排他ロックされていないか確かめる。dx12_get_log に OS のエラーが出る");
            std::ostringstream oss; oss << ifs.rdbuf();

            resp["ok"] = true;
            resp["result"] = {{"path", rel}, {"code", oss.str()},
                               {"compiled", app.m_shaderManager && app.m_shaderManager->HasValidCustomShader(rel)}};
            const std::string issue = shaderdiag::GetIssue(rel);
            if (!issue.empty()) resp["result"]["issue"] = issue;
        });

    app.McpDefine("set_mesh_shader", "alphaBlend:bool,entity:int,name:string,shaderPath:string", MCP_REG_HANDLER
        {
            // MeshRenderer::shaderPath の割当/解除。Inspector の「Shader」コンボと同じ操作を MCP から。
            // modelPath と違いメッシュ再ロードを伴わない(PSO 選択が変わるだけ)ので即時反映して安全。
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.all_of<MeshRenderer>(e)) throw McpError(McpErr::NotFound, "entity has no MeshRenderer",
                "set_mesh_shader はメッシュ（モデル / プリミティブ）にだけ効く。スプライトなら dx12_set_sprite_shader");
            app.McpUndo().Track<MeshRenderer>(e);   // Undo 用（書き換える前に申告）
            auto& mr = reg.get<MeshRenderer>(e);

            std::string rel = params.value("shaderPath", std::string());
            if (!rel.empty())
            {
                if (rel.rfind("shaders/", 0) == 0)
                    rel.erase(0, 8);  // assets相対表記("shaders/foo.hlsl")も受け付けて正規化
                if (rel.empty())     // 入力が "shaders/" ちょうどだと erase で空になる
                    throw McpError(McpErr::InvalidParam, "invalid shaderPath (assets/shaders 相対のみ)",
                        "shaderPath はファイル名まで含める（例: shaders/water_ripple.hlsl か water_ripple.hlsl）。外すなら空文字 \"\"");
                if (rel.front() == '/' || rel.find('\\') != std::string::npos ||
                    rel.find(':') != std::string::npos || rel.find("..") != std::string::npos)
                    throw McpError(McpErr::InvalidParam, "invalid shaderPath (assets/shaders 相対のみ)",
                        "shaderPath は assets/shaders 相対（例: water_ripple.hlsl）。絶対パス・..・バックスラッシュは不可");
                if (!fs::exists(fs::path(PathResolver::ProjectShaderDir()) / rel))
                    throw McpError(McpErr::NotFound, "shader not found: " + rel,
                        "dx12_list_assets で shaders/ 以下を確かめる。無ければ dx12_create_shader で作ってから割り当てる");
            }
            mr.shaderPath = rel;
            if (params.contains("alphaBlend"))
                mr.shaderAlphaBlend = params.value("alphaBlend", false);

            resp["ok"] = true;
            resp["result"] = {{"entityId", static_cast<u32>(e)}, {"shaderPath", mr.shaderPath},
                               {"alphaBlend", mr.shaderAlphaBlend},
                               {"skinnedFallbackWarning", reg.all_of<SkeletalAnimation>(e) && !mr.shaderPath.empty()}};
        });

    app.McpDefine("list_particle_layers", "entity:int,name:string", MCP_REG_HANDLER
        {
            // 放出器のレイヤー一覧。Trigger の PlayEffect/StopEffect に渡す名前もここで分かる。
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.all_of<ParticleEmitter>(e))
                throw McpError(McpErr::NotFound, "entity has no ParticleEmitter",
                    "パーティクルの放出器が付いていない。dx12_create_entity type:\"particle_emitter\" で作るか、dx12_vfx_apply で付ける");
            const auto& em = reg.get<ParticleEmitter>(e);
            json arr = json::array();
            for (size_t i = 0; i < em.layers.size(); ++i)
            {
                const auto& l = em.layers[i];
                arr.push_back({
                    {"index", static_cast<int>(i)},
                    // 名前が空でも Trigger から指せるように、実際に使える名前を返す
                    {"name", l.name.empty() ? ("Layer " + std::to_string(i + 1)) : l.name},
                    {"kind", l.kind}, {"rate", l.rate}, {"looping", l.looping},
                    {"offset", {l.offset.x, l.offset.y, l.offset.z}},
                    {"vfxPath", l.vfxPath},
                });
            }
            resp["ok"] = true;
            resp["result"] = {{"entityId", static_cast<u32>(e)}, {"layers", arr},
                              {"count", static_cast<int>(em.layers.size())}};
        });

    app.McpDefine("add_particle_layer", "entity:int,layerName:string,name:string", MCP_REG_HANDLER
        {
            // レイヤーを 1 枚足す。中身は set_component の layer 指定で書く。
            // ★これが無いと MCP からは 1 枚目しか触れない（set_component は既存レイヤーしか
            //   対象にできないため）。「炎に煙を重ねる」が AI からできるようにするための入口。
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.all_of<ParticleEmitter>(e))
                throw McpError(McpErr::NotFound, "entity has no ParticleEmitter",
                    "放出器が無い。dx12_create_entity type:\"particle_emitter\" で作ってからレイヤーを足す");
            app.McpUndo().Track<ParticleEmitter>(e);
            auto& em = reg.get<ParticleEmitter>(e);
            if (em.layers.size() >= 16)
                throw McpError(McpErr::InvalidParam, "レイヤーが多すぎます（上限 16 枚）",
                    "要らないレイヤーを dx12_remove_particle_layer で消すか、別の放出器エンティティに分ける");
            em.layers.emplace_back();
            auto& l = em.layers.back();
            l.name = params.value("layerName", std::string());
            if (l.name.empty()) l.name = "Layer " + std::to_string(em.layers.size());
            resp["ok"] = true;
            resp["result"] = {{"entityId", static_cast<u32>(e)},
                              {"index", static_cast<int>(em.layers.size() - 1)},
                              {"name", l.name},
                              {"count", static_cast<int>(em.layers.size())}};
        });

    app.McpDefine("remove_particle_layer", "entity:int,layer:any,name:string", MCP_REG_HANDLER
        {
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.all_of<ParticleEmitter>(e))
                throw McpError(McpErr::NotFound, "entity has no ParticleEmitter",
                    "放出器が無い。レイヤーの一覧は dx12_list_particle_layers（放出器の付いたエンティティで呼ぶ）");
            app.McpUndo().Track<ParticleEmitter>(e);
            auto& em = reg.get<ParticleEmitter>(e);
            // 最後の 1 枚は消せない（0 枚 = 付いているのに何も出ない状態を作らない）。
            // 丸ごと消したいときは remove_component で ParticleEmitter を外すこと。
            if (em.layers.size() <= 1)
                throw McpError(McpErr::InvalidParam,
                               "最後の 1 枚は削除できません",
                               "放出器ごと消すなら remove_component component=particleEmitter");
            int idx = -1;
            if (params.contains("layer") && params["layer"].is_number_integer())
                idx = params["layer"].get<int>();
            else if (params.contains("layer") && params["layer"].is_string())
            {
                const std::string want = params["layer"].get<std::string>();
                for (size_t i = 0; i < em.layers.size(); ++i)
                    if (em.layers[i].name == want) { idx = static_cast<int>(i); break; }
            }
            if (idx < 0 || idx >= static_cast<int>(em.layers.size()))
                throw McpError(McpErr::NotFound, "layer が見つかりません",
                               "list_particle_layers で index / name を確認すること");
            em.layers.erase(em.layers.begin() + idx);
            resp["ok"] = true;
            resp["result"] = {{"entityId", static_cast<u32>(e)},
                              {"count", static_cast<int>(em.layers.size())}};
        });

    app.McpDefine("set_mesh_shader_params", "effect:number,entity:int,name:string,params:any,paramsB:any",
              MCP_REG_HANDLER
        {
            // カスタムシェーダーの自由枠（b0 の effectValue / shaderParamsB / shaderParams）を書く。
            //
            // ★これが無いと、AI はシェーダーを【割り当てられるが動かせない】。
            //   set_mesh_shader で貼っても全パラメータが 0 のままなので、
            //   波の大きさ 0・速度 0 の水面のように「貼ったのに何も起きない」状態になる
            //   （実際に踏んだ: 海を貼っても真っ平らな板にしか見えなかった）。
            //   意味付けは各シェーダーのヘッダコメントにある（read_shader で読める）。
            //
            // ルート定数なので毎フレーム呼んでも安価。頂点バッファの作り直しは起きない。
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.all_of<MeshRenderer>(e))
                throw McpError(McpErr::NotFound, "entity has no MeshRenderer",
                    "set_mesh_shader_params はメッシュにだけ効く。先に dx12_set_mesh_shader でカスタムシェーダを割り当てる");
            app.McpUndo().Track<MeshRenderer>(e);
            auto& mr = reg.get<MeshRenderer>(e);

            if (params.contains("effect"))
                mr.effectValue = params["effect"].get<float>();
            if (params.contains("params"))
            {
                const auto v = params["params"].get<std::vector<float>>();
                if (v.size() > 4) throw McpError(McpErr::InvalidParam, "params は最大 4 要素",
                    "params は最大 4 要素の数値配列（例: [0.5, 2.0, 0, 0]）。5 つ目以降は paramsB（3 要素）か effect へ");
                float* dst = &mr.shaderParams.x;
                for (size_t i = 0; i < v.size(); ++i) dst[i] = v[i];
            }
            if (params.contains("paramsB"))
            {
                const auto v = params["paramsB"].get<std::vector<float>>();
                if (v.size() > 3) throw McpError(McpErr::InvalidParam, "paramsB は最大 3 要素",
                    "paramsB は最大 3 要素の数値配列（例: [1, 0, 0]）。各要素の意味は dx12_read_shader のヘッダコメント");
                float* dst = &mr.shaderParamsB.x;
                for (size_t i = 0; i < v.size(); ++i) dst[i] = v[i];
            }

            resp["ok"] = true;
            resp["result"] = {
                {"entityId", static_cast<u32>(e)},
                {"shaderPath", mr.shaderPath},
                {"effect", mr.effectValue},
                {"params", {mr.shaderParams.x, mr.shaderParams.y, mr.shaderParams.z, mr.shaderParams.w}},
                {"paramsB", {mr.shaderParamsB.x, mr.shaderParamsB.y, mr.shaderParamsB.z}},
            };
            if (mr.shaderPath.empty())
                resp["result"]["warning"] =
                    "このエンティティにはカスタムシェーダーが割り当てられていません"
                    "（値は保存されますが既定シェーダーは読みません）。set_mesh_shader を先に呼ぶこと";
        });

    app.McpDefine("set_sprite_shader", "alphaBlend:bool,entity:int,name:string,shaderPath:string", MCP_REG_HANDLER
        {
            // Sprite2D::shaderPath の割当/解除。set_mesh_shader と同型だが、対象はworld-spaceスプライトのみ
            // (ルートシグネチャ/頂点フォーマットがメッシュ用と異なる別キャッシュ。docs/AUTHORING.md参照)。
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.all_of<Sprite2D>(e)) throw McpError(McpErr::NotFound, "entity has no Sprite2D",
                "set_sprite_shader は Sprite2D 付きにだけ効く。メッシュなら dx12_set_mesh_shader");
            app.McpUndo().Track<Sprite2D>(e);
            auto& sp = reg.get<Sprite2D>(e);

            std::string rel = params.value("shaderPath", std::string());
            if (!rel.empty())
            {
                if (rel.rfind("shaders/", 0) == 0)
                    rel.erase(0, 8);  // assets相対表記("shaders/foo.hlsl")も受け付けて正規化
                if (rel.empty())     // 入力が "shaders/" ちょうどだと erase で空になる
                    throw McpError(McpErr::InvalidParam, "invalid shaderPath (assets/shaders 相対のみ)",
                        "shaderPath はファイル名まで含める（例: shaders/sprite_glow.hlsl か sprite_glow.hlsl）。外すなら空文字 \"\"");
                if (rel.front() == '/' || rel.find('\\') != std::string::npos ||
                    rel.find(':') != std::string::npos || rel.find("..") != std::string::npos)
                    throw McpError(McpErr::InvalidParam, "invalid shaderPath (assets/shaders 相対のみ)",
                        "shaderPath は assets/shaders 相対（例: sprite_glow.hlsl）。絶対パス・..・バックスラッシュは不可");
                if (!fs::exists(fs::path(PathResolver::ProjectShaderDir()) / rel))
                    throw McpError(McpErr::NotFound, "shader not found: " + rel,
                        "dx12_list_assets で shaders/ 以下を確かめる。無ければ dx12_create_shader で作ってから割り当てる");
            }
            sp.shaderPath = rel;
            if (params.contains("alphaBlend"))
                sp.shaderAlphaBlend = params.value("alphaBlend", false);

            resp["ok"] = true;
            resp["result"] = {{"entityId", static_cast<u32>(e)}, {"shaderPath", sp.shaderPath},
                               {"alphaBlend", sp.shaderAlphaBlend},
                               {"worldSpaceWarning", !sp.worldSpace && !sp.shaderPath.empty()}};
        });

    app.McpDefine("attach_lua_component", "entity:int,name:string,script:string", MCP_REG_HANDLER
        {
            const std::string script = params.value("script", std::string());
            if (script.empty()) throw std::runtime_error("missing 'script'");
            // assets 配下限定。絶対パス/ドライブレター/バックスラッシュ/".." を弾いて
            // assets ルート外の任意ファイルを Lua として読ませない(traversal 防止)。
            if (script.front() == '/' || script.find('\\') != std::string::npos ||
                script.find(':') != std::string::npos || script.find("..") != std::string::npos)
                throw std::runtime_error("invalid script path (assets 相対のみ)");
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            app.McpUndo().Track<LuaScript>(e);   // 付いていなければ「無し」を覚える（Undo で外れる）
            app.m_scriptEngine->AttachScriptToEntity(e, script);
            app.m_scriptEngine->ReloadScript(e);
            resp["ok"] = true;
        });

    app.McpDefine("create_entity",
              "name:string,parent:any,parentName:any,position:any,size:float,subdivisions:int,type:string",
              MCP_REG_HANDLER
        {
            // 生成はメッシュ構築に cmdList が要るためフレーム境界で遅延処理。本物の entityId は
            // 生成後に SendToClient で返す(遅延同期)。Play 中は spawn キューが drain されないため拒否。
            if (busyPlaying)
                throw McpError(McpErr::ModeConflict, "cannot create entities while Playing; call dx12_stop first",
                    "dx12_stop で Editor へ戻してから作る（Play 中に作っても Stop で消える）");
            // ★type は必須。省略や綴り違いを黙って box にすると「頼んだ物と違う箱」が増えるだけで気づけない（R2-04 / R3-03）。
            //   宣言していないキー（position の綴り違いや size の誤記など）も黙って捨てず、明示エラーで返す。
            ThrowIfInvalidCreateEntityParams(params);   // 実行と dryRun で同じ検査（McpCreateEntityValidate.h）
            const std::string type = params["type"].get<std::string>();
            std::string name = params.value("name", std::string());
            const auto pos = params.value("position", std::vector<float>{0.0f, 0.0f, 0.0f});
            if (pos.size() != 3) throw McpError(McpErr::InvalidParam, "position must be [x,y,z]",
                "例: position:[0, 0.5, 0]（ワールド座標の 3 要素）");
            std::string marker;
            if      (type == "box")    marker = "__primitive_box__";
            else if (type == "sphere") marker = "__primitive_sphere__";
            else if (type == "plane")  marker = "__primitive_plane__";
            else if (type == "empty")  marker = "__empty__";
            else if (type == "camera")            marker = "__camera__";
            else if (type == "light_directional") marker = "__directional_light__";
            else if (type == "light_point")       marker = "__point_light__";
            else if (type == "light_spot")        marker = "__spot_light__";
            else if (type == "area_light" || type == "areaLight" || type == "rectLight") marker = "__area_light_rect__";   // W3-C4: 面光源（矩形）
            else if (type == "area_light_disk")   marker = "__area_light_disk__";
            else if (type == "area_light_tube")   marker = "__area_light_tube__";
            else if (type == "particle_emitter")  marker = "__particle_emitter__";
            else if (type == "trigger")           marker = "__trigger__";
            else if (type == "decal")             marker = "__decal__";
            else if (type == "water")             marker = "__water__";
            else if (type == "ui_canvas")     marker = "__ui_canvas__";
            else if (type == "ui_image")      marker = "__ui_image__";
            else if (type == "ui_text")       marker = "__ui_text__";
            else if (type == "ui_button")     marker = "__ui_button__";
            else if (type == "ui_slider")     marker = "__ui_slider__";
            else if (type == "ui_toggle")     marker = "__ui_toggle__";
            else if (type == "ui_scrollview") marker = "__ui_scrollview__";
            else throw McpError(McpErr::InvalidParam,
                "type must be one of: box, sphere, plane, empty, camera, light_directional, "
                "light_point, light_spot, area_light (= areaLight / rectLight。矩形), area_light_disk, area_light_tube, "
                "particle_emitter, trigger, decal, water, ui_canvas, ui_image, "
                "ui_text, ui_button, ui_slider, ui_toggle, ui_scrollview",
                "3D の箱なら type:\"box\"、何も描かない親なら type:\"empty\"。モデルは dx12_spawn_model、プレハブは dx12_spawn_prefab");

            // 親の明示指定(id か名前)。全種別で有効（ui_canvas だけは常にルートなので検査で弾いている）。
            entt::entity uiParentOverride = entt::null;
            if (type != "ui_canvas"
                && (params.contains("parent") || params.contains("parentName")))
            {
                auto& reg = app.m_scene->GetRegistry();
                if (params.contains("parent"))
                {
                    const auto pe = static_cast<entt::entity>(params["parent"].get<u32>());
                    if (!reg.valid(pe)) throw McpError(McpErr::NotFound, "invalid parent entity id",
                        "parent は既存エンティティの entityId（dx12_list_entities で取り直す）。名前で指すなら parentName");
                    uiParentOverride = pe;
                }
                else
                {
                    const std::string pname = params["parentName"].get<std::string>();
                    for (auto [pe, tag] : reg.view<const NameTag>().each())
                        if (tag.name == pname) { uiParentOverride = pe; break; }
                    if (uiParentOverride == entt::null)
                    {
                        McpError err(McpErr::NotFound, "parentName not found: " + pname,
                            "parentName は既存の名前と完全一致が要る。dx12_find_entity で確かめるか、UI なら先に type:\"ui_canvas\" を作る");
                        err.name       = "E_NOT_FOUND_ENTITY";
                        err.cause      = "parentName に一致する名前のエンティティが無い";
                        err.didYouMean = McpSuggestEntityNames(*app.m_scene, pname);
                        err.fix.push_back(MakeMcpFix("list_entities",
                            json{{"name_prefix", McpEncodeUtf8(McpDecodeUtf8(pname).substr(0, 3))}},
                            "先頭が同じ名前の一覧で正しい名前を確かめる"));
                        throw err;
                    }
                }
            }
            if (name.empty())   // 既定名: 種別名を先頭大文字に
            {
                if (type.rfind("ui_", 0) == 0)
                {
                    // ui_scrollview → "UIScrollView" 等、UI は Pascal 風の既定名にする
                    if      (type == "ui_canvas")     name = "UICanvas";
                    else if (type == "ui_image")      name = "UIImage";
                    else if (type == "ui_text")       name = "UIText";
                    else if (type == "ui_button")     name = "UIButton";
                    else if (type == "ui_slider")     name = "UISlider";
                    else if (type == "ui_toggle")     name = "UIToggle";
                    else                              name = "UIScrollView";
                }
                else
                {
                    name = type;
                    if (name[0] >= 'a' && name[0] <= 'z') name[0] = static_cast<char>(name[0] - 'a' + 'A');
                }
            }
            // idempotency: 同 key で既に生成済みかつ有効ならそれを即返す(再試行の重複生成防止)。
            if (!deferred.idempotencyKey.empty())
            {
                auto it = app.Sub<McpJobState>().idempotency.find(deferred.idempotencyKey);
                if (it != app.Sub<McpJobState>().idempotency.end() &&
                    app.m_scene->GetRegistry().valid(static_cast<entt::entity>(it->second)))
                {
                    resp["ok"] = true;
                    resp["result"] = {{"entityId", it->second}, {"name", name},
                                      {"sceneGeneration", app.m_sceneGeneration}, {"idempotentReplay", true}};
                }
            }
            if (!resp.contains("result"))
            {
                PendingSpawnRequest sreq;
                sreq.modelPath = marker;
                sreq.position  = { pos[0], pos[1], pos[2] };
                sreq.name      = name;
                sreq.mcp       = deferred;
                sreq.parent    = uiParentOverride;
                // 平面だけの追加指定。水/海のシェーダーを貼るなら subdivisions を
                // 上げないと 4 頂点の板のままで波が出ない（describe_shader_contract の gotchas 参照）。
                sreq.planeSubdivisions = (std::max)(1u, params.value("subdivisions", 1u));
                sreq.planeSize         = params.value("size", 0.0f);
                app.m_editorCtx->pendingSpawns.push_back(std::move(sreq));
                isDeferred = true;
            }
        });

    app.McpDefine("delete_entity", "entity:int,name:string", MCP_REG_HANDLER
        {
            // 削除ドレイン(Render)は Editor モード限定。Play 中に積むと drain されず未応答ハングするため弾く。
            if (busyPlaying)
                throw McpError(McpErr::ModeConflict, "cannot delete while Playing; call dx12_stop first",
                    "dx12_stop で Editor へ戻してから消す（Play 中の削除は Stop で元に戻る）");
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            // 子ごと削除+Undo はフレーム境界で処理し、deletedCount を遅延応答で返す。
            app.m_editorCtx->mcpDeletions.push_back(McpPendingDelete{ e, deferred });
            isDeferred = true;
        });

    app.McpDefine("set_transform", "entity:int,name:string,position:any,quaternion:any,rotation:any,scale:any", MCP_REG_HANDLER
        {
            const auto e = ResolveMcpEntity(*app.m_scene, params);   // 無効 id は "invalid entity id" を投げる
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.all_of<Transform>(e))
                throw McpError(McpErr::NotFound, "entity has no Transform",
                    "Transform を持たないエンティティ。dx12_get_entity で componentTypes を確かめる");
            app.McpUndo().Track<Transform>(e);
            auto& t = reg.get<Transform>(e);
            if (params.contains("position"))
            {
                const auto p = params["position"].get<std::vector<float>>();
                if (p.size() != 3) throw McpError(McpErr::InvalidParam, "position must be [x,y,z]",
                    "例: position:[1, 0, -2]（ワールド座標の 3 要素）");
                t.position = { p[0], p[1], p[2] };
            }
            if (params.contains("rotation"))
            {
                const auto r = params["rotation"].get<std::vector<float>>();
                if (r.size() != 3) throw McpError(McpErr::InvalidParam, "rotation must be [x,y,z]",
                    "例: rotation:[0, 90, 0]（度単位のオイラー角 [x,y,z]）。四元数なら quaternion:[x,y,z,w]");
                t.rotation = { r[0], r[1], r[2] };
                t.useQuaternion = false;   // Euler を反映(物理同期の quaternion に上書きされないように)
            }
            if (params.contains("quaternion"))
            {
                const auto q = params["quaternion"].get<std::vector<float>>();
                if (q.size() != 4) throw McpError(McpErr::InvalidParam, "quaternion must be [x,y,z,w]",
                    "例: quaternion:[0, 0.7071, 0, 0.7071]（[x,y,z,w] の 4 要素）。度で指定するなら rotation:[x,y,z]");
                t.quaternion = { q[0], q[1], q[2], q[3] };
                t.useQuaternion = true;   // set_component の transform 経路と同じ挙動に揃える
                // ★euler も揃える。シーン JSON は rotation(euler) しか持たないので、
                //   ここを揃えないと保存時に**古い euler** が書かれて開き直すと姿勢が戻る
                //   （成功が返るうえ、その場では正しく見えるので気づけない）。
                t.rotation = QuaternionToEulerDegrees(t.quaternion);
            }
            if (params.contains("scale"))
            {
                const auto s = params["scale"].get<std::vector<float>>();
                if (s.size() != 3) throw McpError(McpErr::InvalidParam, "scale must be [x,y,z]",
                    "例: scale:[1, 1, 1]（3 要素。一様に大きくするなら [2, 2, 2]）");
                t.scale = { s[0], s[1], s[2] };
            }
            resp["ok"] = true;
            resp["result"] = {{"entityId", static_cast<u32>(e)}};
        });

    app.McpDefine("get_entity", "entity:int,name:string", MCP_REG_HANDLER
        {
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            // 既存シリアライザを流用(リフレクション的に全コンポーネントを JSON 化)。
            std::string js = SceneSerializer::SerializeEntity(*app.m_scene, e, PathResolver::AssetsDir());
            json result = json::parse(js);
            result["entityId"] = static_cast<u32>(e);
            json types = McpComponentTypesOf(reg, e);
            // Lua スクリプトが entity.<key> で直接読めるコンポーネントだけを別出し(現状 transform のみ)。
            // MCP で見えても Lua では nil になる boxCollider 等との取り違えを防ぐ。
            json luaReadable = json::array();
            for (auto& k : types) if (LuaReadableComponent(k.get<std::string>())) luaReadable.push_back(k);
            result["luaReadable"] = std::move(luaReadable);
            result["componentTypes"] = std::move(types);
            result["sceneGeneration"] = app.m_sceneGeneration;

            // ★モデルに焼き込まれたマテリアルのテクスチャ有無をサブメッシュ単位で出す。
            //   SerializeEntity は「シーン JSON に書くべきもの」＝エンティティ側の
            //   オーバーライド（materialTextureOverrides / materials）しか出さないので、
            //   これが無いと **AI は「このメッシュに法線マップが載っているか」を観測できない**。
            //   見えないものは直せないので、dx12_polish_audit の「法線マップが無い」も
            //   法線マップ付きのモデルを置いた後ですら消えなかった。
            //   Texture はパスを持たない（ResourceManager がキャッシュを握る）ので有無だけ返す。
            if (const auto* mr = reg.try_get<MeshRenderer>(e))
            {
                // 拡張シェーディングの「基の値」: .dxmat 割当のサブメッシュはその .dxmat、それ以外はモデルの Material
                auto baseShadingOf = [&](u32 mi, const Material* mat) -> ShadingExt
                {
                    if (mr->HasMaterialAsset(mi) && app.m_materialAssetManager)
                        if (const auto* ent = app.m_materialAssetManager->FindLoaded(mr->MaterialAssetOf(mi)); ent && ent->valid)
                            return ent->data.shading;
                    return mat ? mat->shading : ShadingExt{};
                };
                auto ShadingExtToJson = [](const ShadingExt& x) -> json
                {
                    return {{"clearCoat", x.clearCoat}, {"clearCoatRoughness", x.clearCoatRoughness},
                            {"anisotropy", x.anisotropy}, {"anisotropyRotation", x.anisotropyRotation},
                            {"sheenColor", {x.sheenColor[0], x.sheenColor[1], x.sheenColor[2]}},
                            {"sheenRoughness", x.sheenRoughness}, {"specularFactor", x.specularFactor},
                            {"specularColor", {x.specularColor[0], x.specularColor[1], x.specularColor[2]}}, {"ior", x.ior}};
                };
                json baked = json::array();
                for (const Material* mat : mr->materials)
                {
                    baked.push_back({
                        {"albedo",         mat && mat->albedoTexture         != nullptr},
                        {"normal",         mat && mat->normalMapTexture      != nullptr},
                        {"metalRoughness", mat && mat->metalRoughnessTexture != nullptr},
                        // hasAO = ORM の R をマテリアル AO として読んでいる / aoStrength = 実効の強さ（上書き込み。AO なしは 0）
                        {"hasAO",          mat && mat->occlusionInMR},
                        {"aoStrength",     ResolveAoStrength(mat, mr->overrideAoStrength)},
                        // 拡張シェーディングの実効値（材質 × エンティティ上書き。ResolveShadingExt 後。.dxmat 割当のサブメッシュは .dxmat の値）
                        {"shading",        ShadingExtToJson(ResolveShadingExt(
                                               baseShadingOf(static_cast<u32>(baked.size()), mat), mr->overrideShading))},
                    });
                }
                if (!baked.empty()) result["bakedTextures"] = std::move(baked);
            }
            resp["ok"] = true;
            resp["result"] = std::move(result);
        });

    app.McpDefine("save_scene", "path:string", MCP_REG_HANDLER
        {
            std::string rel = params.value("path", std::string());
            std::string full;
            if (rel.empty())
            {
                std::string why, errName;
                if (app.McpSceneSaveBlocked(why, errName))
                {
                    McpError e(McpErr::ModeConflict, why, "人が確認を選ぶか Git の操作が終わってから撃ち直す。外で変わったシーンは open_scene で読み直す");
                    e.name = errName;
                    throw e;
                }
                if (app.m_editorCtx->currentScenePath.empty())
                    throw std::runtime_error("no current scene; specify 'path'");
                full = app.m_editorCtx->currentScenePath;          // 既存は絶対パス
            }
            else
            {
                if (rel.front() == '/' || rel.find('\\') != std::string::npos ||
                    rel.find(':') != std::string::npos || rel.find("..") != std::string::npos)
                    throw std::runtime_error("invalid path (assets 相対のみ)");
                full = PathResolver::AssetsDir() + rel;        // 末尾 '/' 付き
                fs::create_directories(fs::path(full).parent_path());
            }
            mcpsafety::JournalBackup(fs::path(full));   // M5
            // ★分割保存のセルファイル（foo.parts/）は退避しない: 1 回の保存で数百ファイル・数十 MB の複製になり、
            //   10 万体で保存が数秒伸びるため（変わるのは変えたセルだけで、git の差分で戻せる）。
            if (!SceneSerializer::Save(*app.m_scene, full, PathResolver::AssetsDir()))
                throw std::runtime_error("save failed");
            // path 省略＝現在シーンへの保存のときだけ未保存フラグを落とす
            // （別名保存は「今開いているシーン」が保存されたわけではない）
            if (rel.empty() && app.m_editorCtx) app.MarkSceneClean();
            resp["ok"] = true;
            resp["result"] = json::object();
            mcpscene::AddTo(resp["result"], mcpscene::Resolve(full, PathResolver::AssetsDir(), PathResolver::BaseDir()));   // path（assets 相対）/ projectPath
            // 分割保存（シーン設定 partition.cellSize > 0）のときは、書いたファイルの内訳を返す（§4.3）
            if (const auto& sr = SceneSerializer::LastSaveReport(); sr.cellSize > 0.0f)
                resp["result"]["partition"] = {{"cellSize", sr.cellSize}, {"partitioned", sr.partitioned},
                                               {"cellFiles", sr.files}, {"filesWritten", sr.written},
                                               {"filesUnchanged", sr.unchanged}, {"filesRemoved", sr.removed},
                                               {"maxFileBytes", sr.maxFileBytes}, {"totalBytes", sr.totalBytes}};
            // 保存のたびに配置検査の要約を返す。「置いて保存して終わり」を許さないための仕掛け
            // （Editor 中だけ。Playing 中の位置を測っても物理が動かした後の値で意味が無い）。
            if (app.m_engineMode != Application::EngineMode::Playing)
                resp["result"]["layout"] = app.McpLayoutSummary();
        });

    app.McpDefine("open_scene", "path:string", MCP_REG_HANDLER
        {
            std::string rel = params.value("path", std::string());
            if (rel.empty()) throw McpError(McpErr::InvalidParam, "missing 'path'",
                "path に assets 相対のシーン（例: scenes/main.json）を渡す。一覧は dx12_list_scenes");
            if (rel.front() == '/' || rel.find('\\') != std::string::npos ||
                rel.find(':') != std::string::npos || rel.find("..") != std::string::npos)
                throw McpError(McpErr::InvalidParam, "invalid path (assets 相対のみ)",
                    "path は assets 相対（例: scenes/main.json）。絶対パス・..・バックスラッシュは不可");
            // pendingLoadPath は Editor モードでのみ drain される(Play 中はロードしない)。
            if (busyPlaying)
                throw McpError(McpErr::ModeConflict, "cannot open scene while Playing; call dx12_stop first",
                    "先に dx12_stop で Editor へ戻してから開く");
            // 単一スロット: 既に未処理の open_scene があれば 2件目を弾く(上書きで1件目が宙吊りになるのを防ぐ)。
            // ★app.Sub<LoadingState>().sceneLoadJob も見ること。pendingLoadPath は「段階ロードのジョブを作った時点で」
            //   空になるので、ジョブ進行中はここが素通りしていた。その状態で open_scene を受けると、
            //   進行中だったジョブの FinishSceneLoad が【こちらの】遅延応答を消費してしまい、
            //   要求したシーンがまだ読まれていないのに ok が返る（実際に踏んだ: 別シーンの
            //   完了で 9 秒後に ok が返り、要求したシーンのロードはその後に始まっていた）。
            if (app.m_loading || app.Sub<McpIoState>().loadReply.client != 0 || !app.m_editorCtx->pendingLoadPath.empty() || app.Sub<LoadingState>().sceneLoadJob
                || app.m_editorCtx->pendingNewScene)
                throw McpError(McpErr::ModeConflict, "a scene load is already in progress; retry after it completes",
                    "読み込み中のシーンが終わるまで待つ。dx12_ping の sceneLoading が false になったら呼び直す");
            const std::string full = PathResolver::AssetsDir() + rel;
            if (!fs::exists(full)) throw McpNotFoundAsset("scene not found: " + rel,
                "dx12_list_scenes で実在するシーンのパスを確かめる。新しく作るなら dx12_new_scene",
                rel, "scenes", {".json"}, "E_NOT_FOUND_SCENE", "list_scenes", json::object());
            // 遅延ロード: フレーム境界の機構が pendingLoadPath を消費し SceneSerializer::Load を行う。
            // 完了後に app.Sub<McpIoState>().loadReply 経由で sceneName/entityCount/sceneGeneration を返す(遅延同期)。
            app.m_editorCtx->pendingLoadPath    = full;
            app.m_editorCtx->pendingLoadSkipConfirm = true;   // 未保存モーダルを出さない（AI は押せない）
            app.Sub<McpIoState>().loadReply = deferred;
            isDeferred = true;
        });

    app.McpDefine("open_project", "path:string", MCP_REG_HANDLER
        {
            // プロジェクトを開く(ランチャーのクリックと同等)。path はプロジェクトルート絶対パス。
            // BeginProjectLoad は数フレームかけて非同期にロードする(スプラッシュ表示→シーン差替)ので、
            // ここでは開始だけして即応答する。完了確認は dx12_ping の currentScene で行える。
            if (busyPlaying)
                throw McpError(McpErr::ModeConflict, "cannot open project while Playing; call dx12_stop first",
                    "先に dx12_stop で Editor へ戻してから開く");
            if (app.m_loading)
                throw McpError(McpErr::ModeConflict, "a project load is already in progress; retry after it completes",
                    "プロジェクトの読み込みが終わるまで待つ（dx12_ping が currentScene を返すようになったら終わり）");
            if (app.Sub<McpIoState>().loadReply.client != 0 || !app.m_editorCtx->pendingLoadPath.empty() || app.Sub<LoadingState>().sceneLoadJob)
                throw McpError(McpErr::ModeConflict, "a scene load is already in progress; retry after it completes",
                    "読み込み中のシーンが終わるまで待つ。dx12_ping の currentScene が変わったら呼び直す");
            // 人が Project 窓などから切り替え・閉じる操作の確認を待っている間は、割り込んで別のプロジェクトを開かない
            // （確認の答えで、開いた後のプロジェクトのシーンを保存・破棄してしまう / 人の確認が宙に浮くのを防ぐ）。
            if (app.HumanDiscardRequestPending())
                throw McpError(McpErr::ModeConflict, "a human is answering an unsaved-changes / project-switch prompt; retry after it is closed",
                    "人が未保存の確認（または別のプロジェクトへの切り替え）に答えている最中。閉じたら呼び直す（dx12_ping の sceneDirty を見る）");
            const std::string root = params.value("path", std::string());
            if (root.empty()) throw McpError(McpErr::InvalidParam, "missing 'path' (project root absolute path)",
                "path にプロジェクトのルートフォルダの絶対パス（.dx12proj がある所。例: C:/Users/me/Documents/dev/game/Nocturne）");
            if (std::error_code ec; !fs::exists(fs::path(PathResolver::Utf8ToWide(root)), ec) || !fs::is_directory(fs::path(PathResolver::Utf8ToWide(root)), ec))
                throw McpError(McpErr::NotFound, "project folder not found: " + root,
                    "path はプロジェクトのルートフォルダの絶対パス。フォルダが実在するか確かめる");
            ProjectInfo info;
            if (!ProjectManager::ProjectFromFolder(root, info))
                throw McpError(McpErr::NotFound, "not a project folder: " + root,
                    ".dx12proj があるフォルダを渡す（assets フォルダではなくその 1 つ上）");
            app.BeginProjectLoad(info, /*isNew=*/false);
            resp["ok"] = true;
            resp["result"] = {{"name", info.name}, {"rootDir", info.rootDir},
                              {"defaultScene", info.defaultScene}, {"loading", true}};
        });

    app.McpDefine("list_scenes", "", MCP_REG_HANDLER
        {
            json arr = json::array();
            const std::string root = PathResolver::AssetsDir();      // 末尾 '/'
            const fs::path scenesDir = fs::path(root) / "scenes";    // scenes/ 配下のみシーン扱い
            if (fs::exists(scenesDir))
            {
                for (const auto& de : fs::recursive_directory_iterator(scenesDir))
                {
                    if (!de.is_regular_file() || de.path().extension() != ".json") continue;
                    // 分割保存のセルファイル（foo.parts/cell_*.json）はシーンではない（foo.json が本体）
                    if (de.path().parent_path().extension() == ".parts") continue;
                    std::string relPath = fs::relative(de.path(), fs::path(root)).generic_string();
                    arr.push_back({{"path", relPath}, {"name", de.path().stem().string()}});
                }
            }
            resp["ok"] = true;
            resp["result"] = std::move(arr);
        });

    app.McpDefine("list_assets", "type:string", MCP_REG_HANDLER
        {
            const std::string filter = params.value("type", std::string());
            json arr = json::array();
            const std::string root = PathResolver::AssetsDir();
            // ext + 相対パスで分類。.json は scenes/ 配下だけ "scene"(game.json/sceneflow.json 等を除外)。
            auto classify = [](std::string ext, const std::string& relPath) -> std::string {
                std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
                if (ext == ".gltf" || ext == ".glb" || ext == ".fbx" || ext == ".obj") return "model";
                if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".dds" ||
                    ext == ".tga" || ext == ".bmp") return "texture";
                if (ext == ".lua") return "script";
                if (ext == ".hlsl") return "shader";
                if (ext == ".wav" || ext == ".mp3" || ext == ".ogg") return "audio";
                if (ext == ".json")
                    return (relPath.rfind("scenes/", 0) == 0 && relPath.find(".parts/") == std::string::npos) ? "scene" : std::string();
                if (ext == ".prefab") return "prefab";
                return std::string();
            };
            if (fs::exists(fs::path(root)))
            {
                for (const auto& de : fs::recursive_directory_iterator(fs::path(root)))
                {
                    if (!de.is_regular_file()) continue;
                    std::string relPath = fs::relative(de.path(), fs::path(root)).generic_string();
                    std::string type = classify(de.path().extension().string(), relPath);
                    if (type.empty()) continue;
                    if (!filter.empty() && type != filter) continue;
                    arr.push_back({{"path", relPath}, {"type", type}, {"name", de.path().stem().string()}});
                }
            }
            resp["ok"] = true;
            resp["result"] = std::move(arr);
        });

    app.McpDefine("spawn_model", "name:string,path:string,position:any", MCP_REG_HANDLER
        {
            if (busyPlaying)
                throw McpError(McpErr::ModeConflict, "cannot spawn while Playing; call dx12_stop first",
                    "dx12_stop で Editor へ戻してから置く（Play 中に置いても Stop で消える）");
            std::string path = params.value("path", std::string());
            if (path.empty()) throw McpError(McpErr::InvalidParam, "missing 'path'",
                "path に assets 相対のモデル（例: models/tree.glb）を渡す。一覧は dx12_list_assets");
            if (path.front() == '/' || path.find('\\') != std::string::npos ||
                path.find(':') != std::string::npos || path.find("..") != std::string::npos)
                throw McpError(McpErr::InvalidParam, "invalid path (assets 相対のみ)",
                    "path は assets 相対（例: models/tree.glb）。外部のファイルは先に dx12_import_asset で取り込む");
            if (!fs::exists(PathResolver::AssetsDir() + path))
                throw McpNotFoundAsset("model not found: " + path,
                    "dx12_list_assets で実在と綴り（拡張子・大文字小文字）を確かめる。外部のファイルなら dx12_import_asset",
                    path, "", {".glb", ".gltf", ".fbx", ".obj", ".vgeo"}, "E_NOT_FOUND_ASSET", "list_assets",
                    json{{"type", "model"}});
            const auto pos = params.value("position", std::vector<float>{0.0f, 0.0f, 0.0f});
            if (pos.size() != 3) throw McpError(McpErr::InvalidParam, "position must be [x,y,z]",
                "例: position:[0, 0, 5]（ワールド座標の 3 要素）");
            std::string name = params.value("name", std::string());
            if (name.empty()) name = fs::path(path).stem().string();
            // idempotency: 同 key で生成済みかつ有効ならそれを即返す。
            if (!deferred.idempotencyKey.empty())
            {
                auto it = app.Sub<McpJobState>().idempotency.find(deferred.idempotencyKey);
                if (it != app.Sub<McpJobState>().idempotency.end() &&
                    app.m_scene->GetRegistry().valid(static_cast<entt::entity>(it->second)))
                {
                    // ★以前は「要求された」name / meshPath をそのまま返していた。
                    //   キーは idempotency_key だけなので、同じキーで別の path / position を
                    //   投げても ok:true が返り、実体は動かないまま**要求した方のモデル名**を
                    //   報告する。同じキーを使い回して N 個置こうとすると、N 回成功が返って
                    //   実体は 1 個、というのが検知できなかった。
                    //   実体の値（uniquify 済みの NameTag と実際の modelPath）を返す。
                    const entt::entity replayed = static_cast<entt::entity>(it->second);
                    auto& rreg = app.m_scene->GetRegistry();
                    const std::string actualName = rreg.all_of<NameTag>(replayed)
                                                 ? rreg.get<NameTag>(replayed).name : std::string{};
                    const std::string actualPath = rreg.all_of<MeshRenderer>(replayed)
                                                 ? rreg.get<MeshRenderer>(replayed).modelPath : std::string{};
                    resp["ok"] = true;
                    resp["result"] = {{"entityId", it->second}, {"name", actualName},
                                      {"meshPath", actualPath}, {"sceneGeneration", app.m_sceneGeneration},
                                      {"idempotentReplay", true}};
                    if (actualPath != path)
                        resp["result"]["note"] =
                            "同じ idempotency_key で別のモデルが要求されましたが、"
                            "初回に作られたエンティティをそのまま返しています（新規生成はしていません）。"
                            "別の物を置くならキーを変えてください。";
                }
            }
            if (!resp.contains("result"))
            {
                // 実モデルのロードは GPU を伴うため cmdList 有効なフレーム境界で遅延処理。
                // create_entity と同じ pendingSpawns に積む(marker でなく実パスを入れる)。
                PendingSpawnRequest sreq;
                sreq.modelPath = path;
                sreq.position  = { pos[0], pos[1], pos[2] };
                sreq.name      = name;
                sreq.mcp       = deferred;
                app.m_editorCtx->pendingSpawns.push_back(std::move(sreq));
                isDeferred = true;
            }
        });

    app.McpDefine("set_component", "component:string,data:any,entity:int,layer:any,name:string,values:any",
              MCP_REG_HANDLER
        {
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            const std::string comp = params.value("component", std::string());
            if (comp.empty()) throw McpError(McpErr::InvalidParam, "missing 'component'",
                "component に jsonKey を渡す（例: \"pointLight\" / \"rigidBody\"）。一覧は dx12_describe_components");
            // フィールドは 'data'（'values' も別名として許容）。どちらも無ければエラー。
            // 旧実装は無指定を空オブジェクト扱い＝全フィールドをデフォルトで再生成する事故になっていた
            // （onClickEvent 等が黙って消える）。
            json data;
            if (params.contains("data"))        data = params["data"];
            else if (params.contains("values")) data = params["values"];
            // tags だけは文字列の配列(describe_components の記述どおり)。M11: 以前は object 必須のせいで配列を渡すと必ず断られていた。
            const bool tagsArray = (comp == "tags" && data.is_array());
            if (!tagsArray && (!data.is_object() || data.empty()))
                throw McpError(McpErr::InvalidParam,
                    "missing component fields: pass a non-empty 'data' object",
                    "例: data:{\"intensity\": 2.5}（変えたいフィールドだけでよい。名前と型は dx12_describe_components）");
            // 'layer'（どのパーティクルレイヤーを編集するか）はデータではなく【選択子】なので
            // params 直下に書けるほうが自然。実処理側は data の中しか見ないため、ここで移し替える。
            // ★これをやらないと layer 指定が黙って無視され、常に 1 枚目が書き換わる
            //   （実際に踏んだ: 3 枚のレイヤーを作ったのに全部 1 枚目へ上書きされた）。
            if (data.is_object() && params.contains("layer") && !data.contains("layer"))
                data["layer"] = params["layer"];
            // BUG-07: particleEmitter の layer 指定が範囲外・不明なら、黙って汎用マージへ落とさずエラーで返す
            //（ApplyOrphanComponent は「該当なし」と「失敗」の両方で false を返すため、ここで先に検査する）。
            // 検査は Undo の記録より前に行い、失敗した呼び出しが履歴に残らないようにする。
            if (comp == "particleEmitter" && data.is_object() && data.contains("layer"))
            {
                // 放出器が無い場合は ApplyOrphanComponent が 1 枚目を作るので、レイヤー数は 1 として扱う
                auto* curEm = reg.try_get<ParticleEmitter>(e);
                const int layerCount = curEm ? static_cast<int>(curEm->layers.size()) : 1;
                const json& lj = data["layer"];
                bool ok = false;
                if (lj.is_number_integer())
                {
                    const int idx = lj.get<int>();
                    ok = idx >= 0 && idx < std::max(layerCount, 1);
                }
                else if (lj.is_string())
                {
                    ok = curEm ? curEm->FindLayer(lj.get<std::string>()) != nullptr : lj.get<std::string>().empty();
                }
                if (!ok)
                {
                    McpError err(McpErr::InvalidParam,
                                 "set_component: particleEmitter の layer が範囲外または見つかりません",
                                 "layer は 0〜" + std::to_string(std::max(layerCount, 1) - 1)
                                 + " の添字か、既存のレイヤー名。一覧は dx12_list_particle_layers、足すなら dx12_add_particle_layer");
                    err.name = "E_OUT_OF_RANGE";
                    err.cause = "layer が既存のレイヤーを指していない（黙って 1 枚目を書き換えないよう、何も変更せずに断る）";
                    err.details = {{"field", "layer"}, {"value", lj}, {"max", std::max(layerCount, 1) - 1}};
                    throw err;
                }
            }
            app.McpUndo().TrackByJsonKey(e, comp);   // 未知のキーは下で UNKNOWN_COMPONENT になる
            if (comp == "transform")
            {
                // コア不変: 専用処理(set_transform 相当)
                auto& t = reg.get_or_emplace<Transform>(e);
                if (data.contains("position"))
                {
                    auto p = data["position"].get<std::vector<float>>();
                    if (p.size() != 3) throw McpError(McpErr::InvalidParam, "position must be [x,y,z]",
                        "例: data:{\"position\":[0, 1, 0]}（3 要素）");
                    t.position = { p[0], p[1], p[2] };
                }
                if (data.contains("rotation"))
                {
                    auto r = data["rotation"].get<std::vector<float>>();
                    if (r.size() != 3) throw McpError(McpErr::InvalidParam, "rotation must be [x,y,z]",
                        "例: data:{\"rotation\":[0, 90, 0]}（度単位のオイラー角 3 要素）");
                    t.rotation = { r[0], r[1], r[2] };
                    t.useQuaternion = false;
                }
                if (data.contains("quaternion"))
                {
                    auto q = data["quaternion"].get<std::vector<float>>();
                    if (q.size() != 4) throw McpError(McpErr::InvalidParam, "quaternion must be [x,y,z,w]",
                        "例: data:{\"quaternion\":[0, 0, 0, 1]}（[x,y,z,w] の 4 要素）");
                    t.quaternion = { q[0], q[1], q[2], q[3] };
                    t.useQuaternion = true;
                    // set_transform と同じ理由で euler も揃える（保存で姿勢が戻らないように）
                    t.rotation = QuaternionToEulerDegrees(t.quaternion);
                }
                if (data.contains("scale"))
                {
                    auto s = data["scale"].get<std::vector<float>>();
                    if (s.size() != 3) throw McpError(McpErr::InvalidParam, "scale must be [x,y,z]",
                        "例: data:{\"scale\":[1, 1, 1]}（3 要素）");
                    t.scale = { s[0], s[1], s[2] };
                }
            }
            else if (tagsArray)
            {
                // M11: タグは置換(空配列で全部外す)。文字列以外の要素は断る。
                Tag tg;
                for (const auto& s : data)
                {
                    if (!s.is_string()) throw McpError(McpErr::InvalidParam, "tags must be an array of strings",
                        "例: data:[\"enemy\",\"boss\"]（文字列だけの配列）");
                    tg.tags.push_back(s.get<std::string>());
                }
                if (tg.tags.empty()) reg.remove<Tag>(e);
                else                 reg.emplace_or_replace<Tag>(e, std::move(tg));
            }
            // orphan(レジストリ未登録)コンポーネントは専用適用(save/load 経路に触れない)。
            else if (ApplyOrphanComponent(reg, e, comp, data))
            {
                // 適用済み(emplace_or_replace)。
            }
            else
            {
                // 部分更新(マージ): 現在値を書き出してから data を被せる。未指定フィールドが
                // デフォルトへ戻らない(従来は data のみで再生成=丸ごと置換の罠だった)。
                json cur = json::object();
                {
                    JsonArchive curAr(cur);   // §6.1: serialize は Archive 越し（MCP のワイヤ形式は JSON のまま）
                    RuntimeComponentRegistry::Get().ForEach([&](const RuntimeComponentInfo& info) {
                        if (info.serialize) info.serialize(reg, e, curAr);
                    });
                }
                json merged = (cur.contains(comp) && cur[comp].is_object()) ? cur[comp] : json::object();
                // ★rigidBody を【新しく作る】ときだけ、新規作成の既定（摩擦 0.6 / 反発 0.1 / CCD ON）を下敷きにする
                //   （既存の rigidBody の部分更新と、シーン JSON の読み込みは従来どおり。gi.mode と同じ「新規だけ」の方針）。
                if (comp == "rigidBody" && !(cur.contains(comp) && cur[comp].is_object()))
                {
                    merged = json{{"friction", 0.6}, {"restitution", 0.1}, {"continuousCollision", true}};
                }
                merged.update(data);
                // deserialize に emplace-only の型があるため、"上書き(set)" 実現には
                // 既存を remove してから登録済みデシリアライザで再生成する。
                if (!RemoveRegisteredComponent(reg, e, comp))
                    throw McpError(McpErr::UnknownComponent,
                        "unknown/unsupported component: " + comp + " (call dx12_describe_components)",
                        "dx12_describe_components で settable な jsonKey を確かめる。メッシュの見た目は set_pbr / set_color / set_texture、Lua は set_lua_property");
                json ej;
                ej[comp] = merged;        // deserialize は ej.contains(jsonKey) を見る形
                const json& cej = ej;
                JsonArchive ejAr(cej);
                RuntimeComponentRegistry::Get().ForEach([&](const RuntimeComponentInfo& info) {
                    if (info.deserialize) info.deserialize(reg, e, ejAr);
                });
            }
            resp["ok"] = true;
            resp["result"] = {{"entityId", static_cast<u32>(e)}, {"component", comp}};
        });

    app.McpDefine("remove_component", "component:string,entity:int,name:string", MCP_REG_HANDLER
        {
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            const std::string comp = params.value("component", std::string());
            if (comp == "transform" || comp == "name")
                throw McpError(McpErr::InvalidParam, "cannot remove core component (transform/name)",
                    "transform と name は外せない。エンティティごと消すなら dx12_delete_entity、名前を変えるなら dx12_rename_entity");
            app.McpUndo().TrackByJsonKey(e, comp);
            if (!RemoveRegisteredComponent(reg, e, comp))
                throw McpError(McpErr::UnknownComponent,
                    "unknown/unsupported component: " + comp + " (call dx12_describe_components)",
                    "dx12_describe_components で removable な jsonKey を確かめる（get_entity の componentTypes に出る名前）");
            resp["ok"] = true;
            resp["result"] = {{"entityId", static_cast<u32>(e)}, {"removed", comp}};
        });

    // ---- ゲーム内 UI を「押す」（合成ポインタ）----
    // ★AI がテストプレイでメニューを操作できるようにするための口。これが無いと
    //   「タイトルから始めて 1 面をクリアする」のような検証が、UI に触れないので成立しない。
    //   実マウスと同じ経路へ流し込むので、覆われているボタンは**押せないのが正しく再現される**
    //   （名前で onClick を直接呼ぶ実装にすると、そこが嘘になってテストの意味が無くなる）。
    app.McpDefine("ui_click", "name:string,entity:int,x:number,y:number,move:bool", MCP_REG_HANDLER
        {
            if (!app.m_uiSystem) throw McpError(McpErr::InvalidParam, "UI システムが無い",
                "ゲーム内 UI の初期化前。dx12_ping が応答し、シーンが開いてから呼ぶ");
            if (app.Sub<McpIoState>().stepReply.client != 0)
                throw McpError(McpErr::ModeConflict, "a step is already pending; retry shortly",
                    "前の ui_click / step_frames の応答（2〜3 フレーム）を待ってから押す");

            const float uiVw = (app.m_renderW > 0) ? static_cast<float>(app.m_renderW) : 1920.0f;
            const float uiVh = (app.m_renderH > 0) ? static_cast<float>(app.m_renderH) : 1080.0f;

            float lx = 0.0f, ly = 0.0f;
            std::string targetName;
            if (params.contains("name") || params.contains("entity"))
            {
                auto& reg = app.m_scene->GetRegistry();
                const auto e = ResolveMcpEntity(*app.m_scene, params);
                std::vector<UiResolvedRect> rects;
                UISystem::ResolveRects(reg, 0.0f, 0.0f, uiVw, uiVh, rects);
                const UiResolvedRect* rr = nullptr;
                for (const auto& r : rects) if (r.e == e) { rr = &r; break; }
                if (!rr)
                    throw McpError(McpErr::NotFound,
                        "その要素には uiRect が無いか、キャンバスの下にぶら下がっていない",
                        "dx12_ui_tree で構造と resolvedRect を確認すること");
                lx = (rr->min.x + rr->max.x) * 0.5f;
                ly = (rr->min.y + rr->max.y) * 0.5f;
                targetName = reg.all_of<NameTag>(e) ? reg.get<NameTag>(e).name : std::string();
            }
            else if (params.contains("x") && params.contains("y"))
            {
                // 正規化 0..1（ビューポート基準）。解像度に依らないので台本に書ける。
                lx = static_cast<float>(McpFloatParam(params, "x", 0.5f, 0.0f, 1.0f)) * uiVw;
                ly = static_cast<float>(McpFloatParam(params, "y", 0.5f, 0.0f, 1.0f)) * uiVh;
                targetName = "(座標指定)";
            }
            else
            {
                throw McpError(McpErr::InvalidParam, "name / entity か x,y のどちらかが要る",
                    "x,y はビューポート基準の 0..1。何も無い所を押してフォーカスを外すのにも使える");
            }

            const bool moveOnly = params.value("move", false);
            if (moveOnly) app.m_uiSystem->InjectPointerMove(lx, ly);
            else          app.m_uiSystem->InjectPointerClick(lx, ly);

            // 押す→離す→イベント配送で 3 フレーム見る（step_frames と同じ遅延応答に相乗り）。
            app.Sub<McpIoState>().stepExtra = {
                {"target", targetName},
                {"viewportLocal", {{"x", lx}, {"y", ly}}},
                {"viewport", {{"width", uiVw}, {"height", uiVh}}},
                {"moveOnly", moveOnly},
                {"note", "実マウスと同じ経路へ流したので、前面に別の要素が被っていれば"
                         "押せないのが正しい挙動。結果は dx12_ui_tree / ゲーム側の状態で確かめること"}};
            app.Sub<McpIoState>().stepFramesLeft = moveOnly ? 2 : 3;
            app.Sub<McpIoState>().stepFramesRequested = app.Sub<McpIoState>().stepFramesLeft;
            app.Sub<McpIoState>().stepReply = deferred;
            isDeferred = true;
        });

    app.McpDefine("ui_tree", "", MCP_REG_HANDLER
        {
            // ゲーム内 UI ツリーを丸ごと JSON で返す（AI が UI 構造を「見る」ための読み取り API）。
            // 座標はキャンバス空間 px（= uiRect で指定する単位。ビューポート非依存）。
            auto& reg = app.m_scene->GetRegistry();

            std::vector<UiResolvedRect> rects;
            // ★以前は 1920x1080 決め打ちだった。scaleMode=ConstantPixel のキャンバスでは
            //   キャンバス矩形＝ビューポートそのものなので、右下に寄せた要素の resolvedRect が
            //   実際のゲーム画面と食い違い、dx12_ui_audit の画面外/重なり判定もその誤差を継ぐ。
            //   実際に描いている解像度で解決する（未初期化のときだけ 1920x1080 へ倒す）。
            const float uiVw = (app.m_renderW > 0) ? static_cast<float>(app.m_renderW) : 1920.0f;
            const float uiVh = (app.m_renderH > 0) ? static_cast<float>(app.m_renderH) : 1080.0f;
            UISystem::ResolveRects(reg, 0.0f, 0.0f, uiVw, uiVh, rects);
            auto findRect = [&rects](entt::entity e) -> const UiResolvedRect* {
                for (const auto& rr : rects) if (rr.e == e) return &rr;
                return nullptr;
            };

            // 兄弟順つき子リスト（UISystem::ResolveAndDrawCanvases と同じ規約）
            std::unordered_map<entt::entity, std::vector<entt::entity>> children;
            for (auto [e, t] : reg.view<const Transform>().each())
                if (t.parent != entt::null && reg.valid(t.parent))
                    children[t.parent].push_back(e);
            for (auto& [p, list] : children)
                std::stable_sort(list.begin(), list.end(),
                                 [&reg](entt::entity a, entt::entity b)
                                 {
                                     const auto* ra = reg.try_get<UIRect>(a);
                                     const auto* rb = reg.try_get<UIRect>(b);
                                     return (ra ? ra->order : 0) < (rb ? rb->order : 0);
                                 });

            std::function<json(entt::entity)> makeNode = [&](entt::entity e) -> json {
                json n;
                n["entityId"] = static_cast<u32>(e);
                if (const auto* tag = reg.try_get<NameTag>(e)) n["name"] = tag->name;
                json kinds = json::array();
                if (reg.all_of<UICanvas>(e))     kinds.push_back("uiCanvas");
                if (reg.all_of<UIImage>(e))      kinds.push_back("uiImage");
                if (reg.all_of<UIText>(e))       kinds.push_back("uiText");
                if (reg.all_of<UIButton>(e))     kinds.push_back("uiButton");
                if (reg.all_of<UISlider>(e))     kinds.push_back("uiSlider");
                if (reg.all_of<UIToggle>(e))     kinds.push_back("uiToggle");
                if (reg.all_of<UIScrollView>(e)) kinds.push_back("uiScrollView");
                if (reg.all_of<UILayout>(e))     kinds.push_back("uiLayout");
                if (reg.all_of<UIAnimator>(e))   kinds.push_back("uiAnimator");
                n["components"] = std::move(kinds);
                if (const auto* r = reg.try_get<UIRect>(e))
                {
                    n["uiRect"] = {{"anchorMin", {r->anchorMin.x, r->anchorMin.y}},
                                   {"anchorMax", {r->anchorMax.x, r->anchorMax.y}},
                                   {"pivot", {r->pivot.x, r->pivot.y}},
                                   {"offsetMin", {r->offsetMin.x, r->offsetMin.y}},
                                   {"offsetMax", {r->offsetMax.x, r->offsetMax.y}},
                                   {"order", r->order}, {"visible", r->visible},
                                   {"clipChildren", r->clipChildren}};
                    if (r->rotation != 0.0f) n["uiRect"]["rotation"] = r->rotation;
                    if (r->skewX != 0.0f)    n["uiRect"]["skewX"] = r->skewX;
                    // ★alpha / scaleX / scaleY が抜けていた。どれも 0 なら**何も描かれない**のに
                    //   visible:true + 実サイズの resolvedRect が返るので、
                    //   「パネルが出ない」を調べに来た相手がツリーから何も気づけなかった。
                    n["uiRect"]["alpha"]  = r->alpha;
                    n["uiRect"]["scaleX"] = r->scaleX;
                    n["uiRect"]["scaleY"] = r->scaleY;
                    if (r->visible && (r->alpha <= 0.0f || r->scaleX == 0.0f || r->scaleY == 0.0f))
                        n["uiRect"]["invisibleReason"] =
                            (r->alpha <= 0.0f) ? "alpha=0" : "scale=0";
                    if (const UiResolvedRect* rr = findRect(e))
                    {
                        // 解決済み矩形をキャンバス空間 px へ（[x, y, w, h]、キャンバス左上原点）
                        const float cs = (rr->canvasScale > 1e-6f) ? rr->canvasScale : 1.0f;
                        n["resolvedRect"] = {(rr->min.x - rr->canvasOrigin.x) / cs,
                                             (rr->min.y - rr->canvasOrigin.y) / cs,
                                             (rr->max.x - rr->min.x) / cs,
                                             (rr->max.y - rr->min.y) / cs};
                    }
                }
                // 品質監査が「矩形だけ」ではなく可読性・過装飾・入力領域まで判断できるよう、
                // UI の見た目に関わる値を ui_tree に含める。テクスチャ本体等の重いデータは返さない。
                if (const auto* img = reg.try_get<UIImage>(e))
                {
                    n["uiImage"] = {{"texturePath", img->texturePath},
                                    {"color", {img->color.x, img->color.y, img->color.z, img->color.w}},
                                    {"cornerRadius", img->cornerRadius},
                                    {"raycastBlock", img->raycastBlock},
                                    {"shape", img->shape}, {"fillAmount", img->fillAmount},
                                    {"gradientDir", img->gradientDir},
                                    {"gradientScrollSpeed", img->gradientScrollSpeed},
                                    {"outlineWidth", img->outlineWidth},
                                    {"outlineStyle", img->outlineStyle},
                                    {"shadowAlpha", img->shadowColor.w},
                                    {"shadowSoftness", img->shadowSoftness}};
                }
                if (const auto* txt = reg.try_get<UIText>(e))
                {
                    n["text"] = txt->text;
                    n["uiText"] = {{"fontSize", txt->fontSize},
                                   {"color", {txt->color.x, txt->color.y, txt->color.z, txt->color.w}},
                                   {"alignH", txt->alignH}, {"alignV", txt->alignV},
                                   {"wrap", txt->wrap}, {"fontPath", txt->fontPath},
                                   {"outlineWidth", txt->outlineWidth},
                                   {"shadowAlpha", txt->shadowColor.w},
                                   {"letterSpacing", txt->letterSpacing},
                                   {"charAnim", txt->charAnim}, {"rich", txt->rich}};
                }
                if (const auto* btn = reg.try_get<UIButton>(e))
                    n["uiButton"] = {{"onClickEvent", btn->onClickEvent},
                                     {"interactable", btn->interactable}};
                if (const auto* lay = reg.try_get<UILayout>(e))
                    n["uiLayout"] = {{"mode", lay->mode}, {"cellW", lay->cellW},
                                     {"cellH", lay->cellH}, {"spacing", lay->spacing},
                                     {"padding", {lay->padding.x, lay->padding.y,
                                                  lay->padding.z, lay->padding.w}},
                                     {"gridCols", lay->gridCols}};
                if (const auto* anim = reg.try_get<UIAnimator>(e))
                    n["uiAnimator"] = {{"showAnim", anim->showAnim},
                                       {"showDuration", anim->showDuration},
                                       {"showDelay", anim->showDelay},
                                       {"hoverScale", anim->hoverScale},
                                       {"pressScale", anim->pressScale},
                                       {"loopAnim", anim->loopAnim},
                                       {"loopAmount", anim->loopAmount}};
                auto it = children.find(e);
                if (it != children.end() && !it->second.empty())
                {
                    json kids = json::array();
                    for (entt::entity c : it->second) kids.push_back(makeNode(c));
                    n["children"] = std::move(kids);
                }
                return n;
            };

            struct Entry { entt::entity e; int order; };
            std::vector<Entry> canvases;
            for (auto [e, cv] : reg.view<const UICanvas>().each())
                canvases.push_back({e, cv.sortOrder});
            std::stable_sort(canvases.begin(), canvases.end(),
                             [](const Entry& a, const Entry& b) { return a.order < b.order; });

            json arr = json::array();
            for (const Entry& c : canvases)
            {
                const auto& cv = reg.get<UICanvas>(c.e);
                json cn = makeNode(c.e);
                cn["uiCanvas"] = {{"refWidth", cv.refWidth}, {"refHeight", cv.refHeight},
                                  {"scaleMode", cv.scaleMode}, {"sortOrder", cv.sortOrder},
                                  {"visible", cv.visible}};
                arr.push_back(std::move(cn));
            }
            resp["ok"] = true;
            resp["result"] = {{"canvases", std::move(arr)},
                              {"note", "coordinates are canvas-space px (same units as uiRect offsets); "
                                       "resolvedRect = [x, y, w, h] from canvas top-left"}};
        });

    app.McpDefine("describe_components", "component:string", MCP_REG_HANDLER
        {
            const std::string only = params.value("component", std::string());
            json all = McpComponentSchema();
            if (only.empty())
            {
                resp["ok"] = true;
                resp["result"] = std::move(all);
            }
            else
            {
                json filtered = json::array();
                for (auto& c : all["components"])
                    if (c.value("jsonKey", std::string()) == only) filtered.push_back(c);
                if (filtered.empty())
                    throw McpError(McpErr::UnknownComponent, "unknown component: " + only,
                        "only は jsonKey（例: \"pointLight\"）。only を外して呼ぶと全部の一覧が返る");
                resp["ok"] = true;
                resp["result"] = {{"components", std::move(filtered)}};
            }
        });

    app.McpDefine("describe_lua_api", "", MCP_REG_HANDLER
        {
            // Lua スクリプトから使えるバインディング一覧(静的)。MCP のコンポーネントと
            // Lua から読める API のズレ(entity.boxCollider は nil 等)を AI に伝えるため。
            resp["ok"] = true;
            resp["result"] = McpLuaApi();
        });

    app.McpDefine("set_parent", "entity:int,name:string,parent:any", MCP_REG_HANDLER
        {
            auto& reg = app.m_scene->GetRegistry();
            const auto child = ResolveMcpEntity(*app.m_scene, params);   // entity か name で子を指定
            const u32 pid = params.value("parent", 0xFFFFFFFFu);
            entt::entity parent = entt::null;
            if (pid != 0xFFFFFFFFu)
            {
                parent = static_cast<entt::entity>(pid);
                if (!reg.valid(parent)) throw std::runtime_error("invalid parent id");
                // サイクル検出: parent の祖先鎖に child が現れたら拒否(O(N))。
                // 祖先鎖自体が既に相互参照で壊れていても抜けられるよう深さ上限を置く。
                int depth = 0;
                for (entt::entity cur = parent; cur != entt::null && depth < 4096; ++depth)
                {
                    if (cur == child) throw std::runtime_error("would create cycle");
                    auto* t = reg.try_get<Transform>(cur);
                    cur = t ? t->parent : entt::null;
                }
                if (depth >= 4096) throw std::runtime_error("parent chain broken (cycle)");
            }
            app.McpUndo().Track<Transform>(child);
            auto& t = reg.get_or_emplace<Transform>(child);
            t.parent = parent;   // 階層は Transform.parent が駆動。SerializeEntity に自動反映。
            resp["ok"] = true;
        });

    app.McpDefine("group_entities", "color:any,entities:any,folder:string,name:string,names:any,parent:any", MCP_REG_HANDLER
        {
            // 複数エンティティをまとめる。
            //   folder 指定あり: 整理用のフォルダ（Folder）を作る。ヒエラルキーの Ctrl+G と同じ。★1 回の Undo。★ワールド位置は保つ。
            //   folder 指定なし: 従来どおり空の親(グループ)。親は原点・無回転・スケール1で作るので、子のワールド行列は変わらない＝見た目は動かない。
            auto& reg = app.m_scene->GetRegistry();

            // entities(id / guid / 名前の配列) と names(名前配列) の両方を受ける
            std::vector<entt::entity> targets;
            if (params.contains("entities"))
                for (const auto& v : params["entities"])
                    targets.push_back(resolveFlexible(reg, v, "entities"));
            if (params.contains("names"))
            {
                // 名前 → 最初に見つかる 1 体（従来の線形走査と同じ解決）。件数が多いとき（M×N の 2 乗）は索引を 1 回だけ作る
                std::unordered_map<std::string, entt::entity> nameIndex;
                const bool useIndex = params["names"].size() > 8;
                if (useIndex)
                    for (auto [oe, tag] : reg.view<NameTag>().each())
                        nameIndex.emplace(tag.name, oe);   // emplace は既存キーを上書きしない＝最初の 1 体
                for (const auto& v : params["names"])
                {
                    const std::string want = v.get<std::string>();
                    entt::entity found = entt::null;
                    if (useIndex)
                    {
                        const auto it = nameIndex.find(want);
                        if (it != nameIndex.end()) found = it->second;
                    }
                    else
                        for (auto [oe, tag] : reg.view<NameTag>().each())
                            if (tag.name == want) { found = oe; break; }
                    if (found == entt::null) throw McpError(McpErr::NotFound, "entity not found: " + want,
                        "names は完全一致の名前。dx12_find_entity で確かめるか、entities に id で渡す");
                    targets.push_back(found);
                }
            }
            if (targets.empty()) throw std::runtime_error("missing 'entities' or 'names'");

            if (params.contains("folder") && params["folder"].is_string())
            {
                // ---- フォルダを作る（HierarchyPanel の Ctrl+G と同じ関数 hier::CreateFolder）----
                if (!app.m_editorCtx) throw McpError(McpErr::ModeConflict, "editor context unavailable",
                    "フォルダの作成は Undo を積むため、エディタ起動中にだけ使える");
                std::string base = params["folder"].get<std::string>();
                if (base.empty()) base = "Folder";
                auto taken = [&](const std::string& s) {
                    for (auto [oe, tag] : reg.view<NameTag>().each()) if (tag.name == s) return true;
                    return false;
                };
                std::string fname = base;
                for (int n = 2; taken(fname); ++n) fname = base + "_" + std::to_string(n);

                entt::entity parentOverride = entt::null;
                if (params.contains("parent") && !params["parent"].is_null())
                {
                    parentOverride = resolveFlexible(reg, params["parent"], "parent");
                    if (!reg.all_of<Transform>(parentOverride)) throw std::runtime_error("parent has no Transform");
                }
                int color = -1;
                if (params.contains("color") && !params["color"].is_null())
                {
                    if (params["color"].is_number_integer()) color = params["color"].get<int>();
                    else
                    {
                        color = folderstyle::ParseColor(params["color"].get<std::string>());
                        if (color == -2) throw std::runtime_error("color: 赤/橙/黄/緑/水/青/紫/桃 または red/orange/yellow/green/cyan/blue/purple/pink、#RRGGBB、none");
                    }
                }
                const size_t before = reg.storage<EditorFolder>().size();
                const entt::entity folder = hier::CreateFolder(reg, *app.m_editorCtx, targets, fname.c_str(), parentOverride, color);
                if (folder == entt::null || reg.storage<EditorFolder>().size() == before)
                    throw std::runtime_error("folder was not created");
                app.m_editorCtx->Select(folder);
                size_t moved = 0;
                for (auto [e2, t2] : reg.view<Transform>().each()) if (t2.parent == folder) ++moved;
                const auto* gd = reg.try_get<EntityGuid>(folder);
                resp["ok"] = true;
                resp["result"] = nlohmann::json{
                    {"folderId", static_cast<u32>(folder)},
                    {"folder", gd ? FormatEntityGuidHex(gd->value) : std::string()},
                    {"guid", gd ? FormatEntityGuidHex(gd->value) : std::string()},
                    {"name", fname},
                    {"count", moved},
                    {"sceneGeneration", app.m_sceneGeneration},
                };
                Logger::Info("MCP group_entities: フォルダ '{}' に {} 件をまとめました", fname, moved);
                return;
            }

            // 祖先も対象に含まれている子は除く(親ごと動くので二重に付け替えない)。
            // 対象が多いとき線形探索だと M の 2 乗になるので集合で引く
            const std::unordered_set<entt::entity> targetSet(targets.begin(), targets.end());
            auto inTargets = [&](entt::entity e) { return targetSet.count(e) != 0; };
            std::unordered_set<entt::entity> memberSet;
            std::vector<std::pair<entt::entity, entt::entity>> members;   // (子, 元の親)
            for (entt::entity e : targets)
            {
                if (!reg.all_of<Transform>(e)) continue;
                if (reg.all_of<GridPlane>(e)) continue;    // 内部用グリッドは巻き込まない
                bool ancestorIncluded = false;
                entt::entity cur = reg.get<Transform>(e).parent;
                for (int d = 0; cur != entt::null && reg.valid(cur) && d < 4096; ++d)
                {
                    if (inTargets(cur)) { ancestorIncluded = true; break; }
                    auto* pt = reg.try_get<Transform>(cur);
                    cur = pt ? pt->parent : entt::null;
                }
                if (ancestorIncluded) continue;
                if (!memberSet.insert(e).second) continue;  // 重複指定
                members.emplace_back(e, reg.get<Transform>(e).parent);
            }
            if (members.empty()) throw std::runtime_error("no groupable entities (all nested under each other?)");

            // 名前は重複したら連番(後から name 指定で引けるように)
            std::string base = params.value("name", std::string("Group"));
            if (base.empty()) base = "Group";
            auto taken = [&](const std::string& s) {
                for (auto [oe, tag] : reg.view<NameTag>().each()) if (tag.name == s) return true;
                return false;
            };
            std::string gname = base;
            for (int n = 2; taken(gname); ++n) gname = base + "_" + std::to_string(n);

            // 元の親が全員同じならグループもそこへ入れる(階層の位置を保つ)
            const entt::entity commonParent = members.front().second;
            const bool sameParent = std::all_of(members.begin(), members.end(),
                [&](const auto& m) { return m.second == commonParent; });

            entt::entity group = reg.create();
            reg.emplace<NameTag>(group, NameTag{gname});
            Transform gt{};
            if (sameParent) gt.parent = commonParent;
            reg.emplace<Transform>(group, gt);
            for (const auto& m : members)
                reg.get<Transform>(m.first).parent = group;

            // エディタの Ctrl+G と同じく Undo 可能にする(AI がまとめた整理を取り消せる)
            if (app.m_editorCtx)
            {
                app.m_editorCtx->undoSystem.PushCommand(std::make_unique<GroupCommand>(
                    &reg, gname, group, sameParent ? commonParent : entt::null, members));
                app.m_editorCtx->Select(group);
            }

            resp["ok"] = true;
            resp["result"] = nlohmann::json{
                {"groupId", static_cast<u32>(group)},
                {"name", gname},
                {"count", members.size()},
                {"sceneGeneration", app.m_sceneGeneration},
            };
            Logger::Info("MCP group_entities: '{}' に {} 件をまとめました", gname, members.size());
        });

    app.McpDefine("ungroup_folder", "folder:any", MCP_REG_HANDLER
        {
            // フォルダを解除する（1 段）。中身はフォルダの親（無ければルート）へ出る。ワールド位置は保つ。1 回の Undo。
            auto& reg = app.m_scene->GetRegistry();
            if (!params.contains("folder")) throw std::runtime_error("missing 'folder'");
            const entt::entity f = resolveFlexible(reg, params["folder"], "folder");
            if (!eflags::Self<EditorFolder>(reg, f)) throw McpError(McpErr::InvalidParam, "entity is not a folder",
                "folder には dx12_group_entities の folder で作ったフォルダ（list_entities の isFolder:true）を渡す");
            if (!app.m_editorCtx) throw McpError(McpErr::ModeConflict, "editor context unavailable",
                "フォルダの解除は Undo を積むため、エディタ起動中にだけ使える");
            const std::string fname = reg.all_of<NameTag>(f) ? reg.get<NameTag>(f).name : std::string();
            const std::vector<entt::entity> moved = hier::UngroupFolders(reg, *app.m_editorCtx, {f});
            resp["ok"] = true;
            resp["result"] = nlohmann::json{
                {"name", fname},
                {"count", moved.size()},
                {"sceneGeneration", app.m_sceneGeneration},
            };
            Logger::Info("MCP ungroup_folder: '{}' を解除（中身 {} 件）", fname, moved.size());
        });

    app.McpDefine("rename_entity", "entity:any,name:string", MCP_REG_HANDLER
        {
            // ここの "name" は新しい名前。エンティティ指定は entity(id) のみ(name 引きは曖昧なので不可)。
            const auto e = static_cast<entt::entity>(params.value("entity", 0xFFFFFFFFu));
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.valid(e)) throw McpError(McpErr::NotFound, "invalid entity id",
                "entity に今のシーンの entityId を渡す（rename_entity は name を新しい名前に使うので id 指定のみ。dx12_find_entity で id を引く）");
            if (!reg.all_of<NameTag>(e)) throw McpError(McpErr::NotFound, "entity has no NameTag",
                "名前を持たない内部エンティティ（グリッド等）は改名できない。dx12_list_entities に出る物を選ぶ");
            std::string base = params.value("name", std::string());
            if (base.empty()) throw std::runtime_error("missing 'name'");
            auto taken = [&](const std::string& s) {
                for (auto [oe, tag] : reg.view<NameTag>().each())
                    if (oe != e && tag.name == s) return true;
                return false;
            };
            std::string name = base;
            int n = 2;            // 重複時は連番付与(MakeUniqueName 相当をインライン)
            while (taken(name)) name = base + "_" + std::to_string(n++);
            const std::string oldName = reg.get<NameTag>(e).name;
            app.McpUndo().Track<NameTag>(e);
            reg.get<NameTag>(e).name = name;
            // 名前で結ばれた参照（Lua の entity プロパティ / Trigger の filter・target）を
            // 追従させる。これが無いとリネームした瞬間に無言で切れる。
            RewriteEntityNameRefs(reg, oldName, name);
            // 参照の書き換えは他のエンティティに及ぶので、エディタのリネームと同じコマンドで戻す
            // （ここで積んだ物は MCP の呼び出しとして横取りされ、NameTag の値と 1 エントリにまとまる）
            if (oldName != name && app.m_editorCtx && app.m_engineMode == Application::EngineMode::Editor)
                app.m_editorCtx->undoSystem.PushCommand(std::make_unique<RenameRefsCommand>(&reg, oldName, name));
            resp["ok"] = true;
            resp["result"] = {{"name", name}, {"previousName", oldName}};
        });

    app.McpDefine("ping", "", MCP_REG_HANDLER
        {
            const int entityCount = static_cast<int>(app.m_scene->GetRegistry().view<NameTag>().size());   // 単一型の view は size() が正確（全走査しない）
            // フリート運用の観測値（加算キー）。VRAM は「このプロセス」の使用量と OS の予算。取れなければ -1。
            double vramUsedMB = -1.0, vramBudgetMB = -1.0;
            if (app.m_graphicsDevice)
            {
                double u = 0.0, b = 0.0;
                if (fleet::QueryVideoMemoryMB(app.m_graphicsDevice->GetDevice(), u, b)) { vramUsedMB = u; vramBudgetMB = b; }
            }
            const auto& fleetGuard = fleet::Instance();
            resp["ok"] = true;
            resp["result"] = {
                {"pong", true},
                {"mode", app.m_engineMode == Application::EngineMode::Playing ? "Playing" : "Editor"},
                {"entityCount", entityCount},
                {"sceneGeneration", app.m_sceneGeneration},
                {"sceneDirty", app.m_editorCtx->IsSceneDirty()},   // 未保存の変更があるか
                // シーン/プロジェクトの読み込み中か。true の間は open_scene / new_scene / open_project が
                // E_MODE_CONFLICT で断られる。起動直後の操作はこれが false になってから。
                {"sceneLoading", app.m_loading || app.Sub<LoadingState>().sceneLoadJob != nullptr || app.Sub<McpIoState>().loadReply.client != 0
                                 || !app.m_editorCtx->pendingLoadPath.empty() || app.m_editorCtx->pendingNewScene},
                {"projectLoading", app.m_loading},
                // MCP セッション中は編集の 2 秒後に自動で本保存されるので、sceneDirty は
                // 一瞬しか true にならない。未保存の確認モーダルも出ない（＝ここで止まらない）。
                {"aiAutoSave", app.m_editorCtx->aiSessionEver},
                // 決定論ステップが時間を止めているか（true なら次の step_frames まで進まない）
                {"paused", app.m_editorCtx->paused},
                {"savePending", app.m_editorCtx->mcpSaveCountdown >= 0.0f},
                // ★TS 側はこれまで「エンジンログに混ざる絶対パス」から assets ディレクトリを
                //   推定していた（#20-3）。ここで正確に返すので推定は不要。
                {"assetsDir", PathResolver::AssetsDir()},
                {"scriptsDir", PathResolver::ScriptsDir()},
                {"baseDir", PathResolver::BaseDir()},
                {"projectShaderDir", PathResolver::ProjectShaderDir()},
                {"cwd", std::filesystem::current_path().string()},
                // 仮想入力モード（AI が OS のカーソル/フォーカスを奪わず UI を操作する）と --background の状態。
                {"virtualInput", vinput::Enabled()},
                {"background", BackgroundModeName(app.m_bgOptions.mode)},
                // 表示倍率（1.0 = 100%）。エディタの UI 倍率 = OS の倍率（--dpi-scale があればそれ）。
                // imgui_pointer 等の座標は【物理クライアント px】（論理 px ではない）。論理 = 物理 ÷ dpiScale。
                {"dpiScale", app.m_imguiManager ? app.m_imguiManager->GetUiScale() : 1.0f},
                {"protocolVersion", 4},
                // ---- マニフェスト（TS サーバが「method 表が変わったか」を 1 往復で知るための加算キー）----
                // manifestHash は表を組んだ時に 1 度だけ計算したもの（ここでは計算しない）。
                {"manifestHash", app.Sub<McpJobState>().manifestHash},
                {"manifestProtocol", 1},
                {"engineVersion", kEngineVersion},
                {"engineStartedAtMs", McpEngineStartedAtMs()},   // プロセス起動の epoch ms。再起動の検知に使う
                {"methodCount", app.Sub<McpJobState>().methods.size()},
                // ---- フリート（複数エンジン管理）用の加算キー ----
                {"pid", static_cast<unsigned>(GetCurrentProcessId())},
                {"instanceId", fleetGuard.InstanceId()},
                {"uptimeSec", fleetGuard.UptimeSec()},
                {"idleSec", fleetGuard.IdleSec()},          // 最後の MCP 操作(ping / describe_mcp_manifest 除く)か実入力からの秒
                {"idleExitMin", fleetGuard.IdleExitMin()},  // 0 = 自動終了なし
                {"ownerPid", static_cast<unsigned>(fleetGuard.OwnerPid())},   // 0 = 親の監視なし
                {"vramUsedMB", vramUsedMB},
                {"vramBudgetMB", vramBudgetMB},
                {"safety", McpSafetyInfoJson()}   // M5: guarded ゲート / 冪等ストア / ジャーナル（ApplicationMcpManifest.cpp）
            };
            // 現在のシーン。currentScene = assets 相対（open_scene に渡せる形。assets の外なら null）、
            // currentSceneProjectPath = プロジェクトルート相対（未保存の自動退避は ".dx12/untitled/..."）。
            mcpscene::AddTo(resp["result"], mcpscene::Resolve(app.m_editorCtx->currentScenePath, PathResolver::AssetsDir(), PathResolver::BaseDir()),
                            "currentScene", "currentSceneProjectPath");
        });

    app.McpDefine("find_entity", "name:string", MCP_REG_HANDLER
        {
            const std::string name = params.value("name", std::string());
            if (name.empty()) throw McpError(McpErr::InvalidParam, "missing 'name'",
                "name に探す名前（完全一致）を渡す。前方一致で探すなら dx12_list_entities の name_prefix");
            auto ent = app.m_scene->FindEntity(name);
            resp["ok"] = true;
            if (ent.IsValid())
                resp["result"] = {{"entityId", static_cast<u32>(ent.GetHandle())}, {"name", name}};
            else
                resp["result"] = nullptr;
        });

    app.McpDefine("query_entities", "box:any,limit:int,offset:int,tag:string", MCP_REG_HANDLER
        {
            auto& reg = app.m_scene->GetRegistry();
            const std::string tag = params.value("tag", std::string());
            std::vector<entt::entity> hits;
            if (params.contains("box") && params["box"].is_array() && params["box"].size() == 4)
            {
                auto b = params["box"].get<std::vector<float>>();
                hits = app.m_scene->QueryInBox(b[0], b[1], b[2], b[3], tag);  // minX,minZ,maxX,maxZ
            }
            else if (!tag.empty())
            {
                hits = app.m_scene->QueryByTag(tag);
            }
            else
            {
                throw McpError(McpErr::InvalidParam, "provide 'tag' and/or 'box':[minX,minZ,maxX,maxZ]",
                    "タグで絞るなら tag:\"enemy\"、範囲で絞るなら box:[minX, minZ, maxX, maxZ]（両方でも可）");
            }
            // ページング（list_entities と同じ規則）: limit 省略 = 既定 10000 件で打ち切り・limit:0 は無制限
            constexpr size_t kDefaultLimit = 10000;
            const long long limitIn = params.value("limit", -1LL);
            const size_t offset     = static_cast<size_t>((std::max)(0LL, params.value("offset", 0LL)));
            const size_t limit      = limitIn < 0 ? kDefaultLimit : (limitIn == 0 ? (std::numeric_limits<size_t>::max)() : static_cast<size_t>(limitIn));
            json arr = json::array();
            size_t matched = 0;
            for (auto e : hits)
            {
                if (!reg.valid(e)) continue;
                ++matched;
                if (matched <= offset || arr.size() >= limit) continue;
                std::string nm = reg.all_of<NameTag>(e) ? reg.get<NameTag>(e).name : std::string();
                arr.push_back({{"entityId", static_cast<u32>(e)}, {"name", nm}});
            }
            resp["ok"] = true;
            resp["result"] = {{"entities", arr}, {"count", arr.size()}, {"total", matched}, {"offset", offset}};
            if (offset + arr.size() < matched)
            {
                resp["result"]["truncated"] = true;
                resp["result"]["nextOffset"] = offset + arr.size();
            }
        });

    app.McpDefine("select_entity", "entity:int,name:string", MCP_REG_HANDLER
        {
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            app.m_editorCtx->Select(e);
            resp["ok"] = true;
            resp["result"] = {{"selected", static_cast<u32>(e)}};
        });

    app.McpDefine("focus_camera", "entity:int,name:string", MCP_REG_HANDLER
        {
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.all_of<Transform>(e))
                throw McpError(McpErr::NotFound, "entity has no Transform",
                    "Transform を持たないエンティティには寄れない。dx12_list_entities で 3D の物を選ぶ");
            const auto& t = reg.get<Transform>(e);
            float dist = 8.0f;
            if (reg.all_of<MeshRenderer>(e))
            {
                const auto& mr = reg.get<MeshRenderer>(e);
                float maxExtent = 0.0f;
                for (const auto* mesh : mr.meshes)
                {
                    if (!mesh) continue;
                    auto mn = mesh->GetAABBMin();
                    auto mx = mesh->GetAABBMax();
                    maxExtent = std::max({maxExtent,
                        (mx.x - mn.x) * t.scale.x, (mx.y - mn.y) * t.scale.y, (mx.z - mn.z) * t.scale.z});
                }
                if (maxExtent > 0.0f) dist = std::clamp(maxExtent * 2.0f, 2.0f, 100.0f);
            }
            DirectX::XMFLOAT3 wpos = t.position;
            if (t.parent != entt::null && reg.valid(t.parent))
            {
                DirectX::XMFLOAT4X4 wf;
                DirectX::XMStoreFloat4x4(&wf, ComputeWorldMatrix(reg, e));
                wpos = { wf._41, wf._42, wf._43 };
            }
            // インスタンス群は全インスタンスの合成 AABB の中心へ寄り、広がりで距離を決める
            if (const auto* igrp = reg.try_get<InstanceGroup>(e); igrp && igrp->_set && !igrp->_set->items.empty())
            {
                DirectX::XMFLOAT3 gmn, gmx; bool ghas = false;
                if (McpWorldAabb(reg, e, gmn, gmx, ghas) && ghas)
                {
                    wpos = { (gmn.x + gmx.x) * 0.5f, (gmn.y + gmx.y) * 0.5f, (gmn.z + gmx.z) * 0.5f };
                    const float ext = std::max({gmx.x - gmn.x, gmx.y - gmn.y, gmx.z - gmn.z});
                    if (ext > 0.0f) dist = std::clamp(ext * 1.2f, 2.0f, 2000.0f);
                }
            }
            auto fwd = app.m_camera->GetForward();
            DirectX::XMFLOAT3 camPos{ wpos.x - fwd.x * dist, wpos.y - fwd.y * dist, wpos.z - fwd.z * dist };
            app.m_camera->SetPosition(camPos);
            resp["ok"] = true;
            resp["result"] = {{"cameraPos", {camPos.x, camPos.y, camPos.z}},
                              {"target", {wpos.x, wpos.y, wpos.z}}, {"distance", dist}};
        });

    app.McpDefine("set_pbr", "alphaCutoff:any,alphaMode:string,anisotropy:any,anisotropyRotation:any,anisotropyRotationDeg:any,"
              "aoStrength:any,clearCoat:any,clearCoatRoughness:any,emissiveColor:any,emissiveIntensity:any,"
              "entity:int,ior:any,metallic:any,name:string,opacity:any,roughness:any,sheenColor:any,sheenRoughness:any,"
              "specularColor:any,specularFactor:any,uvScaleU:any,uvScaleV:any", MCP_REG_HANDLER
        {
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.all_of<MeshRenderer>(e))
                throw McpError(McpErr::NotFound, "entity has no MeshRenderer",
                    "set_pbr はメッシュ（モデル / プリミティブ）にだけ効く。ライトは set_component の pointLight / spotLight / directionalLight（太陽は dx12_set_sun）、UI は uiImage");
            app.McpUndo().Track<MeshRenderer>(e);
            auto& mr = reg.get<MeshRenderer>(e);
            if (params.contains("metallic"))  mr.overrideMetallic  = params["metallic"].get<float>();
            if (params.contains("roughness")) mr.overrideRoughness = params["roughness"].get<float>();
            // ---- マテリアル AO ----
            // aoStrength: 0..1 でその強さ（0 = AO オフ）、負で「モデルの値（glTF occlusionTexture.strength）に従う」へ戻す。
            //             モデルが AO を持たないときは保存されるだけで絵は変わらない（get_entity の bakedTextures[].hasAO）。
            if (params.contains("aoStrength"))
            {
                const float v = params["aoStrength"].get<float>();
                mr.overrideAoStrength = (v < 0.0f) ? -1.0f : std::clamp(v, 0.0f, 1.0f);
            }
            // ---- 拡張シェーディング（クリアコート / 異方性 / シーン(布) / スペキュラ・IOR。glTF の KHR_materials_* と同じ意味）----
            // 数値の欄は「負 または null = 材質に従う」へ戻す。例外: anisotropy は -1..1 の値域に負が入るので null だけで戻す。
            //   clearCoat 0..1 / clearCoatRoughness 0..1 / anisotropy -1..1 / anisotropyRotation ラジアン（anisotropyRotationDeg は度）
            //   sheenColor [r,g,b] 0..1 / sheenRoughness 0..1 / specularFactor 0..1 / specularColor [r,g,b] 0..16 / ior 1..5
            {
                auto& ov = mr.overrideShading;
                auto num01 = [&](const char* key, f32& dst, f32 hi)
                {
                    if (!params.contains(key)) return;
                    const auto& v = params[key];
                    if (v.is_null()) { dst = -1.0f; return; }
                    if (!v.is_number())
                        throw McpError(McpErr::InvalidParam, std::string(key) + " は数値（負 / null で材質に従う）",
                            std::string("例: ") + key + ":0.5。材質に従う状態へ戻すなら " + key + ":-1");
                    const f32 x = v.get<f32>();
                    dst = (x < 0.0f || !std::isfinite(x)) ? -1.0f : std::clamp(x, 0.0f, hi);
                };
                auto rgb = [&](const char* key, f32 (&dst)[3], f32 hi)
                {
                    if (!params.contains(key)) return;
                    const auto& v = params[key];
                    if (v.is_null()) { dst[0] = dst[1] = dst[2] = -1.0f; return; }
                    if (!v.is_array() || v.size() < 3 || !v[0].is_number() || !v[1].is_number() || !v[2].is_number())
                        throw McpError(McpErr::InvalidParam, std::string(key) + " は [r,g,b]（リニア。null で材質に従う）",
                            std::string("例: ") + key + ":[0.8, 0.2, 0.1]");
                    const f32 r = v[0].get<f32>(), g = v[1].get<f32>(), b = v[2].get<f32>();
                    if (r < 0.0f || g < 0.0f || b < 0.0f) { dst[0] = dst[1] = dst[2] = -1.0f; return; }
                    dst[0] = std::clamp(r, 0.0f, hi); dst[1] = std::clamp(g, 0.0f, hi); dst[2] = std::clamp(b, 0.0f, hi);
                };
                num01("clearCoat", ov.clearCoat, 1.0f);
                num01("clearCoatRoughness", ov.clearCoatRoughness, 1.0f);
                if (params.contains("anisotropy"))
                {
                    const auto& v = params["anisotropy"];
                    if (v.is_null()) { ov.anisotropySet = false; ov.anisotropy = 0.0f; }
                    else if (v.is_number()) { ov.anisotropySet = true; ov.anisotropy = std::clamp(v.get<f32>(), -1.0f, 1.0f); }
                    else throw McpError(McpErr::InvalidParam, "anisotropy は -1..1 の数値（null で材質に従う）",
                                        "例: anisotropy:0.6（接線方向に伸びる）/ -0.6（従法線方向）。戻すなら anisotropy:null");
                }
                if (params.contains("anisotropyRotation") || params.contains("anisotropyRotationDeg"))
                {
                    const bool deg = params.contains("anisotropyRotationDeg");
                    const auto& v = params[deg ? "anisotropyRotationDeg" : "anisotropyRotation"];
                    if (v.is_null()) ov.anisotropyRotation = -1.0f;
                    else if (v.is_number())
                    {
                        f32 x = v.get<f32>();
                        if (deg) x *= 0.017453292519943295f;
                        if (!std::isfinite(x)) ov.anisotropyRotation = -1.0f;
                        else
                        {
                            // 負は「従う」と衝突するので 0..2π へ丸めて保存する（-90° = 270° として効く。従うへ戻すのは null）
                            const f32 twoPi = 6.28318530718f;
                            x = std::fmod(x, twoPi);
                            if (x < 0.0f) x += twoPi;
                            ov.anisotropyRotation = x;
                        }
                    }
                    else throw McpError(McpErr::InvalidParam, "anisotropyRotation はラジアン（anisotropyRotationDeg は度）の数値。null で材質に従う",
                                        "例: anisotropyRotationDeg:90（接線から反時計回りに 90 度）");
                }
                rgb("sheenColor", ov.sheenColor, 1.0f);
                num01("sheenRoughness", ov.sheenRoughness, 1.0f);
                num01("specularFactor", ov.specularFactor, 1.0f);
                rgb("specularColor", ov.specularColor, 16.0f);
                if (params.contains("ior"))
                {
                    const auto& v = params["ior"];
                    if (v.is_null()) ov.ior = -1.0f;
                    else if (v.is_number()) { const f32 x = v.get<f32>(); ov.ior = (x < 1.0f || !std::isfinite(x)) ? -1.0f : std::clamp(x, 1.0f, 5.0f); }
                    else throw McpError(McpErr::InvalidParam, "ior は 1..5 の数値（1 未満 / null で材質に従う）", "例: ior:1.33（水）/ 1.5（ガラス・既定）/ 2.4（ダイヤ）");
                }
            }
            // ---- 自己発光（emissive）----
            // emissiveIntensity: 発光の強さ 0..64（0 で消灯、負で「マテリアルに従う」へ戻す）
            // emissiveColor: [r,g,b] 0..1（リニア）。省略して強度だけ指定すると白として扱う
            //                （ResolveEmissiveParams の救済。renderer/Material.h 参照）
            if (params.contains("emissiveIntensity"))
            {
                const float v = params["emissiveIntensity"].get<float>();
                mr.overrideEmissiveIntensity = (v < 0.0f) ? -1.0f
                                             : std::clamp(v, 0.0f, kEmissiveIntensityMax);
            }
            if (params.contains("emissiveColor"))
            {
                const auto& c = params["emissiveColor"];
                if (!c.is_array() || c.size() < 3)
                    throw McpError(McpErr::InvalidParam, "emissiveColor は [r,g,b]（0..1）",
                        "例: emissiveColor:[1, 0.6, 0.2]（0..1 の RGB 3 要素）。光らせるには emissiveIntensity も上げる");
                mr.overrideEmissiveColor = { std::clamp(c[0].get<float>(), 0.0f, 1.0f),
                                             std::clamp(c[1].get<float>(), 0.0f, 1.0f),
                                             std::clamp(c[2].get<float>(), 0.0f, 1.0f) };
            }
            // ---- 透明（アルファクリップ / アルファブレンド）----
            // alphaMode: "auto"(既定=モデルのマテリアルに従う) / "opaque" / "mask" / "blend"
            // alphaCutoff: MASK のしきい値 0..1（負でマテリアルに従う）
            // opacity: BLEND の不透明度 0..1（1 未満なら alphaMode 未指定でも半透明になる）
            if (params.contains("alphaMode"))
            {
                std::string m = params["alphaMode"].get<std::string>();
                std::transform(m.begin(), m.end(), m.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (m == "auto" || m.empty()) mr.alphaModeOverride = -1;
                else if (m == "opaque")       mr.alphaModeOverride = 0;
                else if (m == "mask")         mr.alphaModeOverride = 1;
                else if (m == "blend")        mr.alphaModeOverride = 2;
                else throw McpError(McpErr::InvalidParam,
                                    "alphaMode は auto / opaque / mask / blend のいずれか",
                                    "葉・柵など抜くなら mask（alphaCutoff と一緒に）、ガラスや煙なら blend（opacity と一緒に）",
                                    {"auto", "opaque", "mask", "blend"});
            }
            if (params.contains("alphaCutoff"))
                mr.alphaCutoffOverride = std::clamp(params["alphaCutoff"].get<float>(), -1.0f, 1.0f);
            if (params.contains("opacity"))
                mr.opacity = std::clamp(params["opacity"].get<float>(), 0.0f, 1.0f);
            const bool uvChanged = params.contains("uvScaleU") || params.contains("uvScaleV");
            if (params.contains("uvScaleU"))  mr.uvScaleU = params["uvScaleU"].get<float>();
            if (params.contains("uvScaleV"))  mr.uvScaleV = params["uvScaleV"].get<float>();
            // ★UV タイリングは頂点バッファへ焼き込む方式なので、値を書くだけでは絵が変わらない。
            //   他の書き込み経路（Inspector / EditorLayer / シーン読み込み / Lua）は全部
            //   ApplyUVScale を呼んでいて、ここだけ抜けていた＝ ok と新しい値が返るのに
            //   ジオメトリは無変化、保存して開き直すと初めて効く、という形になっていた。
            if (uvChanged && app.m_scene && app.m_scene->GetDevice())
                for (auto* mesh : mr.meshes)
                    if (mesh) mesh->ApplyUVScale(*app.m_scene->GetDevice(), mr.uvScaleU, mr.uvScaleV);
            resp["ok"] = true;
            const char* modeNames[3] = {"opaque", "mask", "blend"};
            resp["result"] = {{"entityId", static_cast<u32>(e)},
                              {"metallic", mr.overrideMetallic}, {"roughness", mr.overrideRoughness},
                              {"uvScaleU", mr.uvScaleU}, {"uvScaleV", mr.uvScaleV},
                              {"alphaMode", mr.alphaModeOverride < 0
                                                ? std::string("auto")
                                                : std::string(modeNames[mr.alphaModeOverride])},
                              {"alphaCutoff", mr.alphaCutoffOverride},
                              {"opacity", mr.opacity},
                              {"emissiveIntensity", mr.overrideEmissiveIntensity},
                              {"aoStrength", mr.overrideAoStrength},
                              {"shadingOverride", [&]() { json o = json::object(); shadingjson::WriteOverride(o, mr.overrideShading); return o; }()},
                              {"emissiveColor", {mr.overrideEmissiveColor.x,
                                                 mr.overrideEmissiveColor.y,
                                                 mr.overrideEmissiveColor.z}}};
        });

    app.McpDefine("duplicate_entity", "entity:int,name:string", MCP_REG_HANDLER
        {
            if (busyPlaying)
                throw McpError(McpErr::ModeConflict, "cannot duplicate while Playing; call dx12_stop first",
                    "dx12_stop で Editor へ戻してから複製する（Play 中の複製は Stop で消える）");
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            app.m_editorCtx->mcpDuplications.push_back(McpPendingDelete{ e, deferred });  // .entity=複製元
            isDeferred = true;
        });

    // undo / redo は mcp/ApplicationMcpUndo.cpp（トランザクションと一緒に置いてある）。

    app.McpDefine("new_scene", "savePath:string,profile:string", MCP_REG_HANDLER
        {
            if (busyPlaying)
                throw McpError(McpErr::ModeConflict, "cannot create a new scene while Playing",
                    "先に dx12_stop で Editor へ戻してから作る");
            // ★読み込み中の new_scene は受け付けない（open_scene と同じ流儀で明示エラー）。
            //   起動直後に受けると、読み込み途中のシーンや後から消化される pendingLoadPath と競合し、
            //   空シーンへの編集が既存シーンに自動保存される事故が実際に起きた。黙って成功を返さない。
            if (app.m_loading || app.Sub<LoadingState>().sceneLoadJob || app.Sub<McpIoState>().loadReply.client != 0 || !app.m_editorCtx->pendingLoadPath.empty()
                || app.m_editorCtx->pendingNewScene)
                throw McpError(McpErr::ModeConflict, "a scene/project load is in progress; new_scene was not applied",
                    "読み込み中は新規シーンを作れない（既存シーンへ上書きされる恐れ）。dx12_ping の sceneLoading が false になってから呼び直す");
            // W1-C8: profile = "epic"（既定。品質プリセット Epic の構成 + 物理大気 + UE Filmic + 自動露出。DXR / DLSS が無ければ縮退）
            //        | "classic"（従来の新規シーン）。
            std::string profile = "epic";
            if (params.contains("profile") && !params["profile"].is_null())
            {
                if (!params["profile"].is_string() || !IsNewSceneProfileName(params["profile"].get<std::string>()))
                    throw McpError(McpErr::InvalidParam, "profile は epic | classic",
                        "例: profile:'epic'（既定）。従来の新規シーンなら profile:'classic'");
                profile = params["profile"].get<std::string>();
            }
            std::string rel = params.value("savePath", std::string());
            if (!rel.empty())
            {
                if (rel.front() == '/' || rel.find('\\') != std::string::npos ||
                    rel.find(':') != std::string::npos || rel.find("..") != std::string::npos)
                    throw McpError(McpErr::InvalidParam, "invalid savePath (assets 相対のみ)",
                        "savePath は assets 相対（例: scenes/level2.json）。省略すると未保存の新規シーンになる");
                app.m_editorCtx->pendingNewScenePath = PathResolver::AssetsDir() + rel;
            }
            SetNextNewSceneProfile(profile);   // 次の新規シーン 1 回だけ（フレーム境界で ApplyNewSceneProfile が消費する）
            app.m_editorCtx->pendingNewScene        = true;   // フレーム境界で空シーン生成 + sceneGeneration++
            app.m_editorCtx->pendingNewSceneSkipConfirm = true;   // 未保存モーダルを出さない（AI は押せない）
            // 切り替えが終わってから本当の結果（sceneName / path / entityCount / sceneGeneration）を返す。
            // open_scene と同じ遅延応答の枠（app.Sub<McpIoState>().loadReply）を使う（R1-13）。
            app.Sub<McpIoState>().loadReply = deferred;
            isDeferred = true;
        });

    app.McpDefine("spawn_prefab", "name:string,path:string,position:any", MCP_REG_HANDLER
        {
            if (busyPlaying)
                throw McpError(McpErr::ModeConflict, "cannot spawn while Playing; call dx12_stop first",
                    "dx12_stop で Editor へ戻してから置く（Play 中に置いても Stop で消える）");
            std::string path = params.value("path", std::string());
            if (path.empty()) throw McpError(McpErr::InvalidParam, "missing 'path'",
                "path に assets 相対のプレハブ（例: prefabs/enemy.prefab）を渡す。一覧は dx12_list_assets");
            if (path.front() == '/' || path.find('\\') != std::string::npos ||
                path.find(':') != std::string::npos || path.find("..") != std::string::npos)
                throw McpError(McpErr::InvalidParam, "invalid path (assets 相対のみ)",
                    "path は assets 相対（例: prefabs/enemy.prefab）。絶対パス・..・バックスラッシュは不可");
            if (fs::path(path).extension() != ".prefab")
                throw McpError(McpErr::InvalidParam, "path must be a .prefab",
                    "プレハブは .prefab。モデル（.glb / .fbx）なら dx12_spawn_model、作るなら dx12_create_prefab");
            if (!fs::exists(PathResolver::AssetsDir() + path))
                throw McpError(McpErr::NotFound, "prefab not found: " + path,
                    "dx12_list_assets で prefabs/ 以下の実在を確かめる。無ければ dx12_create_prefab でエンティティから作る");
            const auto pos = params.value("position", std::vector<float>{0.0f, 0.0f, 0.0f});
            if (pos.size() != 3) throw McpError(McpErr::InvalidParam, "position must be [x,y,z]",
                "例: position:[0, 0, 5]（ワールド座標の 3 要素）");
            // ★idempotency のリプレイ判定（#20-4。ここが無かったので実バグだった）。
            //   スポーン完了時に root id を app.Sub<McpJobState>().idempotency へ記録してはいたが、
            //   **再送されたときに参照する側が無く、同じ key で何度でも重複生成できた**。
            //   create_entity / spawn_model と同じ規律に揃える。
            if (!deferred.idempotencyKey.empty())
            {
                auto& reg = app.m_scene->GetRegistry();
                auto it = app.Sub<McpJobState>().idempotency.find(deferred.idempotencyKey);
                if (it != app.Sub<McpJobState>().idempotency.end() &&
                    reg.valid(static_cast<entt::entity>(it->second)))
                {
                    const auto root = static_cast<entt::entity>(it->second);
                    json ids = json::array();
                    ids.push_back(static_cast<u32>(root));
                    for (auto c : reg.view<const Transform>())
                        if (c != root && McpIsDescendantOf(reg, c, root)) ids.push_back(static_cast<u32>(c));
                    resp["ok"] = true;
                    resp["result"] = {{"entityId", it->second}, {"rootEntityId", it->second},
                                      {"entityIds", ids},
                                      {"name", reg.all_of<NameTag>(root) ? reg.get<NameTag>(root).name
                                                                         : std::string()},
                                      {"sceneGeneration", app.m_sceneGeneration}, {"idempotentReplay", true}};
                    return;
                }
            }
            PendingSpawnRequest sreq;
            sreq.modelPath = path;          // 拡張子 .prefab で spawn ループが展開し root+ids を返す
            sreq.position  = { pos[0], pos[1], pos[2] };
            sreq.name      = params.value("name", std::string());
            sreq.mcp       = deferred;
            app.m_editorCtx->pendingSpawns.push_back(std::move(sreq));
            isDeferred = true;
        });
}



} // namespace dx12e
