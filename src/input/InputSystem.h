#pragma once

#include <Windows.h>
#include <Xinput.h>
#include "core/Types.h"
#include "input/VirtualInput.h"
#include "engine/input/InputBindingNames.h"

namespace dx12e
{

// XInput の接続ポーリング対象数（Xbox コントローラーは最大4台まで同時接続可能）
constexpr int kMaxGamepads = 4;

// パッド1台分の状態。Update() 内で毎フレーム XInputGetState() から更新される。
struct GamepadState
{
    bool connected = false;
    WORD buttons = 0;
    WORD prevButtons = 0;
    f32 leftStickX = 0.0f, leftStickY = 0.0f;   // デッドゾーン適用済み、-1..1
    f32 rightStickX = 0.0f, rightStickY = 0.0f; // デッドゾーン適用済み、-1..1
    f32 leftTrigger = 0.0f, rightTrigger = 0.0f; // デッドゾーン適用済み、0..1
    // SetPadVibrationTimed() で設定した残り秒数。0 なら手動停止まで鳴り続ける（SetPadVibration 直接呼び出し互換）。
    f32 vibrationTimeLeft = 0.0f;
};

class InputSystem
{
public:
    void Initialize(HWND hwnd);
    void Update(f32 dt = 0.0f);  // フレーム開始時に呼ぶ（前フレームの状態をリセット + XInputポーリング）

    // キーボード
    // ★範囲チェックは必須。m_keys は 256 要素で、この 2 つは Lua から生の int で叩ける
    //   （input:isKeyDown / actions.bind 経由の述語）。PAD_A(0x1000=4096) を渡すのは
    //   PAD_* が同じくグローバルにある以上ごく自然な間違いで、以前はオブジェクトの
    //   3KB 先を読んで**ゴミを返すか落ちる**かだった（警告もログも無し）。
    bool IsKeyDown(int vkCode) const
    { return (vkCode >= 0 && vkCode < 256) && m_keys[vkCode]; }
    bool IsKeyPressed(int vkCode) const
    { return (vkCode >= 0 && vkCode < 256) && m_keys[vkCode] && !m_prevKeys[vkCode]; }
    // 物理キーの押下状態（フォーカスに関係なく OS の現在値）。
    // ★仮想入力モード中は OS を見ずに、AI が注入した仮想キーの状態を返す
    //   （エディタのフライカメラ WASD 等が、人の実キーではなく AI の操作で動くように）。
    bool IsAsyncKeyDown(int vkCode) const
    {
        if (vinput::Enabled()) return vinput::VirtualKeyDown(vkCode);
        return (GetAsyncKeyState(vkCode) & 0x8000) != 0;
    }

    // ゲームパッド（XInput / Xbox コントローラー。pad = 0..3）
    // ボタン判定には PAD_* 定数（ScriptEngine 側で公開、値は XINPUT_GAMEPAD_* と同一）を渡す。
    bool IsPadConnected(int pad) const;
    int  GetConnectedPadCount() const;
    bool IsPadButtonDown(int pad, int button) const;
    bool IsPadButtonPressed(int pad, int button) const;
    bool IsPadButtonReleased(int pad, int button) const;
    f32 GetPadLeftStickX(int pad) const;
    f32 GetPadLeftStickY(int pad) const;
    f32 GetPadRightStickX(int pad) const;
    f32 GetPadRightStickY(int pad) const;
    f32 GetPadLeftTrigger(int pad) const;
    f32 GetPadRightTrigger(int pad) const;
    // ── アクション用の集約（接続中の全パッドを見る）──
    // 軸の現在値 / 1 フレーム前の値（inputbind::PadAxis の番号）。接続中のパッドのうち絶対値が最大のもの。
    f32 PadAxisValue(int axis) const { return (axis >= 0 && axis < 6) ? m_axisCur[axis] : 0.0f; }
    f32 PadAxisPrev(int axis) const  { return (axis >= 0 && axis < 6) ? m_axisPrev[axis] : 0.0f; }
    bool AnyPadButtonDown(int mask) const;
    bool AnyPadButtonPressed(int mask) const;
    // 最後に操作したデバイス（キーボード+マウス / ゲームパッド）。Update() が毎フレーム判定する。
    inputbind::Device LastDevice() const { return m_lastDevice.Current(); }
    // このフレームの Update() で LastDevice が切り替わったか（切り替わったフレームだけ true）。
    bool DeviceChangedThisFrame() const { return m_deviceChanged; }
    // 振動。motor は 0.0..1.0（left=低周波・強モーター、right=高周波・弱モーター）。
    void SetPadVibration(int pad, f32 leftMotor, f32 rightMotor);
    // seconds 秒後に自動で振動を止める（毎フレーム呼んでも良いワンショット/パルス向け）。
    void SetPadVibrationTimed(int pad, f32 leftMotor, f32 rightMotor, f32 seconds);

