#pragma once
// ===========================================================================
// McpIoState（R4 段 2a）: MCP の「入出口」の状態。ブリッジ（TCP）・遅延応答・スクショ・仮想入力の待ち。
//   旧 Application のメンバ（対応表は docs/REFACTOR_MAP.md の R4 段 2 の節）。
//   使う側はこのヘッダだけを include して `Sub<McpIoState>()` を呼ぶ。
//   ★bridge はスレッドを持つ。Application::Shutdown が旧 m_mcpBridge.reset() と同じ位置（最優先）で
//     `Sub<McpIoState>().bridge.reset()` する（m_sub は Shutdown で reset しない）。
//   ★段 7 の McpContext（scene / editorCtx / camera / engineMode / sceneGeneration / mcpBridge）は bridge をここから借りる想定
//     （bridge の所有はこの State のまま。McpContext は生ポインタで参照する）。
// ===========================================================================
#include "core/Types.h"
#include "core/mcp/McpBridge.h"      // unique_ptr<McpBridge> のデストラクタに完全型が要る（軽量ヘッダ）
#include "core/mcp/McpDeferred.h"

#include <chrono>
#include <nlohmann/json.hpp>
#include <wrl/client.h>
#include <directx/d3d12.h>

#include <cstdint>
#include "renderer/vfx/VfxCapture.h"

#include <memory>
#include <string>
#include <vector>

namespace dx12e
{
class FrameAccumPass;   // renderer/FrameAccumPass.h

// dx12_imgui_pointer / key の完了待ち。reply は targetPump フレーム目が流れ切って settle フレーム後に返す。
struct McpVInputWait
{
    McpDeferred    reply;
    uint64_t       targetPump = 0;   // vinput::Global().Pumped() がこの値以上で入力は全部適用済み
    int            settle = 2;       // その後、ImGui が反応するまで待つフレーム数
    nlohmann::json info;             // 応答に載せる（積んだ内容）
};

// ---- screenshot_final（バックバッファ＝ポスト適用後の最終画を読む。§6 B5 の根治）------
// ReadbackSceneBgra はポスト前の m_sceneRT を読むので、グレーディング / ブルーム /
// ビネット / TAA 解決結果が一切写らない。ここはバックバッファのビューポート矩形を
// 「ImGui を描く前に」コピーするので、エディタのパネルは写らず絵だけが撮れる。
struct McpFinalShot
{
    // 時間をかけて描く撮影（accumulate）。index = 今描いている枚数（0 始まり、-1 = 平均の最中でない）
    vfx::ShotQuality accum;
    int              accumIndex = -1;
    std::chrono::steady_clock::time_point accumStart;   // 1 枚目を描き始めた時刻（応答の ms）
    std::string      accumErr;
    McpDeferred reply;              // client == 0 で非アクティブ
    std::string path;               // 出力先（空なら CWD/mcp_screenshot_final.png）
    bool        pending  = false;   // 次に描くフレームでコピーする
    bool        captured = false;   // コピー済み → Run ループが PNG 化して応答する
    bool        wantSceneRt = false;// true なら m_sceneRT を撮る（dx12_screenshot の決定論モード）
    bool        deterministic = false;   // 応答に載せる印
    // ★この 1 枚だけエディタのデバッグ描画（アイコン / 選択枠 / カメラ視錐台 /
    //   物理・ナビのワイヤ / 床グリッド）を止めて撮る（dx12_screenshot_final gizmos:false）。
    //   撮影が終われば finalShot ごと {} に戻るので後始末は要らない
    //   ＝「次の 1 枚では必ず元通り」が構造で保証される（render_debug の作法と同じ）。
    bool        hideGizmos = false;
    // true なら ImGui を描き終えた後（Present 直前）のバックバッファ全面を撮る
    // （dx12_imgui_screenshot。パネル / ギズモ / 仮想カーソルが写る。PrintWindow を使わない
    //  ので窓が背面・画面外・最小化でも撮れる）。false は従来どおり ImGui を描く前のビューポート矩形。
    bool        withImGui = false;
    u32         w = 0, h = 0;       // 撮った矩形（ビューポート）
    u32         rowPitch = 0;
    u64         bytes    = 0;       // readback バッファの実サイズ（Map の read range に使う。
                                    // pitch*h ではない＝最終行はパディングされないので超えると E_INVALIDARG）
    u32         format   = 0;       // DXGI_FORMAT（RGBA/BGRA の入れ替え判定用）
    Microsoft::WRL::ComPtr<ID3D12Resource> readback;
    // ---- Q2（校正）: 出力形式と任意解像度のオフスクリーン出力 ----
    // 既定（従来どおり）= PNG のみ・ビューポート矩形。撮影が終われば finalShot ごと {} に戻る
    // ＝オフスクリーン解像度も自動で元へ戻る（戻し忘れが構造的に起きない）。
    bool        wantPng = true;     // 表示色の 8bit PNG（従来の出力）
    bool        wantPfm = false;    // ポスト前の線形 float（PFM）
    bool        wantExr = false;    // 同（EXR。無圧縮 float32）
    u32         offW = 0, offH = 0; // 0 でなければ、この解像度のオフスクリーンへ描いて出す（ビューポートに依存しない）
    bool        offApplied = false; // シーン系 RT がその解像度へ切り替わった
    u32         offFramesLeft = 0;  // 非決定論モードで切替後に回すフレーム数
    int         offSettle = 8;      // 決定論モードの収束フレーム数
    std::string offFormats;         // 応答用
    bool        linearRecorded = false;   // 線形 float を記録できた（RenderPostChain が立てる）
    std::string linearErr;                // 記録できなかった理由
    bool OffscreenActive() const { return offW > 0 && reply.client != 0; }
    bool WantLinear() const { return wantPfm || wantExr; }
    bool AccumWanted() const { return accum.samples > 0 && reply.client != 0; }   // 時間をかけて描く撮影を受け付けてから、返すまで
    bool Accumulating() const { return AccumWanted() && accumIndex >= 0; }          // 平均の最中
};

struct McpIoState
{
    std::unique_ptr<McpBridge> bridge;   // エディタ専用 AI ブリッジ(TCP)。ゲームでは null。
    int  portRequest = 0;                // --mcp-port: 0 なら既定(8787 から探す)

