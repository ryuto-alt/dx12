// ===========================================================================
// MCP: エディタ操作（設定 / Play / 入力 / スクショ / 計測）
// ---------------------------------------------------------------------------
// Application.cpp から機械分割した実装 TU。分割の全体像は ApplicationInternal.h。
// method の足し方は本ファイル内 McpDefine の並びに倣う（作法は ApplicationInternal.h の MCP ディスパッチ表の節）。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/mcp/McpRegistrar.h"
#include "core/sub/VgState.h"
#include "core/sub/McpJobState.h"
#include "core/sub/McpIoState.h"
#include "core/sub/PlayState.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/CharacterController.h"
#include "ecs/components/DecalComponent.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/EntityRefs.h"
#include "ecs/components/FoliageLayer.h"
#include "ecs/components/InstanceGroupComp.h"
#include "ecs/components/Lights.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/SkeletalAnimation.h"
#include "ecs/components/Transform.h"
#include "ecs/components/WaterBody.h"
#include "core/AppAccess.h"   // W1-C9: IblRebakeWaitFrames
#include "core/mcp/McpSafety.h"   // M5: ファイルジャーナル（書く直前に JournalBackup）
#include "core/mcp/McpAtmosphere.h"   // 物理ベース大気 A1 の JSON 変換
#include "core/mcp/McpPerfGpuStats.h"   // FU-E-22: gpuFrameMs の分位点
#include "core/mcp/FleetGuard.h"   // vramBaselineMB（QueryVideoMemoryMB）
#include "core/mcp/McpIblShot.h"   // W1-FU-E-30: IBL 待ちの応答欄
#include "core/mcp/McpImageEncode.h"   // W2-A13: jpeg / maxEdge / crop
#include "scripting/ScriptProfile.h"   // E-08: perf_stats の luaTop
#include "scripting/ScriptErrorInfo.h"   // E-10: get_script_errors の file / line / stack

