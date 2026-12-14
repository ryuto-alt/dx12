// ScriptEngine::RegisterEventsBinding — ScriptEngine.cpp から移した Lua バインドの一部(中身は元のまま)。共有物は ScriptEngineBindCommon.h。
#include "scripting/ScriptEngineBindCommon.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/NetworkIdentity.h"

namespace dx12e
{

// events グローバルを C++ EventBus への薄いバインドとして登録する。
//   events:on(name, fn)     → EventBus::On で購読。fn は EngineEvent を Lua テーブルへ
//                              変換した data を 1 引数で受け取る（旧 events:emit(name, data) 互換）。
//                              戻り値は購読ID。events:off(id) で個別解除に使う。
//   events:off(id)          → EventBus::Off。on が返したIDの購読だけを解除（clear と違い全消去しない）。
//   events:emit(name, data) → EventBus::Emit で即時発火。data は { key=val,... }（num/str/bool）。
//   events:clear()          → EventBus::Clear。
// m_eventBus は実行時に参照する（バインド登録時は null でも安全。WireScriptCallbacks 後に有効化）。
// ラムダは this をキャプチャ。ScriptEngine は lua_State より長命なので lifetime 安全。
void ScriptEngine::RegisterEventsBinding()
{
    auto& lua = *m_lua;

    sol::table ev = lua.create_named_table("events");

    // emit の Entity / 浅いテーブル（E-12）の運び屋。emit は同期なので、ハンドラが走る間だけここに積む。
    // EngineEvent の data には積んだ位置だけを "__extra" として持たせる（EngineEvent は C++ の他の用途でも使うので触らない）。
    auto extras = std::make_shared<std::vector<payload::Value>>();
    static constexpr const char* kExtraKey = "__extra";

    // EngineEvent → Lua table 変換（source/other と data の各キー値を詰める）。
    // source / other は従来の数値 id に加えて、Entity の sourceEntity / otherEntity も入れる。
    auto evToTable = [this, extras](sol::state_view L, const EngineEvent& e) -> sol::table {
        sol::table t = L.create_table();
        entt::registry* reg = m_scene ? &m_scene->GetRegistry() : nullptr;
        const payload::Value* ex = nullptr;
        for (const auto& kv : e.data)
        {
            if (kv.key == kExtraKey)
            {
                if (const double* d = std::get_if<double>(&kv.val))
                {
                    const std::size_t i = static_cast<std::size_t>(*d);
                    if (i < extras->size()) ex = &(*extras)[i];
                }
                continue;
            }
            std::visit([&](const auto& val) { t.set(kv.key, val); }, kv.val);
        }
        // Entity と（コピーした）浅いテーブル。受け取るたびに新しく作る（受け手どうしで書き換えが見えない）
        if (ex)
            for (const payload::Entry& en : ex->table)
            {
                sol::object v = payload::Push(L, en.val, reg);
                if (en.isInt) t[en.n] = v; else t[en.s] = v;
            }
        if (e.source != entt::null)
        {
            t["source"] = static_cast<std::uint32_t>(entt::to_integral(e.source));
            if (reg) t["sourceEntity"] = Entity(e.source, reg);
        }
        if (e.other != entt::null)
        {
            t["other"] = static_cast<std::uint32_t>(entt::to_integral(e.other));
            if (reg) t["otherEntity"] = Entity(e.other, reg);
        }
        return t;
    };

    // ── 所有者（E-03）: コンポーネントの Lua が走っている間 m_currentOwner がそのエンティティ。
    //    prelude の time.after / every / task.spawn が __owner() で所有者を記録し、tick で __owner_state() を見る。
    // ★内部関数（prelude だけが使う）なので set_function ではなく set で登録する。
    //   set_function("名") は公開 API として describe_lua_api / 型定義の検査対象になる。
    lua.set("__owner", [this]() -> sol::optional<std::uint32_t> {
        if (m_currentOwner == entt::null) return sol::nullopt;
        m_ownerUsed = true;
        OwnedFor(m_currentOwner);   // 購読が 0 件でも記録を作り、env を控える（LuaScript の差し替えで旧 env のタイマー・タスクも解除するため）
        return static_cast<std::uint32_t>(entt::to_integral(m_currentOwner));
    });
    // コルーチン / タイマーのコールバックを走らせる間だけ所有者を差し替える（戻り値は直前の所有者。nil = なし）
    lua.set("__owner_swap", [this](sol::optional<std::uint32_t> next) -> sol::optional<std::uint32_t> {
        const entt::entity prev = m_currentOwner;
        m_currentOwner = next ? static_cast<entt::entity>(*next) : entt::null;
        if (prev == entt::null) return sol::nullopt;
        return static_cast<std::uint32_t>(entt::to_integral(prev));
    });
    // 0=動いてよい / 1=止める（コンポーネントが無効）/ 2=所有者が消えた（所有物を捨てる）
    lua.set("__owner_state", [this](std::uint32_t id) -> int {
        if (!m_scene) return 0;
        auto& reg = m_scene->GetRegistry();
        const entt::entity e = static_cast<entt::entity>(id);
        if (!reg.valid(e) || !reg.all_of<LuaScript>(e)) return 2;
        if (!reg.get<LuaScript>(e).enabled || eflags::IsDisabled(reg, e)) return 1;
        return 0;
    });

    // ── エラーの出どころ（E-10）: prelude の task / time が使う内部関数 ──
    //    __traceback(msg) … xpcall のメッセージハンドラ。エラーの起きた場所で traceback をつける（debug ライブラリは廃止済みなので C API で作る）
    //    __co_traceback(co, msg) … エラーで死んだコルーチンの traceback（coroutine.resume は traceback を返さない）
    //    __script_error(kind, msg, owner) … 所有者のスクリプト名つきでログし、MCP の get_script_errors に残す
    lua.set("__traceback", [](sol::this_state ts, sol::object msg) -> std::string {
        lua_State* L = ts;
        std::string m;
        if (msg.is<std::string>()) m = msg.as<std::string>();
        else { sol::function tostr = sol::state_view(L)["tostring"]; m = tostr(msg); }
        luaL_traceback(L, L, m.c_str(), 1);
        std::string r = lua_tostring(L, -1) ? lua_tostring(L, -1) : "";
        lua_pop(L, 1);
        return r;
    });
    lua.set("__co_traceback", [](sol::this_state ts, sol::thread co, const std::string& msg) -> std::string {
        lua_State* L = ts;
        luaL_traceback(L, co.thread_state(), msg.c_str(), 0);
        std::string r = lua_tostring(L, -1) ? lua_tostring(L, -1) : "";
        lua_pop(L, 1);
        return r;
    });
    lua.set("__script_error", [this](const std::string& kind, const std::string& msg, sol::optional<std::uint32_t> owner) {
        ReportAsyncError(kind.c_str(), owner ? static_cast<entt::entity>(*owner) : entt::null, msg);
    });

    // on(name, fn [, {global=true}]) → 購読IDを返す。events:off(id) で個別解除できる（0 は無効ID）。
    // コンポーネントの中で呼ぶと、そのコンポーネントの購読になる（削除・リロード・Play 停止で自動解除）。
    // game.lua から呼ぶか opts.global=true なら所有者なし（従来どおり Play 停止まで残る）。
    ev.set_function("on", [this, evToTable](sol::object /*self*/,
                                            const std::string& name,
                                            sol::function fn,
                                            sol::optional<sol::table> opts) -> std::uint32_t {
        if (!m_eventBus)
        {
            // EventBus は Play 中のみ有効（WireScriptCallbacks 後に注入される）。
            // エディタ停止中に events:on を呼んでも購読は登録されない。
            // OnStart() 内で登録すること。この警告は実行中に1回だけ出る。
            static bool s_warned = false;
            if (!s_warned)
            {
                s_warned = true;
                Logger::Warn("events:on を呼びましたが EventBus が利用できません"
                             "（events:on/emit は Playing 中のみ有効。OnStart() 内で登録してください）");
            }
            return 0;
        }
        sol::main_function mfn = fn;   // GC 寿命を確実に保持
        entt::entity owner = m_currentOwner;
        if (opts)
        {
            sol::object g = (*opts)["global"];
            if (g.is<bool>() && g.as<bool>()) owner = entt::null;
        }
        const std::uint32_t subId = m_eventBus->On(name, [this, mfn, evToTable, owner](const EngineEvent& e) mutable {
            sol::protected_function pf = mfn;
            if (!pf.valid()) return;
            const std::string budgetLabel = "events:" + e.name;
            // 処理時間の集計は購読したスクリプトの名前で出す（所有者なし = game.lua は "events:名前"）
            std::string profName;
            if (owner != entt::null && m_scene)
            {
                auto& reg = m_scene->GetRegistry();
                if (reg.valid(owner))
                    if (const auto* ols = reg.try_get<LuaScript>(owner)) profName = ols->scriptPath;
            }
            // 所有者のない（game.lua / global の）ハンドラは、動的なイベント名ごとに項目を増やさず "events:*" にまとめる
            if (profName.empty()) profName = "events:*";
            scriptbudget::Guard budget(m_lua->lua_state(), &budgetLabel, "event", &profName);
            // ハンドラの中で張った購読・タイマーは、このハンドラの所有者のもの（emit した側のものにしない）
            OwnerScope scope(m_currentOwner, owner);
            auto r = pf(evToTable(sol::state_view(*m_lua), e));
            if (!r.valid())
            {
                sol::error err = r;
                ReportAsyncError("event", owner, std::string("イベント「") + e.name + "」のハンドラ: " + err.what());
            }
        });
        if (owner != entt::null && subId != 0)
        {
            OwnedFor(owner).ids.push_back(subId);
        }
        return subId;
    });

    // off(id) → on が返した購読IDを個別解除（clear と違い全消去しない）。
    ev.set_function("off", [this](sol::object /*self*/, std::uint32_t id) {
        if (m_eventBus) m_eventBus->Off(id);
        if (m_currentOwner != entt::null)
        {
            auto it = m_ownedSubs.find(static_cast<std::uint32_t>(entt::to_integral(m_currentOwner)));
            if (it != m_ownedSubs.end())
                it->second.ids.erase(std::remove(it->second.ids.begin(), it->second.ids.end(), id), it->second.ids.end());
        }
    });

    // emit(name, data?) … data の値は数値 / 真偽 / 文字列に加えて Entity・Vec3・浅いテーブル（コピーして渡す）。
    //   data.source / data.other に Entity を入れると、C++ 側の発火と同じく source / other（数値 id）+ sourceEntity / otherEntity になる。
    ev.set_function("emit", [this, extras](sol::object /*self*/, const std::string& name,
                                           sol::optional<sol::table> data) {
        if (!m_eventBus) return;
        EngineEvent e;
        e.name = name;
        payload::Value ex;
        ex.kind = payload::Value::Kind::Table;
        if (data.has_value())
        {
            for (const auto& kv : *data)
            {
                if (!kv.first.is<std::string>()) continue;
                std::string key = kv.first.as<std::string>();
                if (key == kExtraKey) continue;   // 予約キー（運び屋の番号）。利用者のデータに現れても無視する
                const sol::object& v = kv.second;
                if      (v.is<bool>())        e.set(key, v.as<bool>());
                else if (v.is<double>())      e.set(key, v.as<double>());
                else if (v.is<std::string>()) e.set(key, v.as<std::string>());
                else if (v.is<Entity>() && (key == "source" || key == "other"))
                {
                    (key == "source" ? e.source : e.other) = v.as<Entity>().GetHandle();
                }
                else
                {
                    payload::Entry en;
                    en.s = key;
                    std::string why;
                    if (payload::Capture(v, en.val, why))
                        ex.table.push_back(std::move(en));
                    static std::set<std::string> warned;   // 毎フレーム撃つ emit でログを埋めない
                    if (!why.empty() && warned.insert(name + "." + key).second)
                        Logger::Warn("events:emit(\"{}\") の data.{}: {}", name, key, why);
                }
            }
        }
        const bool hasExtra = !ex.table.empty();
        if (hasExtra)
        {
            extras->push_back(std::move(ex));
            e.set(kExtraKey, static_cast<double>(extras->size() - 1));
        }
        m_eventBus->Emit(e);
        if (hasExtra) extras->pop_back();
    });

    ev.set_function("clear", [this](sol::object /*self*/) {
        if (m_eventBus) m_eventBus->Clear();
    });
}

void ScriptEngine::RegisterNetworkBindings()
{
    auto& lua = *m_lua;
    sol::table net = lua.create_named_table("net");

    // port/ip 省略時は NetworkConfig の既定値を使う。net が未注入(エディタ等)ならエラー文字列を返す。
    // ---- net.udpOpen(port): 127.0.0.1 専用 UDP（ファイル IPC の代わり）。Shutdown / GC で必ず閉じる ----
    lua.new_usertype<ScriptUdpSocket>("UdpSocket", sol::no_constructor,
        "recv", [](ScriptUdpSocket& u, sol::this_state ts) -> sol::object {
            std::string s;
            if (!u.Recv(s)) return sol::make_object(ts, sol::lua_nil);
            return sol::make_object(ts, s);
        },
        "recvLatest", [](ScriptUdpSocket& u, sol::this_state ts) -> sol::object {
            std::string s;
            if (!u.RecvLatest(s)) return sol::make_object(ts, sol::lua_nil);
            return sol::make_object(ts, s);
        },
        "send",  [](ScriptUdpSocket& u, int port, const std::string& text) { return u.Send(port, text); },
        "close", [](ScriptUdpSocket& u) { u.Close(); });
    // net.udpOpen(port) でも net:udpOpen(port) でも呼べる（先頭が数値ならそれが port）
    net.set_function("udpOpen", [this](sol::object a, sol::optional<int> b, sol::this_state ts)
        -> std::tuple<sol::object, sol::object> {
        const int port = b ? *b : (a.is<int>() ? a.as<int>() : 0);
        std::string err;
        auto sock = ScriptUdpSocket::Open(port, err);
        if (!sock) return { sol::make_object(ts, sol::lua_nil), sol::make_object(ts, err) };
        std::erase_if(m_udpSockets, [](const std::weak_ptr<ScriptUdpSocket>& w) { return w.expired(); });
        m_udpSockets.push_back(sock);
        return { sol::make_object(ts, sock), sol::make_object(ts, sol::lua_nil) };
    });

    net.set_function("host", [this](sol::object /*self*/, sol::optional<int> port) -> std::string {
        if (!m_network) return "network system unavailable";
        u16 p = port.has_value() ? static_cast<u16>(*port) : m_network->Config().defaultPort;
        std::string err;
        if (!m_network->Host(p, m_network->Config().maxPlayers, err)) return err;
        return "";
    });

    net.set_function("join", [this](sol::object /*self*/, const std::string& ip,
                                     sol::optional<int> port) -> std::string {
        if (!m_network) return "network system unavailable";
        u16 p = port.has_value() ? static_cast<u16>(*port) : m_network->Config().defaultPort;
        std::string err;
        if (!m_network->Join(ip, p, err)) return err;
        return "";
    });

    net.set_function("disconnect", [this](sol::object /*self*/) {
        if (m_network) m_network->Disconnect();
    });

    net.set_function("isServer",    [this](sol::object /*self*/) { return m_network && m_network->IsServer(); });
    net.set_function("isClient",    [this](sol::object /*self*/) { return m_network && m_network->IsClient(); });
    net.set_function("isConnected", [this](sol::object /*self*/) { return m_network && m_network->IsConnected(); });
    net.set_function("localClientId", [this](sol::object /*self*/) -> int {
        return m_network ? static_cast<int>(m_network->LocalClientId()) : 0;
    });

    net.set_function("players", [this](sol::object /*self*/) -> sol::table {
        sol::table out = m_lua->create_table();
        if (!m_network) return out;
        int i = 1;
        for (const auto& p : m_network->Players())
        {
            sol::table row = m_lua->create_table();
            row["id"]  = static_cast<int>(p.id);
            row["rtt"] = static_cast<int>(p.rttMs);
            row["bytesSent"] = static_cast<double>(p.bytesSent);
            row["bytesReceived"] = static_cast<double>(p.bytesReceived);
            out[i++] = row;
        }
        return out;
    });

    // クライアント専用。毎フレーム呼ぶ想定(呼ばなかったフレームは前回値が送られ続ける)。
    // t = { moveX=, moveZ=, aimYaw=, aimPitch=, buttons=, jump= }(全省略可、既定0/false)。
    net.set_function("setInput", [this](sol::object /*self*/, sol::table t) {
        if (!m_network) return;
        NetworkSystem::InputCommand cmd;
        cmd.moveVelX  = t.get_or("moveX", 0.0f);
        cmd.moveVelZ  = t.get_or("moveZ", 0.0f);
        cmd.aimYaw    = t.get_or("aimYaw", 0.0f);
        cmd.aimPitch  = t.get_or("aimPitch", 0.0f);
        cmd.buttons   = static_cast<u32>(t.get_or("buttons", 0));
        cmd.jump      = t.get_or("jump", false);
        m_network->SetLocalInput(cmd);
    });

    // サーバー専用。entity の NetworkIdentity._owner の最新入力を返す
    // (owner未接続/入力未受信なら全部ゼロのテーブル)。
    net.set_function("getInput", [this](sol::object /*self*/, Entity& e) -> sol::table {
        sol::table out = m_lua->create_table();
        out["moveX"] = 0.0f; out["moveZ"] = 0.0f;
        out["aimYaw"] = 0.0f; out["aimPitch"] = 0.0f;
        out["buttons"] = 0; out["jump"] = false;
        if (!m_network || !e.IsValid() || !e.HasComponent<NetworkIdentity>()) return out;

        const auto cmd = m_network->GetLatestInput(e.GetComponent<NetworkIdentity>()._owner);
        out["moveX"] = cmd.moveVelX;   out["moveZ"] = cmd.moveVelZ;
        out["aimYaw"] = cmd.aimYaw;    out["aimPitch"] = cmd.aimPitch;
        out["buttons"] = static_cast<int>(cmd.buttons);
        out["jump"] = cmd.jump;
        return out;
    });

    // サーバー専用。実際の生成はフレーム境界(InstantiatePrefabがcmdListを要るため)。
    // 戻り値: netId(int, 失敗時0), err(string)。生成完了は net.spawned イベントで分かる。
    net.set_function("spawn", [this](sol::object /*self*/, const std::string& prefabPath,
                                       f32 x, f32 y, f32 z, sol::optional<int> owner) -> std::tuple<int, std::string> {
        if (!m_network) return { 0, "network system unavailable" };
        const ClientId ownerId = owner.has_value() ? static_cast<ClientId>(*owner) : kServerClientId;
        std::string err;
        NetId id = m_network->RequestSpawn(prefabPath, x, y, z, ownerId, err);
        return { static_cast<int>(id), err };
    });

    // サーバー専用。破棄は即時(cmdList不要)。
    net.set_function("despawn", [this](sol::object /*self*/, Entity& e) -> std::string {
        if (!m_network) return "network system unavailable";
        if (!e.IsValid() || !e.HasComponent<NetworkIdentity>())
            return "entity has no NetworkIdentity";
        const NetId id = e.GetComponent<NetworkIdentity>()._netId;
        std::string err;
        m_network->RequestDespawn(id, m_scene->GetRegistry(), err);
        return err;
    });

    // netId からエンティティを引く(スポーン完了後のnet.spawnedハンドラ等から使う想定)。
    // 見つからなければ IsValid()==false の Entity を返す。
    net.set_function("findByNetId", [this](sol::object /*self*/, int netId) -> Entity {
        entt::entity e = m_network ? m_network->FindEntityByNetId(static_cast<NetId>(netId)) : entt::null;
        return Entity(e, &m_scene->GetRegistry());
    });

    // RPC: 引数は number/string/boolean/Vec3 のみ対応(テーブルや関数は不可)。
    auto toRpcArgs = [](sol::variadic_args va) -> RpcArgs {
        RpcArgs args;
        for (auto v : va)
        {
            sol::object o = v;
            if      (!o.valid() || o.is<sol::nil_t>()) args.push_back(RpcValue{});
            else if (o.is<bool>())                     args.push_back(RpcValue::MakeBool(o.as<bool>()));
            else if (o.is<double>())                   args.push_back(RpcValue::MakeNumber(o.as<double>()));
            else if (o.is<DirectX::XMFLOAT3>())         args.push_back(RpcValue::MakeVec3(o.as<DirectX::XMFLOAT3>()));
            else if (o.is<std::string>())               args.push_back(RpcValue::MakeString(o.as<std::string>()));
            else args.push_back(RpcValue{});   // 未対応型はnil扱い(警告なし、シンプルさ優先)
        }
        return args;
    };
    auto fromRpcArgs = [](sol::state& lua, const RpcArgs& args) -> std::vector<sol::object> {
        std::vector<sol::object> out;
        out.reserve(args.size());
        for (const auto& a : args)
        {
            switch (a.type)
            {
            case RpcValue::Type::Bool:   out.push_back(sol::make_object(lua, a.b)); break;
            case RpcValue::Type::Number: out.push_back(sol::make_object(lua, a.num)); break;
            case RpcValue::Type::String: out.push_back(sol::make_object(lua, a.str)); break;
            case RpcValue::Type::Vec3:   out.push_back(sol::make_object(lua, a.vec)); break;
            case RpcValue::Type::Nil:
            default:                     out.push_back(sol::make_object(lua, sol::nil)); break;
            }
        }
        return out;
    };

    net.set_function("rpc", [this, toRpcArgs](sol::object /*self*/, const std::string& name,
                                                sol::variadic_args va) -> std::string {
        if (!m_network) return "network system unavailable";
        std::string err;
        m_network->SendRpcToServer(name, toRpcArgs(va), err);
        return err;
    });

    net.set_function("rpcAll", [this, toRpcArgs](sol::object /*self*/, const std::string& name,
                                                   sol::variadic_args va) -> std::string {
        if (!m_network) return "network system unavailable";
        std::string err;
        m_network->SendRpcToAll(name, toRpcArgs(va), err);
        return err;
    });

    net.set_function("rpcClient", [this, toRpcArgs](sol::object /*self*/, int clientId, const std::string& name,
                                                      sol::variadic_args va) -> std::string {
        if (!m_network) return "network system unavailable";
        std::string err;
        m_network->SendRpcToClient(static_cast<ClientId>(clientId), name, toRpcArgs(va), err);
        return err;
    });

    net.set_function("onRpc", [this, fromRpcArgs](sol::object /*self*/, const std::string& name, sol::function fn) {
        if (!m_network) return;
        sol::main_function mfn = fn;   // GC 寿命を確実に保持(events:on と同じ流儀)
        m_network->SetRpcHandler(name, [this, mfn, fromRpcArgs, name](ClientId sender, const RpcArgs& args) mutable {
            sol::protected_function pf = mfn;
            if (!pf.valid()) return;
            std::vector<sol::object> luaArgs;
            luaArgs.push_back(sol::make_object(*m_lua, static_cast<int>(sender)));
            for (auto& a : fromRpcArgs(*m_lua, args)) luaArgs.push_back(a);
            const std::string budgetLabel = "RPC: " + name;   // 相手が送ってくる RPC のハンドラが戻らなくても固まらない
            scriptbudget::Guard budget(m_lua->lua_state(), &budgetLabel, "rpc");
            auto r = pf(sol::as_args(luaArgs));
            if (!r.valid())
            {
                sol::error err = r;
                Logger::Warn("RPCハンドラでエラー（{}）: {}", name, err.what());
            }
        });
    });
}

} // namespace dx12e
