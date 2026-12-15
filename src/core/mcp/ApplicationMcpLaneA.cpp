// ===========================================================================
// レーン A の MCP 登録口（W05-01b。EnsureMcpMethodTable() が呼ぶ）と、
// W05-02（BUG-06）: 人の未保存の変更を自動保存・保存系の経路が本体へ上書きしないための AppAccess の定義。
// Application.h は変えない（W7 まで凍結）。private に触れる処理は core/AppAccess.h のレーン A のブロック。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/sub/LoadingState.h"
#include "core/mcp/McpRegistrar.h"
#include "core/sub/McpIoState.h"
#include "core/AppAccess.h"
#include "core/AutosaveGuard.h"
#include "core/SceneBackup.h"
#include "core/mcp/McpImageEncode.h"
#include "core/mcp/McpManifestBuild.h"
#include "ecs/components/GridPlane.h"
#include "ecs/components/Transform.h"
#include <entt/entt.hpp>
#include "editor/EditorStateMcp.h"
#include "editor/viewport/GridFrame.h"
#include "editor/viewport/IconsFrame.h"
#include "editor/viewport/GridMath.h"
#include "editor/undo/GuidIndex.h"   // OnSceneEntitiesRebuilt（W2-A3）
#include "editor/EditorLayer.h"
#include "editor/panels/HierarchyPanel.h"
#include "graphics/DeviceCaps.h"
#include "graphics/GraphicsDevice.h"
#include "scene/SceneSettingsHash.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <vector>
#include "core/SafeRemove.h"

