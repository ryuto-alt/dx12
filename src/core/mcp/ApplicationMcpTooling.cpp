// ===========================================================================
// MCP: ビルド検証 / Lua / テクスチャ / アニメ / マルチプレイ
// ---------------------------------------------------------------------------
// Application.cpp から機械分割した実装 TU。分割の全体像は ApplicationInternal.h。
// method の足し方は本ファイル内 McpDefine の並びに倣う（作法は ApplicationInternal.h の MCP ディスパッチ表の節）。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "scene/DefaultPrimitiveLook.h"
#include "core/mcp/McpRegistrar.h"
#include "ecs/components/AnimatorController.h"
#include "ecs/components/FootIK.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/SkeletalAnimation.h"
#include "core/SafeRemove.h"   // 再帰削除の最後の砦（ルート・ホームなどは消さない）
#include "core/AtomicFile.h"
#include "core/loading/LoadingConfig.h"
#include "core/loading/LoadingOverlay.h"
#include "core/vfs/PakInspect.h"
#include "core/vfs/Vfs.h"

namespace dx12e
{
using namespace appdetail;


// ---- ビルド検証 / Lua / テクスチャ / アニメーション / マルチプレイ ----
void McpRegistrar::RegisterTooling(Application& app, McpContext& ctx)
{
    using json = nlohmann::json;
    namespace fs = std::filesystem;

    // ════════════════════════════════════════════════════════════
    //  ビルド/検証パイプライン連携
    // ════════════════════════════════════════════════════════════
    app.McpDefine("validate_scene", "path:string", MCP_REG_HANDLER
        {
            std::string rel = params.value("path", std::string());
            fs::path scenePath;
            if (rel.empty())
            {
                if (app.m_editorCtx->currentScenePath.empty())
                    throw McpError(McpErr::InvalidParam, "no scene currently open and 'path' not given",
                        "path に検証するシーン（例: scenes/main.json）を渡すか、先に dx12_open_scene で開く");
                scenePath = app.m_editorCtx->currentScenePath;
            }
            else
            {
                if (rel.front() == '/' || rel.find('\\') != std::string::npos ||
                    rel.find(':') != std::string::npos || rel.find("..") != std::string::npos)
                    throw McpError(McpErr::InvalidParam, "invalid path (assets 相対のみ)",
                        "path は assets 相対（例: scenes/main.json）。絶対パス・..・バックスラッシュは不可");
                scenePath = fs::path(PathResolver::AssetsDir()) / rel;
            }
            if (!fs::exists(scenePath)) throw McpError(McpErr::NotFound, "scene not found: " + scenePath.string(),
                "dx12_list_scenes で実在するシーンのパスを確かめる");

            wchar_t exeBuf[MAX_PATH] = {};
            GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
            std::string exePath(fs::path(exeBuf).string());

            // 呼び出しごとに専用の作業ディレクトリで実行(validate_report.txt の競合/汚染回避)。
            static int s_validateSeq = 0;
            fs::path workDir = fs::temp_directory_path() /
                ("dx12_validate_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(++s_validateSeq));
            std::error_code ec;
            fs::create_directories(workDir, ec);

            const std::string args = "--validate \"" + scenePath.string() + "\"";
            const int code = RunEngineSubprocessAndWait(exePath, args, workDir.string(), 30000);

            std::string report;
            std::ifstream rf(workDir / "validate_report.txt", std::ios::binary);
            if (rf) { std::ostringstream ss; ss << rf.rdbuf(); report = ss.str(); }
            saferm::RemoveAll(workDir, ec);

            resp["ok"] = true;
            resp["result"] = {{"pass", code == 0}, {"exitCode", code}, {"report", report},
                              {"scenePath", scenePath.string()}};
        });

    // ゲームのビルドは裏ジョブ（ApplicationBuild.cpp）。既定は開始して即応答し、進捗は get_build_status、
    // 止めるのは cancel_build。wait:true だけは従来どおり完了まで同期（エディタは固まる。大きなプロジェクトでは
    // MCP のタイムアウトを超えるので使わないこと）。
    app.McpDefine("build_game", "wait:bool", MCP_REG_HANDLER
        {
            const bool wait = params.value("wait", false);
            json result;
            if (wait)
            {
                const bool ok = app.BuildGame();
                result = {{"success", ok}};
                if (app.m_editorCtx)
                {
                    result["outputDir"] = app.m_editorCtx->lastBuildDir.empty()
                        ? (app.m_editorCtx->buildConfig.outputDir.empty()
                               ? (PathResolver::BaseDir() + "build/game") : app.m_editorCtx->buildConfig.outputDir)
                        : app.m_editorCtx->lastBuildDir;
                    if (!ok) { result["error"] = app.m_editorCtx->buildErrorMsg; app.m_editorCtx->buildErrorMsg.clear(); }
                }
            }
            else
            {
                std::string err;
                const bool started = app.StartBuildGame(/*fromUi=*/false, err);
                result = app.BuildStatusJson();
                result["started"] = started;
                if (started)
                    result["next"] = "get_build_status で進捗を読む(state: running → succeeded|failed|cancelled)。止めるのは cancel_build。";
                else
                {
                    result["error"] = err;
                    if (app.IsBuildRunning()) result["next"] = "既に実行中。get_build_status で進捗を読むか cancel_build で止める。";
                }
            }
            resp["ok"] = true;
            resp["result"] = std::move(result);
        });

    // ---- unopak_inspect / build_verify_output（読み取りだけ。純ロジックは vfs/PakInspect.*）-------------
    app.McpDefine("unopak_inspect", "path:string,sniff:bool,verify:bool,exe:string", MCP_REG_HANDLER
        {
            const std::string path = params.value("path", std::string());
            if (path.empty())
                throw McpError(McpErr::InvalidParam, "missing 'path'", "game.unopak のパス、またはビルド出力フォルダを渡す");
            std::error_code ec;
            fs::path p = fs::path(path);
            if (fs::is_directory(p, ec)) p /= vfs::kPakFileName;
            vfs::InspectOptions opt;
            opt.sniff  = params.value("sniff", true);
            opt.verify = params.value("verify", true);
            resp["ok"] = true;
            resp["result"] = vfs::ToJson(vfs::InspectPak(p.string(), params.value("exe", std::string()), opt));
        });

    app.McpDefine("build_verify_output", "dir:string,verifyBlobs:bool", MCP_REG_HANDLER
        {
            const std::string dir = params.value("dir", std::string());
            if (dir.empty())
                throw McpError(McpErr::InvalidParam, "missing 'dir'", "ビルド出力フォルダを渡す（build_game の outputDir）");
            resp["ok"] = true;
            resp["result"] = vfs::ToJson(vfs::VerifyOutputDir(dir, params.value("verifyBlobs", true)));
        });

    // ---- loading_screen_get / set / preview（assets/loading.json。検証は loading/LoadingConfig.*）---------
    app.McpDefine("loading_screen_get", "", MCP_REG_HANDLER
        {
            const fs::path p = fs::path(PathResolver::AssetsDir()) / "loading.json";
            std::error_code ec;
            json r;
            r["path"] = p.string();
            r["exists"] = fs::exists(p, ec);
            std::string text;
            if (r["exists"].get<bool>())
            {
                const std::vector<uint8_t> bytes = vfs::ReadAssetAbs(p.wstring());
                text.assign(bytes.begin(), bytes.end());
            }
            loading::ParseResult pr = loading::ParseLoadingJson(text);
            r["valid"] = pr.Ok();
            r["errors"] = pr.errors;
            r["warnings"] = pr.warnings;
            if (pr.Ok())
            {
                r["style"] = loading::StyleName(pr.config.style);
                r["config"] = json::parse(loading::SerializeLoadingJson(pr.config), nullptr, false);
            }
            resp["ok"] = true;
            resp["result"] = std::move(r);
        });

    app.McpDefine("loading_screen_set", "config:object,validateOnly:bool", MCP_REG_HANDLER
        {
            if (!params.contains("config") || !params["config"].is_object())
                throw McpError(McpErr::InvalidParam, "missing 'config'（loading.json の中身のオブジェクト）",
                               "loading_screen_get で現在の config を読み、直したものを渡す");
            loading::ParseResult pr = loading::ParseLoadingJson(params["config"].dump());
            json r;
            r["errors"] = pr.errors;
            r["warnings"] = pr.warnings;
            r["saved"] = false;
            if (!pr.Ok())
            {
                resp["ok"] = true;
                resp["result"] = std::move(r);
                return;
            }
            std::vector<std::string> w, e;
            loading::ClampAndValidate(pr.config, w, e);
            for (auto& s : w) r["warnings"].push_back(s);
            if (!e.empty())
            {
                r["errors"] = e;
                resp["ok"] = true;
                resp["result"] = std::move(r);
                return;
            }
            const std::string text = loading::SerializeLoadingJson(pr.config);
            r["config"] = json::parse(text, nullptr, false);
            if (!params.value("validateOnly", false))
            {
                const fs::path p = fs::path(PathResolver::AssetsDir()) / "loading.json";
                const auto wr = atomicfile::WriteFile(p, text);
                if (!wr) throw McpError(McpErr::Internal, "loading.json を保存できません: " + wr.error, "");
                r["saved"] = true;
                r["path"] = p.string();
            }
            resp["ok"] = true;
            resp["result"] = std::move(r);
        });

    app.McpDefine("loading_screen_preview", "style:string,durationMs:int,intervalMs:int,width:int,height:int,config:object",
        MCP_REG_HANDLER
        {
            loading::LoadingConfig cfg;
            if (params.contains("config") && params["config"].is_object())
            {
                loading::ParseResult pr = loading::ParseLoadingJson(params["config"].dump());
                if (!pr.Ok()) throw McpError(McpErr::InvalidParam, "config が不正: " + pr.errors.front(), "");
                cfg = pr.config;
            }
            else
            {
                std::string err;
                if (!loading::ReadLoadingConfig(cfg, err)) throw McpError(McpErr::InvalidParam, "loading.json が不正: " + err, "loading_screen_get で確認");
            }
            const std::string style = params.value("style", std::string());
            if (!style.empty())
            {
                const auto st = loading::StyleFromName(style);
                if (!st) throw McpError(McpErr::InvalidParam, "style は gauge / keyart / minimal / custom", "");
                cfg.style = *st;
                if (*st == loading::LoadingStyle::KeyArt) loading::FillDefaultKeyArtImage(cfg);
            }
            loading::PreviewOptions po;
            po.durationMs = std::clamp(params.value("durationMs", 3000), 200, 20000);
            po.intervalMs = std::clamp(params.value("intervalMs", 16), 0, 200);
            po.width  = std::clamp(params.value("width", 1280), 320, 3840);
            po.height = std::clamp(params.value("height", 720), 180, 2160);
            po.keepEvery = std::max(1, (po.durationMs / std::max(1, po.intervalMs ? po.intervalMs : 16)) / 5);
            po.maxImages = 6;
            const loading::PreviewResult pv = loading::RenderPreviewFrames(cfg, po,
                [](const std::string& rel) { return vfs::ReadAsset(rel); });
            json r;
            r["ok"] = pv.ok;
            r["style"] = loading::StyleName(cfg.style);
            r["adapter"] = pv.adapter;
            if (!pv.ok) r["error"] = pv.error;
            r["renderIntervals"] = {{"count", pv.renderIntervals.count}, {"meanMs", pv.renderIntervals.meanMs},
                                    {"p50Ms", pv.renderIntervals.p50Ms}, {"p99Ms", pv.renderIntervals.p99Ms},
                                    {"maxMs", pv.renderIntervals.maxMs}, {"passesA1", pv.renderIntervals.PassesA1()}};
            json imgs = json::array();
            if (!pv.images.empty())
            {
                std::error_code ec;
                const fs::path dir = fs::temp_directory_path(ec) / ("uno-loading-preview-" + std::to_string(GetTickCount64()));
                fs::create_directories(dir, ec);
                int n = 0;
                for (const auto& im : pv.images)
                {
                    const fs::path f = dir / ("frame_" + std::to_string(n++) + ".png");
                    if (loading::WritePng(f.wstring(), im))
                        imgs.push_back({{"path", f.string()}, {"tMs", im.tMs}, {"progress", im.progress}});
                }
                r["dir"] = dir.string();
                r["note"] = "画像は読み終わったらフォルダごと消してよい";
            }
            r["images"] = std::move(imgs);
            resp["ok"] = true;
            resp["result"] = std::move(r);
        });

    // ---- get_build_status / cancel_build -------------------------------------
    {
        McpMeta m;
        m.summary    = "ゲームのビルド(build_game の裏ジョブ)の状態。{state: idle|running|succeeded|failed|cancelled, stage(1..stageCount), stageName, "
                       "pct(0..100。テクスチャの事前生成の段は読めないので段の始まりの値で indeterminate:true), done/total, elapsedSec, detail, outputDir, error?}。"
                       "クックの結果は cookResults[{path,kind,result(ok|fallback|error),message,bytesIn,bytesOut,cacheHit}](失敗・フォールバックが先頭)と "
                       "cookSummary{ok,cooked,fallback,error,total,meshCacheHits/Misses,cookMs,fallbackModels,keptSourceModels,jsonTextEntries,warnings,truncated}。"
                       "成功時は outputSummary / unopakSummary も付く。まだ一度も走らせていなければ {state:'idle'}。";
        m.keywords   = "build game status progress ビルド 進捗 状態 配布 パック 完了 待つ get_build_status";
        m.category   = "project";
        m.effect     = McpEffect::Read;
        m.mode       = "any";
        m.timeoutMs  = 10000;
        m.idempotent = true;
        m.next       = {{"cancel_build", "実行中のビルドを止める"}};
        app.McpDefine("get_build_status", McpMeta(m), MCP_REG_HANDLER
            {
                app.PollBuildGame();   // 終わっていれば後始末（スレッドの回収・通知）
                resp["ok"] = true;
                resp["result"] = app.BuildStatusJson();
            });
    }
    {
        McpMeta m;
        m.summary    = "実行中のゲームのビルド(build_game)を止める。段の切れ目とファイルごとに止まり、テクスチャの事前生成の子プロセスは即終了。"
                       "途中の出力フォルダは消す。{requested:bool}。止まったかは get_build_status(state:'cancelled')で確かめる。";
        m.keywords   = "build game cancel stop ビルド キャンセル 中止 止める cancel_build";
        m.category   = "project";
        m.effect     = McpEffect::Runtime;
        m.mode       = "any";
        m.timeoutMs  = 10000;
        m.idempotent = true;
        m.next       = {{"get_build_status", "止まったか確かめる"}};
        app.McpDefine("cancel_build", McpMeta(m), MCP_REG_HANDLER
            {
                resp["ok"] = true;
                resp["result"] = {{"requested", app.CancelBuildGame()}};
            });
    }

    // ════════════════════════════════════════════════════════════
    //  Lua 即時実行(eval) — デバッグ用。globals フォールバック環境で実行するため
    //  scene/physics/camera/audio 等の既存グローバルバインディングがそのまま使える。
    //  print() は Logger へ差し替え済みなので log() と同じく dx12_get_log で見える。
    // ════════════════════════════════════════════════════════════
    app.McpDefine("eval_lua", "code:string", MCP_REG_HANDLER
        {
            const std::string code = params.value("code", std::string());
            if (code.empty()) throw McpError(McpErr::InvalidParam, "missing 'code'",
                "code に実行する Lua を渡す（例: code:\"return 1 + 1\"）。return した値が result に入る");
            std::string resultStr, err;
            const bool ok = app.m_scriptEngine->EvalLua(code, resultStr, err);
            if (!ok) throw McpError(McpErr::Internal, "Lua error: " + err,
                "エラー文の行番号を見て直す。使える API は dx12_describe_lua_api で引ける");
            resp["ok"] = true;
            resp["result"] = {{"result", resultStr}};
        });

    // ════════════════════════════════════════════════════════════
    //  マテリアルテクスチャ上書き(Inspector の D&D 割当と同じ経路)
    // ════════════════════════════════════════════════════════════
    app.McpDefine("set_texture", "entity:int,name:string,path:string,slot:string,submesh:int", MCP_REG_HANDLER
        {
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.all_of<MeshRenderer>(e))
                throw McpError(McpErr::InvalidParam, "entity has no meshRenderer",
                    "set_texture はメッシュ（モデル / プリミティブ）にだけ効く。スプライトは set_component の sprite2d.texturePath");
            const std::string slot = params.value("slot", std::string("albedo"));
            const u32 submesh = params.value("submesh", 0u);
            std::string rel = params.value("path", std::string());
            if (!rel.empty())
            {
                if (rel.front() == '/' || rel.find('\\') != std::string::npos ||
                    rel.find(':') != std::string::npos || rel.find("..") != std::string::npos)
                    throw McpError(McpErr::InvalidParam, "invalid path (assets 相対のみ)",
                        "path は assets 相対（例: textures/brick_albedo.png）。外すなら空文字 \"\"");
                if (!fs::exists(fs::path(PathResolver::AssetsDir()) / rel))
                    throw McpError(McpErr::NotFound, "texture not found: " + rel,
                        "dx12_list_assets で textures/ 以下の実在と綴りを確かめる。外部のファイルなら dx12_import_asset");
            }
            app.McpUndo().Track<MeshRenderer>(e);
            auto& mr = reg.get<MeshRenderer>(e);
            // Material は同一モデルの全インスタンスで共有されるため直接触らず、
            // インスタンス単位の override に書く(描画側 EnsureMaterialOverrideSrv が合成)。
            if      (slot == "albedo")         MeshRenderer::SetOverride(mr.overrideAlbedoTexture, submesh, rel);
            else if (slot == "normal")         MeshRenderer::SetOverride(mr.overrideNormalTexture, submesh, rel);
            else if (slot == "metalRoughness") MeshRenderer::SetOverride(mr.overrideMetalRoughnessTexture, submesh, rel);
            // 自己発光。★テクスチャを貼っただけでは光らない（色×強度が既定で 0 のため）。
            //   dx12_set_pbr の emissiveIntensity を一緒に上げること。
            else if (slot == "emissive")       MeshRenderer::SetOverride(mr.overrideEmissiveTexture, submesh, rel);
            else throw McpError(McpErr::InvalidParam, "slot must be albedo|normal|metalRoughness|emissive",
                "slot は albedo / normal / metalRoughness / emissive のどれか（色の画像なら albedo）");
            ReleaseDefaultPrimitiveTint(mr);
            resp["ok"] = true;
            resp["result"] = {{"entityId", static_cast<u32>(e)}, {"slot", slot},
                              {"submesh", submesh}, {"path", rel}};
        });

    // ════════════════════════════════════════════════════════════
    //  スケルタルアニメーション制御(Lua playAnim/playAnimByName と同じ経路)
    // ════════════════════════════════════════════════════════════
    app.McpDefine("play_anim", "blend:number,clip:int,clipName:any,entity:int,layer:int,loop:any,name:string,"
              "speed:any,state:any", MCP_REG_HANDLER
        {
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.all_of<SkeletalAnimation>(e))
                throw McpError(McpErr::InvalidParam, "entity has no skeletalAnimation",
                    "スキンメッシュ（ボーン入りのモデル）にだけ使える。dx12_get_anim_state でアニメを持つか確かめる");
            auto& sa = reg.get<SkeletalAnimation>(e);
            if (!sa.animator) throw McpError(McpErr::Internal, "animator not initialized",
                "モデルの読み込みが終わっていない可能性。数フレーム後（dx12_step_frames）に呼び直す");
            const float blend = params.value("blend", 0.3f);

            // state を渡された場合は FSM の遷移（AnimatorController が必要）。
            // 渡さなければ従来どおり clip / clipName の CrossFadeTo（完全後方互換）。
            if (params.contains("state"))
            {
                const std::string want = params["state"].get<std::string>();
                if (!reg.all_of<AnimatorController>(e))
                    throw McpError(McpErr::InvalidParam, "entity has no animatorController",
                        "state 指定はアニメーショングラフ（.animfsm）が要る。set_component で animatorController.graphPath を付けるか、clip / clipName で直接再生する");
                auto& ac = reg.get<AnimatorController>(e);
                if (!ac._state || !ac._state->valid)
                    throw McpError(McpErr::Internal,
                        "animatorController graph not loaded (graphPath='" + ac.graphPath + "')",
                        "graphPath の .animfsm が読めていない。dx12_describe_anim_graph path:<graphPath> で中身とエラーを確かめる");
                const u32 layer = params.value("layer", 0u);
                if (!anim_graph::PlayState(*ac._state, layer, want, blend))
                    throw McpError(McpErr::NotFound,
                        "no state named '" + want + "' on layer " + std::to_string(layer)
                        + " (dx12_describe_anim_graph で一覧を確認)",
                        "dx12_describe_anim_graph で layer ごとの state 名を確かめる（大文字小文字も一致させる）");
                resp["ok"] = true;
                resp["result"] = {{"entityId", static_cast<u32>(e)}, {"state", want},
                                  {"layer", layer}, {"blend", blend}};
            }
            else
            {
                int idx = -1;
                if (params.contains("clipName"))
                {
                    const std::string want = params["clipName"].get<std::string>();
                    for (int i = 0; i < static_cast<int>(sa.clips.size()); ++i)
                        if (sa.clips[i]->GetName() == want) { idx = i; break; }
                    if (idx < 0) throw McpError(McpErr::NotFound, "no clip named '" + want + "' (dx12_get_anim_state で一覧を確認)",
                        "dx12_get_anim_state の clips（名前の配列）で正しい名前を確かめる。番号で指すなら clip:<index>");
                }
                else
                {
                    idx = params.value("clip", 0);
                    if (idx < 0 || idx >= static_cast<int>(sa.clips.size()))
                        throw McpError(McpErr::InvalidParam, "clip index out of range (0.." +
                            std::to_string(sa.clips.empty() ? 0 : sa.clips.size() - 1) + ")",
                            "dx12_get_anim_state の clips（名前の配列）の長さを確かめ、0 から数えた番号を渡す。名前で指すなら clipName");
                }
                sa.animator->CrossFadeTo(sa.clips[idx].get(), blend);
                if (params.contains("loop")) sa.animator->SetLooping(params["loop"].get<bool>());
                if (params.contains("speed")) sa.animator->SetSpeed(params["speed"].get<float>());
                resp["ok"] = true;
                resp["result"] = {{"entityId", static_cast<u32>(e)}, {"clip", idx},
                                  {"clipName", sa.clips[idx]->GetName()}, {"blend", blend},
                                  {"speed", sa.animator->GetSpeed()}};
            }
        });

