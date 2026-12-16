// ScriptEngine::RegisterBindingsGame — ScriptEngine.cpp から移した Lua バインドの一部(中身は元のまま)。共有物は ScriptEngineBindCommon.h。
#include "scripting/ScriptEngineBindCommon.h"

namespace dx12e
{

namespace
{
// actions の割り当て（binding）の読み取り。数値 / 文字列 / {x, threshold=} / それらのリスト（入れ子可）を out へ足す。
bool ParseBindingOne(const sol::object& o, float thr, std::vector<ActionMap::Binding>& out, std::string& err)
{
    ActionMap::Binding b{};
    b.c = DirectX::XMFLOAT3{1.0f, 0.0f, 0.0f};
    b.thr = thr;
    if (o.get_type() == sol::type::number)
    {
        const int v = static_cast<int>(o.as<double>());
        const bool isMask = v == 0x100 || v == 0x200 || v == 0x1000 || v == 0x2000 || v == 0x4000 || v == 0x8000;
        if (v >= 0 && v < 256) b.key = v;
        else if (isMask) b.key = inputbind::PadButtonKey(v);   // PAD_LB / PAD_RB / PAD_A / PAD_B / PAD_X / PAD_Y（XINPUT のマスク値）
        else if (inputbind::IsValidEncodedKey(v) || v >= kHwKeyBase) b.key = v;
        else { err = "割り当てとして読めない数値です: " + std::to_string(v); return false; }
    }
    else if (o.get_type() == sol::type::string)
    {
        const auto k = inputbind::ParseBinding(o.as<std::string>());
        if (!k) { err = "未知の割り当て名です: \"" + o.as<std::string>() + "\""; return false; }
        b.key = *k;
    }
    else { err = "割り当ては数値か文字列で書いてください"; return false; }
    out.push_back(b);
    return true;
}

bool ParseBindingMany(const sol::object& o, std::vector<ActionMap::Binding>& out, std::string& err)
{
    if (o.get_type() != sol::type::table) return ParseBindingOne(o, 0.5f, out, err);
    sol::table t = o.as<sol::table>();
    // raw_get（メタテーブルを通さない）で読む
    const sol::object kThr = t.raw_get<sol::object>("threshold");
    const sol::object kKey = t.raw_get<sol::object>("key");
    const sol::object kBind = t.raw_get<sol::object>("bind");
    const bool hasThr = kThr.get_type() == sol::type::number;
    if (hasThr || kKey.get_type() != sol::type::lua_nil || kBind.get_type() != sol::type::lua_nil)
    {
        sol::object first = kKey.get_type() != sol::type::lua_nil ? kKey
                          : kBind.get_type() != sol::type::lua_nil ? kBind
                          : t.raw_get<sol::object>(1);
        return ParseBindingOne(first, hasThr ? kThr.as<float>() : 0.5f, out, err);
    }
    for (int i = 1; i <= 64; ++i)   // 配列の要素（nil で終わり。上限 64）
    {
        sol::object e = t.raw_get<sol::object>(i);
        if (e.get_type() == sol::type::lua_nil) break;
        if (!ParseBindingMany(e, out, err)) return false;
    }
    return true;
}

// Lua のテーブル → 中立の OptionMap（キー = 文字列のものだけ。値は 数値 / 文字列 / 文字列の配列。それ以外は捨てる）
loading::OptionMap TableToOptionMap(const sol::table& t)
{
    loading::OptionMap m;
    for (const auto& kv : t)
    {
        if (!kv.first.is<std::string>()) continue;
        loading::OptionValue v;
        const sol::object& o = kv.second;
        if (o.is<double>() && o.get_type() == sol::type::number) { v.isNumber = true; v.number = o.as<double>(); }
        else if (o.is<std::string>() && o.get_type() == sol::type::string) v.str = o.as<std::string>();
        else if (o.get_type() == sol::type::table)
        {
            v.isList = true;
            for (const auto& e : o.as<sol::table>())
                if (e.second.get_type() == sol::type::string) v.list.push_back(e.second.as<std::string>());
        }
        else continue;
        m[kv.first.as<std::string>()] = std::move(v);
    }
    return m;
}
} // namespace

void ScriptEngine::RegisterBindingsGame()
{
    auto& lua = *m_lua;

    // loadScene / fadeToScene 等の末尾の表（{loading=, image=, transition=, tips=, caption=, minShow=}）をアプリへ渡す。表が無ければ何もしない。
    auto passLoadOptions = [this](const std::string& rel, const sol::optional<sol::table>& opts) {
        if (opts && m_loadOptionsCb) m_loadOptionsCb(rel, TableToOptionMap(*opts));
    };

    // --- Input ---
    lua.new_usertype<InputSystem>("Input",
        "isKeyDown",      &InputSystem::IsKeyDown,
        "isKeyPressed",   &InputSystem::IsKeyPressed,
        "isAsyncKeyDown", &InputSystem::IsAsyncKeyDown,
        "isMouseCaptured", &InputSystem::IsMouseCaptured,
        "setMouseCapture", &InputSystem::SetMouseCapture,
        "isRightMouseDown", &InputSystem::IsRightMouseDown,
        "getMouseDeltaX",  &InputSystem::GetMouseDeltaX,
        "getMouseDeltaY",  &InputSystem::GetMouseDeltaY,
        // --- ゲームパッド(XInput / Xbox コントローラー、pad = 0..3) ---
        "isPadConnected",      &InputSystem::IsPadConnected,
        "getConnectedPadCount", &InputSystem::GetConnectedPadCount,
        "isPadButtonDown",     &InputSystem::IsPadButtonDown,
        "isPadButtonPressed",  &InputSystem::IsPadButtonPressed,
        "isPadButtonReleased", &InputSystem::IsPadButtonReleased,
        "getPadLeftStickX",   &InputSystem::GetPadLeftStickX,
        "getPadLeftStickY",   &InputSystem::GetPadLeftStickY,
        "getPadRightStickX",  &InputSystem::GetPadRightStickX,
        "getPadRightStickY",  &InputSystem::GetPadRightStickY,
        "getPadLeftTrigger",  &InputSystem::GetPadLeftTrigger,
        "getPadRightTrigger", &InputSystem::GetPadRightTrigger,
        "setPadVibration",      &InputSystem::SetPadVibration,
        "setPadVibrationTimed", &InputSystem::SetPadVibrationTimed,
        // 最後に操作したデバイス: "keyboard"（キーボード+マウス）/ "gamepad"。切り替わると OnInputDeviceChanged(dev) が呼ばれる
        "lastDevice", [](InputSystem& in) { return std::string(inputbind::DeviceName(in.LastDevice())); },
        // --- ゲーム UI が入力を食ったか（自分の入力を止める判断用）---
        // ★HUD にボタンを 1 つ置くだけで、スティック移動がメニュー移動と二重に効き、
        //   ジャンプ(A/Space)が onClick も撃つ。エンジンは自動で抑止しない
        //   （既存プロジェクトの挙動を勝手に変えないため）ので、ゲーム側がこれで判断する。
        "isUiCapturingMouse", [this](InputSystem&) -> bool {
            return m_uiSystem && m_uiSystem->WantsMouse();
        },
        "isUiCapturingNav", [this](InputSystem&) -> bool {
            return m_uiSystem && m_uiSystem->WantsNav();
        }
    );

    // --- actions（アクションマップ）---
    // 「W キーで前進」ではなく「move アクションで前進」と書くための層。
    // キー割り当てを設定として差し替えられる＝リバインドの土台になる。
    // ★ActionMap は「キーが押されているか」を述語で受け取る設計（InputSystem 非依存）なので、
    //   ここで InputSystem を捕まえたラムダを渡す。ActionMap 側は入力の実体を知らないままでいる。
    {
        sol::table act = lua.create_named_table("actions");

        // ---- 割り当て（binding）の読み取り ----
        // binding は次のどれか:
        //   数値            KEY_* / MOUSE_* / PAD_*（ボタン）/ PAD_LX_POS などの軸の方向の定数
        //   文字列          "KEY_SPACE" "W" "MOUSE_LEFT" "PAD_A" "PAD_DPAD_UP" "PAD_LX+" "PAD_LX-" "PAD_RT"
        //   テーブル        {"PAD_LX+", threshold=0.3}（軸の方向のしきい値。既定 0.5）か、割り当てのリスト {KEY_SPACE, "PAD_A"}
        // ★数値の PAD_*（XINPUT のマスク値）は actions では「パッドのボタン」として読む（以前は範囲外で捨てていた）。
        using Binding = ActionMap::Binding;
        // 本体は無名名前空間の ParseBindingMany（再帰するので自由関数）
        auto parseMany = [](const sol::object& o, std::vector<Binding>& out, std::string& err) {
            return ParseBindingMany(o, out, err);
        };

        // bind(name, binding, [x, y, z])  x,y,z 省略時は (1,0,0)＝ボタン用。
        //   binding は上の形（数値・文字列・テーブル）。複数はリストで渡す: bind("jump", {KEY_SPACE, PAD_A, "MOUSE_RIGHT"})
        //   旧来の bind(name, KEY_W, 0, 1)（末尾の数値 = 寄与ベクトル）はそのまま動く。
        act.set_function("bind",
            [this, parseMany](sol::variadic_args va) {
                if (!m_actionMap) return;
                if (va.size() < 2 || va[0].get_type() != sol::type::string)
                    throw std::runtime_error("actions.bind(name, binding, [x, y, z]) の形で呼んでください");
                const std::string name = va[0].get<std::string>();
                // 末尾の数値（最大 3 個）は寄与ベクトル。ただし先頭の割り当て（va[1]）は数値でも割り当てとして読む。
                std::size_t end = va.size();
                float c[3] = {1.0f, 0.0f, 0.0f};
                std::size_t nc = 0;
                while (end > 2 && nc < 3 && va[end - 1].get_type() == sol::type::number) { --end; ++nc; }
                for (std::size_t i = 0; i < nc; ++i) c[i] = va[end + i].get<float>();
                if (nc > 0) { for (std::size_t i = nc; i < 3; ++i) c[i] = 0.0f; }
                std::vector<Binding> list; std::string err;
                for (std::size_t i = 1; i < end; ++i)
                    if (!parseMany(sol::object(va[i]), list, err))
                        throw std::runtime_error("actions.bind(\"" + name + "\"): " + err);
                for (const Binding& b : list)
                    m_actionMap->Bind(name, b.key, DirectX::XMFLOAT3{c[0], c[1], c[2]}, b.thr);
            });

        // bindAxis(name, {neg=binding(s), pos=binding(s), axis=PAD_LX, deadzone=0.2})  → axis(name) が -1..1
        act.set_function("bindAxis", [this, parseMany](const std::string& name, sol::table t) {
            if (!m_actionMap) return;
            ActionMap::AxisDef d;
            std::string err;
            for (const char* side : {"neg", "pos"})
            {
                sol::object o = t.raw_get<sol::object>(side);
                if (!o.valid() || o.get_type() == sol::type::lua_nil) continue;
                if (!parseMany(o, std::string(side) == "neg" ? d.neg : d.pos, err))
                    throw std::runtime_error("actions.bindAxis(\"" + name + "\", " + side + "): " + err);
            }
            sol::object ax = t.raw_get<sol::object>("axis");
            if (ax.is<double>())
            {
                const int a = static_cast<int>(ax.as<double>());
                if (a < 0 || a >= inputbind::kAxisCount)
                    throw std::runtime_error("actions.bindAxis(\"" + name + "\"): axis は PAD_LX / PAD_LY / PAD_RX / PAD_RY / PAD_LT / PAD_RT を渡してください");
                d.axis = a;
            }
            else if (ax.is<std::string>())
            {
                const auto k = inputbind::ParseBinding(ax.as<std::string>());
                if (!k || !inputbind::IsPadAxisKey(*k))
                    throw std::runtime_error("actions.bindAxis(\"" + name + "\"): 未知の軸 \"" + ax.as<std::string>() + "\"");
                d.axis = inputbind::PadAxisOf(*k);
            }
            {
                const sol::object dz = t.raw_get<sol::object>("deadzone");
                d.deadzone = dz.get_type() == sol::type::number ? dz.as<float>() : 0.2f;
            }
            m_actionMap->SetAxis(name, std::move(d));
        });

        // rebind(name, index, binding) … index は 1 始まり（actions.bindings(name) の順）。実行中の割り当て変更。
        act.set_function("rebind", [this, parseMany](const std::string& name, int index, sol::object binding) {
            if (!m_actionMap) return false;
            std::vector<Binding> list; std::string err;
            if (!parseMany(binding, list, err) || list.size() != 1)
                throw std::runtime_error("actions.rebind(\"" + name + "\"): " + (err.empty() ? std::string("割り当ては 1 つだけ渡してください") : err));
            return m_actionMap->Rebind(name, static_cast<std::size_t>(index > 0 ? index - 1 : 0xFFFFFF), list[0].key, list[0].thr);
        });

        // bindings(name) -> { "KEY_W", "PAD_LX+", ... }（割り当ての名前の一覧。設定画面の表示用）
        act.set_function("bindings", [this](sol::this_state ts, const std::string& name) {
            sol::state_view L(ts);
            sol::table out = L.create_table();
            if (!m_actionMap) return out;
            const auto it = m_actionMap->Bindings().find(name);
            if (it == m_actionMap->Bindings().end()) return out;
            int i = 1;
            for (const Binding& b : it->second)
                out[i++] = b.key >= kHwKeyBase ? std::string("HW") : inputbind::FormatBinding(b.key);
            return out;
        });

        // get(name) -> x, y, z（押されているキーの寄与を合算）
        act.set_function("get", [this](const std::string& name) {
            if (!m_actionMap || !m_input) return std::make_tuple(0.0f, 0.0f, 0.0f);
            const auto v = m_actionMap->Evaluate(name,
                [this](int k) { return ActionKeyDown(k); },
                [this](int a) { return ActionAxis(a); });
            return std::make_tuple(v.x, v.y, v.z);
        });

        // axis(name) -> -1..1（bindAxis の軸。キーの neg/pos とスティックのうち絶対値が大きい方）
        act.set_function("axis", [this](const std::string& name) {
            if (!m_actionMap || !m_input) return 0.0f;
            return m_actionMap->AxisValue(name,
                [this](int k) { return ActionKeyDown(k); },
                [this](int a) { return ActionAxis(a); });
        });

        // vector(name) -> x, y（長さは最大 1。割り当ての寄与 (x, y) と、軸アクション "<name>.x" / "<name>.y" の合成）
        act.set_function("vector", [this](const std::string& name) {
            if (!m_actionMap || !m_input) return std::make_tuple(0.0f, 0.0f);
            const auto v = m_actionMap->Vector(name,
                [this](int k) { return ActionKeyDown(k); },
                [this](int a) { return ActionAxis(a); });
            return std::make_tuple(v.x, v.y);
        });

        // glyph(name) -> 今のデバイスに合ったボタン名（"Space" / "A" / "LS Right" など。アイコンではなく名前だけ）
        act.set_function("glyph", [this](const std::string& name) -> std::string {
            if (!m_actionMap) return {};
            const inputbind::Device dev = m_input ? m_input->LastDevice() : inputbind::Device::Keyboard;
            std::vector<int> keys;
            if (const auto it = m_actionMap->Bindings().find(name); it != m_actionMap->Bindings().end())
                for (const Binding& b : it->second) keys.push_back(b.key);
            if (const auto ax = m_actionMap->Axes().find(name); ax != m_actionMap->Axes().end())
            {
                for (const Binding& b : ax->second.pos) keys.push_back(b.key);
                for (const Binding& b : ax->second.neg) keys.push_back(b.key);
                if (ax->second.axis >= 0) keys.push_back(inputbind::PadAxisKey(ax->second.axis, true));
            }
            for (int k : keys)
                if (const auto d = inputbind::DeviceOfKey(k); d && *d == dev) return inputbind::GlyphLabel(k);
            for (int k : keys)   // 今のデバイスの割り当てが無ければ、どれか 1 つ
                if (const auto d = inputbind::DeviceOfKey(k); d) return inputbind::GlyphLabel(k);
            return {};
        });

        // saveUserBindings() … いまの割り当てを %APPDATA% 側（プロジェクト定義の上書き）へ保存する。
        act.set_function("saveUserBindings", [this]() { if (m_actionSaveUserCb) m_actionSaveUserCb(); });

        // down(name) -> bool（いずれかのキーが押されている）
        act.set_function("down", [this](const std::string& name) {
            if (!m_actionMap || !m_input) return false;
            return m_actionMap->Active(name, [this](int k) { return ActionKeyDown(k); },
                                             [this](int a) { return ActionAxis(a); });
        });

        // pressed(name) -> bool（このフレームで押された。連打の判定用。軸の方向割り当てはしきい値を越えた瞬間）
        act.set_function("pressed", [this](const std::string& name) {
            if (!m_actionMap || !m_input) return false;
            return m_actionMap->Active(name, [this](int k) { return ActionKeyPressed(k); },
                                             [this](int a) { return ActionAxis(a); },
                                             [this](int a) { return ActionAxisPrev(a); });
        });

        act.set_function("clear", [this](const std::string& name) {
            if (m_actionMap) m_actionMap->ClearAction(name);
        });
        act.set_function("clearAll", [this]() { if (m_actionMap) m_actionMap->Clear(); });
        act.set_function("count", [this](const std::string& name) {
            return m_actionMap ? static_cast<int>(m_actionMap->BindingCount(name)) : 0;
        });
        // 設定画面から呼ぶ。プロジェクト直下の input_bindings.json へ書く。
        act.set_function("save", [this]() { if (m_actionSaveCb) m_actionSaveCb(); });
    }

    // --- hw（物理ハードウェア: Arduino / ESP32）---
    RegisterHardwareBindings();

    // --- Camera ---
    lua.new_usertype<Camera>("Camera",
        "moveForward",  &Camera::MoveForward,
        "moveRight",    &Camera::MoveRight,
        "moveUp",       &Camera::MoveUp,
        "rotate",       &Camera::Rotate,
        "getPosition",  &Camera::GetPosition,
        "setPosition",  &Camera::SetPosition,
        "getYaw",       &Camera::GetYaw,
        "getPitch",     &Camera::GetPitch,
        "setYaw",       &Camera::SetYaw,
        "setPitch",     &Camera::SetPitch,
        "getMoveSpeed",  &Camera::GetMoveSpeed,
        "setMoveSpeed",  &Camera::SetMoveSpeed,
        "getMouseSensitivity", &Camera::GetMouseSensitivity,
        "setMouseSensitivity", &Camera::SetMouseSensitivity,
        // ワールド座標→正規化スクリーン座標(u,v∈[0,1], 左上原点)。戻り: u, v, visible
        // スクリプトの頭上ダメージ数値などが使う。w<=0(背面)や画面外は visible=false。
        "project", [](Camera& cam, f32 x, f32 y, f32 z) {
            using namespace DirectX;
            XMVECTOR clip = XMVector4Transform(XMVectorSet(x, y, z, 1.0f), cam.GetViewProjMatrix());
            f32 w = XMVectorGetW(clip);
            if (w <= 1e-5f) return std::make_tuple(0.0f, 0.0f, false);
            f32 u = XMVectorGetX(clip) / w * 0.5f + 0.5f;
            f32 v = 0.5f - XMVectorGetY(clip) / w * 0.5f;
            bool vis = (u > -0.2f && u < 1.2f && v > -0.2f && v < 1.2f);
            return std::make_tuple(u, v, vis);
        }
    );

    // --- Audio ---
    // ★束縛の本体は ScriptAudioBindings.cpp（音の担当が他の担当とぶつからないよう分けてある）。
    RegisterAudioBindings(lua);

    // --- セーブ（save.*）---
    // ★束縛の本体は ScriptSaveBindings.cpp（セーブの担当が他の担当とぶつからないよう分けてある）。
    RegisterSaveBindings(lua, m_scene, this);

    // --- グローバル変数 ---
    lua["scene"]  = m_scene;
    lua["input"]  = m_input;
    lua["camera"] = m_camera;
    lua["audio"]  = m_audio;
    // ★ASSETS（assets の絶対パス）は Lua へ見せない。PC のユーザー名などが漏れる上、io が無いので使い道も無い。
    //   ファイルは fs.read("assets 相対パス") で読む。

    // --- キーコード定数 ---
    lua["KEY_W"]     = static_cast<int>('W');
    lua["KEY_A"]     = static_cast<int>('A');
    lua["KEY_S"]     = static_cast<int>('S');
    lua["KEY_D"]     = static_cast<int>('D');
    lua["KEY_E"]     = static_cast<int>('E');
    lua["KEY_Q"]     = static_cast<int>('Q');
    lua["KEY_SPACE"] = static_cast<int>(VK_SPACE);
    lua["KEY_SHIFT"] = static_cast<int>(VK_SHIFT);
    lua["KEY_TAB"]   = static_cast<int>(VK_TAB);
    lua["KEY_ESCAPE"] = static_cast<int>(VK_ESCAPE);
    lua["KEY_F1"]    = static_cast<int>(VK_F1);
    lua["KEY_F2"]    = static_cast<int>(VK_F2);
    lua["KEY_F3"]    = static_cast<int>(VK_F3);
    lua["KEY_RBUTTON"] = static_cast<int>(VK_RBUTTON);
    lua["KEY_UP"]    = static_cast<int>(VK_UP);
    lua["KEY_DOWN"]  = static_cast<int>(VK_DOWN);
    lua["KEY_LEFT"]  = static_cast<int>(VK_LEFT);
    lua["KEY_RIGHT"] = static_cast<int>(VK_RIGHT);
    lua["KEY_ENTER"] = static_cast<int>(VK_RETURN);

    // 全英字 KEY_A..KEY_Z / 数字 KEY_0..KEY_9 を公開（Win32 VK は ASCII 大文字/数字と一致）。
    // これで Lua から任意のキーを KEY_X のように参照できる（W/A/S/D/E/Q は上書きだが同値）。
    for (char ch = 'A'; ch <= 'Z'; ++ch)
    {
        char name[8]; std::snprintf(name, sizeof(name), "KEY_%c", ch);
        lua[name] = static_cast<int>(ch);
    }
    for (char ch = '0'; ch <= '9'; ++ch)
    {
        char name[8]; std::snprintf(name, sizeof(name), "KEY_%c", ch);
        lua[name] = static_cast<int>(ch);
    }

    // --- ゲームパッドボタン定数（isPadButtonDown/Pressed/Released に渡す。値は XINPUT_GAMEPAD_* と同一）---
    lua["PAD_DPAD_UP"]    = static_cast<int>(XINPUT_GAMEPAD_DPAD_UP);
    lua["PAD_DPAD_DOWN"]  = static_cast<int>(XINPUT_GAMEPAD_DPAD_DOWN);
    lua["PAD_DPAD_LEFT"]  = static_cast<int>(XINPUT_GAMEPAD_DPAD_LEFT);
    lua["PAD_DPAD_RIGHT"] = static_cast<int>(XINPUT_GAMEPAD_DPAD_RIGHT);
    lua["PAD_START"]      = static_cast<int>(XINPUT_GAMEPAD_START);
    lua["PAD_BACK"]       = static_cast<int>(XINPUT_GAMEPAD_BACK);
    lua["PAD_LSTICK"]     = static_cast<int>(XINPUT_GAMEPAD_LEFT_THUMB);
    lua["PAD_RSTICK"]     = static_cast<int>(XINPUT_GAMEPAD_RIGHT_THUMB);
    lua["PAD_LB"]         = static_cast<int>(XINPUT_GAMEPAD_LEFT_SHOULDER);
    lua["PAD_RB"]         = static_cast<int>(XINPUT_GAMEPAD_RIGHT_SHOULDER);
    lua["PAD_A"]          = static_cast<int>(XINPUT_GAMEPAD_A);
    lua["PAD_B"]          = static_cast<int>(XINPUT_GAMEPAD_B);
    lua["PAD_X"]          = static_cast<int>(XINPUT_GAMEPAD_X);
    lua["PAD_Y"]          = static_cast<int>(XINPUT_GAMEPAD_Y);

    // --- actions 用の定数（actions.bind / bindAxis に渡す）---
    // マウスのボタン（KEY_RBUTTON と同じ値）
    lua["MOUSE_LEFT"]   = 1;
    lua["MOUSE_RIGHT"]  = 2;
    lua["MOUSE_MIDDLE"] = 4;
    // パッドの軸の番号（bindAxis の axis=）
    lua["PAD_LX"] = static_cast<int>(inputbind::kAxisLX);
    lua["PAD_LY"] = static_cast<int>(inputbind::kAxisLY);
    lua["PAD_RX"] = static_cast<int>(inputbind::kAxisRX);
    lua["PAD_RY"] = static_cast<int>(inputbind::kAxisRY);
    lua["PAD_LT"] = static_cast<int>(inputbind::kAxisLT);
    lua["PAD_RT"] = static_cast<int>(inputbind::kAxisRT);
    // パッドの軸の方向（bind の割り当て。"PAD_LX+" の文字列でも同じ）。LT / RT は *_POS だけ
    lua["PAD_LX_POS"] = inputbind::PadAxisKey(inputbind::kAxisLX, true);  lua["PAD_LX_NEG"] = inputbind::PadAxisKey(inputbind::kAxisLX, false);
    lua["PAD_LY_POS"] = inputbind::PadAxisKey(inputbind::kAxisLY, true);  lua["PAD_LY_NEG"] = inputbind::PadAxisKey(inputbind::kAxisLY, false);
    lua["PAD_RX_POS"] = inputbind::PadAxisKey(inputbind::kAxisRX, true);  lua["PAD_RX_NEG"] = inputbind::PadAxisKey(inputbind::kAxisRX, false);
    lua["PAD_RY_POS"] = inputbind::PadAxisKey(inputbind::kAxisRY, true);  lua["PAD_RY_NEG"] = inputbind::PadAxisKey(inputbind::kAxisRY, false);
    lua["PAD_LT_POS"] = inputbind::PadAxisKey(inputbind::kAxisLT, true);
    lua["PAD_RT_POS"] = inputbind::PadAxisKey(inputbind::kAxisRT, true);

    // --- ユーティリティ / デバッグログ（エディタのコンソールパネルに出る）---
    // 任意個・任意型の引数を tostring でつないで出す（Unity の Debug.Log 相当）。
    //   log("hp:", hp)  /  logWarn("弾切れ")  /  logError("想定外:", state)
    // print() も同じ経路へ差し替え（素の print は捕捉されずどこにも出ないため）。
    auto joinArgs = [](sol::variadic_args va, sol::this_state ts) -> std::string {
        sol::state_view L(ts);
        sol::protected_function tostr = L["tostring"];
        std::string line;
        for (auto v : va)
        {
            if (!line.empty()) line += "\t";
            auto r = tostr(v);
            line += r.valid() ? r.get<std::string>() : std::string("?");
        }
        return line;
    };
    lua["log"] = [joinArgs](sol::variadic_args va, sol::this_state ts) {
        Logger::Info("[Lua] {}", joinArgs(va, ts));
    };
    lua["logWarn"] = [joinArgs](sol::variadic_args va, sol::this_state ts) {
        Logger::Warn("[Lua] {}", joinArgs(va, ts));
    };
    lua["logError"] = [joinArgs](sol::variadic_args va, sol::this_state ts) {
        Logger::Error("[Lua] {}", joinArgs(va, ts));
    };
    lua["print"] = [joinArgs](sol::variadic_args va, sol::this_state ts) {
        Logger::Info("[Lua] {}", joinArgs(va, ts));
    };

    // --- シーンをまたいで残る数値ストレージ（スコア受け渡し等）---
    lua["saveNum"] = [this](const std::string& key, double v) { m_blackboard[key] = v; };
    lua["loadNum"] = [this](const std::string& key, sol::optional<double> def) -> double {
        auto it = m_blackboard.find(key);
        return (it != m_blackboard.end()) ? it->second : def.value_or(0.0);
    };

    // --- ディスク永続の数値ストア（settings.json。音量・映像設定などの保存用）---
    lua["savePersist"] = [this](const std::string& key, double v) {
        if (m_persistSaveCb) m_persistSaveCb(key, v);
    };
    lua["loadPersist"] = [this](const std::string& key, sol::optional<double> def) -> double {
        return m_persistLoadCb ? m_persistLoadCb(key, def.value_or(0.0)) : def.value_or(0.0);
    };

    // --- 映像設定（display:*。Application が注入したコールバック経由）---
    // set 系は即適用され settings.json に保存される。ゲームモード起動時に自動適用。
    {
        auto display = lua.create_named_table("display");
        display.set_function("setVSync", [this](sol::object, bool b) {
            if (m_displayCb.setVsync) m_displayCb.setVsync(b);
        });
        display.set_function("getVSync", [this](sol::object) -> bool {
            return m_displayCb.getVsync ? m_displayCb.getVsync() : false;
        });
        display.set_function("setFpsLimit", [this](sol::object, int v) {
            if (m_displayCb.setFpsLimit) m_displayCb.setFpsLimit(v);
        });
        display.set_function("getFpsLimit", [this](sol::object) -> int {
            return m_displayCb.getFpsLimit ? m_displayCb.getFpsLimit() : 0;
        });
        display.set_function("setWindowMode", [this](sol::object, const std::string& m) {
            if (m_displayCb.setWindowMode) m_displayCb.setWindowMode(m);
        });
        display.set_function("getWindowMode", [this](sol::object) -> std::string {
            return m_displayCb.getWindowMode ? m_displayCb.getWindowMode() : "windowed";
        });
        display.set_function("setResolution", [this](sol::object, int w, int h) {
            if (m_displayCb.setResolution) m_displayCb.setResolution(w, h);
        });
        display.set_function("getResolution", [this](sol::object) -> std::tuple<int, int> {
            int w = 0, h = 0;
            if (m_displayCb.getResolution) m_displayCb.getResolution(w, h);
            return { w, h };
        });
        // 描画の内部解像度（表示の何倍か。0.25〜1.0。保存しない）。次フレームの先頭で RT を作り直す（時間履歴は捨てる）ので、頻繁には変えないこと。
        display.set_function("setRenderScale", [this](sol::object, float s) {
            if (m_displayCb.setRenderScale) m_displayCb.setRenderScale(s);
        });
        display.set_function("getRenderScale", [this](sol::object) -> float {
            return m_displayCb.getRenderScale ? m_displayCb.getRenderScale() : 1.0f;
        });
        display.set_function("getResolutions", [this](sol::object, sol::this_state ts) -> sol::table {
            sol::state_view sv(ts);
            sol::table list = sv.create_table();
            if (m_displayCb.getResolutions)
            {
                int i = 1;
                for (auto& [w, h] : m_displayCb.getResolutions())
                {
                    sol::table e = sv.create_table();
                    e["w"] = w;
                    e["h"] = h;
                    list[i++] = e;
                }
            }
            return list;
        });
    }

    // --- ゲーム制御（Application が注入したコールバック経由）---
    lua["loadScene"] = [this, passLoadOptions](const std::string& rel, sol::optional<sol::table> opts) {
        passLoadOptions(rel, opts);
        if (m_loadSceneCb) m_loadSceneCb(rel);
    };
    // シーンが参照するテクスチャ/モデルをキャッシュへ先読み(シーン切替時のカクつき対策)。
    // シーン自体は切り替えない。例: title の OnStart で preloadScene("scenes/stage_select.json")
    lua["preloadScene"] = [this](const std::string& rel) { if (m_preloadSceneCb) m_preloadSceneCb(rel); };
    // preloadScene の【非同期版】。エンジンが 1 フレーム数 ms ずつしか読まないので、
    // 読んでいる間も OnUpdate と描画が回り続ける＝ロード画面を動かしたままにできる。
    // ★同期版は「読み終わるまで戻ってこない」。重いシーンでは十数秒メッセージポンプが
    //   止まり、その間に描いた絵は 1 枚も出ない＝遊ぶ側にはハングに見える。
    // ★毎フレーム呼んでも安全（同じシーンの二重要求は Application 側で握り潰す）。
    lua["preloadSceneAsync"] = [this](const std::string& rel) {
        if (m_scenePreloadCb.begin) m_scenePreloadCb.begin(rel);
    };
    // 先読みの進み具合 0..1。要求していない / 読み終わったときは 1 が返る。
    // ★要求した直後から 0 になる（ジョブはフレーム境界で作られるが、そこは埋めてある）。
    lua["scenePreloadProgress"] = [this]() -> float {
        return m_scenePreloadCb.progress ? m_scenePreloadCb.progress() : 1.0f;
    };
    // いま読んでいるアセットの assets 相対パス（表示用）。読んでいなければ ""。
    lua["scenePreloadCurrent"] = [this]() -> std::string {
        return m_scenePreloadCb.current ? m_scenePreloadCb.current() : std::string();
    };
    // 先読み API の続き（設計書 §4.6）: 済んでいるか / 取り消し。★キャッシュは追い出さない（済みの印だけ）。
    lua["isScenePreloaded"] = [this](const std::string& rel) -> bool {
        return m_scenePreloadCb.isPreloaded ? m_scenePreloadCb.isPreloaded(rel) : false;
    };
    lua["cancelScenePreload"] = [this]() { if (m_scenePreloadCb.cancel) m_scenePreloadCb.cancel(); };
    lua["nextScene"] = [this]() { if (m_nextSceneCb) m_nextSceneCb(); };
    lua["quit"]      = [this]() { if (m_quitCb) m_quitCb(); };
    // フェード等のトランジション付きシーン切替。
    // 型の一覧は renderer/SceneTransition.h（番号）と renderer/TransitionPresets.h（ID）。
    // ★秒を省いたときの既定は kDefaultTransitionDuration = 1.0 秒。以前の 0.6 秒は
    //   「切り替わった」と認識する前に終わってしまい、演出の形も読み取れなかった。
    lua["fadeToScene"] = [this, passLoadOptions](const std::string& rel, sol::optional<float> dur, sol::optional<sol::table> opts) {
        passLoadOptions(rel, opts);
        if (m_transitionCb) m_transitionCb(rel, 0, dur.value_or(kDefaultTransitionDuration));
    };
    // エディタ（トランジション窓）で選んだ既定プリセットで切り替える。
    // type/dur を渡さない＝ -1 / 0 が「既定を使え」の合図（Application 側で解決する）。
    lua["sceneTransition"] = [this, passLoadOptions](const std::string& rel, sol::optional<float> dur, sol::optional<sol::table> opts) {
        passLoadOptions(rel, opts);
        if (m_transitionCb) m_transitionCb(rel, -1, dur.value_or(0.0f));
    };
    // type は番号でもプリセット ID の文字列でも受ける。ID の一覧は TransitionPresets.h
    // （"fade" / "flash" / "dissolve" / "mosaic" / "wipe" / "wipe_v" / "wipe_diag" /
    //   "curtain" / "slide" / "blinds" / "blinds_v" / "clock" / "spiral" / "iris" /
    //   "diamond" / "star" / "plus" / "heart" / "melt" / "shatter" / "glitch" / "hex" /
    //   "checker" / "ripple" / "flood" / "burn" / "rush" / "seek"）。
    // 番号は enum の値と直結していて覚えられないので、Lua からは ID を勧める。
    lua["transitionToScene"] = [this, passLoadOptions](const std::string& rel, sol::object type,
                                      sol::optional<float> dur, sol::optional<sol::table> opts) {
        if (!m_transitionCb) return;
        passLoadOptions(rel, opts);
        int t = -1;
        if (type.is<int>())
        {
            t = type.as<int>();
        }
        else if (type.is<std::string>())
        {
            const std::string id = type.as<std::string>();
            if (const TransitionPreset* p = FindTransitionPreset(id.c_str()))
            {
                t = static_cast<int>(p->type);
                // ID 指定で秒を省いたらプリセットの秒を使う（番号指定は下の既定 1.0 秒）
                if (!dur) { m_transitionCb(rel, t, p->duration); return; }
            }
            else
            {
                Logger::Warn("transitionToScene: 未知のトランジション ID \"{}\""
                             "（プロジェクトの既定プリセットで切り替えます）", id);
            }
        }
        m_transitionCb(rel, t, dur.value_or(t < 0 ? 0.0f : kDefaultTransitionDuration));
    };
    // フォーカスナビ(矢印/D-pad + Enter/Space/A)へ初期フォーカスを与える。
    // Entity か数値 id を受ける。メニュー表示時に既定ボタンへ当ててパッド即操作可能にする用。
    lua["setUiFocus"] = [this](sol::object target) {
        if (!m_uiFocusCb) return;
        if (target.is<Entity>())
            m_uiFocusCb(static_cast<std::uint32_t>(target.as<Entity>().GetHandle()));
        else if (target.is<double>())
            m_uiFocusCb(static_cast<std::uint32_t>(target.as<double>()));
    };

    // --- ゲーム内 UI（即時モード）---
    // ui:text(x,y,text,[size,r,g,b,a]) / ui:button(x,y,w,h,label)->bool / ui:image(x,y,w,h,path)
    {
        auto ui = lua.create_named_table("ui");
        ui.set_function("text",
            [this](sol::object, float x, float y, const std::string& text,
                   sol::optional<float> size, sol::optional<float> r,
                   sol::optional<float> g, sol::optional<float> b, sol::optional<float> a)
            {
                if (m_uiTextCb)
                    m_uiTextCb(x, y, text, size.value_or(24.0f),
                               r.value_or(1.0f), g.value_or(1.0f), b.value_or(1.0f), a.value_or(1.0f));
            });
        ui.set_function("button",
            [this](sol::object, float x, float y, float w, float h, const std::string& label) -> bool
            {
                return m_uiButtonCb ? m_uiButtonCb(x, y, w, h, label) : false;
            });
        ui.set_function("image",
            [this](sol::object, float x, float y, float w, float h, const std::string& path)
            {
                if (m_uiImageCb) m_uiImageCb(x, y, w, h, path);
            });
        // ui:rect(x,y,w,h,[r,g,b,a,rounding]) 塗りつぶし矩形（バー/パネル背景に）
        ui.set_function("rect",
            [this](sol::object, float x, float y, float w, float h,
                   sol::optional<float> r, sol::optional<float> g, sol::optional<float> b,
                   sol::optional<float> a, sol::optional<float> rounding)
            {
                if (m_uiRectCb)
                    m_uiRectCb(x, y, w, h, r.value_or(1.0f), g.value_or(1.0f), b.value_or(1.0f),
                               a.value_or(1.0f), rounding.value_or(0.0f));
            });
    }

}

} // namespace dx12e