namespace dx12e
{
void McpRegistrar::RegisterLaneA(Application& app, McpContext& ctx)
{
    using namespace appdetail;
    // W05-04: デバイスの機能（caps）。読み取り専用。値は GraphicsDevice が作成時に 1 回だけ判定したもの。
    app.McpDefine("get_device_caps", "", MCP_REG_HANDLER
        {
            const DeviceCaps* caps = app.m_graphicsDevice ? app.m_graphicsDevice->GetCaps() : nullptr;
            if (!caps) throw McpError(McpErr::Internal, "device caps not available", "GraphicsDevice が初期化される前。起動直後なら少し待って呼び直す");
            nlohmann::json c = nlohmann::json::object();
            for (const DeviceCapsField& f : DeviceCapsFields(*caps))
            {
                if (f.kind == DeviceCapsField::Kind::Bool) c[f.name] = (f.value != 0);
                else                                       c[f.name] = f.value;
            }
            const u32 sm = caps->highestShaderModel;
            char smName[16];
            std::snprintf(smName, sizeof(smName), "%u.%u", sm >> 4, sm & 0xF);
            resp["ok"]         = true;
            resp["shaderModelName"] = smName;
            resp["summary"]    = DeviceCapsSummary(*caps);
            resp["caps"]       = std::move(c);
        });

    // W2-A13（RQ-A3）: image_encode — ディスク上の PNG を WIC で切り出し・縮小・JPEG / PNG 化して書く。
    //   DN1 の shot_review のコンタクトシート（TS で組んだ PNG）を JPEG にするのに使う。符号化はワーカースレッド 1 本。
    //   out は <project>/.dx12 かシステムの一時フォルダの中だけ。in はそれらか、エンジンの CWD（スクショの既定の置き場）の中だけ。
    {
        using namespace mcpimg;
        using mcpdata::P;
        McpMeta m;
        m.summary    = "ディスク上の PNG を切り出し・縮小して JPEG / PNG で書き出す（画像の返却を小さくする）。maxEdge の std=1568 / hi=2576 は長辺で、拡大はしない。";
        m.keywords   = "image encode jpeg png resize crop maxEdge 縮小 切り出し 画像 圧縮 コンタクトシート shot_review";
        m.category   = "capture";
        m.target     = "image_encode";
        m.effect     = McpEffect::WriteFile;
        m.timeoutMs  = 30000;
        m.idempotent = true;
        m.deferred   = true;
        m.params     = {P("in", "string", true, nullptr, nullptr, nullptr, nullptr, "入力の PNG（<project>/.dx12・一時フォルダ・エンジンの CWD の中）。"),
                        P("out", "string", true, nullptr, nullptr, nullptr, nullptr, "出力先（<project>/.dx12 か一時フォルダの中だけ。'..' は拒否）。拡張子は format に合わせて付け直す。"),
                        P("format", "enum", false, "jpeg|png", nullptr, nullptr, "\"jpeg\"", "出力形式。既定 jpeg。"),
                        P("quality", "int", false, nullptr, "50", "95", "85", "JPEG の品質（jpeg のときだけ）。"),
                        P("maxEdge", "any", false, nullptr, nullptr, nullptr, nullptr, "長辺の上限 px（16〜16384）か \"std\"(1568) / \"hi\"(2576)。切り出しの後に掛け、拡大はしない。"),
                        P("crop", "object", false, nullptr, nullptr, nullptr, nullptr, "{x,y,w,h}。元画像に対する 0〜1 の比。")};
        m.next       = {{"screenshot_final", "撮ってそのまま小さく返すなら format:\"jpeg\", maxEdge:\"std\" を直接付ける"}};
        m.examples   = {{"{\"in\":\".dx12/shots/sheet.png\",\"out\":\".dx12/shots/sheet.jpg\",\"format\":\"jpeg\",\"maxEdge\":\"std\"}", "1568x868 のシートを JPEG にする"}};
        app.McpDefine("image_encode", McpMeta(m), MCP_REG_HANDLER
            {
                namespace fs = std::filesystem;
                const std::string in  = params.value("in", std::string());
                const std::string out = params.value("out", std::string());
                if (in.empty() || out.empty()) throw McpError(McpErr::InvalidParam, "in and out are required", "in / out は PNG のパス");
                FormatSel fmt;
                std::string err;
                nlohmann::json fp = nlohmann::json::object();
                fp["format"] = params.value("format", std::string("jpeg"));
                if (!ParseFormats(fp, fmt, err) || (fmt.png == fmt.jpeg) || fmt.pfm || fmt.exr)
                    throw McpError(McpErr::InvalidParam, err.empty() ? "format must be \"jpeg\" or \"png\"" : err, "format は jpeg か png");
                ImageEncodeOpts opts;
                opts.jpeg = fmt.jpeg;
                if (!ParseEncodeParams(params, fmt, opts.params, err))
                    throw McpError(McpErr::InvalidParam, err, "quality 50..95 / maxEdge 16..16384 か \"std\" \"hi\" / crop {x,y,w,h} は 0..1");
                std::vector<fs::path> outRoots{fs::path(PathResolver::BaseDir()) / ".dx12"};
                std::error_code tec;
                const fs::path tmp = fs::temp_directory_path(tec);
                if (!tec) outRoots.push_back(tmp);
                std::vector<fs::path> inRoots = outRoots;
                inRoots.push_back(fs::current_path());
                const fs::path inP = fs::absolute(PathFromUtf8(in));
                const fs::path outP = fs::absolute(PathFromUtf8(StripImageExt(out) + (fmt.jpeg ? ".jpg" : ".png")));
                if (!IsInsideAnyRoot(outP, outRoots))
                    throw McpError(McpErr::InvalidParam, "out must be inside <project>/.dx12 or the temp folder",
                                   "書き込みはプロジェクトの .dx12 か一時フォルダの中だけ（'..' も不可）");
                if (!IsInsideAnyRoot(inP, inRoots))
                    throw McpError(McpErr::InvalidParam, "in must be inside <project>/.dx12, the temp folder or the engine working directory",
                                   "読み込みは .dx12・一時フォルダ・エンジンの CWD の中だけ");
                std::error_code fec;
                if (!fs::is_regular_file(inP, fec))
                    throw McpError(McpErr::InvalidParam, "in not found: " + in, "in は存在する PNG のパス");
                opts.in  = PathToUtf8(inP);
                opts.out = PathToUtf8(outP);
                AppAccess::QueueImageEncode(app, deferred, opts);
                isDeferred = true;
            });
    }

    // W2-A5: 床グリッドの機能（EditorGridFeature）が読む Application を結ぶ（登録は 1 回きり。Application は 1 つ）。
    AppAccess::EditorGridBind(app);

    // W2-A5: ビューポートの表示設定。グリッド（後段のオーバーレイ）の ON / OFF・スナップ連動・濃さと、選択のトンボ。
    {
        using mcpdata::P;
        McpMeta g;
        g.summary  = "ビューポートの表示設定を読む（床グリッド {enabled, snapLinked, opacity} と selectionMarks）。";
        g.keywords = "viewport prefs grid overlay snap opacity selection marks グリッド 床 表示設定 ビューポート";
        g.category = "editor";
        g.target   = "viewport_prefs";
        g.effect   = McpEffect::Read;
        g.idempotent = true;
        app.McpDefine("get_viewport_prefs", McpMeta(g), MCP_REG_HANDLER
            {
                if (!app.m_editorCtx) throw McpError(McpErr::Internal, "editor context not available", "エディタモードで呼ぶ");
                resp["ok"]   = true;
                resp["prefs"] = edstate::ViewportPrefsJson(*app.m_editorCtx);
                resp["prefs"]["grid"]["legacy"] = AppAccess::EditorGridLegacy();
            });

        McpMeta s;
        s.summary  = "ビューポートの表示設定を変える（部分更新）。grid.legacy:true は旧のグリッド（フォワードのパス 2。TAA で消える）へ戻す A/B 用。";
        s.keywords = "viewport prefs grid overlay snap opacity selection marks legacy グリッド 床 表示設定 ビューポート";
        s.category = "editor";
        s.target   = "viewport_prefs";
        s.effect   = McpEffect::WriteSetting;
        s.idempotent = true;
        s.params   = {P("grid", "object", false, nullptr, nullptr, nullptr, nullptr, "{enabled:bool, snapLinked:bool, opacity:0..1, legacy:bool, maskOnly:bool}。maskOnly はデバッグ出力（ビューポートを黒で塗りグリッドの被覆だけを白で描く）。snapLinked は細線の間隔をスナップの移動量へ合わせる。"),
                      P("selectionMarks", "bool", false, nullptr, nullptr, nullptr, nullptr, "選択のトンボの表示。")};
        s.next     = {{"get_viewport_prefs", "今の値を確かめる"}};
        s.examples = {{"{\"grid\":{\"enabled\":true,\"snapLinked\":true,\"opacity\":0.8}}", "グリッドを少し薄くする"}};
        app.McpDefine("set_viewport_prefs", McpMeta(s), MCP_REG_HANDLER
            {
                if (!app.m_editorCtx) throw McpError(McpErr::Internal, "editor context not available", "エディタモードで呼ぶ");
                std::string err;
                if (params.contains("grid") && params["grid"].is_object() && params["grid"].contains("legacy")
                    && !params["grid"]["legacy"].is_boolean())
                    throw McpError(McpErr::InvalidParam, "grid.legacy must be boolean", "grid.legacy は true / false");
                if (params.contains("grid") && params["grid"].is_object() && params["grid"].contains("maskOnly")
                    && !params["grid"]["maskOnly"].is_boolean())
                    throw McpError(McpErr::InvalidParam, "grid.maskOnly must be boolean", "grid.maskOnly は true / false");
                if (!edstate::ApplyViewportPrefs(*app.m_editorCtx, params, err))
                    throw McpError(McpErr::InvalidParam, err, "grid {enabled, snapLinked, opacity 0..1} / selectionMarks bool");
                if (params.contains("grid") && params["grid"].is_object() && params["grid"].contains("legacy"))
                    AppAccess::EditorGridSetLegacy(params["grid"]["legacy"].get<bool>());
                if (params.contains("grid") && params["grid"].is_object() && params["grid"].contains("maskOnly"))
                    AppAccess::EditorGridSetMaskOnly(params["grid"]["maskOnly"].get<bool>());
                resp["ok"]   = true;
                resp["prefs"] = edstate::ViewportPrefsJson(*app.m_editorCtx);
                resp["prefs"]["grid"]["legacy"] = AppAccess::EditorGridLegacy();
                resp["prefs"]["grid"]["maskOnly"] = AppAccess::EditorGridMaskOnly();
            });
    }
}

const DeviceCaps* AppAccess::GetDeviceCaps(Application& app)
{
    return app.m_graphicsDevice ? app.m_graphicsDevice->GetCaps() : nullptr;
}

namespace
{
using Reason = EditorContext::DiscardReason;

const char* ReasonName(Reason r)
{
    switch (r)
    {
    case Reason::Quit:      return "Quit";
    case Reason::OpenScene: return "OpenScene";
    case Reason::NewScene:  return "NewScene";
    case Reason::FleetIdle: return "FleetIdle";
    case Reason::Launcher:  return "Launcher";
    default:                return "Autosave";
    }
}

// 人の変更の追跡と退避の状態（Application は 1 つ。ヘッダは凍結なのでここに持つ）
struct LaneAState
{
    // settings 指紋の追跡（dispatch の前後と毎フレームの更新で共有）
    bool     trackValid = false;
    u64      trackHash  = 0;
    int      framesSinceMcpWrite = 1000000;   // 最後の MCP の書き込み系の終わりからのフレーム数（Poll が進める）
    // 退避
    autosaveguard::ProtectStamp stamp;        // 退避済みの状態（LastHumanEditSeq, 人の settings 変更の有無）
    autosaveguard::ProtectStamp failedStamp;  // 退避に失敗した状態（同じ状態では再試行・再通知しない）
    std::chrono::steady_clock::time_point lastProtect{};
    bool        hasProtected = false;
    std::string lastBackupId;
    std::string rollingAutoId;                // 自動保存の経路の退避の世代（1 枠。次の退避で置き換える。DF-W05-R2-02）
    std::string rollingAutoScene;             // rollingAutoId を作ったシーンのパス（別シーンの退避は消さない。DF-W05-R3-01）
    std::string untitledStem;                 // 保存先の無い新規シーンの退避の名前（MarkSceneClean まで同じ）
    bool        saveWroteHumanEdits = false;  // 直近の save_scene が人の未保存の変更を含めて本体へ書いた
    // 保存済みの内容の指紋（W1-A16 / R1-09）。保存・読み込み・破棄のたびに取り直し、Undo / Redo で内容がこれに
    // 戻ったら「未保存」を解く。UndoCore.h（凍結）に保存点の印は足せないので、内容そのもので比べる。
    // 指紋は MarkSceneClean の「後」に確定する内容（読み込み完了・新規シーンの既定の配置・エディタ用グリッド）を含めたいので、
    // MarkSceneClean では印を立てるだけにして、次の静かなフレームで取る（needFingerprint）。
    bool        needFingerprint   = false;
    bool        savedContentValid = false;
    int         quietFrames       = 0;   // 読み込み・新規構築が終わってからの静かなフレーム数（指紋は内容が落ち着いてから取る）
    u64         savedContentHash  = 0;
    u64         savedSettingsFp   = 0;     // 指紋を取った時点の設定の指紋（Undo できない設定はこれと比べる）
    size_t      savedUndoDepth    = 0;     // 指紋を取った時点の Undo の深さ。Undo / Redo だけで保存した内容へ戻るなら深さも同じ（FU-E-16）
    // 指紋の計算の負荷の計測（FU-E-16）。直列化 1 回ぶんの時間を測り、深さが違うときは計算ごと省く。
    u64         hashRuns     = 0;          // SceneContentHash を実際に走らせた回数
    u64         hashSkipped  = 0;          // 深さが保存時と違うので省いた回数
    double      hashLastMs   = 0.0;
    double      hashMaxMs    = 0.0;
    // 直前のフレームの Undo スタックの様子（人の Undo / Redo を検出する）
    u64         lastEditSeq   = 0;
    u64         lastPushSeq   = 0;
    size_t      lastUndoDepth = 0;
    bool        lastValid     = false;
    // 前回見た保存済みの印。MarkSceneClean を通らない保存（名前を付けて保存）で進んだら指紋を取り直す。
    u64         lastSavedSeq  = 0;
    bool        lastSavedSeqValid = false;
};
LaneAState& S() { static LaneAState s; return s; }

// シーンを保存ファイルと同じ直列化にした文字列の指紋（FNV-1a 64）。保存済みの内容と今の内容が同じかの比較に使う。
u64 SceneContentHash(Scene& scene)
{
    const auto t0 = std::chrono::steady_clock::now();
    const std::string text = SceneSerializer::SaveToStringV2(scene, PathResolver::AssetsDir());
    u64 h = 1469598103934665603ull;
    for (const unsigned char c : text) { h ^= c; h *= 1099511628211ull; }
    LaneAState& st = S();
    st.hashLastMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    st.hashMaxMs  = (std::max)(st.hashMaxMs, st.hashLastMs);
    ++st.hashRuns;
    constexpr double kSlowHashMs = 20.0;   // 大きいシーンでは Undo / Redo の 1 回ごとに重い。気づけるよう 1 度ずつ知らせる
    static bool warned = false;
    if (st.hashLastMs > kSlowHashMs && !warned)
    {
        warned = true;
        Logger::Info("シーンの内容の指紋に {:.1f} ms かかりました（{} バイト。保存点の判定。Undo の深さが保存時と違うときは計算しません）", st.hashLastMs, text.size());
    }
    return h;
}

// MCP の書き込みの後に、遅延実行（後のフレームで走る生成・読み込み）の設定変更が着地するまでのフレーム数。
// 時間（秒）ではなくフレームで数える: 人の変更をこの間だけ見落とす（約 50ms）代わりに、MCP の書き込みが続いても人の変更を拾える。
constexpr int kMcpDeferredFrames = 3;
constexpr int kFingerprintSettleFrames = 4;   // 静かになってから保存済みの内容の指紋を取るまでの待ち
constexpr double kAutoProtectMinIntervalSec = 30.0;   // 自動保存の経路の退避の最短間隔（閉じる・開く・終了は無視する）

std::string UntitledStem()
{
    LaneAState& st = S();
    if (st.untitledStem.empty())
    {
        const std::time_t t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm tmv{};
        char buf[32] = {};
        if (localtime_s(&tmv, &t) == 0) std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &tmv);
        st.untitledStem = std::string("_protect_untitled_") + buf;
    }
    return st.untitledStem;
}

// .dx12/protect/<stem>.* の退避用の一時ファイルを消す（残った .parts / .nav が次の世代へ混ざらないように）
void CleanStaging(const std::filesystem::path& dir, const std::string& stem)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;
    std::vector<fs::path> victims;
    for (const auto& e : fs::directory_iterator(dir, ec))
    {
        const std::string n = e.path().filename().string();
        if (n.size() > stem.size() && n.compare(0, stem.size(), stem) == 0 && n[stem.size()] == '.') victims.push_back(e.path());
    }
    for (const fs::path& v : victims) saferm::RemoveAll(v, ec, dir);
}

} // namespace

