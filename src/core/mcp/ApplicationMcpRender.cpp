// ===========================================================================
// MCP: 描画設定（ポスト / SSAO / SSR / SSGI / TAA / フォグ / DXR）
// ---------------------------------------------------------------------------
// Application.cpp から機械分割した実装 TU。分割の全体像は ApplicationInternal.h。
// method の足し方は本ファイル内 McpDefine の並びに倣う（作法は ApplicationInternal.h の MCP ディスパッチ表の節）。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/mcp/McpRegistrar.h"
#include "renderer/DdgiVolume.h"
#include "core/AppAccess.h"
#include "core/sub/LightingState.h"   // W3-C4: get_shading の areaLights
#include "graphics/RenderBackendExt.h"
#include "renderer/QualityLimits.h"

namespace dx12e
{
using namespace appdetail;


// ---- 描画設定（ポスト / SSAO / SSR / SSGI / コンタクトシャドウ / TAA / フォグ） ----
void McpRegistrar::RegisterRender(Application& app, McpContext& ctx)
{
    using json = nlohmann::json;
    namespace fs = std::filesystem;

    // ════════════════════════════════════════════════════════════
    //  ビジュアル/ポスト設定の操作(ポストプロセス・SSAO)
    // ════════════════════════════════════════════════════════════
    // ★get / set とも DX12E_POST_FIELDS（renderer/PostProcessSettings.h）から生成する。
    //   手書きの並びが 3 箇所（get / set / TS スキーマ）に散っていたせいで、
    //   エンジンに足したのに MCP から読めない・書けないフィールドが常に湧いていた。
    //   TS 側の取りこぼしは tools/mcp-server/schemaDrift.test.ts が X マクロと突き合わせて赤くする。
    app.McpDefine("get_post_process", "", MCP_REG_HANDLER
        {
            const auto& pp = app.m_scene->GetPostSettings();
            json out = json::object();
#define DX12E_MCP_PPGET_B(f) out[#f] = pp.f;
#define DX12E_MCP_PPGET_F(f) out[#f] = pp.f;
#define DX12E_MCP_PPGET_I(f) out[#f] = pp.f;
#define DX12E_MCP_PPGET_V(f) out[#f] = json::array({pp.f.x, pp.f.y, pp.f.z});
#define DX12E_MCP_PPGET_S(f) out[#f] = pp.f;
            DX12E_POST_FIELDS(DX12E_MCP_PPGET_B, DX12E_MCP_PPGET_F, DX12E_MCP_PPGET_I,
                              DX12E_MCP_PPGET_V, DX12E_MCP_PPGET_S)
            DX12E_POST_FIELDS_V2(DX12E_MCP_PPGET_B, DX12E_MCP_PPGET_F, DX12E_MCP_PPGET_I,
                                 DX12E_MCP_PPGET_V, DX12E_MCP_PPGET_S)
#undef DX12E_MCP_PPGET_B
#undef DX12E_MCP_PPGET_F
#undef DX12E_MCP_PPGET_I
#undef DX12E_MCP_PPGET_V
#undef DX12E_MCP_PPGET_S
            resp["ok"] = true;
            resp["result"] = std::move(out);
        });

    app.McpDefine("set_post_process", McpPostParamSpec(), MCP_REG_HANDLER
        {
            app.McpUndo().TrackSceneValue(app.m_scene->GetPostSettings());   // Undo 用（apply_lighting_preset と揃える）
            auto& pp = app.m_scene->GetPostSettings();
            auto vec3In = [&params](const char* key, DirectX::XMFLOAT3& dst)
            {
                if (!params.contains(key) || !params[key].is_array()) return;
                auto v = params[key].get<std::vector<float>>();
                if (v.size() == 3) dst = {v[0], v[1], v[2]};
            };
#define DX12E_MCP_PPSET_B(f) pp.f = params.value(#f, pp.f);
#define DX12E_MCP_PPSET_F(f) pp.f = params.value(#f, pp.f);
#define DX12E_MCP_PPSET_I(f) pp.f = params.value(#f, pp.f);
#define DX12E_MCP_PPSET_V(f) vec3In(#f, pp.f);
#define DX12E_MCP_PPSET_S(f) pp.f = params.value(#f, pp.f);
            DX12E_POST_FIELDS(DX12E_MCP_PPSET_B, DX12E_MCP_PPSET_F, DX12E_MCP_PPSET_I,
                              DX12E_MCP_PPSET_V, DX12E_MCP_PPSET_S)
            DX12E_POST_FIELDS_V2(DX12E_MCP_PPSET_B, DX12E_MCP_PPSET_F, DX12E_MCP_PPSET_I,
                                 DX12E_MCP_PPSET_V, DX12E_MCP_PPSET_S)
#undef DX12E_MCP_PPSET_B
#undef DX12E_MCP_PPSET_F
#undef DX12E_MCP_PPSET_I
#undef DX12E_MCP_PPSET_V
#undef DX12E_MCP_PPSET_S
            resp["ok"] = true;
            resp["result"] = {{"applied", true}};
        });

    app.McpDefine("get_ssao", "", MCP_REG_HANDLER
        {
            const auto& s = app.m_scene->GetSSAOSettings();
            resp["ok"] = true;
            resp["result"] = {{"enabled", s.enabled}, {"radius", s.radius}, {"bias", s.bias},
                              {"intensity", s.intensity}, {"power", s.power},
                              {"sampleCount", s.sampleCount}, {"blur", s.blur},
                              {"multiBounce", s.multiBounce},
                              {"active", s.enabled && app.ScreenSpaceViewSupported()}};
        });

    app.McpDefine("set_ssao", McpSsaoParamSpec(), MCP_REG_HANDLER
        {
            auto& s = app.m_scene->GetSSAOSettings();
            s.enabled = params.value("enabled", s.enabled);
            s.radius = params.value("radius", s.radius);
            s.bias = params.value("bias", s.bias);
            s.intensity = params.value("intensity", s.intensity);
            s.power = params.value("power", s.power);
            s.sampleCount = params.value("sampleCount", s.sampleCount);
            s.blur = params.value("blur", s.blur);
            s.multiBounce = params.value("multiBounce", s.multiBounce);
            resp["ok"] = true;
            resp["result"] = {{"applied", true}};
        });

    app.McpDefine("get_ssr", "", MCP_REG_HANDLER
        {
            const auto& s = app.m_scene->GetSsrSettings();
            resp["ok"] = true;
            resp["result"] = {{"enabled", s.enabled}, {"intensity", s.intensity},
                              {"maxDistance", s.maxDistance}, {"thickness", s.thickness},
                              {"maxSteps", s.maxSteps}, {"stride", s.stride},
                              {"roughnessCutoff", s.roughnessCutoff}, {"edgeFade", s.edgeFade},
                              {"bias", s.bias},
                              {"active", s.enabled && app.ScreenSpaceViewSupported()}};
        });

    app.McpDefine("set_ssr", "bias:any,edgeFade:any,enabled:any,intensity:any,maxDistance:any,maxSteps:any,"
              "roughnessCutoff:any,stride:any,thickness:any", MCP_REG_HANDLER
        {
            auto& s = app.m_scene->GetSsrSettings();
            s.enabled         = params.value("enabled",         s.enabled);
            s.intensity       = params.value("intensity",       s.intensity);
            s.maxDistance     = params.value("maxDistance",     s.maxDistance);
            s.thickness       = params.value("thickness",       s.thickness);
            s.maxSteps        = params.value("maxSteps",        s.maxSteps);
            s.stride          = params.value("stride",          s.stride);
            s.roughnessCutoff = params.value("roughnessCutoff", s.roughnessCutoff);
            s.edgeFade        = params.value("edgeFade",        s.edgeFade);
            s.bias            = params.value("bias",            s.bias);
            resp["ok"] = true;
            resp["result"] = {{"applied", true}};
        });

    app.McpDefine("get_ssgi", "", MCP_REG_HANDLER
        {
            const auto& s = app.m_scene->GetSsgiSettings();
            resp["ok"] = true;
            resp["result"] = {{"enabled", s.enabled}, {"intensity", s.intensity},
                              {"radius", s.radius}, {"thickness", s.thickness},
                              {"rayCount", s.rayCount}, {"stepCount", s.stepCount},
                              {"clampValue", s.clampValue}, {"feedback", s.feedback},
                              {"iblFallback", s.iblFallback},
                              {"algorithm", s.algorithm}, {"sliceCount", s.sliceCount}, {"sliceSteps", s.sliceSteps},
                              {"thicknessNear", s.thicknessNear}, {"thicknessScale", s.thicknessScale}, {"lvbIntensity", s.lvbIntensity},
                              {"active", s.enabled && app.ScreenSpaceViewSupported()},
                              // 今フレーム SSILVB で描いたか（algorithm=1 でも V2 でない / 正射なら false = 従来の経路）と、作った画像の VRAM
                              {"ssilvbActive", app.m_screenSpaceGi && app.m_screenSpaceGi->Lighting().RanLastFrame()},
                              {"ssilvbVramMB", app.m_screenSpaceGi ? static_cast<double>(app.m_screenSpaceGi->Lighting().VramBytes()) / 1048576.0 : 0.0}};
        });

    app.McpDefine("set_ssgi", "algorithm:any,clampValue:any,enabled:any,feedback:any,iblFallback:any,intensity:any,lvbIntensity:any,radius:any,"
              "rayCount:any,sliceCount:any,sliceSteps:any,stepCount:any,thickness:any,thicknessNear:any,thicknessScale:any", MCP_REG_HANDLER
        {
            auto& s = app.m_scene->GetSsgiSettings();
            s.enabled     = params.value("enabled",     s.enabled);
            s.intensity   = params.value("intensity",   s.intensity);
            s.radius      = params.value("radius",      s.radius);
            s.thickness   = params.value("thickness",   s.thickness);
            s.rayCount    = params.value("rayCount",    s.rayCount);
            s.stepCount   = params.value("stepCount",   s.stepCount);
            s.clampValue  = params.value("clampValue",  s.clampValue);
            s.feedback    = params.value("feedback",    s.feedback);
            s.iblFallback = params.value("iblFallback", s.iblFallback);
            s.algorithm      = McpIntParam(params, "algorithm", s.algorithm, 0, 1);
            s.sliceCount     = McpIntParam(params, "sliceCount", s.sliceCount, 1, 4);
            s.sliceSteps     = McpIntParam(params, "sliceSteps", s.sliceSteps, 4, 32);
            s.thicknessNear  = McpFloatParam(params, "thicknessNear", s.thicknessNear, 0.0f, 2.0f);
            s.thicknessScale = McpFloatParam(params, "thicknessScale", s.thicknessScale, 0.0f, 0.2f);
            s.lvbIntensity   = McpFloatParam(params, "lvbIntensity", s.lvbIntensity, 0.0f, 4.0f);
            resp["ok"] = true;
            resp["result"] = {{"applied", true}};
        });

    app.McpDefine("get_contact_shadow", "", MCP_REG_HANDLER
        {
            const auto& c = app.m_scene->GetContactShadowSettings();
            resp["ok"] = true;
            resp["result"] = {{"enabled", c.enabled}, {"rayLength", c.rayLength},
                              {"thickness", c.thickness}, {"bias", c.bias},
                              {"intensity", c.intensity}, {"steps", c.steps},
                              {"maxDistance", c.maxDistance}, {"fadeDistance", c.fadeDistance},
                              {"localLights", c.localLights}, {"localRayLength", c.localRayLength},
                              // W2-RQ-C18（C4）: LS-03（波面方式）の欄
                              {"mode", c.mode}, {"ssSamples", c.ssSamples}, {"surfaceThickness", c.surfaceThickness},
                              {"bilinearThreshold", c.bilinearThreshold}, {"shadowContrast", c.shadowContrast},
                              {"ignoreEdgePixels", c.ignoreEdgePixels},
                              // ★RT サン影が ON だと t11 スロットを取られて無効になる
                              {"active", (c.enabled || c.localLights) && app.ScreenSpaceViewSupported()
                                         && (c.mode == 1 || !app.m_scene->GetRtSettings().shadowEnabled)}};
        });

    app.McpDefine("set_contact_shadow", "bias:any,enabled:any,fadeDistance:any,intensity:any,localLights:any,localRayLength:any,"
              "maxDistance:any,rayLength:any,steps:any,thickness:any,mode:any,ssSamples:any,surfaceThickness:any,bilinearThreshold:any,shadowContrast:any,"
              "ignoreEdgePixels:any", MCP_REG_HANDLER
        {
            auto& c = app.m_scene->GetContactShadowSettings();
            c.enabled      = params.value("enabled",      c.enabled);
            c.rayLength    = params.value("rayLength",    c.rayLength);
            c.thickness    = params.value("thickness",    c.thickness);
            c.bias         = params.value("bias",         c.bias);
            c.intensity    = params.value("intensity",    c.intensity);
            c.steps        = params.value("steps",        c.steps);
            c.maxDistance  = params.value("maxDistance",  c.maxDistance);
            c.fadeDistance = params.value("fadeDistance", c.fadeDistance);
            c.localLights    = params.value("localLights",    c.localLights);
            c.localRayLength = params.value("localRayLength", c.localRayLength);
            // W2-RQ-C18（C4）: LS-03 の欄。値の解析だけ（範囲はシーン読み込みの丸め SanitizeContactShadow と同じ）。
            if (params.contains("mode"))              c.mode              = static_cast<int>(McpIntParam(params, "mode", c.mode, 0, 1));
            if (params.contains("ssSamples"))         c.ssSamples         = static_cast<int>(McpIntParam(params, "ssSamples", c.ssSamples, 8, 256));
            if (params.contains("surfaceThickness"))  c.surfaceThickness  = McpFloatParam(params, "surfaceThickness", c.surfaceThickness, 0.0001f, 0.5f);
            if (params.contains("bilinearThreshold")) c.bilinearThreshold = McpFloatParam(params, "bilinearThreshold", c.bilinearThreshold, 0.0f, 1.0f);
            if (params.contains("shadowContrast"))    c.shadowContrast    = McpFloatParam(params, "shadowContrast", c.shadowContrast, 0.0f, 32.0f);
            c.ignoreEdgePixels = params.value("ignoreEdgePixels", c.ignoreEdgePixels);
            resp["ok"] = true;
            resp["result"] = {{"applied", true}};
        });

    // ---- 法線マップフィルタリング（分散 → ラフネス / 平均法線の復元）----
    app.McpDefine("get_normal_filter", "", MCP_REG_HANDLER
        {
            const auto& n = app.m_scene->GetNormalFilterSettings();
            resp["ok"] = true;
            resp["result"] = {{"enabled", n.enabled}, {"strength", n.strength},
                              {"varianceClamp", n.varianceClamp},
                              {"geometricBlend", n.geometricBlend}};
        });

    app.McpDefine("set_normal_filter", "enabled:any,strength:any,varianceClamp:any,geometricBlend:any",
              MCP_REG_HANDLER
        {
            auto& n = app.m_scene->GetNormalFilterSettings();
            n.enabled        = params.value("enabled",        n.enabled);
            n.strength       = params.value("strength",       n.strength);
            n.varianceClamp  = params.value("varianceClamp",  n.varianceClamp);
            n.geometricBlend = params.value("geometricBlend", n.geometricBlend);
            resp["ok"] = true;
            resp["result"] = {{"applied", true}};
        });

    // ---- 材質シェーディングのシーン設定（マルチスキャッタのエネルギー補償）----
    app.McpDefine("get_shading", "", MCP_REG_HANDLER
        {
            const auto& sh = app.m_scene->GetShadingSettings();
            int applied = 1, v2Fwd = 0, v2Skin = 0, v2Terr = 0, v2Water = 0, v2Fol = 0, v2Vg = 0;
            AppAccess::QueryShadingPsos(app, applied, v2Fwd, v2Skin, v2Terr, v2Water, v2Fol, v2Vg);
            resp["ok"] = true;
            // shadingRevision = シーンの設定（1 = V1 / 2 = UNO_SHADING_V2）。appliedRevision = 今 PSO に反映済みの値（次のフレーム先頭で追いつく）。
            // v2PsoCount = V2 の .cso から作れたフォワード系 PSO の数（revision=1 のときは 0）。FU-E-25: 水・植生・VG（resolve）も足す。
            resp["result"] = {{"multiScatter", sh.multiScatter},
                              {"shadingRevision", static_cast<int>(sh.shadingRevision)},
                              // V2 の機能ごとの切り替えと強さ（shadingRevision=2 のときだけ効く。W1-C5）
                              {"microShadow", sh.microShadow}, {"horizonOcclusion", sh.horizonOcclusion}, {"gtso", sh.gtso},
                              {"microShadowK", sh.microShadowK}, {"horizonK", sh.horizonK},
                              {"appliedRevision", applied},
                              {"v2PsoCount", v2Fwd + v2Skin + v2Terr + v2Water + v2Fol + v2Vg},
                              {"v2Pso", {{"forward", v2Fwd}, {"skinned", v2Skin}, {"terrain", v2Terr},
                                         {"water", v2Water}, {"foliage", v2Fol}, {"vg", v2Vg}}},
                              // W3-C4 / LS-06: 面光源。mode 0 = LTC / 1 = 代表点。maxLtcLights 0 = 既定 16。
                              //   count = 収集した面光源、ltc = LTC で評価、repPoint = V2 で代表点へ縮退、v1Fallback = V1 のシーンで中心のスポットへ縮退（AREA_LIGHT_V1_FALLBACK 相当）。
                              {"areaLights", {{"mode", static_cast<int>(sh.areaLightsMode)},
                                              {"maxLtcLights", sh.maxLtcLights ? static_cast<int>(sh.maxLtcLights) : 16},
                                              {"count", app.Sub<LightingState>().areaLightsTotal},
                                              {"ltc", app.Sub<LightingState>().areaLightsLtc},
                                              {"repPoint", app.Sub<LightingState>().areaLightsRepPoint},
                                              {"v1Fallback", app.Sub<LightingState>().areaLightsV1Fallback},
                                              {"ltcTableReady", app.Sub<LightingState>().ltcTableWritten}}}};
        });

    app.McpDefine("set_shading", "multiScatter:any,shadingRevision:any,microShadow:any,horizonOcclusion:any,gtso:any,microShadowK:any,horizonK:any", MCP_REG_HANDLER
        {
            auto& sh = app.m_scene->GetShadingSettings();
            if (params.contains("multiScatter") && !params["multiScatter"].is_boolean())
                throw McpError(McpErr::InvalidParam, "multiScatter は true / false",
                    "例: multiScatter:false（従来の補償なしに戻す）");
            // shadingRevision: 1 = 従来（V1。既定）/ 2 = UNO_SHADING_V2。範囲外は E_OUT_OF_RANGE で弾く（黙って丸めない）。
            u8 rev = sh.shadingRevision;
            if (params.contains("shadingRevision") && !params["shadingRevision"].is_null())
            {
                const auto& v = params["shadingRevision"];
                if (!v.is_number_integer())
                    throw McpError(McpErr::InvalidParam, "shadingRevision は整数（1 または 2）",
                        "例: shadingRevision:2（UNO_SHADING_V2。次のフレームの先頭でフォワード系 PSO とグラフ材質が切り替わる）");
                const long long n = v.get<long long>();
                if (n < 1 || n > 2)
                {
                    McpError err(McpErr::InvalidParam, "shadingRevision が範囲外: " + std::to_string(n), "有効値は 1（従来）か 2（UNO_SHADING_V2）");
                    err.name = "E_OUT_OF_RANGE";
                    err.cause = "shadingRevision は 1 か 2 だけ";
                    err.details = {{"param", "shadingRevision"}, {"value", n}, {"range", {{"min", 1}, {"max", 2}}}};
                    throw err;
                }
                rev = static_cast<u8>(n);
            }
            // V2 の機能ごとの切り替え（bool）と強さ（0..2。範囲外は E_OUT_OF_RANGE で弾く）
            for (const char* key : {"microShadow", "horizonOcclusion", "gtso"})
                if (params.contains(key) && !params[key].is_boolean())
                    throw McpError(McpErr::InvalidParam, std::string(key) + " は true / false",
                        std::string("例: ") + key + ":false（この機能だけ OFF。shadingRevision=2 のときだけ効く）");
            float strength[2] = {sh.microShadowK, sh.horizonK};
            const char* const strengthKey[2] = {"microShadowK", "horizonK"};
            for (int i = 0; i < 2; ++i)
            {
                if (!params.contains(strengthKey[i]) || params[strengthKey[i]].is_null()) continue;
                const auto& v = params[strengthKey[i]];
                if (!v.is_number())
                    throw McpError(McpErr::InvalidParam, std::string(strengthKey[i]) + " は数値（0 〜 2）",
                        std::string("例: ") + strengthKey[i] + ":1（標準）");
                const double d = v.get<double>();
                if (!(d >= 0.0 && d <= 2.0))
                {
                    McpError err(McpErr::InvalidParam, std::string(strengthKey[i]) + " が範囲外: " + std::to_string(d), "有効値は 0 〜 2（0 = 効果なし、1 = 標準）");
                    err.name = "E_OUT_OF_RANGE";
                    err.cause = std::string(strengthKey[i]) + " は 0 〜 2 だけ";
                    err.details = {{"param", strengthKey[i]}, {"value", d}, {"range", {{"min", 0}, {"max", 2}}}};
                    throw err;
                }
                strength[i] = static_cast<float>(d);
            }
            app.McpUndo().TrackSceneValue(sh);   // W1-FU-E-27: Undo 1 回分（保存もされるようになったので、変更は未保存扱いにもなる）
            sh.microShadow = params.value("microShadow", sh.microShadow);
            sh.horizonOcclusion = params.value("horizonOcclusion", sh.horizonOcclusion);
            sh.gtso = params.value("gtso", sh.gtso);
            sh.microShadowK = strength[0];
            sh.horizonK = strength[1];
            sh.multiScatter = params.value("multiScatter", sh.multiScatter);
            sh.shadingRevision = rev;
            resp["ok"] = true;
            resp["result"] = {{"applied", true}, {"multiScatter", sh.multiScatter}, {"shadingRevision", static_cast<int>(sh.shadingRevision)},
                              {"microShadow", sh.microShadow}, {"horizonOcclusion", sh.horizonOcclusion}, {"gtso", sh.gtso},
                              {"microShadowK", sh.microShadowK}, {"horizonK", sh.horizonK}};
        });

    // ---- 内部解像度スケール（#16。レンダー解像度と表示解像度の分離）----
    // 3D シーンだけを scale 倍の解像度で描き、最終パスで表示解像度へ引き伸ばす。
    // UI / ImGui / エディタのギズモは常に表示解像度のまま＝文字がボケない。
    // ★get と set を分けてある。理由は下の get_occlusion のコメントと同じで、
    //   "get_x|set_x" の合体形式にすると申告した引数が get 側にも付いてしまい、
    //   MCP サーバのスキーマドリフトテストが落ちる。
    //   （合体形式のままだったせいで、この 2 組は docs/MCP.md に載っているのに
    //     MCP サーバへ 1 度も登録されず、**ドキュメントにある機能が呼べない**状態が続いていた）
    //   drs（動的解像度）: get は状態、set は ON/OFF・目標・上下限。drsHistory = 直近 N フレームの計測も返す。
    app.McpDefine("get_render_scale", "drsHistory:number", MCP_REG_HANDLER
        {
            resp["ok"] = true;
            resp["result"] = app.RenderScaleJson();
            resp["result"]["drs"] = AppAccess::DrsJson(app, static_cast<int>(McpFloatParam(params, "drsHistory", 0.0f, 0.0f, 512.0f)));
        });

    app.McpDefine("set_render_scale", "scale:number,drs:bool,drsTargetMs:number,drsMinScale:number,drsMaxScale:number,drsForceScale:number", MCP_REG_HANDLER
        {
            bool drs = false;
            for (const char* k : {"drs", "drsTargetMs", "drsMinScale", "drsMaxScale", "drsForceScale"}) drs = drs || params.contains(k);
            if (!params.contains("scale") && !drs)
                throw McpError(McpErr::InvalidParam, "need scale (0.25..1.0) or drs*",
                    "例: scale:0.75（0.25..1.0。1.0 がネイティブ解像度、下げるほど軽い）/ drs:true（動的解像度）");
            if (params.contains("scale"))
                app.SetRenderScale(static_cast<f32>(McpFloatParam(params, "scale", 1.0f, 0.25f, 1.0f)));
            if (drs) AppAccess::DrsSet(app, params);
            resp["ok"] = true;
            resp["result"] = app.RenderScaleJson();
            resp["result"]["drs"] = AppAccess::DrsJson(app, 0);
        });

    // シーンの内部描画解像度を WxH に固定する（性能測定用。1920x1080 で測りたいときなど）。0,0 で解除。
    // render_scale とは別軸（固定中は render_scale もパネル矩形も無視）。settings.json には保存しない。
    app.McpDefine("set_view_size", "width:int,height:int", MCP_REG_HANDLER
        {
            if (!params.contains("width") || !params.contains("height"))
                throw McpError(McpErr::InvalidParam, "need width and height",
                    "例: width:1920,height:1080（固定）/ width:0,height:0（解除してパネル矩形×render_scale に戻す）");
            const int w = static_cast<int>(McpFloatParam(params, "width", 0.0f, 0.0f, 8192.0f));
            const int h = static_cast<int>(McpFloatParam(params, "height", 0.0f, 0.0f, 8192.0f));
            if ((w == 0) != (h == 0) || (w != 0 && (w < 16 || h < 16)) || static_cast<long long>(w) * h > 8192LL * 4096LL)
                throw McpError(McpErr::InvalidParam, "width/height は両方 0（解除）か、各辺 16〜8192・総画素 8192x4096 まで",
                    "例: width:1920,height:1080");
            app.SetViewSize(static_cast<u32>(w), static_cast<u32>(h));
            resp["ok"] = true;
            resp["result"] = app.RenderScaleJson();
        });

    app.McpDefine("get_depth_prepass", "", MCP_REG_HANDLER
        {
            resp["ok"] = true;
            resp["result"] = app.DepthPrepassJson();
        });

    app.McpDefine("set_depth_prepass", "enabled:bool", MCP_REG_HANDLER
        {
            if (!params.contains("enabled"))
                throw McpError(McpErr::InvalidParam, "need enabled (bool)",
                    "例: enabled:true（深度プリパスを常に走らせる）/ false（必要なときだけ）");
            app.m_forceDepthPrepass = params.value("enabled", false);
            app.PersistSet("render_depth_prepass", app.m_forceDepthPrepass ? 1.0 : 0.0);
            resp["ok"] = true;
            resp["result"] = app.DepthPrepassJson();
        });
    // ---- Hi-Z オクルージョンカリング ----
    // ★get と set を分けてある。まとめて "get_x|set_x" にすると申告した引数が両方の
    //   ツールに付いてしまい、MCP サーバ側のドリフトテストが「get に enabled が無い」と落ちる。
    app.McpDefine("get_occlusion", "", MCP_REG_HANDLER
        {
            resp["ok"] = true;
            resp["result"] = app.OcclusionStateJson();
        });

    app.McpDefine("set_occlusion", "enabled:bool", MCP_REG_HANDLER
        {
            if (!params.contains("enabled"))
                throw McpError(McpErr::InvalidParam, "need enabled (bool)",
                    "例: enabled:true。★TAA/SSAO/SSR/DXR が全部無効なシーンでは逆に遅くなる（dx12_get_occlusion で確かめる）");
            app.m_occlusionCulling = params.value("enabled", false);
            app.PersistSet("render_occlusion_culling", app.m_occlusionCulling ? 1.0 : 0.0);
            resp["ok"] = true;
            resp["result"] = app.OcclusionStateJson();
        });

    app.McpDefine("get_taa", "", MCP_REG_HANDLER
        {
            const auto& t = app.m_scene->GetTaaSettings();
            resp["ok"] = true;
            resp["result"] = {{"enabled", t.enabled}, {"sampleCount", t.sampleCount},
                              {"feedbackMin", t.feedbackMin}, {"feedbackMax", t.feedbackMax},
                              {"varianceGamma", t.varianceGamma}, {"jitterScale", t.jitterScale},
                              {"debugVelocity", t.debugVelocity},
                              // TAA が ON でも実際に走らない条件を明示する（誤診断を防ぐ）
                              {"active", t.enabled && app.m_taaPass && !app.m_camera->IsOrthographic()
                                         && !(app.m_editorCtx && app.m_editorCtx->view2D)},
                              // ★以前は t.enabled をそのまま返していた。実際に FXAA が抑止されるのは
            //   TAA の resolve が走ったときだけ（正射影 / 2D / 速度プリパス無しでは走らない）。
            //   「2D の絵がぼやける」を調べに来た相手へ逆のことを答えていた。
            {"fxaaSuppressed", t.enabled && app.m_taaPass && !app.m_camera->IsOrthographic()
                               && !(app.m_editorCtx && app.m_editorCtx->view2D)}};
        });

    app.McpDefine("set_taa", "debugVelocity:any,enabled:any,feedbackMax:any,feedbackMin:any,jitterScale:any,"
              "sampleCount:any,varianceGamma:any", MCP_REG_HANDLER
        {
            auto& t = app.m_scene->GetTaaSettings();
            t.enabled       = params.value("enabled",       t.enabled);
            t.sampleCount   = params.value("sampleCount",   t.sampleCount);
            t.feedbackMin   = params.value("feedbackMin",   t.feedbackMin);
            t.feedbackMax   = params.value("feedbackMax",   t.feedbackMax);
            t.varianceGamma = params.value("varianceGamma", t.varianceGamma);
            t.jitterScale   = params.value("jitterScale",   t.jitterScale);
            t.debugVelocity = params.value("debugVelocity", t.debugVelocity);
            resp["ok"] = true;
            resp["result"] = {{"applied", true}};
        });

    // ---- 時間方向アップスケーラ（off / taa / dlss）----
    // 実体は TaaSettings（enabled + upscaler + dlssQuality。シーンに保存）。get は「頼んだもの」と「実際に動いているもの」を
    // 分けて返す（DLSS が使えない環境では effective が taa に落ち、reason に理由が出る）。
    app.McpDefine("get_upscaler", "", MCP_REG_HANDLER
        {
            resp["ok"] = true;
            resp["result"] = app.UpscalerJson();
        });

    app.McpDefine("set_upscaler", "debugJitterSign:any,mode:string,quality:string", MCP_REG_HANDLER
        {
            auto& t = app.m_scene->GetTaaSettings();
            if (params.contains("mode"))
            {
                const std::string m = params.value("mode", std::string());
                if      (m == "off")  { t.enabled = false; }
                else if (m == "taa")  { t.enabled = true; t.upscaler = static_cast<int>(upscale::Kind::Taa); }
                else if (m == "dlss") { t.enabled = true; t.upscaler = static_cast<int>(upscale::Kind::Dlss); }
                else if (m == "taau") { t.enabled = true; t.upscaler = static_cast<int>(upscale::Kind::Taau); }   // W2-RQ-C11（BD-B7）: 内蔵 TAAU
                else throw McpError(McpErr::InvalidParam, "mode は off | taa | dlss | taau", "例: mode:'dlss', quality:'quality' / mode:'taau'");
            }
            if (params.contains("quality"))
            {
                const std::string q = params.value("quality", std::string());
                upscale::DlssQuality dq{};
                if (!upscale::ParseQuality(q.c_str(), dq))
                    throw McpError(McpErr::InvalidParam, "quality は dlaa | quality | balanced | performance",
                                   "例: quality:'performance'（内部 50%）");
                t.dlssQuality = static_cast<int>(dq);
                AppAccess::DlssQualityChosen(app);
            }
            if (params.contains("debugJitterSign") && app.m_upscaler)
                app.m_upscaler->SetDebugJitterSign(static_cast<float>(McpFloatParam(params, "debugJitterSign", 1.0f, -1.0f, 1.0f)));
            // 内部解像度が変わる（DLSS の品質 / 空間スケールとの切替）。次フレームの先頭で即反映し、履歴は捨てる。
            app.m_renderResFlush     = true;
            app.InvalidateTemporalHistory(/*includeDdgi*/ false);
            resp["ok"] = true;
            resp["result"] = app.UpscalerJson();
            resp["result"]["note"] = "反映は次のフレームから（renderResolution / effective は 1〜2 フレーム後に dx12_get_upscaler で確かめる）";
        });

    app.McpDefine("get_volumetric_fog", "", MCP_REG_HANDLER
        {
            const auto& f = app.m_scene->GetVolumetricFogSettings();
            resp["ok"] = true;
            resp["result"] = {
                {"enabled", f.enabled}, {"density", f.density},
                {"albedo", {f.albedo.x, f.albedo.y, f.albedo.z}},
                {"anisotropy", f.anisotropy},
                {"heightFalloff", f.heightFalloff}, {"heightRef", f.heightRef},
                {"distance", f.distance}, {"depthDistribution", f.depthDistribution},
                {"ambient", {f.ambient.x, f.ambient.y, f.ambient.z}},
                {"sunIntensity", f.sunIntensity}, {"lightScattering", f.lightScattering},
                {"temporal", f.temporal}, {"temporalBlend", f.temporalBlend},
                {"extendBeyondRange", f.extendBeyondRange}, {"debugMode", f.debugMode},
                // W2-C7 LS-05a（V2。version=1 のときは読まれない）
                {"version", f.version}, {"sliceCount", f.sliceCount}, {"ambientMode", f.ambientMode},
                {"cloudShadow", f.cloudShadow}, {"varianceClip", f.varianceClip}, {"stbnJitter", f.stbnJitter},
                {"godRaysAuto", f.godRaysAuto}, {"composeOrderV2", f.composeOrderV2}, {"dropletDiameterUm", f.dropletDiameterUm},
                // ON でも実際に走らない条件を明示する（誤診断を防ぐ）
                {"active", f.enabled && f.density > 0.0f && app.m_volumetricFogPass
                           && !app.m_camera->IsOrthographic()
                           && !(app.m_editorCtx && app.m_editorCtx->view2D)},
                // 今動いている版と V2 の診断（3D テクスチャの VRAM / 読み書きの回数 = froxel 全体 1 回を 1 として数える）
                {"v2", app.m_volumetricFogPass ? nlohmann::json{
                    {"running", app.m_volumetricFogPass->V2Active()},
                    {"slices", app.m_volumetricFogPass->GetV2Stats().slices},
                    {"volumeBytes", app.m_volumetricFogPass->V2VolumeBytes()},
                    {"texReadsPerFrame", app.m_volumetricFogPass->GetV2Stats().texReads},
                    {"texWritesPerFrame", app.m_volumetricFogPass->GetV2Stats().texWrites},
                    {"stbn", app.m_volumetricFogPass->GetV2Stats().stbn},
                    {"varianceClip", app.m_volumetricFogPass->GetV2Stats().varianceClip},
                    {"burstFramesLeft", app.m_volumetricFogPass->GetV2Stats().burstLeft},
                    {"historyReset", app.m_volumetricFogPass->GetV2Stats().historyReset}} : nlohmann::json(nullptr)}};
        });

    app.McpDefine("set_volumetric_fog", "albedo:any,ambient:any,anisotropy:any,debugMode:any,density:any,depthDistribution:any,"
              "distance:any,enabled:any,extendBeyondRange:any,heightFalloff:any,heightRef:any,"
              "lightScattering:any,sunIntensity:any,temporal:any,temporalBlend:any,"
              "version:any,sliceCount:any,ambientMode:any,cloudShadow:any,varianceClip:any,stbnJitter:any,godRaysAuto:any,"
              "composeOrderV2:any,dropletDiameterUm:any", MCP_REG_HANDLER
        {
            auto& f = app.m_scene->GetVolumetricFogSettings();
            auto vec3 = [&](const char* key, DirectX::XMFLOAT3& dst)
            {
                if (params.contains(key) && params[key].is_array() && params[key].size() >= 3)
                {
                    dst.x = params[key][0].get<float>();
                    dst.y = params[key][1].get<float>();
                    dst.z = params[key][2].get<float>();
                }
            };
            f.enabled           = params.value("enabled",           f.enabled);
            f.density           = params.value("density",           f.density);
            vec3("albedo", f.albedo);
            f.anisotropy        = params.value("anisotropy",        f.anisotropy);
            f.heightFalloff     = params.value("heightFalloff",     f.heightFalloff);
            f.heightRef         = params.value("heightRef",         f.heightRef);
            f.distance          = params.value("distance",          f.distance);
            f.depthDistribution = params.value("depthDistribution", f.depthDistribution);
            vec3("ambient", f.ambient);
            f.sunIntensity      = params.value("sunIntensity",      f.sunIntensity);
            f.lightScattering   = params.value("lightScattering",   f.lightScattering);
            f.temporal          = params.value("temporal",          f.temporal);
            f.temporalBlend     = params.value("temporalBlend",     f.temporalBlend);
            f.extendBeyondRange = params.value("extendBeyondRange", f.extendBeyondRange);
            f.debugMode         = params.value("debugMode",         f.debugMode);
            // W2-C7 LS-05a（V2）。範囲外は丸める（SceneSettingsV2.cpp の読み込みと同じ範囲）。
            if (params.contains("version"))     f.version     = (params.value("version", f.version) == 2) ? 2 : 1;
            if (params.contains("sliceCount"))  f.sliceCount  = std::clamp(params.value("sliceCount", f.sliceCount), 8, 128);
            if (params.contains("ambientMode")) f.ambientMode = std::clamp(params.value("ambientMode", f.ambientMode), 0, 2);
            f.cloudShadow      = params.value("cloudShadow",    f.cloudShadow);
            f.varianceClip     = params.value("varianceClip",   f.varianceClip);
            f.stbnJitter       = params.value("stbnJitter",     f.stbnJitter);
            f.godRaysAuto      = params.value("godRaysAuto",    f.godRaysAuto);
            f.composeOrderV2   = params.value("composeOrderV2", f.composeOrderV2);
            if (params.contains("dropletDiameterUm"))
                f.dropletDiameterUm = std::clamp(params.value("dropletDiameterUm", f.dropletDiameterUm), 1.0f, 100.0f);
            resp["ok"] = true;
            resp["result"] = {{"applied", true}};
        });

    app.McpDefine("get_shadow_pcss|set_shadow_pcss", "blockerSearchTexels:number,enabled:any,lightTanAngle:number,maxPenumbraTexels:number,"
              "temporalDither:any,epicDynamicCsm:any,pancaking:any,gatherPcss:any,cascadeDitherBlend:any,"
              "receiverNormalOffsetBase:number,receiverNormalOffsetSlope:number,casterBiasScaleV2:number,gatherFilterTaps:any", MCP_REG_HANDLER
        {
            // get/set を 1 本のハンドラで捌く（"a|b" 登録）。束ねる義務はもう無い（C1061 は根治済み）が、
            // 返り値が同一なのでこの形の方が読みやすい。
            auto& p = app.m_scene->GetShadowPcssSettings();
            if (method == "set_shadow_pcss")
            {
                // 検証で弾かれても設定を半端に書き換えないよう、コピーへ書いて最後に 1 回で反映する（W1-FU-E-27 の再検査）。
                ShadowPcssSettings np = p;
                np.enabled = params.value("enabled", np.enabled);
                if (params.contains("lightTanAngle"))
                    np.lightTanAngle = McpFloatParam(params, "lightTanAngle", np.lightTanAngle, 0.001f, 0.5f);
                if (params.contains("maxPenumbraTexels"))
                    np.maxPenumbraTexels = McpFloatParam(params, "maxPenumbraTexels", np.maxPenumbraTexels, 1.0f, 64.0f);
                if (params.contains("blockerSearchTexels"))
                    np.blockerSearchTexels = McpFloatParam(params, "blockerSearchTexels", np.blockerSearchTexels, 1.0f, 64.0f);
                np.temporalDither = params.value("temporalDither", np.temporalDither);
                // W1-C6 LS-02a: Epic の動的 CSM（2048 D16 x3 + pancaking。V2 の受光側の法線オフセット / Gather PCSS / バイアス縮小は shadingRevision=2 と組み合わせて効く）。
                //   シーン JSON の shadowPcss に保存する（W1-FU-E-27。既定と違う値だけ書く）。切り替えは次のフレームの先頭で反映される。
                np.epicDynamicCsm     = params.value("epicDynamicCsm", np.epicDynamicCsm);
                np.pancaking          = params.value("pancaking", np.pancaking);
                np.gatherPcss         = params.value("gatherPcss", np.gatherPcss);
                np.cascadeDitherBlend = params.value("cascadeDitherBlend", np.cascadeDitherBlend);
                if (params.contains("receiverNormalOffsetBase"))
                    np.receiverNormalOffsetBase = McpFloatParam(params, "receiverNormalOffsetBase", np.receiverNormalOffsetBase, 0.0f, 4.0f);
                if (params.contains("receiverNormalOffsetSlope"))
                    np.receiverNormalOffsetSlope = McpFloatParam(params, "receiverNormalOffsetSlope", np.receiverNormalOffsetSlope, 0.0f, 4.0f);
                if (params.contains("casterBiasScaleV2"))
                    np.casterBiasScaleV2 = McpFloatParam(params, "casterBiasScaleV2", np.casterBiasScaleV2, 0.05f, 1.0f);
                if (params.contains("gatherFilterTaps"))
                    np.gatherFilterTaps = static_cast<u32>(McpIntParam(params, "gatherFilterTaps", static_cast<i32>(np.gatherFilterTaps), 8, 32));
                app.McpUndo().TrackSceneValue(p);   // W1-FU-E-27: Undo 1 回分（検証を通ったあとだけ）
                p = np;
            }
            resp["ok"] = true;
            resp["result"] = {{"enabled", p.enabled},
                              {"lightTanAngle", p.lightTanAngle},
                              {"maxPenumbraTexels", p.maxPenumbraTexels},
                              {"blockerSearchTexels", p.blockerSearchTexels},
                              {"temporalDither", p.temporalDither},
                              {"epicDynamicCsm", p.epicDynamicCsm},
                              {"epicCsmApplied", app.m_backendExt && app.m_backendExt->epicCsm.active},   // D16 x3 の影マップへ切り替え済みか（PSO を作れないと false のまま）
                              {"pancaking", p.pancaking},
                              {"gatherPcss", p.gatherPcss},
                              {"cascadeDitherBlend", p.cascadeDitherBlend},
                              {"receiverNormalOffsetBase", p.receiverNormalOffsetBase},
                              {"receiverNormalOffsetSlope", p.receiverNormalOffsetSlope},
                              {"casterBiasScaleV2", p.casterBiasScaleV2},
                              {"gatherFilterTaps", p.gatherFilterTaps},
                              // ON でも実際に走らない条件を明示する（誤診断を防ぐ）
                              {"active", p.enabled && app.m_scene->GetShadowsEnabled()
                                         && !app.m_camera->IsOrthographic()},
                              {"temporalDitherActive", p.enabled && p.temporalDither
                                         && app.m_scene->GetTaaSettings().enabled},
                              {"applied", method == "set_shadow_pcss"},
                              {"note", "OFF にすると従来の 3x3 PCF に戻る（絵はビット一致）。"
                                       "時間ディザは TAA 有効時のみ効く"}};
        });

    // W2-RQ-C21（MOD-SH-10）: CSM の静的キャッシュの欄の読み書き（値の解析だけ。ShadowPcssSettings に保存。中身（統計・動作）は C5 が入れる）。
    //   get_shadow_stats は無いので、ここは get_shadow_pcss の隣に置く。C5 はこのハンドラの結果へ stats を足す。
    app.McpDefine("get_shadow_csm|set_shadow_csm", "staticCacheMode:any,staticCacheRes:any,receiverPlaneBias:any,staticCacheDebugFreeze:any", MCP_REG_HANDLER
        {
            auto& p = app.m_scene->GetShadowPcssSettings();
            if (method == "set_shadow_csm")
            {
                ShadowPcssSettings np = p;   // 検証で弾かれても半端に書き換えない
                if (params.contains("staticCacheMode"))
                    np.staticCacheMode = static_cast<u8>(McpIntParam(params, "staticCacheMode", np.staticCacheMode, 0, 2));
                if (params.contains("staticCacheRes"))
                    np.staticCacheRes = static_cast<u16>(McpIntParam(params, "staticCacheRes", np.staticCacheRes, 256, 4096));
                np.receiverPlaneBias      = params.value("receiverPlaneBias", np.receiverPlaneBias);
                np.staticCacheDebugFreeze = params.value("staticCacheDebugFreeze", np.staticCacheDebugFreeze);
                app.McpUndo().TrackSceneValue(p);
                p = np;
            }
            resp["ok"] = true;
            resp["result"] = {{"staticCacheMode", p.staticCacheMode},
                              {"staticCacheRes", p.staticCacheRes},
                              {"receiverPlaneBias", p.receiverPlaneBias},
                              {"staticCacheDebugFreeze", p.staticCacheDebugFreeze},
                              {"applied", method == "set_shadow_csm"},
                              {"stats", AppAccess::CsmStaticCacheStats(app)}};   // W2-C5: モード切替は次のフレームの先頭で反映
        });

    // W2-C5（MOD-SH-10）: 静的層の統計（更新の回数・帯の画素数・無効化の理由・各カスケードの窓）。
    app.McpDefine("get_shadow_stats", "", MCP_REG_HANDLER
        {
            resp["ok"] = true;
            resp["result"] = AppAccess::CsmStaticCacheStats(app);
        });

    app.McpDefine("get_dxr|set_dxr", "aoCombineWithSsao:any,aoDenoise:any,aoDenoiseRadius:number,"
              "ddgiEnabled:any,ddgiSpacing:number,ddgiRayLength:number,ddgiHysteresis:number,"
              "ddgiIntensity:number,ddgiProbeCountX:any,ddgiProbeCountY:any,ddgiProbeCountZ:any,"
              "ddgiOriginX:number,ddgiOriginY:number,ddgiOriginZ:number,ddgiNormalBias:number,"
              "ddgiBounceIntensity:number,ddgiFollowCamera:any,ddgiSpacing1:number,ddgiBudgetMs:number,ddgiCascadeCount:any,"
              "aoEnabled:any,aoIntensity:number,aoPower:number,aoRadius:number,"
              "aoRayCount:any,forceBuildTlas:any,maxInstances:any,shadowEnabled:any,"
              "shadowIntensity:number,shadowMaxDistance:number,shadowNormalBias:number,"
              "shadowSunAngle:number,shadowDenoise:any,shadowDenoiseV2:any,reflectionsEnabled:any,reflectionMaxRoughness:number,"
              "reflectionMaxDistance:number,reflectionHalfRes:any,reflectionIntensity:number,reflectionDenoiseV2:any", MCP_REG_HANDLER
        {
            // get/set を 1 本のハンドラで捌く（"a|b" 登録）。
            //   RT サン影は既存のコンタクトシャドウ枠(t11)、RT-AO は既存の SSAO 枠(t8) へ書く。
            //   ルートシグネチャは 1 DWORD も増えない。
            auto& r = app.m_scene->GetRtSettings();
            if (method == "set_dxr")
            {
                if (!app.m_dxrEnabled)
                    throw McpError(McpErr::InvalidParam,
                        "this GPU does not support inline raytracing",
                        "DXR Tier 1.1 かつ Shader Model 6.5 が必要（RTX 20 系 / RX 6000 系以降）。"
                        "起動ログの \"DXR:\" 行に実際の Tier と SM が出る");
                // DDGI の 1 カスケードのプローブ数（X*Y*Z）は DdgiVolume::kMaxProbes まで。超えると DDGI のリソースが確保できず
                // 黙って壊れた絵になる（22→32 で実際に起きた）ので、何も書き換える前に断る。
                {
                    const DdgiSettings& cur = app.m_scene->GetDdgiSettings();
                    const int nx = std::clamp(params.value("ddgiProbeCountX", cur.probeCountX), 1, 32);
                    const int ny = std::clamp(params.value("ddgiProbeCountY", cur.probeCountY), 1, 32);
                    const int nz = std::clamp(params.value("ddgiProbeCountZ", cur.probeCountZ), 1, 32);
                    const long long total = static_cast<long long>(nx) * ny * nz;
                    if (total > static_cast<long long>(DdgiVolume::kMaxProbes))
                    {
                        McpError err(McpErr::InvalidParam,
                                     "set_dxr: ddgiProbeCountX*Y*Z = " + std::to_string(total) + " exceeds the limit "
                                     + std::to_string(DdgiVolume::kMaxProbes),
                                     "1 カスケードのプローブ数（X*Y*Z）は " + std::to_string(DdgiVolume::kMaxProbes)
                                     + " 以下（例: 22x8x22=3872 / 16x16x16=4096）。カスケードを増やしても 1 段の上限は同じで、段数ぶんアトラスが増える");
                        err.name = "E_OUT_OF_RANGE";
                        err.cause = "ddgiProbeCountX*Y*Z がプローブ数の上限を超えている（超えると DDGI のリソースを確保できず、壊れた絵になる）";
                        err.details = {{"param", "ddgiProbeCountX*ddgiProbeCountY*ddgiProbeCountZ"}, {"value", total},
                                       {"range", {{"min", 1}, {"max", DdgiVolume::kMaxProbes}}},
                                       {"requested", {nx, ny, nz}}};
                        throw err;
                    }
                }
                r.shadowEnabled = params.value("shadowEnabled", r.shadowEnabled);
                r.shadowDenoise = params.value("shadowDenoise", r.shadowDenoise);
                r.shadowDenoiseV2 = params.value("shadowDenoiseV2", r.shadowDenoiseV2);   // W2-RQ-C21（CF7）: RT 影のデノイザ V2（hitT を渡す .cso）
                if (params.contains("shadowSunAngle"))
                    r.shadowSunAngle = McpFloatParam(params, "shadowSunAngle", r.shadowSunAngle, 0.0f, 20.0f);
                if (params.contains("shadowNormalBias"))
                    r.shadowNormalBias = McpFloatParam(params, "shadowNormalBias", r.shadowNormalBias, 0.0f, 1.0f);
                if (params.contains("shadowMaxDistance"))
                    r.shadowMaxDistance = McpFloatParam(params, "shadowMaxDistance", r.shadowMaxDistance, 0.0f, 100000.0f);
                if (params.contains("shadowIntensity"))
                    r.shadowIntensity = McpFloatParam(params, "shadowIntensity", r.shadowIntensity, 0.0f, 1.0f);
                r.aoEnabled = params.value("aoEnabled", r.aoEnabled);
                if (params.contains("aoRadius"))
                    r.aoRadius = McpFloatParam(params, "aoRadius", r.aoRadius, 0.01f, 100.0f);
                if (params.contains("aoRayCount"))
                    r.aoRayCount = std::clamp(params.value("aoRayCount", r.aoRayCount), 1, 8);
                if (params.contains("aoIntensity"))
                    r.aoIntensity = McpFloatParam(params, "aoIntensity", r.aoIntensity, 0.0f, 1.0f);
                if (params.contains("aoPower"))
                    r.aoPower = McpFloatParam(params, "aoPower", r.aoPower, 0.01f, 8.0f);
                r.aoCombineWithSsao = params.value("aoCombineWithSsao", r.aoCombineWithSsao);
                r.aoDenoise         = params.value("aoDenoise", r.aoDenoise);
                r.aoDenoiseRadius   = std::clamp(params.value("aoDenoiseRadius", r.aoDenoiseRadius),
                                                 0.0f, 32.0f);
                if (params.contains("maxInstances"))
                    r.maxInstances = std::clamp(params.value("maxInstances", r.maxInstances), 0, 32768);
                r.forceBuildTlas = params.value("forceBuildTlas", r.forceBuildTlas);
                // RT 反射（R2）。SSR の後段で t16 へ合成。ヒット点の shading は DDGI と共通
                r.reflectionsEnabled = params.value("reflectionsEnabled", r.reflectionsEnabled);
                if (params.contains("reflectionMaxRoughness"))
                    r.reflectionMaxRoughness = McpFloatParam(params, "reflectionMaxRoughness", r.reflectionMaxRoughness, 0.05f, 1.0f);
                if (params.contains("reflectionMaxDistance"))
                    r.reflectionMaxDistance = McpFloatParam(params, "reflectionMaxDistance", r.reflectionMaxDistance, 1.0f, 100000.0f);
                r.reflectionHalfRes = params.value("reflectionHalfRes", r.reflectionHalfRes);
                r.reflectionDenoiseV2 = params.value("reflectionDenoiseV2", r.reflectionDenoiseV2);
                if (params.contains("reflectionIntensity"))
                    r.reflectionIntensity = McpFloatParam(params, "reflectionIntensity", r.reflectionIntensity, 0.0f, 1.0f);

                // DDGI（計画09 Step 6）。RT 設定と同じハンドラで捌く（TLAS が前提なので）。
                DdgiSettings& g = app.m_scene->GetDdgiSettings();
                const DdgiSettings before = g;
                g.enabled     = params.value("ddgiEnabled", g.enabled);
                g.spacing     = std::clamp(params.value("ddgiSpacing", g.spacing), 0.1f, 100.0f);
                g.rayLength   = std::clamp(params.value("ddgiRayLength", g.rayLength), 0.1f, 10000.0f);
                g.hysteresis  = std::clamp(params.value("ddgiHysteresis", g.hysteresis), 0.0f, 0.995f);
                g.intensity   = std::clamp(params.value("ddgiIntensity", g.intensity), 0.0f, 10.0f);
                g.normalBias  = std::clamp(params.value("ddgiNormalBias", g.normalBias), 0.0f, 1.0f);
                // 多重バウンス（段階3）。1 を超えさせない＝ E/(1-ρ·b) が発散する。
                g.bounceIntensity = std::clamp(params.value("ddgiBounceIntensity", g.bounceIntensity), 0.0f, 1.0f);
                g.probeCountX = std::clamp(params.value("ddgiProbeCountX", g.probeCountX), 1, 32);
                g.probeCountY = std::clamp(params.value("ddgiProbeCountY", g.probeCountY), 1, 32);
                g.probeCountZ = std::clamp(params.value("ddgiProbeCountZ", g.probeCountZ), 1, 32);
                // GI S4: カメラ追従（GI モード New のみ有効）/ カスケード 1 の間隔 / 1 フレームの GPU 予算(ms)
                g.followCamera = params.value("ddgiFollowCamera", g.followCamera);
                g.spacing1     = std::clamp(params.value("ddgiSpacing1", g.spacing1), 0.1f, 100.0f);
                g.budgetMs     = std::clamp(params.value("ddgiBudgetMs", g.budgetMs), 0.05f, 20.0f);
                g.cascadeCount = std::clamp(params.value("ddgiCascadeCount", g.cascadeCount), 1, static_cast<int>(DdgiVolume::kMaxCascades));
                g.originX     = params.value("ddgiOriginX", g.originX);
                g.originY     = params.value("ddgiOriginY", g.originY);
                g.originZ     = params.value("ddgiOriginZ", g.originZ);
                // 格子が動いたら古い場所の irradiance は嘘になるので履歴を捨てる。
                // intensity / hysteresis は絵のスケールだけなので捨てない（時間ブレンドを壊さない）。
                const bool gridMoved = g.probeCountX != before.probeCountX
                    || g.probeCountY != before.probeCountY || g.probeCountZ != before.probeCountZ
                    || g.spacing != before.spacing || g.originX != before.originX
                    || g.originY != before.originY || g.originZ != before.originZ
                    || g.rayLength != before.rayLength
                    || g.followCamera != before.followCamera || g.spacing1 != before.spacing1
                    || g.cascadeCount != before.cascadeCount;
                if (app.m_ddgi && ((!before.enabled && g.enabled) || gridMoved))
                    app.m_ddgi->InvalidateHistory();
            }
            const DdgiSettings& dg = app.m_scene->GetDdgiSettings();
            const auto* gd = app.m_graphicsDevice.get();
            const int tier = gd ? static_cast<int>(gd->GetRaytracingTier()) : 0;
            const int sm   = gd ? static_cast<int>(gd->GetHighestShaderModel()) : 0;
            json stats = json::object();
            if (app.m_rtScene)
            {
                const auto& s = app.m_rtScene->GetStats();
                stats = {{"instances", s.instances}, {"blasCount", s.blasCount},
                         {"blasBytes", s.blasBytes}, {"blasTriangles", s.blasTriangles},
                         {"tlasBytes", s.tlasBytes}, {"scratchBytes", s.scratchBytes},
                         {"instanceDescBytes", s.instanceDescBytes},
                         {"skippedSkinned", s.skippedSkinned},
                         {"skippedTransparent", s.skippedTransparent},
                         {"skippedAlphaTest", s.skippedAlphaTest},   // RT2 以降は常に 0（MASK も TLAS に入る）
                         // RT2: TLAS に入った MASK(アルファテスト)のインスタンス数 / 非不透明で建てた BLAS の個数
                         {"alphaTestInstances", s.alphaTestInstances},
                         {"alphaTestBlasCount", s.alphaTestBlasCount},
                         {"droppedOverLimit", s.droppedOverLimit},
                         // TLAS 再利用（静止シーンでは組み直さない）。何フレーム連続で
                         // 前フレームの TLAS を使い回しているか。0 = 今フレームは組み直した。
                         {"tlasReuseFrames", s.tlasReuseFrames},
                         // 静的部分だけ CPU キャッシュから写して組み直した連続フレーム数（スキンドがいるシーン用）
                         {"tlasStaticReuseFrames", s.tlasStaticReuseFrames},
                         // スキンド（計画09 Step 4 / compute スキニング）
                         {"skinnedInstances", s.skinnedInstances},
                         {"skinnedTriangles", s.skinnedTriangles},
                         {"skinnedBlasBytes", s.skinnedBlasBytes},
                         {"skinnedRebuilds", s.skinnedRebuilds},
                         {"skinnedStale", s.skinnedStale},
                         // バインドレス（計画09 Step 5）
                         {"geoInfoWritten", s.geoInfoWritten},
                         {"geoInfoWithAlbedo", s.geoInfoWithAlbedo},
                         {"geoInfoWithTexture", s.geoInfoWithTexture},
                         {"geoInfoWithTint", s.geoInfoWithTint},
                         {"geoInfoWithEmissive", s.geoInfoWithEmissive},
                         {"bindlessSupported", app.m_graphicsDevice
                              && app.m_graphicsDevice->SupportsDynamicResources()},
                         {"bindlessReady", app.m_rtScreenPass && app.m_rtScreenPass->SupportsBindlessHit()},
                         // DDGI（計画09 Step 6）
                         {"ddgiReady", app.m_ddgi && app.m_ddgi->IsReady()},
                         {"ddgiEnabled", app.m_scene && app.m_scene->GetDdgiSettings().enabled},
                         // ★ON でも絵に効いていない条件を名指しする（段階1）。
                         //   false なら TLAS 未構築 / intensity 0 / アトラス未確保のどれか。
                         {"ddgiActive", app.m_ddgiActiveThisFrame},
                         {"ddgiProbes", app.m_ddgi ? app.m_ddgi->GetStats().probes : 0u},
                         {"ddgiRaysCast", app.m_ddgi ? app.m_ddgi->GetStats().raysCast : 0u},
                         {"ddgiBytes", app.m_ddgi ? app.m_ddgi->GetStats().bytes : 0ull},
                         // GI S4: カスケード / 更新の間引き / ライトグリッド
                         {"ddgiCascades", app.m_ddgi ? app.m_ddgi->GetStats().cascades : 1u},
                         {"ddgiUpdatedProbes", app.m_ddgi ? app.m_ddgi->GetStats().updatedProbes : 0u},
                         {"ddgiResetProbes", app.m_ddgi ? app.m_ddgi->GetStats().resetProbes : 0u},
                         {"ddgiBudgetProbes", app.m_ddgi ? app.m_ddgi->GetStats().budgetProbes : 0u},
                         {"ddgiCostUsPerProbe", app.m_ddgi ? app.m_ddgi->GetStats().costUsPerProbe : 0.0f},
                         {"ddgiLightGridCells", app.m_ddgi ? app.m_ddgi->GetStats().lightGridCells : 0u},
                         {"ddgiHysteresisNear", app.m_ddgi ? app.m_ddgi->GetStats().hysteresis0 : 0.0f},
                         {"ddgiHysteresisFar", app.m_ddgi ? app.m_ddgi->GetStats().hysteresis1 : 0.0f},
                         {"bytesPerTriangle", s.blasTriangles
                              ? static_cast<double>(s.blasBytes) / static_cast<double>(s.blasTriangles) : 0.0}};
                if (app.m_ddgi)
                {
                    // 窓の置き場所（カメラ追従）。地面レイのヒット点 [x,y,z,ヒット 1/0] と、窓の中心のカメラからのずらし(m)。
                    const auto& ds = app.m_ddgi->GetStats();
                    stats["ddgiGroundDown"] = {ds.groundDown.x, ds.groundDown.y, ds.groundDown.z, ds.groundDown.w};
                    stats["ddgiGroundView"] = {ds.groundView.x, ds.groundView.y, ds.groundView.z, ds.groundView.w};
                    stats["ddgiAnchorOffsetNear"] = {ds.anchorOffset0.x, ds.anchorOffset0.y, ds.anchorOffset0.z};
                    stats["ddgiAnchorOffsetFar"]  = {ds.anchorOffset1.x, ds.anchorOffset1.y, ds.anchorOffset1.z};
                }
                if (app.m_skinningCompute)
                {
                    const auto& sc = app.m_skinningCompute->GetStats();
                    stats["skinDispatched"] = sc.meshes;
                    stats["skinSkipped"]    = sc.skipped;   // ポーズ不変で省いた数
                    stats["skinVertices"]   = sc.vertices;
                    stats["skinBufferBytes"] = sc.bytes;
                }
            }
            resp["ok"] = true;
            resp["result"] = {{"supported", app.m_dxrEnabled},
                              {"raytracingTier", tier == 0 ? std::string("none")
                                   : std::to_string(tier / 10) + "." + std::to_string(tier % 10)},
                              {"highestShaderModel", std::to_string(sm >> 4) + "." + std::to_string(sm & 0xF)},
                              {"shadowEnabled", r.shadowEnabled},
                              {"shadowSunAngle", r.shadowSunAngle},
                              {"shadowNormalBias", r.shadowNormalBias},
                              {"shadowMaxDistance", r.shadowMaxDistance},
                              {"shadowIntensity", r.shadowIntensity},
                              {"shadowDenoise", r.shadowDenoise},
                              {"shadowDenoiseV2", r.shadowDenoiseV2},
                              {"aoEnabled", r.aoEnabled},
                              {"aoRadius", r.aoRadius},
                              {"aoRayCount", r.aoRayCount},
                              {"aoIntensity", r.aoIntensity},
                              {"aoPower", r.aoPower},
                              {"aoCombineWithSsao", r.aoCombineWithSsao},
                              {"aoDenoise", r.aoDenoise},
                              {"aoDenoiseRadius", r.aoDenoiseRadius},
                              {"maxInstances", r.maxInstances},
                              {"forceBuildTlas", r.forceBuildTlas},
                              {"reflectionsEnabled", r.reflectionsEnabled},
                              {"reflectionMaxRoughness", r.reflectionMaxRoughness},
                              {"reflectionMaxDistance", r.reflectionMaxDistance},
                              {"reflectionHalfRes", r.reflectionHalfRes},
                              {"reflectionIntensity", r.reflectionIntensity},
                              {"reflectionDenoiseV2", r.reflectionDenoiseV2},
                              // DDGI の設定値。set_dxr の読み返し照合(applyAndVerify)はここを見る。
                              {"ddgiEnabled", dg.enabled},
                              {"ddgiSpacing", dg.spacing},
                              {"ddgiRayLength", dg.rayLength},
                              {"ddgiHysteresis", dg.hysteresis},
                              {"ddgiIntensity", dg.intensity},
                              {"ddgiNormalBias", dg.normalBias},
                              {"ddgiBounceIntensity", dg.bounceIntensity},
                              {"ddgiProbeCountX", dg.probeCountX},
                              {"ddgiProbeCountY", dg.probeCountY},
                              {"ddgiProbeCountZ", dg.probeCountZ},
                              {"ddgiFollowCamera", dg.followCamera},
                              {"ddgiSpacing1", dg.spacing1},
                              {"ddgiBudgetMs", dg.budgetMs},
                              {"ddgiCascadeCount", dg.cascadeCount},
                              {"ddgiOriginX", dg.originX},
                              {"ddgiOriginY", dg.originY},
                              {"ddgiOriginZ", dg.originZ},
                              // ON でも実際に走らない条件を明示する（誤診断を防ぐ）
                              {"shadowActive", app.m_rtShadowActiveThisFrame},
                              {"tlasReady", app.m_rtScene && app.m_rtScene->IsReady()},
                              {"stats", stats},
                              {"applied", method == "set_dxr"},
                              {"note", "RT 影は t11(コンタクトシャドウ枠)、RT-AO は t8(SSAO枠)へ書く。"
                                       "ルートシグネチャ増分ゼロ。スキンドは compute スキニング"
                                       "(計画09 Step 4)で TLAS に入る＝キャラにも RT 影 / RT-AO が乗る。"
                                       "半透明だけは TLAS に入らず CSM が担当する（min 合成）"}};
        });
}

// get / set の 2 ツールで同じ形を返すためのヘルパ。
// MCP ハンドラのラムダは明示キャプチャなのでローカルラムダを掴めない＝メンバ関数にしてある
// （OcclusionStateJson と同じ作法）。
nlohmann::json Application::RenderScaleJson() const
{
    u32 dvx = 0, dvy = 0, dvw = 0, dvh = 0;
    GetDisplayViewport(dvx, dvy, dvw, dvh);
    return {
        {"scale", m_renderScale},
        // ★set 直後は「次フレームの Run ループ先頭」で反映されるので、
        //   ここで返る renderResolution はまだ 1 フレーム前の値であり得る。
        {"renderResolution",  {{"width", m_renderW}, {"height", m_renderH}}},
        {"displayResolution", {{"width", dvw},       {"height", dvh}}},
        {"viewSize", {{"width", m_viewSizeW}, {"height", m_viewSizeH}, {"fixed", m_viewSizeW > 0 && m_viewSizeH > 0}}},
        // アップスケーラ（DLSS）の出力解像度。DLSS でなければ renderResolution と同じ。
        {"outputResolution", {{"width", m_postW}, {"height", m_postH}}},
        {"upscaler", m_dlssThisFrame ? "dlss" : "none"},
        {"pending", (m_renderW != 0) && !AppAccess::DrsActive() &&   // 動的解像度の間は内部解像度が動き続けるので「反映待ち」は無い
                    (m_dlssThisFrame
                         ? ((m_viewSizeW > 0 && m_viewSizeH > 0) ? (m_viewSizeW != m_postW || m_viewSizeH != m_postH)
                                                                 : (dvw != m_postW))
                         : ((m_viewSizeW > 0 && m_viewSizeH > 0)
                                ? (m_viewSizeW != m_renderW || m_viewSizeH != m_renderH)
                                : (static_cast<u32>(std::lround(dvw * static_cast<double>(m_renderScale))) != m_renderW)))},
        {"note", "シーン系 RT（sceneRT/深度/SSAO/TAA/SSR/SSGI/ブルーム/DoF/ゴッドレイ）の"
                 "解像度。UI と ImGui は常に表示解像度。dx12_screenshot はレンダー解像度、"
                 "dx12_screenshot_final は表示解像度で返る"}};
}

nlohmann::json Application::UpscalerJson()
{
    const TaaSettings* t = m_scene ? &m_scene->GetTaaSettings() : nullptr;
    const bool enabled = t && t->enabled;
    const bool askDlss = enabled && t->upscaler == static_cast<int>(upscale::Kind::Dlss);
    const bool askTaau = enabled && t->upscaler == static_cast<int>(upscale::Kind::Taau);   // W2-RQ-C11
    const bool taauOn  = askTaau && AppAccess::TaauWanted(*this);
    std::string why;
    const bool dlssOk = askDlss && DlssWanted(&why);
    const upscale::DlssQuality q = upscale::ClampQuality(t ? t->dlssQuality : 1);
    nlohmann::json j = {
        {"mode",      !enabled ? "off" : (askDlss ? "dlss" : (askTaau ? "taau" : "taa"))},
        {"quality",   upscale::QualityName(q)},
        // 「自動」の段の調整と動的解像度を掛けた後の、実際の DLSS の品質
        {"effectiveQuality", upscale::QualityName(AppAccess::DrsDlssQuality(upscale::ClampQuality(qualitytuning::DlssQuality(t ? t->dlssQuality : 1, m_postW, m_postH))))},
        // 実際に今フレーム解決しているもの（DLSS が使えない環境では taa に落ちる）
        {"effective", !enabled ? "off" : (m_dlssThisFrame ? "dlss" : (taauOn ? "taau" : "taa"))},
        {"renderResolution", {{"width", m_renderW}, {"height", m_renderH}}},
        {"outputResolution", {{"width", m_postW},   {"height", m_postH}}},
        {"renderScaleUsed",  !dlssOk},   // DLSS の間は空間レンダースケール(render_scale)を使わない
        {"jitterPhases", m_dlssThisFrame && m_upscaler ? m_upscaler->LastPhaseCount()
                                                       : static_cast<u32>(t ? t->sampleCount : 8)},
        {"textureMipBias", m_texMipBias},
    };
    nlohmann::json d = {
        {"compiledIn", DlssBackend::CompiledIn()},
        {"available",  m_upscaler && m_upscaler->DlssAvailable()},
        {"reason",     m_upscaler ? m_upscaler->DlssReason() : std::string("アップスケーラが初期化されていない")},
    };
    if (m_upscaler)
    {
        d["featureVramMB"] = static_cast<double>(m_upscaler->Dlss().FeatureVramBytes()) / (1024.0 * 1024.0);
        d["evalCount"]     = m_upscaler->EvalCount();
        d["lastEvalOk"]    = m_upscaler->LastEvalOk();
        d["evalErrors"]    = m_upscaler->Dlss().EvalErrors();
        d["featureCreates"] = m_upscaler->Dlss().FeatureCreates();   // 機能の作成を始めた回数
        d["ngxOverlaps"]    = m_upscaler->Dlss().NgxOverlaps();      // 2 スレッドが同時に NGX を呼んだ回数（0 が正しい）
        d["jitterSign"]    = m_upscaler->DebugJitterSign();
        d["cameraCuts"]    = m_upscaler->CutCount();   // カメラカットとして履歴を捨てた回数
    }
    if (askDlss && !dlssOk) d["fallbackReason"] = why;
    // W2-RQ-C11: TAAU（頼んだか / 今動いているか / 内部解像度の比）。TaaPass の TAAU 解決が入るまでは active が false のまま（TAA で描く）。
    j["taau"] = {{"requested", askTaau}, {"active", taauOn}, {"scale", t ? t->v2.taauScale : 0.67f},
                 {"resolveCapable", AppAccess::TaauResolveCapable(*this)}};
    j["dlss"] = d;
    j["gpuMs"] = (m_gpuTimer ? m_gpuTimer->GetMs(GpuTimer::Upscale) : 0.0f);
    return j;
}

nlohmann::json Application::DepthPrepassJson() const
{
    return {
        {"enabled", m_forceDepthPrepass},
        {"note", "深度プリパスを SSAO / コンタクトシャドウ / TAA / SSR / SSGI / DXR と"
                 "無関係に単独で走らせる。gpuPassMs.depthPrepass が描画だけの実測値、"
                 "prepassSsao はそれを含むプリパス一式。正射 / 2D ビューでは自動的に無効"}};
}

} // namespace dx12e