namespace dx12e
{
// ApplicationMcp.cpp の撮影の出力先の解決（W2-A13: screenshot の縮小の経路が使う）。
std::filesystem::path McpScreenshotPath(const std::string& rel, const char* defName);

using namespace appdetail;


// ---- エディタ操作（設定・Play/Stop・入力・スクショ・計測・物理クエリ） ----
void McpRegistrar::RegisterEditor(Application& app, McpContext& ctx)
{
    using json = nlohmann::json;
    namespace fs = std::filesystem;

    // ディスパッチ表そのものを機械可読で返す（#20-7）。TS 側が Application.cpp を
    // テキスト解析しなくてもスキーマのドリフトを検出できるようにするための唯一の入口。
    // 表が正なので「実装にあるのに describe に出ない」は原理的に起きない。
    app.McpDefine("describe_mcp_params", "method:string", MCP_REG_HANDLER
        {
            const std::string only = params.value("method", std::string());
            json methods = json::object();
            for (const auto& [name, entry] : app.Sub<McpJobState>().methods)
            {
                if (!only.empty() && name != only) continue;
                json keys = json::array();
                const std::string spec(entry.paramSpec ? entry.paramSpec : "");
                size_t pos = 0;
                while (pos <= spec.size() && !spec.empty())
                {
                    const size_t comma = spec.find(',', pos);
                    const std::string one =
                        spec.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                    if (!one.empty())
                    {
                        const size_t colon = one.find(':');
                        keys.push_back({{"key",  one.substr(0, colon)},
                                        {"type", colon == std::string::npos ? std::string("any")
                                                                            : one.substr(colon + 1)}});
                    }
                    if (comma == std::string::npos) break;
                    pos = comma + 1;
                }
                methods[name] = std::move(keys);
            }
            if (!only.empty() && methods.empty())
                throw McpError(McpErr::InvalidParam, "unknown method: " + only,
                               "method を省くと全 method を返す");
            resp["ok"] = true;
            resp["result"] = {{"methods", methods},
                              {"count", methods.size()},
                              {"globalKeys", json::array({"idempotency_key", "idempotencyKey", "expectGeneration", "dryRun", "confirm_token"})},
                              {"note", "type は bool/int/number/string/vec3/object/any。"
                                       "\"親.子\" は入れ子オブジェクトのキー（例 skybox.envMapPath）。"
                                       "any は C++ 側で型を静的に決められなかったもので、値の型制約が無い意味ではない"}};
        });

    app.McpDefine("get_scene_settings", "", MCP_REG_HANDLER
        {
            const auto& sky = app.m_scene->GetSkyboxSettings();
            resp["ok"] = true;
            resp["result"] = {{"skybox", {
                                  {"envMapPath", sky.envMapPath}, {"iblIntensity", sky.iblIntensity},
                                  {"skyboxIntensity", sky.skyboxIntensity}, {"drawSkybox", sky.drawSkybox}}},
                              // ★デカールのアトラス。空 = デカールは描かれない(コンポーネントを
                              //   付けても無言で何も出ない)ので、読める/書けるようにしてある。
                              {"decalAtlasPath", app.m_scene->GetDecalAtlasPath()},
                              // シーンファイルの分割保存（§4.3）。cellSize=0 は 1 ファイル。>0 は foo.json + foo.parts/cell_*.json
                              {"partition", {{"cellSize", app.m_scene->GetPartitionCellSize()},
                                             {"enabled", app.m_scene->GetPartitionCellSize() > 0.0f}}},
                              // 物理ベース大気 A1。enabled=false(既定)なら従来の空。atmosphereState は enabled のときだけ意味を持つ(実行時の太陽・IBL 再ベイク・GPU 時間)。
                              {"atmosphere", mcpatmo::ToJson(app.m_scene->GetAtmosphereSettings())},
                              {"atmosphereState", mcpatmo::StateJson(app.m_scene->GetAtmosphereSettings(), app.m_atmo.get())},
                              {"note", "post-process は dx12_get_post_process、SSAO は dx12_get_ssao、SSR は dx12_get_ssr、SSGI は dx12_get_ssgi、ボリュメトリックフォグは dx12_get_volumetric_fog を使う。大気は atmosphere(設定)と atmosphereState(実行時の値)"}};
        });

    app.McpDefine("set_scene_settings", "atmosphere:object,decalAtlasPath:string,partition:object,partition.cellSize:any,skybox:object,skybox.drawSkybox:any,skybox.envMapPath:any,"
              "skybox.iblIntensity:any,skybox.skyboxIntensity:any", MCP_REG_HANDLER
        {
            // シーンファイルの分割保存（§4.3）。cellSize [m] > 0 で有効、0 で無効（次の保存で 1 ファイルへ戻る）。保存したときに効く。
            if (params.contains("partition") && !params["partition"].is_null())
            {
                const json& pj = params["partition"];
                if (!pj.is_object() || (pj.contains("cellSize") && !pj["cellSize"].is_number()))
                    throw McpError(McpErr::InvalidParam, "partition は {cellSize:数値} の形で指定してください",
                        "例: partition:{cellSize:64}（メートル。0 で分割しない）");
                if (pj.contains("cellSize"))
                {
                    const double cs = pj["cellSize"].get<double>();
                    if (!(cs == 0.0 || (cs >= 4.0 && cs <= 100000.0)))
                        throw McpError(McpErr::InvalidParam, "partition.cellSize は 0（分割しない）か 4〜100000 [m] で指定してください",
                            "セルが小さすぎるとファイルが増えすぎる。目安は 64（街・屋内モール）〜 256（広い屋外）");
                    app.McpUndo().TrackSceneValue(app.m_scene->PartitionCellSizeRef());
                    app.m_scene->SetPartitionCellSize(static_cast<float>(cs));
                }
            }
            // 物理ベース大気 A1: 先に複製へ適用して検査し、通ったものだけ本体へ入れる(失敗しても半端に変わらない)。
            bool atmoApplied = false;
            if (params.contains("atmosphere") && !params["atmosphere"].is_null())
            {
                AtmosphereSettings next = app.m_scene->GetAtmosphereSettings();
                std::string err;
                if (!mcpatmo::Apply(next, params["atmosphere"], err))
                    throw McpError(McpErr::InvalidParam, "atmosphere: " + err,
                        "有効なキーは preset / enabled / timeOfDay / timeSpeed / latitudeDeg / dayOfYear / sunMode / driveSun / driveIBL / "
                        "drawStars / drawMoon / sunIlluminance / groundAlbedo / aerialPerspective / apStartDepth / apMaxDistanceKm / apStrength ほか(get_scene_settings の atmosphere と同じ名前)");
                app.McpUndo().TrackSceneValue(app.m_scene->GetAtmosphereSettings());   // Undo は 1 エントリ
                app.m_scene->GetAtmosphereSettings() = next;   // enabled の切替は次フレームで UpdateAtmosphereTime が検出して環境を焼き直す
                atmoApplied = true;
            }
            const json sky = params.value("skybox", json::object());
            auto& s = app.m_scene->GetSkyboxSettings();
            bool envChanged = false;
            if (sky.contains("envMapPath"))
            {
                std::string p = sky["envMapPath"].get<std::string>();
                if (!p.empty() && (p.front() == '/' || p.find('\\') != std::string::npos ||
                    p.find(':') != std::string::npos || p.find("..") != std::string::npos))
                    throw McpError(McpErr::InvalidParam, "invalid envMapPath (assets 相対のみ)",
                        "例: skybox.envMapPath:\"textures/sky/sunset.hdr\"（assets 相対・スラッシュ区切り。空文字で外す）");
                if (p != s.envMapPath) { s.envMapPath = p; envChanged = true; }
            }
            if (sky.contains("iblIntensity"))    s.iblIntensity    = sky["iblIntensity"].get<float>();
            if (sky.contains("skyboxIntensity")) s.skyboxIntensity = sky["skyboxIntensity"].get<float>();
            if (sky.contains("drawSkybox"))      s.drawSkybox      = sky["drawSkybox"].get<bool>();
            if (envChanged) app.ForceSkyboxRebake();  // 環境マップ再ベイク要求

            // デカールアトラス(assets 相対)。空文字でデカールを無効化できる。
            if (params.contains("decalAtlasPath"))
            {
                std::string d = params["decalAtlasPath"].get<std::string>();
                if (!d.empty() && (d.front() == '/' || d.find('\\') != std::string::npos ||
                    d.find(':') != std::string::npos || d.find("..") != std::string::npos))
                    throw McpError(McpErr::InvalidParam, "invalid decalAtlasPath (assets 相対のみ)",
                        "例: decalAtlasPath:\"textures/decals/atlas.png\"（assets 相対・スラッシュ区切り）");
                app.m_scene->SetDecalAtlasPath(d);
            }

            resp["ok"] = true;
            resp["result"] = {{"applied", true}, {"envMapRebake", envChanged},
                              {"decalAtlasPath", app.m_scene->GetDecalAtlasPath()},
                              {"partition", {{"cellSize", app.m_scene->GetPartitionCellSize()}}}};
            if (atmoApplied)
            {
                resp["result"]["atmosphere"] = mcpatmo::ToJson(app.m_scene->GetAtmosphereSettings());
                resp["result"]["atmosphereNote"] =
                    "大気を ON にしても従来の空(skybox.envMapPath)は残る。enabled を false に戻すと従来の空・従来の IBL に戻る。"
                    "driveSun=true の間は、太陽ライト(最初の DirectionalLight)の向き(sunMode=0 のとき)・色・強度を大気が毎フレーム上書きする"
                    "(手動で決めたいなら sunMode=1 か driveSun=false)。";
            }
        });

    app.McpDefine("play", "", MCP_REG_HANDLER
        {
            if (app.m_editorCtx) app.m_editorCtx->paused = false;   // 前回の決定論ステップの停止を解除
            if (app.m_engineMode == Application::EngineMode::Playing)
            {
                resp["ok"] = true;
                resp["result"] = {{"mode", "Playing"}, {"sceneGeneration", app.m_sceneGeneration}};
                if (!app.Sub<McpIoState>().playLayout.is_null()) resp["result"]["layout"] = app.Sub<McpIoState>().playLayout;
            }
            else
            {
                // 単一スロット: 既にモード遷移待ちなら 2件目を弾く(上書きで1件目が宙吊りになるのを防ぐ)。
                if (app.Sub<McpIoState>().modeReply.client != 0)
                    throw McpError(McpErr::ModeConflict, "a mode change is already pending; retry shortly",
                        "直前の play / stop の応答を待ってから呼ぶ。今の状態は dx12_get_mode で分かる");
                // 作業ツリーを書き換える Git の操作（エディタの Git 窓）の最中は、シーンの読み直し・保存と競合するので始めない
                if (app.GitTreeOpBusy())
                    throw McpError(McpErr::ModeConflict, "a git operation is running in the editor (Git window)",
                        "Git の操作が終わってから撃ち直す（dx12_git_status で状態を確認できる）");
                // ★配置検査は「Editor の今」でやること。Play に入ってから測ると物理が
                //   落とした後・押し出した後の位置を見ることになり、埋まりも浮きも嘘になる。
                //   結果は遅延応答へ持ち越す（app.Sub<McpIoState>().playLayout）。
                app.Sub<McpIoState>().playLayout = app.McpLayoutSummary();
                // 実切替は EnterPlayMode(snapshot/script init/GPU) を伴うためフレーム境界で遅延。
                // 遷移確定後に Run() のモード応答ブロックが本物のモード(or 失敗)を返す。
                app.m_pendingMode = Application::EngineMode::Playing;
                app.m_modeChangeRequested = true;
                app.Sub<McpIoState>().modeReply = deferred;
                isDeferred = true;
            }
        });

    app.McpDefine("stop", "", MCP_REG_HANDLER
        {
            // 決定論ステップで止めた時間をここで必ず戻す（止まったままにしない）
            if (app.m_editorCtx) app.m_editorCtx->paused = false;
            if (app.m_engineMode == Application::EngineMode::Editor)
            {
                resp["ok"] = true;
                resp["result"] = {{"mode", "Editor"}, {"sceneGeneration", app.m_sceneGeneration}};
            }
            else
            {
                if (app.Sub<McpIoState>().modeReply.client != 0)
                    throw McpError(McpErr::ModeConflict, "a mode change is already pending; retry shortly",
                        "直前の play / stop の応答を待ってから呼ぶ。今の状態は dx12_get_mode で分かる");
                app.m_pendingMode = Application::EngineMode::Editor;
                app.m_modeChangeRequested = true;     // 次フレームで app.EnterEditorMode()(snapshot 復元)
                app.Sub<McpIoState>().modeReply = deferred;
                isDeferred = true;
            }
        });

    app.McpDefine("get_mode", "", MCP_REG_HANDLER
        {
            resp["ok"] = true;
            resp["result"] = {{"mode", app.m_engineMode == Application::EngineMode::Playing ? "Playing" : "Editor"}};
        });

    app.McpDefine("get_log", "lines:int", MCP_REG_HANDLER
        {
            int lines = params.value("lines", 50);
            if (lines < 1) lines = 1;
            // Logger は CWD の "dx12_engine.log" へ出力。末尾 N 行を返すだけ(リングは足さない)。
            std::ifstream ifs("dx12_engine.log", std::ios::binary);
            json arr = json::array();
            if (ifs)
            {
                std::vector<std::string> all;
                std::string ln;
                while (std::getline(ifs, ln))
                {
                    if (!ln.empty() && ln.back() == '\r') ln.pop_back();
                    all.push_back(ln);
                }
                size_t start = all.size() > static_cast<size_t>(lines) ? all.size() - static_cast<size_t>(lines) : 0;
                for (size_t i = start; i < all.size(); ++i) arr.push_back(all[i]);
            }
            resp["ok"] = true;
            resp["result"] = arr;   // ファイル無しは空配列(grace)
        });

    app.McpDefine("screenshot", "crop:object,deterministic:bool,format:string,formats:any,gizmos:bool,maxEdge:any,path:string,quality:int,settleFrames:int,source:string,waitIblRebake:bool", MCP_REG_HANDLER
        {
            // W2-A13: 画像の返却の縮小。source:"final" は screenshot_final と同じ経路（ポスト後・遅延応答）。既定 "scene" は従来どおり。
            //   format:"jpeg" / maxEdge / crop が無ければ以下の旧の経路を 1 行も変えずに通る（旧の呼び出しは原寸 PNG でバイト一致）。
            mcpimg::FormatSel shotFmt;
            mcpimg::EncodeParams shotEnc;
            bool shotShaped = false;
            {
                const std::string source = params.value("source", std::string("scene"));
                if (source != "scene" && source != "final")
                    throw McpError(McpErr::InvalidParam, "source must be \"scene\" or \"final\"",
                                   "scene = ポスト前のシーン RT（既定）/ final = ポスト後の最終画（screenshot_final と同じ）");
                if (source == "final")
                {
                    const auto fin = app.Sub<McpJobState>().methods.find("screenshot_final");
                    if (fin == app.Sub<McpJobState>().methods.end()) throw McpError(McpErr::Internal, "screenshot_final is not registered", "エンジンの MCP 表の初期化に失敗している。再起動する");
                    fin->second.fn(params, resp, "screenshot_final", deferred, isDeferred, busyPlaying);
                    return;
                }
                if (params.contains("format") || params.contains("formats") || params.contains("quality") ||
                    params.contains("maxEdge") || params.contains("crop"))
                {
                    std::string perr;
                    if (!mcpimg::ParseFormats(params, shotFmt, perr) || !mcpimg::ParseEncodeParams(params, shotFmt, shotEnc, perr))
                        throw McpError(McpErr::InvalidParam, perr,
                            "format は png|jpeg（pfm / exr は screenshot_final）/ quality 50..95 / maxEdge は 16..16384 か \"std\" \"hi\" / crop は {x,y,w,h}（0..1）");
                    shotShaped = shotEnc.HasShaping();
                }
            }
            if (shotFmt.jpeg || shotShaped)
            {
                // 縮小・JPEG つきのシーン RT の撮影。決定論の経路（Application.cpp の収束後の撮影）は応答を組み立てる側が
                // この符号化を知らないので、ここでは受けない。
                if (params.value("deterministic", false) || params.value("waitIblRebake", false) || AppAccess::FreezePinsRender(app))
                    throw McpError(McpErr::InvalidParam,
                        "format:\"jpeg\" / maxEdge / crop are not supported on the deterministic scene capture",
                        "決定論の撮影（deterministic / waitIblRebake / freeze_time 中）は source:\"final\"（screenshot_final と同じ）で縮小・JPEG を付ける");
                std::string serr;
                std::vector<u8> bgra;
                u32 sw = 0, sh = 0;
                if (!app.ReadbackSceneBgra(bgra, sw, sh, serr)) throw std::runtime_error(serr.empty() ? "screenshot failed" : serr);
                std::string pathArg = mcpimg::StripImageExt(params.value("path", std::string()));
                std::filesystem::path outPath = McpScreenshotPath(pathArg, "mcp_screenshot.png");
                std::filesystem::path jpgPath = outPath;
                jpgPath.replace_extension(".jpg");
                nlohmann::json files = nlohmann::json::object();
                if (shotFmt.png && !shotShaped)
                {
                    if (!WriteBgraPng(outPath.wstring(), bgra.data(), sw, sh, serr))
                        throw std::runtime_error(serr.empty() ? "png write failed" : serr);
                }
                if (shotFmt.png) files["png"] = outPath.string();
                nlohmann::json base{{"path", shotFmt.png ? outPath.string() : jpgPath.string()},
                                    {"files", files},
                                    {"width", sw}, {"height", sh},
                                    {"source", "sceneRT(pre-post)"},
                                    {"renderScale", app.m_renderScale},
                                    {"note", "ポストプロセス前のシーン RT（レンダー解像度）を切り出し・縮小して返す。最終画は source:\"final\"（screenshot_final と同じ）"}};
                mcpibl::Arm(params.value("waitIblRebake", false), 0);
                mcpibl::Append(app, base);
                mcpimg::Job job;
                job.reply     = deferred;
                job.bgra      = std::move(bgra);
                job.srcW      = sw;
                job.srcH      = sh;
                job.params    = shotEnc;
                job.baseReply = std::move(base);
                if (shotFmt.png)  job.outputs.push_back({outPath.string(), false});
                if (shotFmt.jpeg) job.outputs.push_back({jpgPath.string(), true});
                mcpimg::Submit(std::move(job));
                isDeferred = true;
                return;
            }
            // 直近フレームのシーン描画を PNG にして絶対パスを返す。AI 側はそのパスを画像として読む。
            // ★これは【ポスト前】の app.m_sceneRT。グレーディング/ブルーム/ビネット/TAA は写らない（§6 B5）。
            //   見た目を判断したいときは dx12_screenshot_final を使うこと。
            // W1-C9（BUG-17）: waitIblRebake:true で、物理大気の ON/OFF・時刻の変更に伴う IBL の焼き直しが終わるまで待ってから撮る。
            //   待つ必要があるときだけ決定論経路（履歴を捨てて収束させる＝時刻・位相は固定。deterministic:false でも決定論になる）へ回し、
            //   収束フレームを足す（settleFrames は 240 で頭打ちにしてから足すので、IBL の待ちは削られない）。無ければ従来どおり。
            const int iblWait = params.value("waitIblRebake", false) ? AppAccess::IblRebakeWaitFrames(app) : 0;
            // FU-E-24: freeze_time で描画を固定している間の撮影は常に決定論経路（履歴を捨てて同じフレーム数だけ回す）。
            //   固定しただけでは TAA / フォグ / SSGI の履歴が撮影までのフレーム数ぶん育つので、絵が撮るたびにずれる。
            if (params.value("deterministic", false) || iblWait > 0 || AppAccess::FreezePinsRender(app))
            {
                if (((app.Sub<PlayState>().deterministicCapture && !AppAccess::TimeFrozen(app)) || app.Sub<McpJobState>().perceive != nullptr || app.Sub<PlayState>().deterministicFramesLeft > 0) || app.Sub<McpIoState>().finalShot.reply.client != 0)
                    throw McpError(McpErr::ModeConflict,
                        "another deterministic screenshot is in flight; retry shortly",
                        "前の決定論スクショの応答を待ってから撮る（settleFrames ぶん、既定 8 フレームで返る）。"
                        "waitIblRebake:true は IBL の焼き直しが未了のとき決定論経路に回るので、deterministic:false でも同じ衝突が起きる");
                app.Sub<McpIoState>().finalShot = {};
                app.Sub<McpIoState>().finalShot.path          = params.value("path", std::string());
                app.Sub<McpIoState>().finalShot.reply         = deferred;
                app.Sub<McpIoState>().finalShot.wantSceneRt   = true;
                app.Sub<McpIoState>().finalShot.deterministic = true;
                mcpibl::Arm(params.value("waitIblRebake", false), iblWait);   // W1-FU-E-30
                // gizmos:false = この 1 枚だけデバッグ描画を止める(既定 true = 従来どおり)。
                // 撮り終われば app.Sub<McpIoState>().finalShot ごと {} に戻るので後始末は不要。
                app.Sub<McpIoState>().finalShot.hideGizmos    = !params.value("gizmos", true);
                // ★履歴を捨ててから固定フレーム数だけ回す（#31）。
                //   位相を固定しただけでは「ピンポンの偶奇」と「撮る前に何フレーム回っていたか」で
                //   結果がわずかに残るので（実測 240 フレーム回しても 1% 残った）、
                //   **同じ初期状態 + 同じフレーム数** にして完全に再現させる。
                app.BeginDeterministicHistory();   // DF-W1-R1B-03: RT 影 / 反射 / DDGI の履歴も初期値へ
                app.Sub<PlayState>().deterministicFramesLeft = std::clamp(params.value("settleFrames", 8), 1, 240) + iblWait;
                app.Sub<PlayState>().deterministicCapture    = true;
                isDeferred = true;
                return;
            }
            std::string serr;
            const std::string path = app.CaptureSceneScreenshot(serr, params.value("path", std::string()));
            if (path.empty()) throw std::runtime_error(serr.empty() ? "screenshot failed" : serr);
            resp["ok"] = true;
            resp["result"] = {{"path", path},
                              {"width", app.m_sceneRT->GetWidth()},
                              {"height", app.m_sceneRT->GetHeight()},
                              {"source", "sceneRT(pre-post)"},
                              // ★#16: シーン RT は「レンダー解像度」そのもの。renderScale<1 なら
                              //   表示解像度より小さい絵が返る（拡大前）。表示解像度で見たいなら final。
                              {"renderScale", app.m_renderScale},
                              {"note", "ポストプロセス前のシーン RT（レンダー解像度）。グレーディング/"
                                       "ブルーム/ビネット/TAA は写らない。最終画は dx12_screenshot_final"
                                       "（gizmos:false は deterministic:true のときだけ効く＝"
                                       "この経路は直前フレームの読み戻しで撮り直さないため）"}};
            mcpibl::Arm(params.value("waitIblRebake", false), 0);   // W1-FU-E-30: ここへ来るのは waitIblRebake 未指定、または待つ必要が無かったとき
            mcpibl::Append(app, resp["result"]);
        });

    // ★§6 B5 の根治。バックバッファ（ポスト適用後の最終画）のビューポート矩形を撮る。
    //   ImGui を描く前にコピーするのでエディタのパネルは写らない＝ゲームと同じ絵になる。
    //   1 フレーム描いてから撮るので遅延応答。
    app.McpDefine("screenshot_final", "accumulate:object,crop:object,deterministic:bool,format:string,formats:any,gizmos:bool,height:int,maxEdge:any,path:string,quality:int,settleFrames:int,waitIblRebake:bool,width:int", MCP_REG_HANDLER
        {
            if (app.Sub<McpIoState>().finalShot.reply.client != 0 || app.Sub<McpIoState>().finalShot.pending || ((app.Sub<PlayState>().deterministicCapture && !AppAccess::TimeFrozen(app)) || app.Sub<McpJobState>().perceive != nullptr || app.Sub<PlayState>().deterministicFramesLeft > 0))   // FU-E-24: freeze_time の固定は撮影中ではない
                throw McpError(McpErr::ModeConflict,
                    "a final screenshot is already pending; retry shortly",
                    "前の screenshot_final の応答を待ってから撮る（通常 1〜9 フレームで返る）。"
                    "waitIblRebake:true は IBL の焼き直しが未了のとき決定論経路に回るので、deterministic:false でも同じ衝突が起きる");
            // W1-C9（BUG-17）: waitIblRebake:true なら IBL の焼き直しが終わるまで収束フレームを足す（待つ必要があるときだけ決定論経路へ）。
            const int iblWait = params.value("waitIblRebake", false) ? AppAccess::IblRebakeWaitFrames(app) : 0;
            const bool det = params.value("deterministic", false) || params.contains("accumulate") || iblWait > 0 || AppAccess::FreezePinsRender(app);   // FU-E-24: 固定中は常に決定論
            app.Sub<McpIoState>().finalShot = {};
            app.Sub<McpIoState>().finalShot.path          = params.value("path", std::string());
            app.Sub<McpIoState>().finalShot.reply         = deferred;
            app.Sub<McpIoState>().finalShot.deterministic = det;
            mcpibl::Arm(params.value("waitIblRebake", false), iblWait);   // W1-FU-E-30
            // ★gizmos:false = この 1 枚だけエディタのデバッグ描画(アイコン / 選択枠 /
            //   カメラ視錐台の水色の線 / 物理・ナビのワイヤ / 床グリッド)を止めて撮る。
            //   既定 true は従来どおり。render_debug と同じで「必ず元へ戻す」が要るが、
            //   状態を app.Sub<McpIoState>().finalShot に載せてあるので撮影完了時の {} 代入で自動的に戻る
            //   ＝戻し忘れが構造的に起きない。
            app.Sub<McpIoState>().finalShot.hideGizmos    = !params.value("gizmos", true);
            // ★Q2: 出力形式（png / pfm / exr。pfm・exr はポスト前の線形 float）と任意解像度（width/height。--size が既定）。
            //   何も指定しなければ従来どおり PNG のみ・ビューポート矩形（絵もビット一致）。
            {
                std::string oerr;
                if (!app.SetupFinalShotOptions(params, oerr))
                {
                    app.Sub<McpIoState>().finalShot = {};
                    throw McpError(McpErr::InvalidParam, oerr,
                        "format は png|jpeg|pfm|exr（formats:[..] で複数）/ jpeg: quality 50..95 / maxEdge（png・jpeg のみ）は 16..16384 か \"std\"(1568) \"hi\"(2576) / crop は {x,y,w,h}（0..1）/ width と height は両方指定（1 辺 16〜8192・総画素 8192x4096 まで。"
                        "pfm/exr は 4096x4096 まで）/ 起動引数 --size WxH が既定");
                }
            }
            if (det && app.Sub<McpIoState>().finalShot.offW > 0)
            {
                // オフスクリーン: 解像度の切替を待ってから収束フレームを数える（ServiceOffscreenShot が進める）。
                app.Sub<McpIoState>().finalShot.offSettle  = std::clamp(params.value("settleFrames", 8), 1, 240) + iblWait;
                app.Sub<PlayState>().deterministicFramesLeft = 0;
                app.Sub<PlayState>().deterministicCapture    = true;
            }
            else if (!det && app.Sub<McpIoState>().finalShot.offW > 0)
            {
                // 非決定論のオフスクリーン: pending は ServiceOffscreenShot が切替後に立てる。
            }
            else if (det)
            {
                // ★#31: time / TAA ジッタ / フォグ・SSGI の位相を固定して N フレーム回し、
                //   時間蓄積が収束してから撮る。pending は収束後に Run ループが立てる。
                // ★履歴を捨ててから固定フレーム数だけ回す（#31）。
                //   位相を固定しただけでは「ピンポンの偶奇」と「撮る前に何フレーム回っていたか」で
                //   結果がわずかに残るので（実測 240 フレーム回しても 1% 残った）、
                //   **同じ初期状態 + 同じフレーム数** にして完全に再現させる。
                app.BeginDeterministicHistory();   // DF-W1-R1B-03: RT 影 / 反射 / DDGI の履歴も初期値へ
                app.Sub<PlayState>().deterministicFramesLeft = std::clamp(params.value("settleFrames", 8), 1, 240) + iblWait;
                app.Sub<PlayState>().deterministicCapture    = true;
            }
            else
            {
                app.Sub<McpIoState>().finalShot.pending = true;   // 次に描くフレームの ImGui 直前でコピーされる
            }
            isDeferred = true;
        });

    app.McpDefine("ui_screenshot", "", MCP_REG_HANDLER
        {
            // エディタウィンドウ全体(ImGui パネル込み = UIエディタ/ゲーム内 UI プレビューが写る)を
            // PNG にして返す。scene RT には ImGui 描画が乗らないため screenshot とは別経路。
            //
            // ★仮想入力モード（--virtual-input / --background）では PrintWindow を使わない。
            //   最小化された窓は PrintWindow が失敗し（IsIconic）、画面外/背面の窓は DWM 任せで
            //   絵が古い/欠けることがある。ImGui を描いた後のバックバッファを直接読み戻す
            //   dx12_imgui_screenshot と同じ経路（遅延応答）へ回す。返り値の形は上位互換（path/width/height + α）。
            if (vinput::Enabled() && !app.m_isGameMode && app.m_imguiManager)
            {
                if (app.Sub<McpIoState>().finalShot.reply.client != 0 || app.Sub<McpIoState>().finalShot.pending || ((app.Sub<PlayState>().deterministicCapture && !AppAccess::TimeFrozen(app)) || app.Sub<McpJobState>().perceive != nullptr || app.Sub<PlayState>().deterministicFramesLeft > 0))
                    throw McpError(McpErr::ModeConflict,
                        "a screenshot is already pending; retry shortly",
                        "前のスクショの応答を待ってから撮る（通常 1〜2 フレームで返る）");
                app.Sub<McpIoState>().finalShot = {};
                app.Sub<McpIoState>().finalShot.reply     = deferred;
                app.Sub<McpIoState>().finalShot.withImGui = true;
                app.Sub<McpIoState>().finalShot.pending   = true;
                isDeferred = true;
                return;
            }
            std::string serr;
            const std::string path = CaptureWindowScreenshot(app.m_window ? app.m_window->GetHwnd() : nullptr, serr);
            if (path.empty()) throw std::runtime_error(serr.empty() ? "ui_screenshot failed" : serr);
            RECT rc{};
            GetClientRect(app.m_window->GetHwnd(), &rc);
            resp["ok"] = true;
            resp["result"] = {{"path", path},
                              {"width", rc.right - rc.left}, {"height", rc.bottom - rc.top},
                              {"note", "editor window capture (includes UI editor panel & game UI preview)"}};
        });

    app.McpDefine("project_world_to_screen", "entity:int,name:string", MCP_REG_HANDLER
        {
            // エンティティのワールド座標を、今シーンビューを描いているカメラ(app.m_camera)の
            // ビュー*射影で画面ピクセルへ投影する。Playing 中は app.m_camera = アクティブなゲームカメラ
            // なので「ゲーム画面で player が中央/画面内か」を数値で確認できる(screenshot と整合)。
            using namespace DirectX;
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            XMVECTOR wpos = XMVectorSetW(ComputeWorldMatrix(reg, e).r[3], 1.0f);
            XMVECTOR clip = XMVector4Transform(wpos, app.m_camera->GetViewProjMatrix());
            const float w = XMVectorGetW(clip);
            const float ndcX = (w != 0.0f) ? XMVectorGetX(clip) / w : 0.0f;
            const float ndcY = (w != 0.0f) ? XMVectorGetY(clip) / w : 0.0f;
            const float ndcZ = (w != 0.0f) ? XMVectorGetZ(clip) / w : 0.0f;
            // ★#16: シーンは RT 全面に描かれるので、RT サイズ＝スクリーン空間そのもの
            //   （かつては RT がウィンドウ全面でシーンはサブ矩形だったため、
            //     エディタでは vpLeft ぶん系統的にずれていた）。
            const float vw = static_cast<float>(app.m_sceneRT->GetWidth());
            const float vh = static_cast<float>(app.m_sceneRT->GetHeight());
            const float px = (ndcX * 0.5f + 0.5f) * vw;
            const float py = (0.5f - ndcY * 0.5f) * vh;   // NDC +Y up → ピクセル +Y down
            const bool visible = (w > 0.0f) && ndcX >= -1.0f && ndcX <= 1.0f &&
                                 ndcY >= -1.0f && ndcY <= 1.0f && ndcZ >= 0.0f && ndcZ <= 1.0f;
            resp["ok"] = true;
            resp["result"] = {{"entityId", static_cast<u32>(e)}, {"x", px}, {"y", py},
                              {"visible", visible}, {"depth", ndcZ}, {"w", w},
                              {"width", app.m_sceneRT->GetWidth()}, {"height", app.m_sceneRT->GetHeight()},
                              {"mode", app.m_engineMode == Application::EngineMode::Playing ? "Playing" : "Editor"}};
        });

    app.McpDefine("get_lua_component_state", "entity:int,name:string", MCP_REG_HANDLER
        {
            // LuaScript の現在のプロパティ値(オーバーライド+スキーマ既定)を全部返す。
            // get_entity は保存済みオーバーライドしか出さないので、スキーマを基準に既定も含めて出す。
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.all_of<LuaScript>(e)) throw McpError(McpErr::NotFound, "entity has no LuaScript",
                "このエンティティには Lua が付いていない。dx12_attach_lua_component で付けるか、dx12_list_entities で luaScript を持つ物を探す");
            const auto& ls = reg.get<LuaScript>(e);
            const auto& schema = app.m_scriptEngine->GetPropertySchema(ls.scriptPath);
            auto typeStr = [](ScriptPropType t) -> const char* {
                switch (t) {
                    case ScriptPropType::Int:    return "int";
                    case ScriptPropType::Bool:   return "bool";
                    case ScriptPropType::String: return "string";
                    case ScriptPropType::Vec3:   return "vec3";
                    case ScriptPropType::Color:  return "color";
                    case ScriptPropType::Entity: return "entity";
                    default:                     return "float";
                } };
            auto emitVal = [](json& pj, const ScriptProp& v) {
                switch (v.type) {
                    case ScriptPropType::Int:    pj["value"] = static_cast<long long>(v.num); break;
                    case ScriptPropType::Bool:   pj["value"] = v.b; break;
                    case ScriptPropType::String:
                    case ScriptPropType::Entity: pj["value"] = v.str; break;
                    case ScriptPropType::Vec3:
                    case ScriptPropType::Color:  pj["value"] = json::array({v.vec.x, v.vec.y, v.vec.z}); break;
                    default:                     pj["value"] = v.num; break;
                } };
            json props = json::array();
            for (const auto& d : schema)
            {
                const ScriptProp* ov = nullptr;
                for (const auto& p : ls.props) if (p.name == d.name) { ov = &p; break; }
                ScriptProp v = ov ? *ov : d.def;
                v.type = d.type;   // オーバーライドの型がズレてても schema を正とする
                json pj{{"name", d.name}, {"type", typeStr(d.type)}, {"isOverride", ov != nullptr}};
                emitVal(pj, v);
                props.push_back(std::move(pj));
            }
            resp["ok"] = true;
            resp["result"] = {{"entityId", static_cast<u32>(e)}, {"scriptPath", ls.scriptPath},
                              {"enabled", ls.enabled}, {"started", ls.started},
                              {"loadError", ls.loadError}, {"errorMessage", ls.errorMessage},
                              {"properties", std::move(props)}};
        });