std::string AppAccess::UntitledDir()
{
    return PathResolver::BaseDir() + ".dx12/untitled/";
}

void AppAccess::SavePointHashStats(u64& runs, u64& skipped, double& lastMs, double& maxMs)
{
    const LaneAState& st = S();
    runs = st.hashRuns; skipped = st.hashSkipped; lastMs = st.hashLastMs; maxMs = st.hashMaxMs;
}

void AppAccess::ResetAutoProtectThrottleForTest()
{
    LaneAState& st = S();
    st.hasProtected = false;
    st.stamp.Reset();
    st.failedStamp.Reset();
}

bool AppAccess::ProtectHumanEdits(Application& app, EditorContext::DiscardReason reason, bool forceArg, bool includeMcp)
{
    namespace fs = std::filesystem;
    EditorContext* ctx = app.m_editorCtx.get();
    if (!ctx || !app.m_scene) return true;
    const bool playing = app.m_engineMode != Application::EngineMode::Editor;
    if (!ctx->IsSceneDirty()) ctx->humanSettingsDirty = false;
    if (!includeMcp && !ctx->IsSceneHumanDirty()) return true;   // MCP 由来の変更だけ。退避の必要は無い
    if (includeMcp && !ctx->IsSceneDirty()) return true;

    LaneAState& st = S();
    // Play 中のシーンは実行の状態。Play の開始時のスナップショット（Stop で戻る先）から退避する。無ければ「退避していない」として false。
    if (playing && app.m_playSceneJson.empty()) return false;
    const bool force = forceArg || includeMcp || reason != Reason::None;   // 閉じる・開く・置き換えは必ず今の状態を残す。UpdateMcpAutoSave の経路だけ間引く
    const unsigned long long humanSeq = ctx->undoSystem.LastHumanEditSeq();
    const unsigned long long sflag = ctx->humanSettingsDirty ? 1ull : 0ull;
    if (!force)
    {
        if (st.failedStamp.Same(humanSeq, sflag)) return false;   // 同じ状態で失敗済み（毎回直列化・通知しない）
        const double since = st.hasProtected ? std::chrono::duration<double>(std::chrono::steady_clock::now() - st.lastProtect).count() : 0.0;
        if (autosaveguard::CanSkipProtect(false, ctx->autosaveBlockedByHumanEdits && st.stamp.Same(humanSeq, sflag), st.hasProtected, since, (std::max)(kAutoProtectMinIntervalSec, static_cast<double>(scenebackup::GlobalPolicy().minIntervalSec))))
            return true;
    }

    const fs::path projectRoot(PathResolver::BaseDir());
    const bool untitled = ctx->currentScenePath.empty();
    const std::string scenePath = untitled ? UntitledDir() + UntitledStem() + ".json" : ctx->currentScenePath;
    const std::string stem = fs::path(scenePath).stem().string();
    const fs::path stageDir = projectRoot / ".dx12" / "protect";
    const std::string staging = (stageDir / (stem + ".json")).string();

    autosaveguard::Ops ops;
    ops.saveMain = [] { return false; };   // 人の変更があるときは使わない
    ops.backup = [&](std::string* err) -> std::string {
        std::error_code ec;
        fs::create_directories(stageDir, ec);
        CleanStaging(stageDir, stem);
        if (playing)
        {
            // ★ファイルを開く（＝前の内容を切り詰める）より前に JSON へ戻す。戻せなかったら何も書かず失敗にする
            std::string playJson;
            try { playJson = SceneSerializer::SnapshotAsJson(app.m_playSceneJson); }   // 退避ファイルは従来どおり JSON
            catch (const std::exception&) { playJson.clear(); }
            if (playJson.empty()) { if (err) *err = "Play 開始時のスナップショットを JSON へ戻せません"; return {}; }
            std::ofstream f(fs::path(staging), std::ios::binary | std::ios::trunc);
            f.write(playJson.data(), static_cast<std::streamsize>(playJson.size()));
            if (!f.good()) { if (err) *err = "退避用にシーンを書けません"; return {}; }
        }
        else if (!SceneSerializer::Save(*app.m_scene, staging, PathResolver::AssetsDir()))
        { if (err) *err = "退避用にシーンを書けません"; return {}; }
        // 新しい世代を作る前に前回の自動の退避を消す（作った後だと Prune が世代数の上限で原本を先に押し出す）。
        //   消すのは理由が自動保存の世代だけ。強制の世代（AI の最初の保存の前の原本など）には触れない。
        if (!force && !st.rollingAutoId.empty())
        {
            if (st.rollingAutoScene == scenePath &&
                scenebackup::ReadReason(projectRoot, st.rollingAutoId) == std::string("protect-human-edits:") + ReasonName(reason))
                scenebackup::Remove(projectRoot, st.rollingAutoId);
            st.rollingAutoId.clear();
        }
        std::string why;
        std::string id = scenebackup::SnapshotExternal(projectRoot, fs::path(scenePath), fs::path(staging),
                                                       std::string("protect-human-edits:") + ReasonName(reason), &why);
        CleanStaging(stageDir, stem);
        if (id.empty() && err) *err = why;
        return id;
    };
    const autosaveguard::Result r = autosaveguard::ProtectOrSave(true, ops);
    const bool humanBlock = ctx->IsSceneHumanDirty();
    st.lastProtect = std::chrono::steady_clock::now();
    st.hasProtected = true;
    if (r.outcome != autosaveguard::Outcome::Protected)
    {
        st.failedStamp.Set(humanSeq, sflag);
        Logger::Error("人の未保存の変更を退避できませんでした（{}）。シーン本体は書きません: {}", ReasonName(reason), r.error);
        ctx->Notify(ui::ToastKind::Error, "未保存の変更を退避できませんでした。シーンは上書きしていません", 8.0f);
        return false;
    }
    st.failedStamp.Reset();
    // DF-W05-R2-02: 自動保存の経路の退避は 1 枠に畳む（前回の自動の退避は backup 内で先に消してある）。
    if (!force)
    {
        st.rollingAutoId = (scenebackup::ReadReason(projectRoot, r.backupId) == std::string("protect-human-edits:") + ReasonName(reason))
                         ? r.backupId : std::string();
        st.rollingAutoScene = st.rollingAutoId.empty() ? std::string() : scenePath;
    }
    else if (r.backupId == st.rollingAutoId)
    {
        // DF-W05-R3-01: 強制の退避が重複排除で自動の世代へ合流した。その世代は破棄された編集の唯一の写しなので 1 枠から外す。
        st.rollingAutoId.clear();
        st.rollingAutoScene.clear();
    }
    if (!humanBlock) { st.lastBackupId = r.backupId; return true; }   // MCP 由来だけの退避（Play 中）。自動保存の停止表示にはしない
    const bool changed = !ctx->autosaveBlockedByHumanEdits || r.backupId != st.lastBackupId;
    ctx->autosaveBlockedByHumanEdits = true;
    st.lastBackupId = r.backupId;
    st.stamp.Set(humanSeq, sflag);
    if (changed)
        Logger::Warn("人の未保存の変更があるので、自動保存はシーンを上書きしません（退避: 以前の版に戻す -> {}）", r.backupId);
    return true;
}