    app.McpDefine("get_anim_state", "entity:int,name:string", MCP_REG_HANDLER
        {
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            json result;
            result["hasSkeletalAnimation"] = reg.all_of<SkeletalAnimation>(e);
            json clips = json::array();
            if (reg.all_of<SkeletalAnimation>(e))
            {
                auto& sa = reg.get<SkeletalAnimation>(e);
                for (const auto& c : sa.clips) clips.push_back(c->GetName());
                if (sa.skeleton) result["boneCount"] = sa.skeleton->GetBoneCount();
                if (sa.animator)
                {
                    result["clipTime"]   = sa.animator->GetClipTime();
                    result["speed"]      = sa.animator->GetSpeed();
                    result["looping"]    = sa.animator->GetLooping();
                    result["blending"]   = sa.animator->IsBlending();
                    if (sa.animator->GetClip())
                        result["currentClip"] = sa.animator->GetClip()->GetName();
                }
            }
            result["clips"] = std::move(clips);

            // ---- AnimatorController（.animfsm）の状態 ----
            const bool hasCtrl = reg.all_of<AnimatorController>(e);
            result["hasController"] = hasCtrl;
            if (hasCtrl)
            {
                auto& ac = reg.get<AnimatorController>(e);
                result["graphPath"] = ac.graphPath;
                result["graphLoaded"] = (ac._state && ac._state->valid);
                if (ac._failed) result["graphError"] = "load or parse failed (see engine log)";
                if (ac._state && ac._state->valid)
                {
                    auto& sa = reg.get<SkeletalAnimation>(e);
                    json layers = json::array();
                    for (size_t li = 0; li < ac._state->layers.size(); ++li)
                    {
                        const auto& lr  = ac._state->layers[li];
                        const auto& def = ac._state->asset.layers[li];
                        json lj;
                        lj["name"]   = def.name;
                        lj["weight"] = lr.weight;
                        lj["state"]  = (lr.curState >= 0 && lr.curState < static_cast<i32>(def.states.size()))
                                     ? def.states[static_cast<size_t>(lr.curState)].name : std::string();
                        lj["normalizedTime"] = anim_graph::NormalizedTime(*ac._state, static_cast<u32>(li), sa.clips);
                        lj["transitioning"]  = lr.inTransition;
                        if (lr.inTransition && lr.transTo >= 0 && lr.transTo < static_cast<i32>(def.states.size()))
                        {
                            lj["transitionTo"] = def.states[static_cast<size_t>(lr.transTo)].name;
                            lj["transitionProgress"] = (lr.transDuration > 0.0f)
                                                     ? (lr.transElapsed / lr.transDuration) : 1.0f;
                        }
                        lj["masked"] = !lr.maskWeights.empty();
                        layers.push_back(std::move(lj));
                    }
                    result["layers"] = std::move(layers);

                    json ps = json::object();
                    for (const auto& [name, v] : ac._state->params)
                    {
                        if (v.type == AnimParamType::Float) ps[name] = v.f;
                        else                                ps[name] = v.b;
                    }
                    result["parameters"] = std::move(ps);
                }
            }

            // ---- FootIK（接地の破綻をスクショ無しで検知できるようにする）----
            if (reg.all_of<FootIK>(e))
            {
                const auto& ik = reg.get<FootIK>(e);
                json fj;
                fj["enabled"]       = ik.enabled;
                fj["weight"]        = ik.weight;
                fj["resolved"]      = ik._resolved;
                fj["resolveFailed"] = ik._resolveFailed;
                fj["bones"] = {{"leftHip", ik._lHip}, {"leftKnee", ik._lKnee}, {"leftFoot", ik._lFoot},
                               {"rightHip", ik._rHip}, {"rightKnee", ik._rKnee}, {"rightFoot", ik._rFoot},
                               {"pelvis", ik._pelvis}};
                if (ik._resolved && reg.all_of<SkeletalAnimation>(e))
                {
                    const auto& sk = reg.get<SkeletalAnimation>(e).skeleton;
                    auto boneName = [&](i32 b) -> std::string {
                        return (sk && b >= 0 && static_cast<u32>(b) < sk->GetBoneCount())
                             ? sk->GetBone(static_cast<u32>(b)).name : std::string();
                    };
                    fj["boneNames"] = {{"leftHip", boneName(ik._lHip)}, {"leftKnee", boneName(ik._lKnee)},
                                       {"leftFoot", boneName(ik._lFoot)}, {"rightHip", boneName(ik._rHip)},
                                       {"rightKnee", boneName(ik._rKnee)}, {"rightFoot", boneName(ik._rFoot)},
                                       {"pelvis", boneName(ik._pelvis)}};
                }
                fj["leftContact"]  = ik._lContact;
                fj["rightContact"] = ik._rContact;
                fj["leftWeight"]   = ik._lWeight;
                fj["rightWeight"]  = ik._rWeight;
                fj["leftLift"]     = ik._lLift;
                fj["rightLift"]    = ik._rLift;
                fj["pelvisOffset"] = ik._pelvisDrop;
                fj["leftNormal"]   = json::array({ik._lNormal.x, ik._lNormal.y, ik._lNormal.z});
                fj["rightNormal"]  = json::array({ik._rNormal.x, ik._rNormal.y, ik._rNormal.z});
                result["footIK"] = std::move(fj);
            }

            resp["ok"] = true;
            resp["result"] = std::move(result);
        });