    // マウス
    f32 GetMouseDeltaX() const { return m_mouseDeltaX; }
    f32 GetMouseDeltaY() const { return m_mouseDeltaY; }
    bool IsMouseCaptured() const { return m_mouseCaptured; }
    bool IsRightMouseDown() const
    {
        if (vinput::Enabled()) return vinput::VirtualRightMouseDown();   // 仮想モード: 仮想の右ボタン
        return (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
    }

    void SetMouseCapture(bool capture);
    void ToggleMouseCapture();
    // 仮想入力モードの切り替え時に呼ぶ。ON にするとき、これまでに掛けた OS のカーソル拘束
    // （非表示 / SetCapture / ClipCursor）が残っていれば解く。OFF にするときは論理キャプチャが
    // 立っていれば次の Update() で掛け直す。
    void OnVirtualModeChanged(bool on);

    // WndProc から呼ぶ
    void OnKeyDown(int vkCode);
    void OnKeyUp(int vkCode);
    // MCP の合成入力用: 次の Update() 直後の1フレームだけ「押下→離す」を発生させる。
    // フレーム先頭(Poll)で呼ばれても IsKeyPressed が立つよう、prevKeys スナップショット後に適用する。
    void InjectKeyPress(int vkCode) { if (vkCode >= 0 && vkCode < 256) m_synthPress[vkCode] = 2; }
    // MCP の合成マウス移動: 次の Update() の 1 フレームだけ生の移動量として乗せる。
    //
    // なぜ要るか（2026-09-10）:
    //   一人称の視点はどのゲームでも `input:getMouseDeltaX()` から作る。エンジン標準の
    //   FpsController も yaw を **Lua のローカル変数**で持っていて、外から
    //   `camera:setYaw()` を撃っても次のフレームで上書きされる（＝AI は前を向かせられない）。
    //   ここに口を開けて初めて「AI が一人称ゲームを歩いて確かめる」が成立する。
    //   キー合成（m_synthPress）と同じく、Update() の差分リセットの直後に載せる。
    void InjectMouseDelta(f32 dx, f32 dy) { m_synthMouseX += dx; m_synthMouseY += dy; }
    void OnRawInput(LPARAM lParam);
    void OnMouseButton(bool rightDown);
    // フォーカス喪失時（他ウィンドウ/タブをクリック等）に呼ぶ。WM_KEYUP が
    // 届かず押しっぱなし判定で動けなくなるのを防ぐため、全キー状態をクリアする。
    // 併せてカーソルの物理拘束も解く（Alt+Tab 中に裏で作業できるように）。
    void OnFocusLost();
    // フォーカス復帰時（WM_SETFOCUS）に呼ぶ。論理キャプチャが立っていれば拘束を掛け直す。
    void OnFocusGained();

private:
    void UpdateGamepads(f32 dt);
    // ponytail: 「論理キャプチャ(m_mouseCaptured)」と「物理拘束(カーソル非表示/クリップ/中央固定)」を
    // 分けるための唯一の仕掛け。ShowCursor はカウンタベースなので何度呼んでも同じ状態に落ち着く。
    void ApplyCursorConstraint(bool on);
    void ApplyCursorConstraintUnchecked(bool on);   // 仮想入力モードのガードを通らない本体

    HWND m_hwnd = nullptr;
    bool m_keys[256] = {};
    bool m_prevKeys[256] = {};
    // 合成キー押下の状態機械(MCP key_press 用)。2=今フレーム押す, 1=次フレーム離す, 0=非アクティブ。
    u8 m_synthPress[256] = {};

    f32  m_mouseDeltaX = 0.0f;
    f32  m_mouseDeltaY = 0.0f;
    // 合成マウス移動の貯め（MCP mouse_move 用）。Update() で 1 フレームぶん載せて 0 に戻す。
    f32  m_synthMouseX = 0.0f;
    f32  m_synthMouseY = 0.0f;
    bool m_mouseCaptured = false;   // 論理状態（Lua/エディタの意図）。フォーカス喪失では落とさない
    // フォーカス復帰フレームの生マウス移動を捨てるフラグ（復帰直後に視点が吹っ飛ぶのを防ぐ）。
    // Update() が毎フレーム先頭で false に戻すので、効くのは復帰したそのフレームだけ。
    bool m_dropMouseDelta = false;
    // 復帰時の拘束掛け直しは WM_SETFOCUS の中ではなく次の Update() で行う。
    // 最小化からの復帰は WM_SETFOCUS 時点でクライアント矩形がまだ最小化サイズ(0x0/画面外)で、
    // その場で ClipCursor するとカーソルを画面外に閉じ込めかねないため。
    bool m_reapplyConstraint = false;
    // OS のカーソル拘束（ShowCursor / SetCapture / ClipCursor）を実際に掛けているか。
    // 掛けていないのに ClipCursor(nullptr) 等で「解く」と、他アプリが掛けた拘束まで外してしまうので、
    // 自分が掛けたときだけ解く。
    bool m_constraintApplied = false;

    GamepadState m_pads[kMaxGamepads];

    // 軸（LX LY RX RY LT RT）の集約値。Update() 内の UpdateGamepads の後で更新する。
    f32 m_axisCur[6] = {};
    f32 m_axisPrev[6] = {};
    inputbind::LastDeviceTracker m_lastDevice;
    bool m_deviceChanged = false;
};

} // namespace dx12e