bool AppAccess::ProtectHumanEditsOrSave(Application& app, EditorContext::DiscardReason reason)
{
    EditorContext* ctx = app.m_editorCtx.get();
    if (!ctx || !app.m_scene) return false;
    if (!ctx->IsSceneDirty()) ctx->humanSettingsDirty = false;
    if (ctx->IsSceneHumanDirty()) return ProtectHumanEdits(app, reason);
    ctx->autosaveBlockedByHumanEdits = false;
    if (app.m_engineMode != Application::EngineMode::Editor)
    {
        // Play 中のシーンは実行の状態なので本体へ書かない。Play 前の状態（MCP の未保存の編集を含む）を退避へ残す。
        if (app.m_playSceneJson.empty()) return false;
        return ProtectHumanEdits(app, reason, true, true);
    }
    return app.SaveSceneForMcp();
}

bool AppAccess::ProtectBeforeSceneReplace(Application& app, EditorContext::DiscardReason reason)
{
    return ProtectHumanEdits(app, reason, true);
}

void AppAccess::McpWriteBegin(Application& app, const std::string& method)
{
    EditorContext* ctx = app.m_editorCtx.get();
    if (!ctx || !app.m_scene) return;
    LaneAState& st = S();
    if (app.m_engineMode != Application::EngineMode::Editor || app.m_showLauncher || app.m_isGameMode)
    { st.trackValid = false; return; }
    const u64 fp = SceneSettingsFingerprint(*app.m_scene);
    // 前回の指紋（毎フレームの更新か、MCP の書き込みの終わりに取った値）から、MCP を通さずに値が変わっていた = 人の編集。
    // ただし直前の MCP の書き込みの遅延実行が着地した直後は MCP 由来として受け入れる。
    if (st.trackValid && fp != st.trackHash && st.framesSinceMcpWrite > kMcpDeferredFrames) ctx->humanSettingsDirty = true;
    st.trackHash = fp;
    st.trackValid = true;
    if (method == "save_scene") st.saveWroteHumanEdits = ctx->IsSceneHumanDirty();   // 人の変更を含めて本体へ書く（警告する。止めはしない）
}

