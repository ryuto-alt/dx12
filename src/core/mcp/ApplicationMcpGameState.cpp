// ===========================================================================
// ゲーム状態の永続化（レーン G）の MCP: game_state（get / set / list_slots）。
//   game.state は Lua のテーブル（シーンを切り替えても残る。Play の開始で空・Stop で捨てる）。
//   get / set は Play 中だけ。list_slots は game.saveState で書いたスロットの名前を返す。
//   JSON は luajson 形式（普通のテーブルは素直なオブジェクト / 配列。Vec3 などは {"$vec3": [...]} のような 1 キーの object）。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/mcp/McpRegistrar.h"
#include "core/AppAccess.h"
#include "core/mcp/McpManifestBuild.h"
#include "scripting/ScriptEngine.h"

#include <sstream>

namespace dx12e
{

namespace
{
std::vector<std::string> SplitPath(const std::string& path)
{
    std::vector<std::string> out;
    std::stringstream ss(path);
    std::string part;
    while (std::getline(ss, part, '.'))
        if (!part.empty()) out.push_back(part);
    return out;
}

// path をたどる。無ければ nullptr。配列は添字（0 始まり）。
const nlohmann::json* Walk(const nlohmann::json& root, const std::vector<std::string>& keys)
{
    const nlohmann::json* cur = &root;
    for (const auto& k : keys)
    {
        if (cur->is_object())
        {
            const auto it = cur->find(k);
            if (it == cur->end()) return nullptr;
            cur = &*it;
        }
        else if (cur->is_array())
        {
            char* end = nullptr;
            const long idx = std::strtol(k.c_str(), &end, 10);
            if (end == k.c_str() || *end != '\0' || idx < 0 || static_cast<size_t>(idx) >= cur->size()) return nullptr;
            cur = &(*cur)[static_cast<size_t>(idx)];
        }
        else return nullptr;
    }
    return cur;
}
} // namespace

void McpRegistrar::RegisterGameState(Application& app, McpContext& ctx)
{
    using mcpdata::P;
    namespace McpErr = appdetail::McpErr;
    using appdetail::McpError;
    using json = nlohmann::json;

    McpMeta m;
    m.summary  = "ゲームの状態 game.state の取得・書き換えと、セーブスロット（game.saveState）の一覧。"
                 "op=get（path で一部だけ）/ set（value を入れる。path なしなら state ごと差し替え）/ list_slots。get・set は Play 中だけ";
    m.keywords = "game state game.state セーブ スロット save slot 永続 シーンをまたぐ 状態 スコア 進行";
    m.category = "script"; m.group = "script"; m.target = "game_state";
    m.effect   = McpEffect::Runtime; m.timeoutMs = 10000;
    m.params   = {P("op", "enum", false, "get|set|list_slots", nullptr, nullptr, "\"get\"", "get / set / list_slots"),
                  P("path", "string", false, nullptr, nullptr, nullptr, nullptr, "get / set: 「.」区切りの場所（例 stage.score。配列は 0 始まりの添字）。省くと state 全体"),
                  P("value", "any", false, nullptr, nullptr, nullptr, nullptr, "set: 入れる値（数値・文字列・真偽・オブジェクト・配列。path なしのときはオブジェクト）")};
    m.next     = {{"play", "get / set は Play 中だけ"}};
    m.examples = {{"{\"op\":\"get\"}", "game.state 全体を JSON で取る"},
                  {"{\"op\":\"set\",\"path\":\"stage.score\",\"value\":1200}", "game.state.stage.score に 1200 を入れる"}};
    app.McpDefine("game_state", McpMeta(m), MCP_REG_HANDLER
        {
            const std::string op = params.value("op", std::string("get"));
            auto& se = *app.m_scriptEngine;
            if (op == "list_slots")
            {
                const auto slots = se.ListGameStateSlots();
                resp["ok"] = true;
                resp["result"] = {{"slots", slots}, {"count", slots.size()}};
                return;
            }
            if (op != "get" && op != "set")
                throw McpError(McpErr::InvalidParam, "op は get / set / list_slots", "例: op:\"get\"");
            if (app.m_engineMode != Application::EngineMode::Playing)
                throw McpError(McpErr::ModeConflict, "game.state は Play 中だけ使えます", "dx12_play で Play を始めてから呼ぶ");

            std::string text, err;
            if (!se.GameStateJsonText(text, err))
                throw McpError(McpErr::InvalidParam, err, "game.state に関数や Entity を入れていないか確認する");
            json state = json::parse(text, nullptr, false);
            if (state.is_discarded()) state = json::object();
            const std::vector<std::string> keys = SplitPath(params.value("path", std::string()));

            if (op == "get")
            {
                const json* v = Walk(state, keys);
                if (!v)
                    throw McpError(McpErr::NotFound, "game.state にその場所がありません", "path を確かめる（op:\"get\" で全体を見る）");
                resp["ok"] = true;
                resp["result"] = {{"value", *v}};
                return;
            }

            // set
            if (!params.contains("value"))
                throw McpError(McpErr::InvalidParam, "value が必要です", "例: {op:\"set\", path:\"score\", value:10}");
            const json value = params["value"];
            if (keys.empty())
            {
                if (!value.is_object())
                    throw McpError(McpErr::InvalidParam, "path を省くときの value はオブジェクトにしてください", "例: value:{\"score\":0}");
                state = value;
            }
            else
            {
                json* cur = &state;
                for (size_t i = 0; i + 1 < keys.size(); ++i)
                {
                    if (!cur->is_object())
                        throw McpError(McpErr::InvalidParam, "途中の \"" + (i == 0 ? std::string("game.state") : keys[i - 1]) + "\" がオブジェクトではありません", "path を確かめる");
                    cur = &(*cur)[keys[i]];
                    if (cur->is_null()) *cur = json::object();
                }
                if (!cur->is_object())
                    throw McpError(McpErr::InvalidParam, "書き込み先の親がオブジェクトではありません", "path を確かめる");
                (*cur)[keys.back()] = value;
            }
            if (!se.SetGameStateJsonText(state.dump(), err))
                throw McpError(McpErr::InvalidParam, err, "value を確かめる");
            resp["ok"] = true;
            resp["result"] = {{"set", true}, {"path", params.value("path", std::string())}};
        });
}

} // namespace dx12e
