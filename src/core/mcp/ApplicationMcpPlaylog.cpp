// ===========================================================================
// プレイ記録の MCP（docs/DEBUG_TOOLS_DESIGN.md §3 の「エンジン側の MCP メソッド」）。
//   playlog_current     … 記録中のセッション ID とパス
//   playlog_bookmark    … いまの Play にしおりを打つ（スクショ + 状態）
//   playlog_list        … セッション一覧（新しい順）
//   playlog_set_status  … status / note / pinned の変更（resolved / discarded は生データのフォルダごと消す）
// 重いもの（digest・window・shot・resolve など）はファイルを直接読む MCP サーバ側（tools/mcp-server）が持つ。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/mcp/McpRegistrar.h"
#include "core/AppAccess.h"
#include "core/mcp/McpImageEncode.h"
#include "core/mcp/McpManifestBuild.h"
#include "core/playlog/PlayRecorder.h"

namespace dx12e
{
namespace {
using json = nlohmann::json;
json SessionJson(const playlog::SessionSummary& s)
{
    return json{{"sessionId", s.id}, {"status", s.status}, {"pinned", s.pinned}, {"note", s.note}, {"mode", s.mode},
                {"project", s.project}, {"startedAt", s.startedAt}, {"endedAt", s.endedAt.empty() ? json(nullptr) : json(s.endedAt)},
                {"endReason", s.endReason.empty() ? json(nullptr) : json(s.endReason)}, {"durationSec", s.durationSec},
                {"counts", {{"errors", s.errors}, {"warnings", s.warnings}, {"hitches", s.hitches}, {"bookmarks", s.bookmarks}, {"anomalies", s.anomalies}}},
                {"bytes", s.bytes}};
}
} // namespace

void McpRegistrar::RegisterPlaylog(Application& app, McpContext& ctx)
{
    using mcpdata::P;
    namespace McpErr = appdetail::McpErr;
    using appdetail::McpError;

    McpMeta cur;
    cur.summary  = "プレイ記録の状態。記録中なら {recording:true, sessionId, dir, baseDir, durationSec}。記録は Play を押すと自動で始まる（.uno/playlogs/）";
    cur.keywords = "playlog current プレイ記録 記録中 セッション";
    cur.category = "play"; cur.group = "playlog"; cur.target = "current";
    cur.effect = McpEffect::Read; cur.timeoutMs = 5000; cur.idempotent = true;
    app.McpDefine("playlog_current", McpMeta(cur), MCP_REG_HANDLER
        {
            auto& rec = playlog::Recorder();
            const auto base = AppAccess::PlaylogBaseDir(app);
            json r = {{"recording", rec.IsRecording()},
                      {"baseDir", mcpimg::PathToUtf8(base)}};
            if (rec.IsRecording())
            {
                r["sessionId"] = rec.CurrentSessionId();
                r["dir"] = mcpimg::PathToUtf8(rec.CurrentSessionDir());
                const auto st = rec.GetStats();
                r["stats"] = {{"linesQueued", st.linesQueued}, {"linesDropped", st.linesDropped}, {"bytesWritten", st.bytesWritten},
                              {"updateCalls", st.updateCalls},
                              {"mainThreadUsPerFrame", st.updateCalls ? st.mainThreadUsTotal / static_cast<double>(st.updateCalls) : 0.0}};
            }
            resp["ok"] = true;
            resp["result"] = std::move(r);
        });

    McpMeta bm;
    bm.summary  = "いまの Play にしおりを打つ（「ここがおかしい」）。スクショと周りの状態（snapshots/<id>.json）が付く。Play 中だけ。{id, sessionId, shot, snapshot}";
    bm.keywords = "playlog bookmark しおり ブックマーク プレイ記録 メモ";
    bm.category = "play"; bm.group = "playlog"; bm.target = "bookmark";
    bm.effect = McpEffect::Runtime; bm.mode = "playing"; bm.timeoutMs = 5000;
    bm.params = {P("note", "string", false, nullptr, nullptr, nullptr, "\"\"", "しおりのメモ（短く）。空でもよい"),
                 P("by", "enum", false, "human|ai", nullptr, nullptr, "\"ai\"", "誰が打ったか。MCP からは既定 ai")};
    app.McpDefine("playlog_bookmark", McpMeta(bm), MCP_REG_HANDLER
        {
            auto& rec = playlog::Recorder();
            if (!rec.IsRecording())
                throw McpError(McpErr::ModeConflict, "記録中ではありません", "dx12_play で Play を始めると記録が始まります（project settings の playlog.enabled が 0 だと記録されません）");
            const std::string by = params.value("by", std::string("ai"));
            const std::string id = rec.AddBookmark(params.value("note", std::string()), by == "human" ? "human" : "ai");
            resp["ok"] = true;
            resp["result"] = {{"id", id}, {"sessionId", rec.CurrentSessionId()}, {"snapshot", "snapshots/" + id + ".json"},
                              {"note", "スクショは次の描画で shots/ に書かれます（playlog.shots が 0 なら撮りません）"}};
        });

    McpMeta ls;
    ls.summary  = "プレイ記録のセッション一覧（新しい順）: [{sessionId, status, pinned, counts, durationSec, startedAt, ...}]。status で絞れる";
    ls.keywords = "playlog list プレイ記録 一覧 セッション";
    ls.category = "play"; ls.group = "playlog"; ls.target = "list";
    ls.effect = McpEffect::Read; ls.timeoutMs = 10000; ls.idempotent = true;
    ls.params = {P("status", "enum", false, "new|reviewing|resolved|discarded", nullptr, nullptr, nullptr, "この status だけ"),
                 P("limit", "int", false, nullptr, "1", "500", "50", "返す件数の上限")};
    app.McpDefine("playlog_list", McpMeta(ls), MCP_REG_HANDLER
        {
            const auto base = AppAccess::PlaylogBaseDir(app);
            const std::string only = params.value("status", std::string());
            const int limit = (std::max)(1, (std::min)(500, params.value("limit", 50)));
            json arr = json::array();
            if (!base.empty())
                for (const auto& s : playlog::ListSessions(base))
                {
                    if (!only.empty() && s.status != only) continue;
                    if (static_cast<int>(arr.size()) >= limit) break;
                    arr.push_back(SessionJson(s));
                }
            resp["ok"] = true;
            resp["result"] = {{"baseDir", mcpimg::PathToUtf8(base)}, {"recordingSessionId", playlog::Recorder().CurrentSessionId()},
                              {"sessions", std::move(arr)}};
        });

    McpMeta ss;
    ss.summary  = "セッションの status / note / pinned を変える。resolved / discarded はフォルダごと消す（pinned と記録中は拒否）。台帳の署名は残る";
    ss.keywords = "playlog set status 解決 破棄 ピン プレイ記録";
    ss.category = "play"; ss.group = "playlog"; ss.target = "status";
    ss.effect = McpEffect::WriteFile; ss.timeoutMs = 15000;
    ss.params = {P("sessionId", "string", true, nullptr, nullptr, nullptr, nullptr, "セッション ID（playlog_list の sessionId）"),
                 P("status", "enum", false, "new|reviewing|resolved|discarded", nullptr, nullptr, nullptr, "省くと変えない。resolved / discarded は生データを消す"),
                 P("note", "string", false, nullptr, nullptr, nullptr, nullptr, "メモ"),
                 P("pinned", "bool", false, nullptr, nullptr, nullptr, nullptr, "ピン留め（保持の上限で消えなくなる）")};
    app.McpDefine("playlog_set_status", McpMeta(ss), MCP_REG_HANDLER
        {
            const auto base = AppAccess::PlaylogBaseDir(app);
            if (base.empty()) throw McpError(McpErr::InvalidParam, "プレイ記録の置き場が分かりません", "プロジェクトを開いてください");
            const std::string id = params.value("sessionId", std::string());
            const std::string status = params.value("status", std::string());
            std::string note; bool pinned = false;
            const bool hasNote = params.contains("note") && params["note"].is_string();
            const bool hasPin = params.contains("pinned") && params["pinned"].is_boolean();
            if (hasNote) note = params["note"].get<std::string>();
            if (hasPin) pinned = params["pinned"].get<bool>();
            bool deleted = false;
            const std::string err = playlog::SetSessionStatus(base, id, status, hasNote ? &note : nullptr, hasPin ? &pinned : nullptr,
                                                              deleted, playlog::Recorder().CurrentSessionId());
            if (!err.empty()) throw McpError(McpErr::InvalidParam, err, "playlog_list で sessionId と状態を確かめる");
            resp["ok"] = true;
            resp["result"] = {{"sessionId", id}, {"status", status}, {"deleted", deleted}};
        });
}
} // namespace dx12e