void AppAccess::McpWriteEnd(Application& app)
{
    EditorContext* ctx = app.m_editorCtx.get();
    if (!ctx || !app.m_scene) return;
    LaneAState& st = S();
    st.framesSinceMcpWrite = 0;
    if (app.m_engineMode != Application::EngineMode::Editor || app.m_showLauncher || app.m_isGameMode) { st.trackValid = false; return; }
    st.trackHash  = SceneSettingsFingerprint(*app.m_scene);   // この呼び出しの結果は MCP 由来として受け入れる
    st.trackValid = true;
}

// 保存済みに揃えたときの後始末（MarkSceneClean と、それを通らない保存の両方から）。
static void ResetAfterSaved(EditorContext& ctx, LaneAState& st)
{
    ctx.humanSettingsDirty = false;
    ctx.autosaveBlockedByHumanEdits = false;
    st.stamp.Reset();
    st.failedStamp.Reset();
    st.hasProtected = false;
    st.untitledStem.clear();
    st.trackValid = false;   // 次の定期の更新で取り直す
    // 保存済みの内容の指紋は取り直す（次の静かなフレームで。TrackSavePoint）。それまでは Undo では解かない。
    st.savedContentValid = false;
    st.needFingerprint   = true;
    st.quietFrames       = 0;
}