    app.McpDefine("get_play_session", "maxEvents:int,maxSamples:int", MCP_REG_HANDLER
        {
            // 直近の Play 1 回ぶんの記録。Play を押した時点で自動的に取り始めており、
            // Stop 後も次の Play まで残る（人間が遊び終えてから取りに来るため）。
            int maxEvents  = params.value("maxEvents", 400);
            int maxSamples = params.value("maxSamples", 200);
            maxEvents  = std::clamp(maxEvents, 1, 8000);
            maxSamples = std::clamp(maxSamples, 1, 4000);
            resp["ok"] = true;
            resp["result"] = app.Sub<PlayState>().session.ToJson(static_cast<size_t>(maxEvents),
                                                  static_cast<size_t>(maxSamples));
        });

    app.McpDefine("get_script_errors", "", MCP_REG_HANDLER
        {
            // いま壊れている LuaScript を全部返す。ログを漁らずに「どれが死んだか」を 1 回で出す用。
            // get_lua_component_state は entity を 1 個ずつ聞く必要があり、どれが壊れたか分からない
            // 状態では使えない(その用途がこれ)。
            json arr = json::array();
            for (const auto& se : app.m_scriptEngine->CollectScriptErrors())
            {
                // E-10: file / line / stack を足した（既存キーはそのまま）。file はエラー文のチャンク名
                //（コンポーネント = assets 相対 "components/Door.lua"、game.lua = プロジェクト相対）。位置が取れなければ "" / 0。
                json stack = json::array();
                for (const auto& s : se.stack) stack.push_back(s);
                arr.push_back({{"entityId", se.entity}, {"name", se.name},
                               {"scriptPath", se.scriptPath}, {"message", se.message},
                               {"file", se.file}, {"line", se.line}, {"stack", std::move(stack)},
                               // true = 保存したのに構文/実行時エラーで反映されず、旧版が動き続けている（preserve リロードの失敗）
                               {"reloadFailed", se.reloadFailed}});
            }
            // タスク / タイマー / イベントハンドラのエラー（コンポーネントは止まらないので errors には出ない）
            json async = json::array();
            for (const auto& ae : app.m_scriptEngine->AsyncErrors())
            {
                const scripterr::Info info = scripterr::Parse(ae.message);
                json stack = json::array();
                for (const auto& fr : info.stack) stack.push_back(fr.text);
                async.push_back({{"kind", ae.kind}, {"scriptPath", ae.script}, {"entityId", ae.entity},
                                 {"message", ae.message}, {"file", info.file}, {"line", info.line},
                                 {"stack", std::move(stack)}});
            }
            // game.lua のエラー（OnUpdate は 1 回目で止める。保存すると再開）
            json globalErr = nullptr;
            // game.lua から来たエラーだけ（読み込み / OnStart / OnUpdate）。GetLastError はコンポーネントのエラーで上書きされるので使わない
            const std::string& globalMsg = app.m_scriptEngine->GlobalError();
            if (!globalMsg.empty())
            {
                const scripterr::Info info = scripterr::Parse(globalMsg);
                json stack = json::array();
                for (const auto& fr : info.stack) stack.push_back(fr.text);
                globalErr = {{"message", globalMsg}, {"file", info.file}, {"line", info.line},
                             {"stack", std::move(stack)}, {"updateStopped", app.m_scriptEngine->IsGlobalUpdateStopped()}};
            }
            resp["ok"] = true;
            resp["result"] = {{"count", arr.size()}, {"errors", std::move(arr)},
                              {"asyncErrors", std::move(async)}, {"globalError", std::move(globalErr)},
                              {"mode", app.m_engineMode == Application::EngineMode::Playing ? "Playing" : "Editor"}};
        });