    app.McpDefine("set_anim_param", "entity:int,name:string,param:string,trigger:bool,value:any", MCP_REG_HANDLER
        {
            // ★このメソッドだけ 'name' が二重の意味を持っていた（エンティティ名 / FSM パラメータ名）。
            //   ResolveMcpEntity は params["name"] を最優先でエンティティ名として引くので、
            //   {entity:7, name:"Speed"} が必ず "no entity named 'Speed'" で落ちていた。
            //   → パラメータ名は 'param' を正とし、'name' は後方互換のフォールバックにする。
            //     エンティティ解決は「entity(id) が有効ならそれを使い、無ければ従来どおり
            //     ResolveMcpEntity（= name をエンティティ名として引く）」。
            //     こうすると {entity, name} も {name, param} も {entity, param} も全部通る。
            auto& reg = app.m_scene->GetRegistry();
            entt::entity e = entt::null;
            {
                const auto idParam = static_cast<entt::entity>(params.value("entity", 0xFFFFFFFFu));
                if (params.contains("entity") && reg.valid(idParam)) e = idParam;
                else                                                e = ResolveMcpEntity(*app.m_scene, params);
            }
            if (!reg.all_of<AnimatorController>(e))
                throw McpError(McpErr::InvalidParam, "entity has no animatorController",
                    "パラメータはアニメーショングラフ（.animfsm）が要る。set_component で animatorController.graphPath を付ける");
            auto& ac = reg.get<AnimatorController>(e);
            if (!ac._state || !ac._state->valid)
                throw McpError(McpErr::Internal,
                    "animatorController graph not loaded (graphPath='" + ac.graphPath + "')",
                    "graphPath の .animfsm が読めていない。dx12_describe_anim_graph path:<graphPath> で中身とエラーを確かめる");
            std::string name = params.value("param", std::string());
            if (name.empty()) name = params.value("name", std::string());
            if (name.empty())
                throw McpError(McpErr::InvalidParam, "missing 'param' (FSM パラメータ名)",
                    "param にパラメータ名、entity か name でエンティティを指定する");
            auto it = ac._state->params.find(name);
            if (it == ac._state->params.end())
                throw McpError(McpErr::NotFound,
                    "no parameter named '" + name + "' (dx12_describe_anim_graph で一覧を確認)",
                    "dx12_describe_anim_graph の parameters[].name で正しい名前を確かめる");

            if (params.value("trigger", false))
            {
                it->second.b = true;
            }
            else if (params.contains("value"))
            {
                const json& v = params["value"];
                if (v.is_boolean())     it->second.b = v.get<bool>();
                else if (v.is_number()) it->second.f = v.get<float>();
                else throw McpError(McpErr::InvalidParam, "value must be a number or a boolean",
                    "float のパラメータは数値（例: value:0.8）、bool は真偽値（value:true）、trigger は trigger:true");
            }
            else
            {
                throw McpError(McpErr::InvalidParam, "either 'value' or 'trigger' is required",
                    "float / bool なら value を、trigger なら trigger:true を渡す");
            }

            json out;
            out["entityId"] = static_cast<u32>(e);
            out["param"] = name;
            out["name"]  = name;   // 後方互換（TS 側が 'param' へ移るまで）
            if (it->second.type == AnimParamType::Float) out["value"] = it->second.f;
            else                                         out["value"] = it->second.b;
            resp["ok"] = true;
            resp["result"] = std::move(out);
        });