// 保存点の追跡（W1-A16 / R1-09）。UndoCore.h（凍結）に保存点の印は足せないので、保存した内容の指紋で比べる。
//  1. MarkSceneClean の後、読み込み・新規シーンの構築が終わって内容が静かになった最初のフレームで指紋を取る。
//  2. 人（または MCP）の Undo / Redo が実行されたら（EditSeq だけ進み、押された回数 PushSeq は同じで、スタックの深さが変わった）
//     内容と設定が保存した状態へ戻っていないか見て、戻っていれば保存済みの印を今に合わせて未保存を解く。
void AppAccess::TrackSavePoint(Application& app, u64 freshSettings)
{
    EditorContext* ctx = app.m_editorCtx.get();
    LaneAState& st = S();
    if (!ctx || !app.m_scene) return;
    UndoSystem& us = ctx->undoSystem;
    const u64 editSeq = us.EditSeq(), pushSeq = us.PushSeq();
    const size_t depth = us.UndoDepth();
    const bool undoRedoApplied = st.lastValid && editSeq != st.lastEditSeq && pushSeq == st.lastPushSeq && depth != st.lastUndoDepth;
    st.lastEditSeq = editSeq; st.lastPushSeq = pushSeq; st.lastUndoDepth = depth; st.lastValid = true;

    // MarkSceneClean を通らない保存（ツールバーの名前を付けて保存）で保存済みの印が進んだら、保存済みの内容の指紋が古い。
    // 取り直しにして、それまで Undo で解かない。
    if (st.lastSavedSeqValid && ctx->sceneSavedSeq != st.lastSavedSeq)
        ResetAfterSaved(*ctx, st);
    st.lastSavedSeq = ctx->sceneSavedSeq;
    st.lastSavedSeqValid = true;

    const bool quiet = !app.m_loading && !app.Sub<LoadingState>().sceneLoadJob && app.m_engineMode == Application::EngineMode::Editor;
    if (!quiet) { st.quietFrames = 0; return; }
    if (st.quietFrames < 1000000) ++st.quietFrames;
    if (st.needFingerprint)
    {
        // 物理大気の太陽の色・強度などは最初の描画のあとで内容へ反映される。構築直後の指紋だと Undo で戻した内容と食い違うため、数フレーム待つ。
        if (st.quietFrames < kFingerprintSettleFrames) return;
        // 保存した状態から変わっていない間だけ取る（変わっていたら、次の MarkSceneClean まで待つ）。
        if (editSeq == ctx->sceneSavedSeq)
        {
            st.savedContentHash  = SceneContentHash(*app.m_scene);
            st.savedSettingsFp   = freshSettings;
            st.savedUndoDepth    = depth;
            st.savedContentValid = true;
            st.needFingerprint   = false;
        }
        return;
    }
    if (!undoRedoApplied || !st.savedContentValid) return;
    if (!ctx->IsSceneDirty()) return;   // もともと保存済み
    if (freshSettings != st.savedSettingsFp) return;   // Undo を積まない設定（ポスト・空・フォグ…）が保存時と違う
    // Undo / Redo だけで保存した内容へ戻るなら、スタックの深さも保存時と同じ。違うなら直列化（シーン全体の文字列化）を省く。
    // 取りこぼすのは「保存後に A→B→A と編集して、その途中へ Undo / Redo で行き来する」ような稀な形だけ（未保存のまま残る安全側）。
    if (depth != st.savedUndoDepth) { ++st.hashSkipped; return; }
    if (SceneContentHash(*app.m_scene) != st.savedContentHash) return;

    // 内容が保存した状態と同じ: 保存済みの印（EditSeq）を今に合わせ、人の変更の旗と退避の状態を落とす。
    // 自動保存は IsSceneHumanDirty が偽になれば再び本体へ書ける。
    ctx->sceneSavedSeq      = editSeq;
    st.lastSavedSeq         = editSeq;
    ctx->settingsHash       = freshSettings;
    ctx->savedSettingsHash  = freshSettings;
    ctx->humanSettingsDirty = false;
    ctx->autosaveBlockedByHumanEdits = false;
    st.stamp.Reset();
    st.failedStamp.Reset();
    st.hasProtected = false;
    st.trackValid = false;
}

void AppAccess::PollHumanSettings(Application& app, bool active, u64 freshHash)
{
    EditorContext* ctx = app.m_editorCtx.get();
    if (!ctx) return;
    LaneAState& st = S();
    if (!active) { st.trackValid = false; st.lastValid = false; return; }   // Play 中と Stop の復元のフレームは判定しない（Stop の後に取り直す）
    TrackSavePoint(app, freshHash);
    if (st.framesSinceMcpWrite < 1000000) ++st.framesSinceMcpWrite;
    if (!st.trackValid) { st.trackHash = freshHash; st.trackValid = true; }
    else if (freshHash != st.trackHash)
    {
        // MCP の書き込みの直後の数フレームは、後のフレームで走る MCP の作業（生成・読み込み）の結果とみなす
        if (st.framesSinceMcpWrite > kMcpDeferredFrames) ctx->humanSettingsDirty = true;
        st.trackHash = freshHash;
    }
    // 汚れていないか（鮮度の高い指紋で判定する。ctx->settingsHash は 0.5 秒ごとの更新で遅れる）
    const bool dirty = ctx->undoSystem.EditSeq() != ctx->sceneSavedSeq || freshHash != ctx->savedSettingsHash;
    if (!dirty) ctx->humanSettingsDirty = false;
    if (!ctx->IsSceneHumanDirty()) ctx->autosaveBlockedByHumanEdits = false;
}