    // ---- 遅延応答（HandleMcpCommand とフレーム境界で共有。client=0 で無効）----
    McpDeferred modeReply;               // play/stop の遅延応答（モード遷移後に送る）
    McpDeferred loadReply;               // open_scene の遅延応答（ロード完了後に送る）
    McpDeferred stepReply;               // step_frames の遅延応答（N フレーム経過後に送る）
    int         stepFramesLeft = 0;      // step_frames で残り何フレーム回すか。0 で非アクティブ。
    // step の遅延応答へ相乗りするツール（ui_click 等）が足したいフィールド。
    // 「N フレーム回してから返す」という仕組みは同じなので、応答の中身だけ差し替える。
    nlohmann::json stepExtra;
    McpDeferred gameViewReply;           // screenshot_game_view の遅延応答（1フレーム描画後に送る）
    // ★撮影先の絶対パス（空ならエンジンの CWD へ書く）。ヘッドレス起動では CWD が
    //   書けない場所（C:\Windows\System32 等）になることがあり、その場合 WIC が開けず
    //   撮影ごと失敗する。呼び出し側が path を指定できるようにするための受け皿。
    std::string gameViewPath;
    McpDeferred renderDebugReply;        // render_debug の遅延応答（N フレーム描いてからスクショを撮って返す）
    int         renderDebugFramesLeft = 0;
    std::string renderDebugPath;         // render_debug の撮影先（同上。空で CWD）

    // dx12_play の遅延応答へ持ち越す配置検査の要約（Play を撃った瞬間＝Editor で測る）。
    nlohmann::json playLayout;
    // dx12_step_frames(deterministic:true) が固定 dt を掛けているか（完了時に必ず戻す）。
    bool stepFixedDt = false;
    bool stepHold = true;                // 決定論ステップの後に時間を止めるか（既定 true）
    int  stepFramesRequested = 0;        // 応答に simulatedSec を載せるため

    std::shared_ptr<FrameAccumPass> frameAccum;   // accumulate の平均。使ったときだけ作り、撮影の後に捨てる
    McpFinalShot finalShot;              // screenshot_final の状態（バックバッファ読み戻し）。
    std::vector<McpVInputWait> vinputWaits;   // dx12_imgui_pointer / key の完了待ち
    // dx12_set_editor_camera が Play 中にカメラを固定している間 true（アクティブ CameraComponent の
    // 毎フレーム同期を止める）。Play/Stop の遷移と {"release":true} で解除。
    bool cameraOverride = false;
};
}