    app.McpDefine("describe_anim_graph", "entity:int,name:string,path:any", MCP_REG_HANDLER
        {
            // entity 指定ならロード済みのグラフを、path 指定なら .animfsm を直接読んで返す。
            AnimGraphAsset asset;
            std::string source;
            if (params.contains("path"))
            {
                source = params["path"].get<std::string>();
                const std::vector<uint8_t> bytes = vfs::ReadAsset(source);
                if (bytes.empty()) throw McpError(McpErr::NotFound, "cannot read " + source,
                    "path は assets 相対の .animfsm（例: animfsm/humanoid.animfsm）。dx12_list_assets で確かめる");
                std::string err;
                if (!ParseAnimGraphAsset(bytes, asset, err))
                    throw McpError(McpErr::InvalidParam, "invalid .animfsm: " + err,
                        "エラー文の位置を直す。書式はエディタのアニメーション窓で保存した .animfsm を参考にする");
            }
            else
            {
                const auto e = ResolveMcpEntity(*app.m_scene, params);
                auto& reg = app.m_scene->GetRegistry();
                if (!reg.all_of<AnimatorController>(e))
                    throw McpError(McpErr::InvalidParam, "entity has no animatorController",
                        "このエンティティにはグラフが無い。path に .animfsm を渡して中身だけ見るか、animatorController を付ける");
                auto& ac = reg.get<AnimatorController>(e);
                if (!ac._state || !ac._state->valid)
                    throw McpError(McpErr::Internal,
                        "animatorController graph not loaded (graphPath='" + ac.graphPath + "')",
                        "graphPath の .animfsm が読めていない。path:<graphPath> で呼ぶとファイル単体の解析結果が見える");
                asset  = ac._state->asset;
                source = ac.graphPath;
            }
            json result;
            result["source"] = source;
            result["graph"]  = json::parse(SerializeAnimGraphAsset(asset));
            resp["ok"] = true;
            resp["result"] = std::move(result);
        });