void AppAccess::AnnotateAutosave(Application& app, nlohmann::json& resp, const std::string& method)
{
    if (method != "save_scene" && method != "editor_state" && method != "scene_backups") return;
    EditorContext* ctx = app.m_editorCtx.get();
    if (!ctx || !resp.value("ok", false)) return;
    if (!resp.contains("result") || !resp["result"].is_object()) return;
    using json = nlohmann::json;
    json& r = resp["result"];
    const bool blocked = ctx->autosaveBlockedByHumanEdits;
    r["autosave"] = json{{"blockedByHumanEdits", blocked}, {"lastBackupId", S().lastBackupId}};
    if (method == "save_scene" && S().saveWroteHumanEdits)
    {
        S().saveWroteHumanEdits = false;
        r["autosave"]["wroteHumanEdits"] = true;
        if (!r.contains("warnings") || !r["warnings"].is_array()) r["warnings"] = json::array();
        r["warnings"].push_back("人の未保存の変更を含めてシーン本体へ保存しました（save_scene は明示の保存なので止めません）。直前の状態は「以前の版に戻す」で戻せます");
    }
    if (blocked)
    {
        if (!r.contains("warnings") || !r["warnings"].is_array()) r["warnings"] = json::array();
        r["warnings"].push_back("人の未保存の変更があるため自動保存を止めています。人に保存を依頼してください（guide: autosave）");
    }
}

void AppAccess::OnSceneMarkedClean(Application& app)
{
    EditorContext* ctx = app.m_editorCtx.get();
    if (!ctx) return;
    LaneAState& st = S();
    ResetAfterSaved(*ctx, st);
    st.lastSavedSeq = ctx->sceneSavedSeq;
    st.lastSavedSeqValid = true;
}

void AppAccess::NudgeViewCameraForTest(Application& app, float dx)
{
    if (!app.m_camera) return;
    DirectX::XMFLOAT3 p = app.m_camera->GetPosition();
    p.x += dx;
    app.m_camera->SetPosition(p);
}

// W2-A3: シーンのエンティティを作り直した後の通知。guid → entt の索引を作り直す（Undo の EntityRef::Resolve が使う）。
// 呼ぶのは シーンの読み込みの完了 / Play の開始（BS が RQ-B4 で入れた 2 行）と Stop の復元（ApplicationScene.cpp の A の区画）。
void AppAccess::OnSceneEntitiesRebuilt(Application& app)
{
    if (app.m_scene) GuidIndex::Rebuild(app.m_scene->GetRegistry());
}

void AppAccess::OnStopRestoreUndo(Application& app, bool idsPreserved)
{
    OnSceneEntitiesRebuilt(app);
    if (!app.m_editorCtx) return;
    app.m_editorCtx->undoSystem.TruncateTo(app.m_editorCtx->playUndoSeq, app.m_editorCtx->playHumanSeq);
    if (idsPreserved) return;
    // 生の entt id を持つコマンド（地形 / スカルプト / 植生 / ライティング）が残っていると、ずれた id で別の物を書く。
    // 全部 guid で引くなら残し、1 つでもあれば従来どおり履歴を捨てる。
    if (ClearUndoIfIdBound(app.m_editorCtx->undoSystem, {"ライティング・プリセット", "3点ライト"}))
        Logger::Warn("Stop: エンティティ id を復元できず、id で持つコマンドが履歴にあったため Undo 履歴を破棄しました");
    else
        Logger::Info("Stop: エンティティ id は変わりましたが、Undo 履歴は guid で引き直すので残します");
}

void AppAccess::HierarchySetOpenForTest(Application& app, entt::entity e, bool open)
{
    if (app.m_editorLayer)
        if (HierarchyPanel* h = app.m_editorLayer->HierarchyForTest()) h->SetOpenForTest(e, open);
}

int AppAccess::HierarchyIsOpenForTest(Application& app, uint64_t guid)
{
    if (!app.m_editorLayer || !app.m_scene) return -1;
    HierarchyPanel* h = app.m_editorLayer->HierarchyForTest();
    return h ? (h->IsOpenByGuid(app.m_scene->GetRegistry(), guid) ? 1 : 0) : -1;
}

// ==== lane-A:av begin ====
// AV（W2 の副レーン）の MCP / AppAccess の定義はここへ足す（入れ子にしない）。

// W2-A13: image_encode のジョブを符号化ワーカーへ積む。出来上がりは PumpImageEncode がメインスレッドで返す。
void AppAccess::QueueImageEncode(Application&, const McpDeferred& reply, const ImageEncodeOpts& o)
{
    mcpimg::Job job;
    job.reply  = reply;
    job.inPath = o.in;
    job.params = o.params;
    job.outputs.push_back({o.out, o.jpeg});
    job.baseReply = {{"in", o.in}, {"out", o.out}, {"path", o.out}};
    mcpimg::Submit(std::move(job));
}

// 符号化が終わった分を McpBridge へ返す（メインスレッドだけ。ワーカーは McpBridge に触れない）。
void AppAccess::PumpImageEncode(Application& app)
{
    using namespace appdetail;
    mcpimg::Done d;
    while (mcpimg::PopDone(d))
    {
        if (d.ok)
        {
            mcpimg::MergeInfo(d.baseReply, d.outputs);
            if (d.baseReply.contains("out")) d.baseReply["path"] = d.baseReply["out"];
            appdetail::CompleteMcp(app.Sub<McpIoState>().bridge.get(), d.reply, std::move(d.baseReply));
        }
        else
        {
            const int code = d.err.rfind("crop", 0) == 0 ? McpErr::InvalidParam : McpErr::Internal;
            appdetail::FailMcp(app.Sub<McpIoState>().bridge.get(), d.reply, code, d.err.empty() ? "image encode failed" : d.err);
        }
    }
}

// ---- W2-A5: 床グリッドを後段のオーバーレイへ移す ----
namespace
{
const Application* g_gridApp   = nullptr;   // EditorGridFeature が読む Application（RegisterMcpLaneAMethods が結ぶ）
bool GridLegacyFromEnv()
{
    char* buf = nullptr; size_t len = 0;
    const bool on = (_dupenv_s(&buf, &len, "UNO_LEGACY_GRID") == 0 && buf && buf[0] == '1');
    std::free(buf);
    return on;
}
bool               g_gridLegacy = GridLegacyFromEnv();   // 旧の経路（フォワードのパス 2）を使う A/B の切替
bool               g_gridMaskOnly = false;               // デバッグ出力（グリッドの被覆だけ）
}

void AppAccess::EditorGridSetMaskOnly(bool maskOnly) { g_gridMaskOnly = maskOnly; }
bool AppAccess::EditorGridMaskOnly() { return g_gridMaskOnly; }

