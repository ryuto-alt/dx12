// ScriptEngine::RegisterBindingsGame — ScriptEngine.cpp から移した Lua バインドの一部(中身は元のまま)。共有物は ScriptEngineBindCommon.h。
#include "scripting/ScriptEngineBindCommon.h"

namespace dx12e
{

namespace
{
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

        // bind(name, key, [x, y, z])  x,y,z 省略時は (1,0,0)＝ボタン用
        act.set_function("bind",
            [this](const std::string& name, int key, sol::optional<f32> x,
                   sol::optional<f32> y, sol::optional<f32> z) {
                if (!m_actionMap) return;
                m_actionMap->Bind(name, key,
                    DirectX::XMFLOAT3{ x.value_or(1.0f), y.value_or(0.0f), z.value_or(0.0f) });
            });

        // get(name) -> x, y, z（押されているキーの寄与を合算）
        act.set_function("get", [this](const std::string& name) {
            if (!m_actionMap || !m_input) return std::make_tuple(0.0f, 0.0f, 0.0f);
            const auto v = m_actionMap->Evaluate(name,
                [this](int k) { return ActionKeyDown(k); });
            return std::make_tuple(v.x, v.y, v.z);
        });

        // down(name) -> bool（いずれかのキーが押されている）
        act.set_function("down", [this](const std::string& name) {
            if (!m_actionMap || !m_input) return false;
            return m_actionMap->Active(name, [this](int k) { return ActionKeyDown(k); });
        });

        // pressed(name) -> bool（このフレームで押された。連打の判定用）
        act.set_function("pressed", [this](const std::string& name) {
            if (!m_actionMap || !m_input) return false;
            return m_actionMap->Active(name, [this](int k) { return ActionKeyPressed(k); });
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
