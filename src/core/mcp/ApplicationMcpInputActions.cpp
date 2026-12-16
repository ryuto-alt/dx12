// ===========================================================================
// MCP: 入力アクション（レーン I）
//   input_actions … アクション（割り当て / 軸アクション）の list / set / remove。変更したら input_bindings.json へ保存する。
//   dryRun:true で保存も適用もせず、変更前後だけ返す。Undo は無い（プロジェクト設定と同じ扱い。before を返すので呼ぶ側が戻せる）。
// 型・Lua・ドキュメントの正は docs/SCRIPTING.md「入力アクション」。
// ===========================================================================
#include <algorithm>

#include "core/ApplicationInternal.h"
#include "core/mcp/McpRegistrar.h"
#include "core/mcp/McpManifestBuild.h"
#include "core/sub/PlayState.h"
#include "engine/input/ActionBindingsIO.h"

namespace dx12e
{
using namespace appdetail;
using namespace mcpdata;   // P(...)

namespace
{
using nlohmann::json;

json BindingJson(const ActionMap::Binding& b, std::size_t index)
{
    json j = {{"index", index}, {"bind", b.key >= kHwKeyBase ? std::string("HW") : inputbind::FormatBinding(b.key)},
              {"glyph", inputbind::GlyphLabel(b.key)}, {"c", json::array({b.c.x, b.c.y, b.c.z})}};
    if (const auto d = inputbind::DeviceOfKey(b.key)) j["device"] = inputbind::DeviceName(*d);
    if (inputbind::IsPadAxisKey(b.key)) j["threshold"] = b.thr;
    return j;
}

json SnapshotJson(const ActionMap& map, const std::string& only)
{
    json actions = json::object();
    std::vector<std::string> names;
    for (const auto& kv : map.Bindings()) if (only.empty() || kv.first == only) names.push_back(kv.first);
    std::sort(names.begin(), names.end());
    for (const std::string& n : names)
    {
        json arr = json::array();
        const auto& list = map.Bindings().at(n);
        for (std::size_t i = 0; i < list.size(); ++i) arr.push_back(BindingJson(list[i], i));
        actions[n] = std::move(arr);
    }
    json axes = json::object();
    for (const auto& kv : map.Axes())
        if (only.empty() || kv.first == only) axes[kv.first] = actionio::AxisToJson(kv.second);
    return json{{"actions", actions}, {"axes", axes}};
}

// 1 つの割り当て（"PAD_A" か {bind, threshold, c}）を読む。読めなければ throw。
ActionMap::Binding BindingFromParam(const json& v, const char* what)
{
    ActionMap::Binding b{};
    b.c = DirectX::XMFLOAT3{1.0f, 0.0f, 0.0f};
    std::string name;
    if (v.is_string()) name = v.get<std::string>();
    else if (v.is_object() && v.contains("bind") && v["bind"].is_string())
    {
        name = v["bind"].get<std::string>();
        if (v.contains("threshold") && v["threshold"].is_number()) b.thr = v["threshold"].get<float>();
        if (v.contains("c") && v["c"].is_array() && v["c"].size() == 3)
            b.c = {v["c"][0].get<float>(), v["c"][1].get<float>(), v["c"][2].get<float>()};
    }
    else throw McpError(McpErr::InvalidParam, std::string(what) + ": 割り当ては名前（\"PAD_A\"）か {bind, threshold, c}",
                        "例: \"KEY_SPACE\" / \"MOUSE_LEFT\" / \"PAD_A\" / \"PAD_LX+\"");
    const auto k = inputbind::ParseBinding(name);
    if (!k)
        throw McpError(McpErr::InvalidParam, std::string(what) + ": 未知の割り当て名 \"" + name + "\"",
                       "KEY_A..KEY_Z / KEY_0..KEY_9 / KEY_SPACE / KEY_SHIFT / KEY_F1.. / MOUSE_LEFT|RIGHT|MIDDLE / PAD_A,B,X,Y,LB,RB,START,BACK,LSTICK,RSTICK,DPAD_UP.. / PAD_LX+,PAD_LX-,PAD_LY+.. / PAD_LT,PAD_RT");
    b.key = *k;
    return b;
}
} // namespace

void McpRegistrar::RegisterInputActions(Application& app, McpContext& ctx)
{
    (void)ctx;
    McpMeta m;
    m.summary  = "入力アクション（割り当て: キー / マウス / パッドのボタン / パッドの軸の方向、軸アクション）の取得・変更。"
                 "op=list: 全アクション（または action 1 つ）を返す。op=set: action の割り当てを bindings（名前の配列）で置き換える（append:true で足す）。"
                 "axis を渡すと軸アクション（{neg:[...], pos:[...], axis:\"PAD_LX\", deadzone:0.2}）を定義する。op=remove: action（index 0 始まりで 1 件だけ）を外す。"
                 "変更は input_bindings.json へ保存される。dryRun:true で保存せず前後だけ返す";
    m.keywords = "input actions bindings rebind keybind gamepad pad axis key mouse 入力 アクション 割り当て キー パッド 軸 リバインド";
    m.category = "input"; m.group = "input"; m.target = "input_actions";
    m.effect = McpEffect::WriteFile; m.mode = "any"; m.timeoutMs = 10000; m.dryRun = "native";
    m.params = {
        P("op", "enum", false, "list|set|remove", nullptr, nullptr, "\"list\"", "list=読む / set=変更して保存 / remove=外して保存"),
        P("action", "string", false, nullptr, nullptr, nullptr, nullptr, "アクション名（list は省略で全部）"),
        P("bindings", "array", false, nullptr, nullptr, nullptr, nullptr, "set: 割り当て。[\"KEY_SPACE\",\"PAD_A\",{\"bind\":\"PAD_RT\",\"threshold\":0.3}]"),
        P("append", "bool", false, nullptr, nullptr, nullptr, "false", "set: 既存の割り当てを残して足す"),
        P("axis", "object", false, nullptr, nullptr, nullptr, nullptr, "set: 軸アクションの定義 {neg:[..], pos:[..], axis:\"PAD_LX\", deadzone:0.2}（action が軸の名前になる）"),
        P("index", "int", false, nullptr, "0", nullptr, nullptr, "remove: 外す割り当ての番号（0 始まり。list の index）。省略で action ごと外す"),
        P("dryRun", "bool", false, nullptr, nullptr, nullptr, "false", "保存せず、変更前後だけ返す"),
    };
    m.next = {{"input_actions", "list で結果を確かめる"}};
    m.examples = {{"{\"op\":\"set\",\"action\":\"jump\",\"bindings\":[\"KEY_SPACE\",\"PAD_A\"]}", "jump をキーボードとパッドの両方に割り当てる"},
                  {"{\"op\":\"set\",\"action\":\"move.x\",\"axis\":{\"neg\":[\"KEY_A\"],\"pos\":[\"KEY_D\"],\"axis\":\"PAD_LX\"}}", "左右の軸アクション"}};
    app.McpDefine("input_actions", McpMeta(m), MCP_REG_HANDLER
        {
            ActionMap& map = app.Sub<PlayState>().actionMap;
            const std::string op = params.value("op", std::string("list"));
            const std::string action = params.value("action", std::string());
            if (op == "list")
            {
                if (!action.empty() && !map.HasAction(action) && !map.HasAxis(action))
                    throw McpError(McpErr::NotFound, "アクション \"" + action + "\" はありません", "op:list（action なし）で名前を見る");
                resp["ok"] = true;
                resp["result"] = SnapshotJson(map, action);
                return;
            }
            if (op != "set" && op != "remove") throw McpError(McpErr::InvalidParam, "op が不明: " + op, "list / set / remove");
            if (action.empty()) throw McpError(McpErr::InvalidParam, "action が要ります", "例: action:\"jump\"");

            const bool dry = params.value("dryRun", false);
            // 変更は複製の上で試し、通ったら本物へ入れる（途中で throw しても半端に残さない）
            ActionMap next = map;
            const json before = SnapshotJson(map, action);
            if (op == "remove")
            {
                if (!map.HasAction(action) && !map.HasAxis(action))
                    throw McpError(McpErr::NotFound, "アクション \"" + action + "\" はありません", "op:list で名前を見る");
                if (params.contains("index"))
                {
                    const int idx = params.value("index", -1);
                    if (idx < 0 || !next.RemoveAt(action, static_cast<std::size_t>(idx)))
                        throw McpError(McpErr::InvalidParam, "index が範囲外: " + std::to_string(idx), "op:list の index（0 始まり）");
                }
                else next.ClearAction(action);
            }
            else
            {
                const bool hasAxis = params.contains("axis");
                if (!hasAxis && !params.contains("bindings"))
                    throw McpError(McpErr::InvalidParam, "set には bindings か axis が要ります", "例: bindings:[\"KEY_SPACE\",\"PAD_A\"]");
                if (params.contains("bindings"))
                {
                    if (!params["bindings"].is_array() || params["bindings"].empty())
                        throw McpError(McpErr::InvalidParam, "bindings は 1 つ以上の配列", "例: [\"KEY_SPACE\",\"PAD_A\"]");
                    std::vector<ActionMap::Binding> list;
                    for (const auto& v : params["bindings"]) list.push_back(BindingFromParam(v, "bindings"));
                    if (!params.value("append", false)) next.ClearBindings(action);
                    for (const auto& b : list) next.Bind(action, b.key, b.c, b.thr);
                }
                if (hasAxis)
                {
                    ActionMap::AxisDef d;
                    std::string err;
                    json a = params["axis"];
                    if (!a.is_object()) throw McpError(McpErr::InvalidParam, "axis はオブジェクト", "例: {\"neg\":[\"KEY_A\"],\"pos\":[\"KEY_D\"],\"axis\":\"PAD_LX\"}");
                    // neg / pos の名前だけの配列も読めるよう、{bind: 名前} に直す
                    for (const char* side : {"neg", "pos"})
                        if (a.contains(side) && a[side].is_array())
                            for (auto& e : a[side]) if (e.is_string()) e = json{{"bind", e.get<std::string>()}};
                    if (!actionio::AxisFromJson(a, d, &err))
                        throw McpError(McpErr::InvalidParam, "axis: " + err, "割り当ては名前（\"KEY_A\" / \"PAD_LX+\"）、axis は PAD_LX / PAD_LY / PAD_RX / PAD_RY / PAD_LT / PAD_RT");
                    next.SetAxis(action, std::move(d));
                }
            }
            const json after = SnapshotJson(next, action);
            const bool changed = before != after;
            if (!dry && changed)
            {
                map = std::move(next);
                app.SaveActionBindings();
            }
            resp["ok"] = true;
            resp["result"] = {{"action", action}, {"changed", changed}, {"dryRun", dry}, {"before", before}, {"after", after},
                              {"file", "input_bindings.json"}};
        });
}

} // namespace dx12e