void AppAccess::EditorGridBind(Application& app) { g_gridApp = &app; }
void AppAccess::EditorGridSetLegacy(bool legacy) { g_gridLegacy = legacy; }
bool AppAccess::EditorGridLegacy() { return g_gridLegacy; }

// 後段のグリッドが床グリッドの担当か。真なら旧のグリッド（フォワードのパス 2）は描かない（RQ-C2）。
//   担当であることと「このフレーム描く」ことは別: ゲームビュー・Play・screenshot_game_view・gizmos:false のフレームでは
//   担当のまま描かない（旧のグリッドが復活して写り込まないように。BUG-52）。
//   UNO_LEGACY_GRID=1 でも旧の経路へ戻せる（A/B 用。起動時の環境変数。set_viewport_prefs の grid.legacy でも切り替わる）。
bool AppAccess::EditorGridOverlayActive(const Application& app)
{
    g_gridApp = &app;   // MCP の表は初回の要求まで組まれない。毎フレーム呼ばれるここでも結ぶ（EditorGridBind と同じ）
    return !g_gridLegacy && app.m_editorCtx != nullptr && !app.m_isGameMode;
}

bool AppAccess::EditorGridFrame(editorgrid::GridFrameInputs& f)
{
    f = editorgrid::GridFrameInputs{};
    const Application* app = g_gridApp;
    if (!app || !EditorGridOverlayActive(*app)) return false;
    const EditorContext& ctx = *app->m_editorCtx;
    const GridOverlayPrefs& gp = ctx.vpPrefs.grid;
    f.opacity      = gp.opacity;
    f.maskOnly     = g_gridMaskOnly;
    f.minorSpacing = editorgrid::MinorSpacing(ctx.snapTranslate, gp.snapLinked);
    // 描かないフレーム: 設定 OFF / Play 中（ゲームの絵）/ screenshot_game_view / gizmos:false の撮影 / 2D ビュー
    const bool gameViewShot = (app->Sub<McpIoState>().gameViewReply.client != 0);
    if (!gp.enabled || app->m_engineMode != Application::EngineMode::Editor || gameViewShot || app->McpHidingGizmos() || ctx.view2D) return true;
    // 床の高さ（GridPlane の Transform。無ければ y = 0）。GridPlane が無効なら描かない。
    f.planeY = 0.0f;
    if (app->m_scene)
    {
        const auto& reg = app->m_scene->GetRegistry();
        for (auto [e, grid, tr] : reg.view<const GridPlane, const Transform>().each())
        {
            (void)e;
            if (!grid.enabled) return true;
            f.planeY = tr.position.y;
            break;
        }
    }
    f.draw = true;
    return true;
}

// ---- W2-A6: ビューポートのアイコン / 補助線（EditorIconsFeature）----
namespace
{
editoricons::IconsLastStats g_iconsStats;
}

void AppAccess::EditorIconsReport(const editoricons::IconsLastStats& s) { g_iconsStats = s; }
editoricons::IconsLastStats AppAccess::EditorIconsLastStats() { return g_iconsStats; }

// 旧の EditorIconRenderer を呼んでいた条件（ApplicationRender.cpp の「Editor Icon Draw」）と同じ:
//   エディタ、または Play を一時停止中（F1）。ゲームのビュー・gizmos:false の撮影・表示 > アイコンの OFF では描かない。
bool AppAccess::EditorIconsFrame(editoricons::IconsFrameInputs& f)
{
    f = editoricons::IconsFrameInputs{};
    const Application* app = g_gridApp;   // 床グリッドと同じ（RegisterMcpLaneAMethods が結ぶ。EditorGridOverlayActive が毎フレーム結び直す）
    if (!app || !app->m_editorCtx || !app->m_scene || app->m_isGameMode)
    {
        g_iconsStats = editoricons::IconsLastStats{};
        return false;
    }
    const EditorContext& ctx = *app->m_editorCtx;
    const bool iconsWhilePaused = (app->m_engineMode == Application::EngineMode::Playing && ctx.paused);
    const bool gameViewShot = (app->Sub<McpIoState>().gameViewReply.client != 0);
    if (!(app->m_engineMode == Application::EngineMode::Editor || iconsWhilePaused) || gameViewShot
        || app->McpHidingGizmos() || !ctx.vpPrefs.showIcons)
    {
        g_iconsStats = editoricons::IconsLastStats{};
        return true;
    }
    f.reg = &app->m_scene->GetRegistry();
    f.ctx = &ctx;
    // いまビューがそのカメラの視点のままなら（一時停止した直後など）、そのカメラ自身の視錐台とアイコンは描かない。
    if (app->m_engineMode == Application::EngineMode::Playing && app->m_viewLockCamEntity != entt::null && f.reg->valid(app->m_viewLockCamEntity))
    {
        const DirectX::XMFLOAT3 cp = app->m_camera->GetPosition();
        const f32 dp = std::fabs(cp.x - app->m_viewLockPos.x) + std::fabs(cp.y - app->m_viewLockPos.y) + std::fabs(cp.z - app->m_viewLockPos.z);
        const f32 da = std::fabs(app->m_camera->GetYaw() - app->m_viewLockYaw) + std::fabs(app->m_camera->GetPitch() - app->m_viewLockPitch);
        if (dp < 1e-3f && da < 1e-3f) f.viewThroughCamera = app->m_viewLockCamEntity;
    }
    for (auto [e, grid, tr] : f.reg->view<const GridPlane, const Transform>().each())
    {
        (void)e;
        if (grid.enabled) f.groundY = tr.position.y;
        break;
    }
    const ImVec2 mp = ImGui::GetIO().MousePos;
    if (mp.x > -1e5f && ctx.IsCursorInViewport(mp.x, mp.y)) { f.hasMouse = true; f.mouseX = mp.x; f.mouseY = mp.y; }
    f.draw = true;
    return true;
}
// ==== lane-A:av end ====

} // namespace dx12e