    app.McpDefine("reload_scripts", "path:string", MCP_REG_HANDLER
        {
            // 実行時エラーで死んだ LuaScript を Play を止めずに戻す。
            // OnUpdate が 1 回でも失敗すると loadError が立ち、そのエンティティは以後の
            // フレームで丸ごとスキップされる（毎フレーム同じエラーを吐かないための設計）。
            // ファイルを直せば mtime 監視が拾うが、「ファイルは変えずにやり直したい」
            // ときの復帰手段が無かった＝エンジンを再起動するしかなかった。ここがその入口。
            const std::string path = params.value("path", std::string());
            const size_t before = app.m_scriptEngine->CollectScriptErrors().size();
            const int n = app.m_scriptEngine->ReloadAllScripts(path);
            resp["ok"] = true;
            resp["result"] = {{"reloaded", n}, {"cleared", before},
                              {"mode", app.m_engineMode == Application::EngineMode::Playing ? "Playing" : "Editor"}};
        });

    app.McpDefine("set_lua_property", "entity:int,key:string,name:string,value:any", MCP_REG_HANDLER
        {
            // LuaScript のプロパティを1つ書き換える。スキーマで型を確認して検証。
            // 実行中(Playing)なら ReloadScript で再注入、Editor では保存だけ(次 Play で反映)。
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.all_of<LuaScript>(e)) throw McpError(McpErr::NotFound, "entity has no LuaScript",
                "このエンティティには Lua が付いていない。先に dx12_attach_lua_component でスクリプトを付ける");
            app.McpUndo().Track<LuaScript>(e);
            const std::string key = params.value("key", std::string());
            if (key.empty()) throw McpError(McpErr::InvalidParam, "missing 'key'",
                "key にプロパティ名を渡す。名前の一覧は dx12_get_lua_component_state の properties[].name");
            if (!params.contains("value")) throw McpError(McpErr::InvalidParam, "missing 'value'",
                "value に新しい値を渡す（型は dx12_get_lua_component_state の properties[].type に合わせる）");
            const json& value = params["value"];
            auto& ls = reg.get<LuaScript>(e);
            const auto& schema = app.m_scriptEngine->GetPropertySchema(ls.scriptPath);
            const ScriptPropDef* def = nullptr;
            for (const auto& d : schema) if (d.name == key) { def = &d; break; }
            if (!def) throw McpError(McpErr::InvalidParam,
                "unknown property '" + key + "' (script の properties に未宣言。dx12_get_lua_component_state で確認)",
                "スクリプト先頭の properties = { ... } に宣言した名前だけ設定できる。宣言を足すなら dx12_read_lua_component で中身を見て書き換える");
            ScriptProp* p = nullptr;
            for (auto& ex : ls.props) if (ex.name == key) { p = &ex; break; }
            if (!p) { ls.props.push_back(def->def); p = &ls.props.back(); }
            p->type = def->type;
            switch (def->type)
            {
            case ScriptPropType::Float:
            case ScriptPropType::Int:
                if (!value.is_number()) throw McpError(McpErr::InvalidParam, "value must be a number",
                    "このプロパティは数値。例: value:1.5（文字列の \"1.5\" ではなく数値で渡す）");
                p->num = value.get<double>(); break;
            case ScriptPropType::Bool:
                if (!value.is_boolean()) throw McpError(McpErr::InvalidParam, "value must be a bool",
                    "このプロパティは真偽値。例: value:true（文字列の \"true\" は不可）");
                p->b = value.get<bool>(); break;
            case ScriptPropType::String:
                if (!value.is_string()) throw McpError(McpErr::InvalidParam, "value must be a string",
                    "このプロパティは文字列。例: value:\"door_open\"");
                p->str = value.get<std::string>(); break;
            case ScriptPropType::Entity:
            {
                if (!value.is_string()) throw McpError(McpErr::InvalidParam, "value must be a string",
                    "entity 型はエンティティの名前を文字列で渡す。例: value:\"Door_01\"（dx12_list_entities の name）");
                // ★名前で指定されたら guid も差し替える。名前だけ書くと古い guid が勝って
                //   この呼び出しが黙って無視される（参照の正は guid）。
                //   まだ guid が振られていない相手なら 0（次の保存で付き、読み込みで昇格する）。
                p->str = value.get<std::string>();
                p->guid = 0;
                if (!p->str.empty())
                {
                    const entt::entity t = ResolveEntityRef(reg, 0, p->str);
                    if (t != entt::null)
                        if (const auto* g = reg.try_get<EntityGuid>(t)) p->guid = g->value;
                }
                break;
            }
            case ScriptPropType::Vec3:
            case ScriptPropType::Color:
            {
                if (!value.is_array() || value.size() != 3)
                    throw McpError(McpErr::InvalidParam, "value must be [x,y,z]",
                        "vec3 / color 型は 3 要素の配列。例: value:[1, 0.5, 0]");
                auto a = value.get<std::vector<float>>();
                p->vec = { a[0], a[1], a[2] }; break;
            }
            }
            if (ls.started) app.m_scriptEngine->ReloadScript(e);  // 実行中のみ再注入(Editor は保存のみ)
            resp["ok"] = true;
            resp["result"] = {{"entityId", static_cast<u32>(e)}, {"key", key}, {"reloaded", ls.started}};
        });

    app.McpDefine("key_down", "key:string", MCP_REG_HANDLER
        {
            // 合成キー押下(押しっぱなし)。次フレーム以降の Lua input:isKeyDown / keyDown() が true になる。
            // key_up を呼ぶまで保持。Playing 中の移動などの確認用(isAsyncKeyDown 系には効かない)。
            const int vk = ParseMcpVk(params);
            app.m_inputSystem->OnKeyDown(vk);
            resp["ok"] = true;
            resp["result"] = {{"key", vk}, {"down", true}};
        });

    app.McpDefine("key_up", "key:string", MCP_REG_HANDLER
        {
            const int vk = ParseMcpVk(params);
            app.m_inputSystem->OnKeyUp(vk);
            resp["ok"] = true;
            resp["result"] = {{"key", vk}, {"down", false}};
        });

    app.McpDefine("key_press", "key:string", MCP_REG_HANDLER
        {
            // 1フレームだけ押す(isKeyPressed が立つ)。ジャンプ等のタップ操作の確認用。
            const int vk = ParseMcpVk(params);
            app.m_inputSystem->InjectKeyPress(vk);
            resp["ok"] = true;
            resp["result"] = {{"key", vk}, {"pressed", true}};
        });

    app.McpDefine("render_debug", "depthRange:number,exposure:number,frames:int,gain:number,mode:string,path:string",
              MCP_REG_HANDLER
        {
            // 中間バッファ可視化。mode を受けて必要な機能を一時的に ON にし、N フレーム描いてから
            // スクリーンショットを撮って返し、設定を元へ戻す（＝呼ぶ前と完全に同じ状態に戻る）。
            //
            // ★実装は 2 系統に分かれる（重複実装を避けるため）:
            //   (A) 専用フルスクリーンパス RenderDebugPass … 可視化が無かったバッファ
            //   (B) 既存のデバッグ表示トグルへの振り分け     … 既に実装済みのもの
            //       shadowCascade = shadowParams.w / lightComplexity,clusterGrid,decalCount =
            //       clusterExtra.z / fog* = FogParams.gMisc.z
            if (app.Sub<McpIoState>().renderDebugReply.client != 0)
                throw McpError(McpErr::ModeConflict, "a render_debug capture is already pending; retry shortly",
                    "前の render_debug の応答を待ってから呼ぶ（frames ぶん、既定 3 フレームで返る）");
            if (!app.m_scene) throw McpError(McpErr::Internal, "no scene",
                "シーンがまだ無い（ランチャー表示中）。dx12_open_project / dx12_open_scene の後に呼ぶ");

            const std::string mode = params.value("mode", std::string());
            // (mode, パスモード(0=既存トグル), 説明)
            struct DbgEntry { const char* name; u32 passMode; };
            static const DbgEntry kEntries[] = {
                {"off",              0},
                {"normal",           static_cast<u32>(RenderDebugMode::Normal)},
                {"roughness",        static_cast<u32>(RenderDebugMode::Roughness)},
                {"metallic",         static_cast<u32>(RenderDebugMode::Metallic)},
                {"depth",            static_cast<u32>(RenderDebugMode::Depth)},
                {"ao",               static_cast<u32>(RenderDebugMode::Ao)},
                {"contactShadow",    static_cast<u32>(RenderDebugMode::ContactShadow)},
                {"velocity",         static_cast<u32>(RenderDebugMode::Velocity)},
                {"ssr",              static_cast<u32>(RenderDebugMode::Ssr)},
                {"ssgi",             static_cast<u32>(RenderDebugMode::Ssgi)},
                {"rt",               static_cast<u32>(RenderDebugMode::RtHit)},
                {"rtDiff",           static_cast<u32>(RenderDebugMode::RtDiff)},
                {"rtAlbedo",         static_cast<u32>(RenderDebugMode::RtAlbedo)},
                // 仮想ジオメトリ P3: 可視性バッファの可視化（VG のラスタが動いているときだけ絵が出る）
                {"vgCluster",        static_cast<u32>(RenderDebugMode::VgCluster)},
                {"vgLod",            static_cast<u32>(RenderDebugMode::VgLod)},
                {"vgTri",            static_cast<u32>(RenderDebugMode::VgTri)},
                {"vgDepth",          static_cast<u32>(RenderDebugMode::VgDepth)},
                {"vgOverdraw",       static_cast<u32>(RenderDebugMode::VgOverdraw)},
                {"vgCoverage",       static_cast<u32>(RenderDebugMode::VgCoverage)},
                // 仮想ジオメトリ P4: 材質 resolve の検証（材質 / ミップ段 / タイル内の材質数 / 頂点法線）
                {"vgMaterial",       static_cast<u32>(RenderDebugMode::VgMaterial)},
                {"vgMip",            static_cast<u32>(RenderDebugMode::VgMip)},
                {"vgTileMaterials",  static_cast<u32>(RenderDebugMode::VgTileMaterials)},
                {"vgNormal",         static_cast<u32>(RenderDebugMode::VgNormal)},
                {"shadowCascade",    0},
                {"lightComplexity",  0},
                {"clusterGrid",      0},
                {"decalCount",       0},
                {"fogScattering",    0},
                {"fogTransmittance", 0},
                {"fogSlice",         0},
            };
            const DbgEntry* entry = nullptr;
            for (const DbgEntry& e : kEntries)
                if (mode == e.name) { entry = &e; break; }
            if (!entry)
            {
                std::string list;
                for (const DbgEntry& e : kEntries) { if (!list.empty()) list += ", "; list += e.name; }
                throw McpError(McpErr::InvalidParam, "unknown mode '" + mode + "'",
                    "有効な mode: " + list +
                    "。albedo と overdraw は非対応（前方レンダラなので albedo の G-Buffer が無く、"
                    "overdraw は加算カウント用の専用パスが要るため）");
            }

            // ---- 引数の検証は「状態を1バイトも変える前」に全部済ませる ----
            // ここを後回しにすると、app.m_renderDebugMode だけ立って
            // app.Sub<McpIoState>().renderDebugFramesLeft(=後始末の予約) が立たないまま例外で抜け、
            // デバッグ可視化が永久に固着する = シーンビューが真っ暗のまま戻らなくなる。
            // (Play/Stop でもシーン再読込でも直らない。Application のメンバなので)
            const f32 dbgGain       = static_cast<f32>(params.value("gain", 1.0));
            const f32 dbgDepthRange = McpFloatParam(params, "depthRange", 100.0f, 0.1f, 100000.0f);
            const f32 dbgExposure   = McpFloatParam(params, "exposure", 1.0f, 0.001f, 1000.0f);
            int frames = params.value("frames", 3);
            frames = std::clamp(frames, 1, 120);
            if ((mode == "lightComplexity" || mode == "clusterGrid" || mode == "decalCount") && !app.m_editorCtx)
                throw McpError(McpErr::Internal, "editor context not available",
                    "lightComplexity / clusterGrid / decalCount はエディタ窓の中でしか描けない。ゲームモードでは他の mode を使う");

            // ---- 現在の状態を退避（返す直前に必ず戻す）----
            auto& taaS  = app.m_scene->GetTaaSettings();
            auto& ssaoS = app.m_scene->GetSSAOSettings();
            auto& csS   = app.m_scene->GetContactShadowSettings();
            auto& ssrS  = app.m_scene->GetSsrSettings();
            auto& ssgiS = app.m_scene->GetSsgiSettings();
            auto& fogS  = app.m_scene->GetVolumetricFogSettings();
            app.m_renderDebugRestore.valid         = true;
            app.m_renderDebugRestore.taa           = taaS.enabled;
            app.m_renderDebugRestore.ssao          = ssaoS.enabled;
            app.m_renderDebugRestore.contactShadow = csS.enabled;
            app.m_renderDebugRestore.ssr           = ssrS.enabled;
            app.m_renderDebugRestore.ssgi          = ssgiS.enabled;
            app.m_renderDebugRestore.clusterDebug  = app.m_editorCtx ? app.m_editorCtx->clusterDebugMode : 0u;
            app.m_renderDebugRestore.cascadeDebug  = app.m_showCascadeDebug;
            app.m_renderDebugRestore.fogDebug      = fogS.debugMode;
            // rtForceTlas は rt 系 mode でしか再退避されないので、常にここで今の値を控える。
            // (控えないと「set_dxr で立てた forceBuildTlas が render_debug の後始末で勝手に戻る」)
            app.m_renderDebugRestore.rtForceTlas   = app.m_scene->GetRtSettings().forceBuildTlas;

            // ---- 必要な機能を一時的に ON ----
            json warn = json::array();
            app.m_renderDebugMode        = entry->passMode;
            app.m_renderDebugModeName    = mode;
            app.m_renderDebugGain        = dbgGain;
            app.m_renderDebugDepthRange  = dbgDepthRange;
            app.m_renderDebugExposure    = dbgExposure;
            app.m_renderDebugRawReadback = (entry->passMode != 0);

            if (mode == "normal" || mode == "roughness" || mode == "metallic" || mode == "velocity")
            {
                // G-Buffer / 速度バッファは深度プリパスの MRT にしか書かれない
                //（＝TAA か SSR/SSGI が有効なときだけ）。
                if (!taaS.enabled && !ssrS.enabled && !ssgiS.enabled)
                {
                    taaS.enabled = true;
                    warn.push_back("G-Buffer/速度は速度プリパスでしか書かれないので TAA を一時的に ON にした");
                }
            }
            else if (mode == "ao")
            {
                if (!ssaoS.enabled) { ssaoS.enabled = true; warn.push_back("SSAO を一時的に ON にした"); }
            }
            else if (mode == "contactShadow")
            {
                if (!csS.enabled) { csS.enabled = true; warn.push_back("コンタクトシャドウを一時的に ON にした"); }
            }
            else if (mode == "ssr")
            {
                if (!ssrS.enabled) { ssrS.enabled = true; warn.push_back("SSR を一時的に ON にした（時間蓄積があるので frames を増やすと安定する）"); }
            }
            else if (mode == "ssgi")
            {
                if (!ssgiS.enabled) { ssgiS.enabled = true; warn.push_back("SSGI を一時的に ON にした（同上）"); }
            }
            else if (mode == "rt" || mode == "rtDiff" || mode == "rtAlbedo")
            {
                // TLAS を建てさせる（RT 影 / RT-AO が両方 OFF でも見られるようにする）。
                // forceBuildTlas はシーン JSON に保存しない一時トグル。
                if (!app.m_dxrEnabled)
                    warn.push_back("この GPU では inline raytracing が使えないので何も出ない"
                                   "（要 DXR Tier 1.1 / Shader Model 6.5）");
                // ★RT 影 / RT-AO / DDGI のどれかで既に TLAS が建つなら**触らない**。
                //   forceBuildTlas は「毎フレーム組み直す」も意味する（静止シーンの TLAS
                //   再利用を止める）ので、ここで立てると rtDiff が『実際に使われている
                //   TLAS』ではなく『撮影用に建て直した TLAS』を検証することになり、
                //   再利用側が壊れていても黒く出てしまう＝検証にならない。
                const RtSettings& rs = app.m_scene->GetRtSettings();
                const bool tlasAlreadyBuilt = rs.shadowEnabled || rs.aoEnabled
                                           || (app.m_ddgi && app.m_scene->GetDdgiSettings().enabled);
                if (!tlasAlreadyBuilt)
                    app.m_scene->GetRtSettings().forceBuildTlas = true;   // 退避は上で済ませてある
                if (mode == "rtAlbedo")
                    warn.push_back("ヒット点のアルベド（計画09 Step 5 のバインドレス検証）。"
                                   "ラスタの絵と色が一致すれば配線が全部正しい。"
                                   "BLAS は LOD0 固定なので比較は近距離で行うこと。"
                                   "Dynamic Resources 非対応 GPU では真っ黒になる");
                if (mode == "rtDiff")
                    warn.push_back("半透明は TLAS に入らない仕様なのでマゼンタになる。"
                                   "スキンドは compute スキニングが動いていれば入る"
                                   "（dx12_get_dxr の stats.skinnedInstances で確認できる）");
            }
            else if (mode == "vgCluster" || mode == "vgLod" || mode == "vgTri" || mode == "vgDepth" || mode == "vgOverdraw" || mode == "vgCoverage"
                     || mode == "vgMaterial" || mode == "vgMip" || mode == "vgTileMaterials" || mode == "vgNormal")
            {
                if (mode == "vgMip")
                    warn.push_back("resolve がアルベドに使うミップ段（解析 UV 勾配。青 = 0 … 赤 = 10 以上 / 灰 = テクスチャ無し）。遠くほど赤くなれば勾配が正しい");
                if (mode == "vgTileMaterials")
                    warn.push_back("8x8 タイル内の異なる材質の数（1 = 緑 … 4 以上 = 赤）。赤いほど resolve の波面が分岐している");
                // 仮想ジオメトリの可視性バッファ。VG の設定 / GPU 対応が揃っていないと何も出ない（プロキシは普通に描かれる）。
                if (!app.m_scene->GetVirtualGeometrySettings().enabled)
                    warn.push_back("仮想ジオメトリが OFF なので何も出ない（先に dx12_set_virtual_geometry {enabled:true}）");
                else if (!app.m_scene->GetVirtualGeometrySettings().raster)
                    warn.push_back("仮想ジオメトリの raster が OFF なので何も出ない（dx12_set_virtual_geometry {raster:true}）");
                else if (!app.m_graphicsDevice->SupportsMeshShaders())
                    warn.push_back("この GPU はメッシュシェーダ非対応なので VG は描かれない（プロキシが描かれる）");
                if (mode == "vgOverdraw")
                    warn.push_back("断片数（深度テストを通った数）。描画順に依存して毎フレーム少し揺れる。計測モードが自動で ON になる");
                if (mode == "vgDepth")
                    warn.push_back("depthRange（m）で黒くなる距離を指定できる");
            }
            else if (mode == "shadowCascade")
            {
                app.m_showCascadeDebug = true;
            }
            else if (mode == "lightComplexity" || mode == "clusterGrid" || mode == "decalCount")
            {
                app.m_editorCtx->clusterDebugMode = (mode == "lightComplexity") ? 1u
                                              : (mode == "clusterGrid")     ? 2u : 3u;
                if (!app.m_clusteredEnabled)
                    warn.push_back("クラスタードライティングが無効（settings.json render_clustered=0 / 正射カメラ）なので何も出ない");
                if (mode == "decalCount")
                {
                    u32 nDecals = 0;
                    for (auto de : app.m_scene->GetRegistry().view<const DecalComponent>()) { (void)de; ++nDecals; }
                    if (nDecals == 0)
                        warn.push_back("シーンにデカールが 1 枚も無いので全面がほぼ黒になる");
                }
            }
            else if (mode == "fogScattering" || mode == "fogTransmittance" || mode == "fogSlice")
            {
                if (!fogS.enabled)
                    warn.push_back("ボリュメトリックフォグが無効なので何も出ない（先に dx12_set_volumetric_fog で ON にすること）");
                fogS.debugMode = (mode == "fogScattering") ? 1 : (mode == "fogTransmittance") ? 2 : 3;
            }
            else if (mode == "off")
            {
                // 何も ON にしない（退避した値をそのまま書き戻して終わる）
            }

            app.Sub<McpIoState>().renderDebugFramesLeft = frames;   // 検証済み（上で clamp 済み）
            app.Sub<McpIoState>().renderDebugPath       = params.value("path", std::string());
            app.Sub<McpIoState>().renderDebugReply      = deferred;
            app.m_renderDebugWarnings      = warn.dump();
            isDeferred = true;
        });

    app.McpDefine("mouse_move", "dx:number,dy:number", MCP_REG_HANDLER
        {
            // 合成マウス移動を 1 フレームぶん注入する。一人称の視点操作はこれが唯一の口。
            // ★キー注入と違い「押しっぱなし」の概念は無い。回したいぶんだけ毎フレーム撃つ。
            //   1 回の呼び出しは 1 フレームぶんなので、step_frames と交互に撃つのが正しい使い方。
            const float dx = params.value("dx", 0.0f);
            const float dy = params.value("dy", 0.0f);
            if (!std::isfinite(dx) || !std::isfinite(dy))
                throw McpError(McpErr::InvalidParam, "dx / dy が NaN か Inf",
                    "dx / dy は有限の数値（ピクセル相当の移動量）。例: dx:40, dy:-10");
            if (!app.m_inputSystem) throw McpError(McpErr::Internal, "input system not ready",
                "入力システムの初期化前。dx12_ping が応答してから呼び直す");
            app.m_inputSystem->InjectMouseDelta(dx, dy);
            resp["ok"] = true;
            resp["result"] = {
                {"dx", dx}, {"dy", dy},
                {"mode", app.m_engineMode == Application::EngineMode::Playing ? "Playing" : "Editor"},
                {"note", "次の 1 フレームぶんだけ乗る。回し続けるには step_frames と交互に撃つこと"},
            };
        });

    app.McpDefine("step_frames", "deterministic:bool,dt:number,frames:any,hold:bool,n:int,reset_particles:bool", MCP_REG_HANDLER
        {
            // N フレーム進めてから応答する同期バリア(遅延応答)。key_down/press の後に呼ぶと
            // 入力がシミュレーションに効いてから get_entity/project_world_to_screen で結果を見られる。
            //
            // deterministic:true で**固定 dt** に切り替える(既定 1/60 秒)。
            // 実時間 dt のままだと、同じ入力を同じフレーム数だけ与えても進む距離が毎回変わる
            // ＝テストプレイの結果が再現しない(ジャンプが届いたり届かなかったりする)。
            // 物理はもともと 60Hz 固定ステップなので dt=1/60 なら端数が出ない。
            int n = params.value("frames", params.value("n", 1));
            if (n < 1) n = 1;
            if (n > 600) n = 600;   // ~10s 上限(クライアント timeout 対策)
            if (app.Sub<McpIoState>().stepReply.client != 0)
                throw McpError(McpErr::ModeConflict, "a step is already pending; retry shortly",
                    "前の step_frames（または ui_click）の応答を待ってから呼ぶ");

            const bool deterministic = params.value("deterministic", false);
            if (deterministic)
            {
                // ★N フレーム進めた「後」は時間を止める（次の step が来るまで進めない）。
                //
                //   なぜ要るか（2026-09-10 に実測して分かった）:
                //   step_frames は「N フレーム進めてから応答」するが、**応答を待つ間も
                //   エンジンは回り続ける**。MCP の往復には数 ms〜数十 ms かかるので、
                //   1 回の往復ごとに不定な数のフレームが余計に進む。dt を固定しても
                //   これが残るので「決定論ステップ」と言いながら再生が毎回 1〜2m ずれていた。
                //   Play を止めずに時間だけ止める仕組み（F1 の一時停止 = EditorContext::paused）が
                //   既にあるので、それを借りて往復の間を凍らせる。
                //   ★止めるのはシミュレーションだけ。描画も MCP も動き続けるので、
                //     この間にスクショも取れるし設定も読める。
                // DF-W1-R1B-03 続き: エディタの配置エミッタ（ParticleEmitter）は実 dt で放出・前進していて、ここへ来るまでの間に使った
                //   乱数の数と端数の放出量が実行ごとに違う。決定論ステップの開始で粒子・乱数列・端数を初期へ戻し、
                //   「同じ初期状態 + 同じフレーム数」にする（taa_torture の火花が別起動でビット一致しなかった）。Play 中の粒子には触れない。
                if (app.m_particleSystem && app.m_scene && app.m_engineMode == Application::EngineMode::Editor && !app.m_isGameMode)
                {
                    // 実 dt で進んだ後の最初の 1 回だけ初期化する（分割ステップ 30+30 が 60 一括と連続になる）。
                    if (!app.m_detStepPrimed || params.value("reset_particles", false))
                    {
                    app.m_particleSystem->ResetForDeterministicStep();
                    auto& peReg = app.m_scene->GetRegistry();
                    for (auto pe : peReg.view<ParticleEmitter>())
                        for (ParticleLayer& l : peReg.get<ParticleEmitter>(pe).layers) l._emitAccum = 0.0f;
                    }
                    app.m_detStepPrimed = true;
                }
                if (app.m_editorCtx) app.m_editorCtx->paused = false;   // これから N フレーム進める
                app.Sub<McpIoState>().stepHold = params.value("hold", true);
                float dt = params.value("dt", 1.0f / 60.0f);
                if (!(dt > 0.0f) || dt > GameClock::kMaxDeltaTime)
                    throw McpError(McpErr::InvalidParam,
                        "dt は 0 より大きく " + std::to_string(GameClock::kMaxDeltaTime) + " 以下",
                        "1/60 = 0.016667 を既定にしている。物理が 60Hz 固定ステップなので端数が出ない");
                app.m_gameClock.SetFixedDelta(dt);
                app.Sub<McpIoState>().stepFixedDt = true;
            }
            app.Sub<McpIoState>().stepFramesLeft = n;
            app.Sub<McpIoState>().stepFramesRequested = n;
            app.Sub<McpIoState>().stepReply = deferred;
            isDeferred = true;
        });

    app.McpDefine("perf_stats", "window:int", MCP_REG_HANDLER
        {
            // 直近 window フレームのリングバッファを平均して即答（ベンチ不要の現状把握用）。
            const u32 have = static_cast<u32>((std::min<u64>)(app.m_perfTotalFrames, Application::kPerfHistory));
            if (have == 0) throw McpError(McpErr::Internal, "no frames recorded yet",
                "起動直後でまだ 1 フレームも描いていない。dx12_step_frames frames:10 の後に呼び直す");
            const int windowReq = params.value("window", 60);
            const u32 n = static_cast<u32>(std::clamp(windowReq, 1, static_cast<int>(have)));

            PerfSummary s{};
            f64 mainDraws = 0, mainTris = 0, shadowDraws = 0, shadowTris = 0;
            std::vector<f32> fm;
            fm.reserve(n);
            std::vector<f32> gpuTotals;   // FU-E-22: フレームごとの GPU Total（p95/p99 用。PerfFrame::gpuMs の先頭は Total）
            gpuTotals.reserve(n);
            for (u32 i = 0; i < n; ++i)
            {
                const Application::PerfFrame& f = app.m_perfHistory[static_cast<size_t>((app.m_perfTotalFrames - 1 - i) % Application::kPerfHistory)];
                gpuTotals.push_back(f.gpuMs[GpuTimer::Total]);
                if (f.frameMs > 0.0f) fm.push_back(f.frameMs);   // 起動直後の未計測 0 は除外
                s.workMs += f.workMs; s.fenceWaitMs += f.fenceWaitMs; s.presentMs += f.presentMs;
                s.draws += f.draws; s.culled += f.culled; s.tris += f.tris;
                mainDraws += f.passMain.draws; mainTris += f.passMain.tris;
                shadowDraws += f.passShadow.draws; shadowTris += f.passShadow.tris;
                for (u32 c = 0; c < CpuScopeCount; ++c)   s.cpuMs[c] += f.cpuMs[c];
            }
            const double inv = 1.0 / static_cast<double>(n);
            s.workMs *= inv; s.fenceWaitMs *= inv; s.presentMs *= inv;
            s.draws *= inv; s.culled *= inv; s.tris *= inv;
            if (app.m_gpuTimer)   // 全スコープの平均は GpuTimer の履歴から（PerfFrame::gpuMs は先頭 24 本だけ）
            {
                float avg[GpuTimer::Count];
                app.m_gpuTimer->AverageHistory(n, avg);
                for (u32 g = 0; g < GpuTimer::Count; ++g) s.gpuMs[g] = avg[g];
            }
            for (u32 c = 0; c < CpuScopeCount; ++c)   s.cpuMs[c] *= inv;
            s.samples = static_cast<int>(fm.size());
            if (!fm.empty())
            {
                double sum = 0; for (f32 v : fm) sum += v;
                s.frameMs = sum / static_cast<double>(fm.size());
                s.fps = (s.frameMs > 0.0) ? 1000.0 / s.frameMs : 0.0;
                s.frameMsP95 = PerfPercentile(fm, 0.95);   // 内部でソート
                s.frameMsMin = fm.front();
                s.frameMsMax = fm.back();
            }
            nlohmann::json rep = PerfReportJson(s, app.m_useVsync, app.m_fpsLimit);
            // W05-05: DRED の実際の ON/OFF（--dred / --no-dred / gameMode 解決後の値）。計測は --no-dred で行うので、読む側が確認できるようにする。
            {   // FU-E-22: SC-1「GPU p95 <= 11ms」の判定用（平均ではなくフレームごとの分布）と、A11 の間引きの状態
                auto r2 = [](double v) { return std::round(v * 100.0) / 100.0; };
                const mcpperf::GpuFrameStats gs = mcpperf::ComputeGpuFrameStats(std::move(gpuTotals));
                rep["gpuFrameMs"] = {{"p50", r2(gs.p50)}, {"p95", r2(gs.p95)}, {"p99", r2(gs.p99)},
                                     {"max", r2(gs.max)}, {"samples", gs.samples}};
                // frameMs にも p99 を足す（既存の avg/min/max/p95 は変えない）
                if (!fm.empty()) rep["frameMs"]["p99"] = r2(PerfPercentile(fm, 0.99));
                // throttleTier: 0 = 制限なし / 1 = 入力なし 30fps / 2 = 非アクティブ 10fps。
                // 計測は tier 0 で行うこと（間引き中の fps / frameMs は上限で頭打ちになる）。
                rep["throttleTier"]    = app.m_editorCtx ? app.m_editorCtx->frameThrottle.tier : 0;
                rep["alwaysRealtime"]  = app.m_editorCtx ? app.m_editorCtx->frameThrottle.alwaysRealtime : false;
                // ヒエラルキーパネルの Render（行の構築 + 描画）の CPU 時間。直近 1 フレームの値（editorUi の内数）。
                rep["hierarchyPanelMs"] = app.m_editorCtx ? std::round(static_cast<double>(app.m_editorCtx->hierRenderMs) * 1000.0) / 1000.0 : 0.0;
            }
            rep["dred"] = app.m_graphicsDevice ? app.m_graphicsDevice->GetOptions().dred : false;
            rep["instancing"] = app.m_instancingEnabled;   // settings.json "render_instancing" で A/B 可
            // クラスタードライティング（Forward+）。settings.json "render_clustered" で A/B 可。
            // OFF / 正射カメラのときは「先頭 64 灯を総当たり」フォールバックで走る。
            rep["clustered"]  = app.m_clusteredEnabled;
            // E-08 A: Lua のスクリプト別・コールバック別の処理時間（上位 10 件。常時集計。キーの追加のみ）。
            //   avgMs = 1 回の平均 / maxMs = 直近の最大 / calls = Play 開始からの回数 / frameMs = 1 フレームの合計（並べ替えの基準）
            {
                auto r3 = [](double v) { return std::round(v * 1000.0) / 1000.0; };
                nlohmann::json top = nlohmann::json::array();
                for (const scriptprofile::Entry& le : scriptprofile::Top(10))
                    top.push_back({{"script", le.script}, {"callback", le.callback}, {"avgMs", r3(le.avgMs)},
                                   {"maxMs", r3(le.maxMs)}, {"calls", le.calls}, {"frameMs", r3(le.frameMs)}});
                rep["luaTop"]     = std::move(top);
                rep["luaTotalMs"] = r3(scriptprofile::TotalFrameMs());
            }
            // W05-26 T-00: 葉だけの GPU 時間 / 親子関係 / VRAM。gpuPassMs（旧名を含む全スコープ）の形は変えない。
            {
                auto r2 = [](double v) { return std::round(v * 100.0) / 100.0; };
                float msf[GpuTimer::Count];
                for (u32 g = 0; g < GpuTimer::Count; ++g) msf[g] = static_cast<float>(s.gpuMs[g]);
                const u64 multi = app.m_gpuTimer ? app.m_gpuTimer->MultiWriteMask() : 0ull;   // 複数ビューで書かれたスコープ（葉から外す）
                // 葉: 構造上の葉は自分の時間、親は "<親>.self" = 親 − Σ子（どの子にも入っていない作業。未計装の子があっても過小にならない）。
                GpuTimer::LeafEntry le[GpuTimer::kMaxScopes];
                const u32 ln = GpuTimer::LeafEntries(msf, multi, le);
                nlohmann::json leaf = nlohmann::json::object();
                for (u32 k = 0; k < ln; ++k)
                    leaf[std::string(GpuTimer::Name(le[k].scope)) + (le[k].self ? ".self" : "")] = r2(le[k].ms);
                nlohmann::json tree = nlohmann::json::object();
                for (u32 g = 0; g < GpuTimer::Count; ++g)
                {
                    const auto sc = static_cast<GpuTimer::Scope>(g);
                    const GpuTimer::ScopeInfo& inf = GpuTimer::Info(sc);
                    nlohmann::json node = {{"parent", g == GpuTimer::Total ? nlohmann::json(nullptr)
                                                                            : nlohmann::json(GpuTimer::Name(inf.parent))},
                                           {"leaf", GpuTimer::IsLeaf(sc)}};
                    if (inf.alias) node["alias"] = inf.alias;
                    tree[inf.name] = node;
                }
                nlohmann::json multiNames = nlohmann::json::array();
                for (u32 g = 1; g < GpuTimer::Count; ++g)
                    if (multi & (1ull << g)) multiNames.push_back(GpuTimer::Name(g));
                rep["gpuLeafMs"]      = leaf;                                   // 葉の合計 ≤ gpuPassMs.total + 0.1ms
                rep["gpuLeafSumMs"]   = r2(GpuTimer::LeafSumMs(msf, multi));
                rep["gpuScopeTree"]   = tree;
                rep["gpuTimerChecks"] = {{"nestViolations",    app.m_gpuTimer ? app.m_gpuTimer->NestViolations() : 0u},
                                         {"leafSumViolations", app.m_gpuTimer ? app.m_gpuTimer->LeafSumViolations() : 0u},
                                         {"multiWrite",        multiNames}};   // 複数ビューで Begin が重複したスコープ（入れ子の検査と葉から除外）
                // このプロセスの現在の VRAM 使用量（MB。fleet::QueryVideoMemoryMB の値で、シーンのアセットも含む）。
                // 「基盤の実測」にするには、空シーンで起動直後に取ること。取れなければ -1。
                double vramUsedMB = -1.0;
                if (app.m_graphicsDevice)
                {
                    double used = 0.0, budget = 0.0;
                    if (fleet::QueryVideoMemoryMB(app.m_graphicsDevice->GetDevice(), used, budget)) vramUsedMB = used;
                }
                rep["vramBaselineMB"] = r2(vramUsedMB);
            }
            rep["occlusion"]  = app.OcclusionReportJson();
            rep["upscaler"]   = app.UpscalerJson();   // 時間方向アップスケーラ（off/taa/dlss・内部/出力解像度）。gpuPassMs.upscale が DLSS の GPU 時間
            if (app.Sub<VgState>().vg) rep["virtualGeometry"] = app.VirtualGeometryStatsJson();   // 仮想ジオメトリ P2（有効化した後だけ出る）
            if (app.m_foliage) rep["foliage"] = app.FoliageStatsJson();               // 植生 F1（FoliageLayer があるときだけ出る）
            rep["instanceGpu"] = app.GpuInstStatsJson();                         // GPU 駆動のインスタンス群（4-3。しきい値 / 今フレームの群数・カリング数・ExecuteIndirect 数）
            if (app.m_water) rep["water"] = app.WaterStatsJson();                    // 水面 W1（WaterBody があるときだけ出る）
            // 内部解像度スケール（#16）。GPU 時間を読むときは必ずこれも見ること
            // （renderScale=0.5 なら画素数が 1/4 になっているので単純比較できない）。
            {
                u32 dvx = 0, dvy = 0, dvw = 0, dvh = 0;
                app.GetDisplayViewport(dvx, dvy, dvw, dvh);
                rep["renderScale"]       = app.m_renderScale;
                rep["depthPrepass"]      = app.m_forceDepthPrepass;   // 計画10 A2 の A/B スイッチ
                rep["renderResolution"]  = {{"width", app.m_renderW}, {"height", app.m_renderH}};
                rep["displayResolution"] = {{"width", dvw},       {"height", dvh}};
            }

            // パス別内訳（平均/フレーム）。other = 深度プリパス/エディタプレビュー等
            rep["passes"] = {
                {"main",   {{"draws", mainDraws / n},   {"tris", static_cast<u64>(mainTris / n)}}},
                {"shadow", {{"draws", shadowDraws / n}, {"tris", static_cast<u64>(shadowTris / n)}}},
                {"other",  {{"draws", s.draws - (mainDraws + shadowDraws) / n},
                            {"tris",  static_cast<u64>(s.tris - (mainTris + shadowTris) / n)}}},
            };

            // シーン構成（描いてる物の内訳。ボトルネック解析の材料）
            auto& reg = app.m_scene->GetRegistry();
            int ents = 0, meshEnts = 0, skinned = 0, ptL = 0, spL = 0, emitters = 0;
            for (auto e : reg.view<const NameTag>()) { (void)e; ++ents; }
            for (auto e : reg.view<const MeshRenderer>()) { (void)e; ++meshEnts; }
            for (auto e : reg.view<const SkeletalAnimation>()) { (void)e; ++skinned; }
            for (auto e : reg.view<const PointLight>()) { (void)e; ++ptL; }
            for (auto e : reg.view<const SpotLight>()) { (void)e; ++spL; }
            for (auto e : reg.view<const ParticleEmitter>()) { (void)e; ++emitters; }
            rep["scene"] = {
                {"entities", ents},
                {"meshRenderers", meshEnts},
                {"drawItems", static_cast<int>(app.m_drawItems.size())},
                {"instanceGroups", static_cast<int>(reg.view<const InstanceGroup>().size())},   // インスタンス群のエンティティ数
                {"instanceGroupItems", static_cast<int>(app.m_statInstGroupItems)},                // 群から展開した DrawItem の数（drawItems の内数）
                {"skinned", skinned},
                {"pointLights", ptL},
                {"spotLights", spL},
                {"particleEmitters", emitters},
                {"shadowsEnabled", app.m_scene->GetShadowsEnabled()},
                {"ssaoEnabled", app.m_scene->GetSSAOSettings().enabled},
                {"ssrEnabled",  app.m_scene->GetSsrSettings().enabled},
                {"ssgiEnabled", app.m_scene->GetSsgiSettings().enabled},
                {"contactShadowEnabled", app.m_scene->GetContactShadowSettings().enabled},
                {"taaEnabled", app.m_scene->GetTaaSettings().enabled},
                {"gpuTimerValid", app.m_gpuTimer && app.m_gpuTimer->IsValid()},
                {"mode", app.m_engineMode == Application::EngineMode::Playing ? "Playing" : "Editor"},
            };
            AppAccess::AppendPerfStatsLaneC(app, rep);   // W2-C1: C / CF の欄の口（空の間は返り値が変わらない。定義は ApplicationMcpLaneC.cpp）
            resp["ok"] = true;
            resp["result"] = rep;
        });

    app.McpDefine("benchmark", "frames:int,uncap:bool", MCP_REG_HANDLER
        {
            // N フレーム計測してから応答する遅延同期。カメラ/シーンは呼び出し側が事前に整えること。
            int n = params.value("frames", 300);
            if (n < 30) n = 30;
            if (n > 3600) n = 3600;
            if (app.m_benchFramesLeft > 0 || app.m_benchReply.client != 0)
                throw McpError(McpErr::ModeConflict, "a benchmark is already running; wait for it to finish",
                    "走っているベンチマークの応答（frames ぶん）を待ってから次を始める");
            app.m_benchSamples.clear();
            app.m_benchSamples.reserve(static_cast<size_t>(n));
            app.m_benchWorst.clear();
            app.m_benchDraws = app.m_benchCulled = app.m_benchTris = 0;
            app.m_benchWork = app.m_benchFence = app.m_benchPresent = 0;
            for (auto& g : app.m_benchGpu) g = 0;
            if (app.m_gpuTimer) app.m_gpuTimer->BenchReset();
            for (auto& c : app.m_benchCpu) c = 0;
            // 既定で FPS 上限/VSync を計測中だけ外す(=真のスループットを測る)。
            // uncap:false を渡せば普段の設定のまま測れる。終了時に必ず戻す。
            if (params.value("uncap", true))
            {
                app.m_benchRestore = true;
                app.m_benchSavedFpsLimit = app.m_fpsLimit;
                app.m_benchSavedVsync    = app.m_useVsync;
                app.m_fpsLimit = 0.0f;
                app.m_useVsync = false;
            }
            app.m_benchFramesLeft = static_cast<u32>(n);
            app.m_benchReply = deferred;
            isDeferred = true;
        });

    app.McpDefine("set_color", "color:any,entity:int,name:string", MCP_REG_HANDLER
        {
            // メッシュの頂点色(基本色の乗算)を設定する。scene:setColor(Lua) と同じ。
            // 足場やコインの色付けに。色は [r,g,b](0..1)。
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            if (!reg.all_of<MeshRenderer>(e)) throw McpError(McpErr::NotFound, "entity has no MeshRenderer",
                "set_color はメッシュ（モデル / プリミティブ）にだけ効く。ライトの色は set_component の pointLight / spotLight / directionalLight の color（太陽は dx12_set_sun）、UI は uiImage の color");
            auto c = params.value("color", std::vector<float>{1.0f, 1.0f, 1.0f});
            if (c.size() != 3) throw McpError(McpErr::InvalidParam, "color must be [r,g,b]",
                "例: color:[1, 0.2, 0.2]（0..1 の RGB 3 要素。アルファは付けない）");
            auto* device = app.m_scene->GetDevice();
            if (!device) throw McpError(McpErr::Internal, "no graphics device",
                "グラフィックスデバイスの初期化前。dx12_ping が応答してから呼び直す");
            app.McpUndo().Track<MeshRenderer>(e);
            auto& mr = reg.get<MeshRenderer>(e);
            mr.colorTint    = {c[0], c[1], c[2], 1.0f};   // シーン保存で色指定が消えないよう記録
            mr.hasColorTint = true;
            // ★共有 Mesh は塗らない（Lua の setColor と同じ理由）。Pfx の共有グローメッシュでは
            //   VB 再生成まで誘発していた（Lua 側には instanced ガードがあったのにここには無かった）。
            mr.instanceColor = mr.colorTint;
            resp["ok"] = true;
            resp["result"] = {{"entityId", static_cast<u32>(e)}, {"color", {c[0], c[1], c[2]}}};
        });

    app.McpDefine("screenshot_game_view", "path:string", MCP_REG_HANDLER
        {
            // アクティブな CameraComponent 視点でシーンを1フレーム描いて撮る(遅延応答)。
            // Editor 中でもゲームカメラの画角を確認できる。Playing 中は通常 screenshot と同じ絵。
            auto& reg = app.m_scene->GetRegistry();
            bool hasActiveCam = false;
            for (auto [e, cam] : reg.view<const CameraComponent>().each())
                if (cam.isActive) { hasActiveCam = true; break; }
            if (!hasActiveCam && app.m_engineMode != Application::EngineMode::Playing)
                throw McpError(McpErr::NotFound,
                    "no active CameraComponent (camera.isActive=true にするか dx12_screenshot を使う)",
                    "先にカメラを置く: dx12_create_entity type:\"camera\"。既にあるなら set_component component:\"camera\" data:{isActive:true}");
            if (app.Sub<McpIoState>().gameViewReply.client != 0)
                throw McpError(McpErr::ModeConflict, "a game-view screenshot is already pending; retry shortly",
                    "前の screenshot_game_view の応答を待ってから撮る（1 フレームで返る）");
            app.Sub<McpIoState>().gameViewPath  = params.value("path", std::string());
            app.Sub<McpIoState>().gameViewReply = deferred;   // フレーム境界で描画→撮影→応答(Run ループ側)
            isDeferred = true;
        });

    // ════════════════════════════════════════════════════════════
    //  ランタイム物理検証(raycast/overlap/velocity) — 全て同期・読み取り系。
    //  bodies は Play 中のみ登録される(RegisterBody は Play 開始/loadScene 時)。
    //  Editor 中に呼んでもエラーにはせず hit=false / entities=[] / velocity=[0,0,0] を返す。
    // ════════════════════════════════════════════════════════════
    app.McpDefine("raycast", "direction:any,maxDistance:number,origin:any", MCP_REG_HANDLER
        {
            auto originV = params.value("origin", std::vector<float>{});
            auto dirV = params.value("direction", std::vector<float>{});
            if (originV.size() != 3 || dirV.size() != 3)
                throw McpError(McpErr::InvalidParam, "origin and direction must be [x,y,z]",
                    "例: origin:[0, 1, 0], direction:[0, -1, 0]（どちらもワールド座標の 3 要素。direction は正規化しなくてよい）");
            const float maxDist = params.value("maxDistance", 1000.0f);
            RaycastHit hit = app.m_physicsSystem->Raycast(
                {originV[0], originV[1], originV[2]}, {dirV[0], dirV[1], dirV[2]}, maxDist);
            json result{{"hit", hit.hit}};
            if (hit.hit)
            {
                result["distance"] = hit.distance;
                result["fraction"] = hit.fraction;
                if (hit.layer >= 0) result["layer"] = hit.layer;
                result["point"]    = {hit.point.x, hit.point.y, hit.point.z};
                result["normal"]   = {hit.normal.x, hit.normal.y, hit.normal.z};
                if (hit.instanceIndex != 0xFFFFFFFFu) result["instanceIndex"] = hit.instanceIndex;   // インスタンス群のどのインスタンスか
                auto& reg = app.m_scene->GetRegistry();
                // 当たった相手: 剛体 / 群はボディから、キャラ（CharacterVirtual。ボディを持たない）は hit.entity から。
                entt::entity ent = hit.entity != entt::null ? hit.entity : app.m_physicsSystem->EntityForBody(hit.bodyId);
                if (hit.entity != entt::null && hit.bodyId == 0xFFFFFFFFu) result["character"] = true;
                if (ent != entt::null && reg.valid(ent))
                {
                    result["entityId"] = static_cast<u32>(ent);
                    if (reg.all_of<NameTag>(ent)) result["name"] = reg.get<NameTag>(ent).name;
                }
            }
            resp["ok"] = true;
            resp["result"] = std::move(result);
        });

    app.McpDefine("overlap_box|overlap_sphere", "center:any,halfExtents:any,maxResults:int,radius:number", MCP_REG_HANDLER
        {
            int maxResults = params.value("maxResults", 32);
            if (maxResults < 1) maxResults = 1;
            if (maxResults > 256) maxResults = 256;
            std::vector<entt::entity> buf(static_cast<size_t>(maxResults));
            size_t n = 0;
            if (method == "overlap_box")
            {
                auto centerV = params.value("center", std::vector<float>{});
                auto halfV = params.value("halfExtents", std::vector<float>{});
                if (centerV.size() != 3 || halfV.size() != 3)
                    throw McpError(McpErr::InvalidParam, "center and halfExtents must be [x,y,z]",
                        "例: center:[0, 1, 0], halfExtents:[0.5, 0.5, 0.5]（箱の中心と半分の大きさ）");
                n = app.m_physicsSystem->OverlapBox({centerV[0], centerV[1], centerV[2]},
                                                 {halfV[0], halfV[1], halfV[2]}, buf.data(), buf.size());
            }
            else
            {
                auto centerV = params.value("center", std::vector<float>{});
                if (centerV.size() != 3)
                    throw McpError(McpErr::InvalidParam, "center must be [x,y,z]",
                        "例: center:[0, 1, 0], radius:0.5");
                const float radius = params.value("radius", 1.0f);
                n = app.m_physicsSystem->OverlapSphere({centerV[0], centerV[1], centerV[2]}, radius,
                                                    buf.data(), buf.size());
            }
            json arr = json::array();
            auto& reg = app.m_scene->GetRegistry();
            for (size_t i = 0; i < n; ++i)
            {
                json item{{"entityId", static_cast<u32>(buf[i])}};
                if (reg.valid(buf[i]) && reg.all_of<NameTag>(buf[i])) item["name"] = reg.get<NameTag>(buf[i]).name;
                arr.push_back(std::move(item));
            }
            resp["ok"] = true;
            resp["result"] = {{"entities", arr}, {"count", arr.size()}};
        });

    app.McpDefine("get_physics_state", "entity:int,name:string", MCP_REG_HANDLER
        {
            // entity / name を省くと物理世界の診断値だけを返す（上限・使用量・上限超過・作れなかったボディ・捨てたステップ）。
            // 密に積んだ剛体で床を抜ける / 一部のボディに判定が無い、の原因はここの updateErrorFlags / failedBodies に出る。
            auto physWorld = [&]() {
                const PhysicsStats st = app.m_physicsSystem->GetStats();
                return json{{"initialized", st.initialized},
                            {"bodies", st.bodies}, {"activeBodies", st.activeBodies},
                            {"maxBodies", st.maxBodies}, {"maxBodyPairs", st.maxBodyPairs},
                            {"maxContactConstraints", st.maxContactConstraints},
                            {"tempAllocatorBytes", st.tempAllocatorBytes},
                            {"updateErrorFlags", st.updateErrorFlags},
                            {"updateErrorSteps", st.updateErrorSteps},
                            {"failedBodies", st.failedBodies},
                            {"droppedSteps", st.droppedSteps},
                            {"lastFrameSteps", st.lastFrameSteps},
                            {"note", "updateErrorFlags: 1=接触キャッシュ上限 2=ボディ対上限 4=接触拘束上限（超過した接触は無視される）"}};
            };
            if (!params.contains("entity") && !params.contains("name"))
            {
                resp["ok"] = true;
                resp["result"] = {{"world", physWorld()}};
                return;
            }
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            json result{{"entityId", static_cast<u32>(e)},
                        {"hasRigidBody", false}, {"velocity", {0.0f, 0.0f, 0.0f}},
                        {"hasCharacterController", false}, {"isGrounded", false}};
            if (reg.all_of<RigidBody>(e))
            {
                const auto& rb = reg.get<RigidBody>(e);
                result["hasRigidBody"] = true;
                result["layer"] = rb.layer;
                if (rb.bodyId != kInvalidBodyId)
                {
                    auto v = app.m_physicsSystem->GetLinearVelocity(rb.bodyId);
                    result["velocity"] = {v.x, v.y, v.z};
                }
            }
            if (reg.all_of<CharacterController>(e))
            {
                result["hasCharacterController"] = true;
                result["isGrounded"] = reg.get<CharacterController>(e)._grounded;
                if (!result.contains("layer")) result["layer"] = reg.get<CharacterController>(e).layer;
            }
            result["world"] = physWorld();
            resp["ok"] = true;
            resp["result"] = std::move(result);
        });

    // ════════════════════════════════════════════════════════════
    //  コンテンツ制作ヘルパー拡充
    // ════════════════════════════════════════════════════════════
    app.McpDefine("read_lua_component", "path:string", MCP_REG_HANDLER
        {
            std::string rel = params.value("path", std::string());
            if (rel.empty()) throw McpError(McpErr::InvalidParam, "missing 'path'",
                "path は assets 相対の .lua（例: components/Door.lua）。一覧は dx12_list_assets");
            if (rel.front() == '/' || rel.find('\\') != std::string::npos ||
                rel.find(':') != std::string::npos || rel.find("..") != std::string::npos)
                throw McpError(McpErr::InvalidParam, "invalid path (assets 相対のみ)",
                    "path は assets 相対（例: components/Door.lua）。絶対パス・..・バックスラッシュは不可");
            const fs::path full = fs::path(PathResolver::AssetsDir()) / rel;
            if (!fs::exists(full)) throw McpError(McpErr::NotFound, "script not found: " + rel,
                "dx12_list_assets で .lua の実在と綴りを確かめる。新しく作るなら dx12_create_lua_component");
            std::ifstream ifs(full, std::ios::binary);
            if (!ifs) throw McpError(McpErr::Internal, "cannot open " + full.string(),
                "ファイルが他のプログラムで排他ロックされていないか確かめる。dx12_get_log に OS のエラーが出る");
            std::ostringstream ss; ss << ifs.rdbuf();
            resp["ok"] = true;
            resp["result"] = {{"path", rel}, {"code", ss.str()}};
        });

    app.McpDefine("create_prefab", "entity:int,name:string,path:string", MCP_REG_HANDLER
        {
            if (busyPlaying)
                throw McpError(McpErr::ModeConflict, "cannot create a prefab while Playing; call dx12_stop first",
                    "先に dx12_stop で Editor へ戻す（Play 中の状態をプレハブにすると Stop で消える値を焼き込む）");
            const auto e = ResolveMcpEntity(*app.m_scene, params);
            auto& reg = app.m_scene->GetRegistry();
            std::string rel = params.value("path", std::string());
            fs::path file;
            if (rel.empty())
            {
                std::string base = reg.all_of<NameTag>(e) ? reg.get<NameTag>(e).name : std::string("Prefab");
                if (base.empty()) base = "Prefab";
                fs::path dir = fs::path(PathResolver::AssetsDir()) / "prefabs";
                fs::create_directories(dir);
                file = dir / (base + ".prefab");
                for (int n = 1; fs::exists(file); ++n)
                    file = dir / (base + " (" + std::to_string(n) + ").prefab");
                rel = "prefabs/" + file.filename().string();
            }
            else
            {
                if (rel.front() == '/' || rel.find('\\') != std::string::npos ||
                    rel.find(':') != std::string::npos || rel.find("..") != std::string::npos)
                    throw McpError(McpErr::InvalidParam, "invalid path (assets 相対のみ)",
                        "path は assets 相対（例: prefabs/enemy.prefab）。省略すると prefabs/<エンティティ名>.prefab");
                if (fs::path(rel).extension() != ".prefab")
                    throw McpError(McpErr::InvalidParam, "path must end with .prefab",
                        "拡張子を .prefab にする（例: prefabs/enemy.prefab）");
                file = fs::path(PathResolver::AssetsDir()) / rel;
                fs::create_directories(file.parent_path());
            }
            mcpsafety::JournalBackup(file);   // M5
            if (!SceneSerializer::SavePrefab(*app.m_scene, e, file.string(), PathResolver::AssetsDir()))
                throw McpError(McpErr::Internal, "failed to save prefab",
                    "書き込み先のフォルダが書けるか、同名ファイルが開かれていないかを確かめる。詳細は dx12_get_log");
            resp["ok"] = true;
            resp["result"] = {{"path", rel}, {"entityId", static_cast<u32>(e)}};
        });
}



} // namespace dx12e