    // ════════════════════════════════════════════════════════════
    //  マルチプレイヤー(フェーズ⑨のローカルテストループを AI から回す)
    // ════════════════════════════════════════════════════════════
    app.McpDefine("net_status", "", MCP_REG_HANDLER
        {
            json result;
            result["available"] = (app.m_networkSystem != nullptr);
            if (app.m_networkSystem)
            {
                const char* role = app.m_networkSystem->IsServer() ? "Host"
                                 : app.m_networkSystem->IsClient() ? "Client" : "Offline";
                result["role"] = role;
                result["isConnected"] = app.m_networkSystem->IsConnected();
                result["localClientId"] = app.m_networkSystem->LocalClientId();
                result["tick"] = app.m_networkSystem->CurrentTick();
                result["syncedEntityCount"] = app.m_networkSystem->SyncedEntityCount(app.m_scene->GetRegistry());
                json players = json::array();
                for (const auto& p : app.m_networkSystem->Players())
                    players.push_back({{"id", p.id}, {"rttMs", p.rttMs},
                                       {"bytesSent", p.bytesSent}, {"bytesReceived", p.bytesReceived}});
                result["players"] = std::move(players);
                const auto& cfg = app.m_networkSystem->Config();
                result["config"] = {{"tickRate", cfg.tickRate}, {"snapshotRate", cfg.snapshotRate},
                                    {"maxPlayers", cfg.maxPlayers}, {"defaultPort", cfg.defaultPort}};
            }
            const char* testRole = app.m_editorCtx->netTestRole == NetTestRole::Host ? "host"
                                 : app.m_editorCtx->netTestRole == NetTestRole::Client ? "client" : "offline";
            result["testRole"] = testRole;
            result["testJoinAddress"] = app.m_editorCtx->netTestJoinAddress;
            resp["ok"] = true;
            resp["result"] = std::move(result);
        });

    app.McpDefine("net_setup", "address:any,port:int,role:string", MCP_REG_HANDLER
        {
            // ツールバーの Play ロールドロップダウンと同じ状態を書く。次の play で
            // EnterPlayMode が Host/Join を自動実行する(直接 Host/Join は EnterPlayMode の
            // イベント順序保証を壊すのでやらない)。
            const std::string role = params.value("role", std::string());
            if (role == "host")         app.m_editorCtx->netTestRole = NetTestRole::Host;
            else if (role == "client")  app.m_editorCtx->netTestRole = NetTestRole::Client;
            else if (role == "offline") app.m_editorCtx->netTestRole = NetTestRole::Offline;
            else throw McpError(McpErr::InvalidParam, "role must be host|client|offline",
                "role は host / client / offline のどれか（自分がサーバなら host）");
            if (params.contains("address")) app.m_editorCtx->netTestJoinAddress = params["address"].get<std::string>();
            // ★port は指定されたときだけ更新する。以前は既定 0 を無条件に代入していたので、
            //   role だけ変える呼び出し（port 省略）で**前回設定した port が黙って消えて**いた。
            if (params.contains("port"))
            {
                const int port = params.value("port", 0);
                if (port < 0 || port > 65535)
                    throw McpError(McpErr::InvalidParam, "port must be 0..65535",
                        "port は 0..65535（0 は既定のポート）。例: port:7777");
                app.m_editorCtx->netTestJoinPort = static_cast<u16>(port);
            }
            resp["ok"] = true;
            resp["result"] = {{"testRole", role}, {"address", app.m_editorCtx->netTestJoinAddress},
                              {"port", app.m_editorCtx->netTestJoinPort}};
        });

    app.McpDefine("net_launch_test_client", "", MCP_REG_HANDLER
        {
            if (!app.m_networkSystem || !app.m_networkSystem->IsServer())
                throw McpError(McpErr::ModeConflict,
                    "not hosting (dx12_net_setup role=host → dx12_play してからテストクライアントを起動する)",
                    "先に dx12_net_setup role:\"host\" → dx12_play でホストを立ててから呼ぶ");
            // ツールバーの「テストクライアント起動」ボタンと同じ: フレーム境界で CreateProcess。
            app.m_editorCtx->netTestLaunchClientRequested = true;
            resp["ok"] = true;
            resp["result"] = {{"requested", true},
                              {"note", "second engine process launches at next frame boundary and auto-joins 127.0.0.1"}};
        });
}



} // namespace dx12e
