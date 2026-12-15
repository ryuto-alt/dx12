#pragma once
// ===========================================================================
// PlayRecorder — プレイ記録（docs/DEBUG_TOOLS_DESIGN.md §2）。
//
//   人が遊んだ内容（入力・エラー・ヒッチ・異常・しおり・スクショ）を <プロジェクト>/.uno/playlogs/<セッション>/ へ自動で書く。
//   書き出しは専用スレッドのキュー。メインスレッドは「イベントを 1 行の文字列にしてキューへ積む」だけ。
//   キューが詰まったら（エラーが出続けても）積まずに捨てて数える。ファイルは 1 本ごとに上限があり、上限で止まる。
//
//   スレッド: Begin / End / Update / AddEvent / AddBookmark / Note などはメインスレッド専用。
//   NotifyCrash だけはどのスレッド（クラッシュハンドラ）から呼んでもよい。
//
//   D3（プレイ記録パネル）が呼ぶ口: AddBookmark / IsRecording / CurrentSessionId / CurrentSessionDir / ListSessions / SetSessionStatus。
//   D5（Play 中の道具）が呼ぶ口: Note。
// ===========================================================================
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace dx12e
{
class InputSystem;
class Camera;
struct EngineEvent;
namespace loading { class ILoadListener; }
}

namespace dx12e::playlog
{

// project settings（settings.json の数値キー playlog.enabled / playlog.maxSessions / playlog.maxMB / playlog.shots）
struct Settings
{
    bool enabled     = true;
    int  maxSessions = 30;
    int  maxMB       = 1024;
    bool shots       = true;
};

// エンジン側から差し込む「いまの世界を聞く」口。すべてメインスレッドで呼ばれる。空でもよい（その機能が止まるだけ）。
struct WorldProbe
{
    // プレイヤーの位置（名前 Player のエンティティ、無ければ CharacterController を持つ最初のもの）。取れなければ false。
    std::function<bool(float outPos[3])> player;
    // 1Hz: 異常の走査。what = "fell_out_of_world" / "nan_transform"、entity = エンティティ名。
    std::function<void(std::vector<std::pair<std::string, std::string>>& outHits)> scanAnomalies;
    // エンティティ id（Lua エラーの entity=N）→ 名前。
    std::function<std::string(uint32_t)> entityName;
    // しおりの状態（§2.4）。out へプレイヤー/カメラ/近くのエンティティ/Lua プロパティを書く。
    std::function<void(nlohmann::json& out)> snapshot;
    // エンティティ数（stats 用）。
    std::function<size_t()> entityCount;
};

struct BeginInfo
{
    std::filesystem::path baseDir;      // <プロジェクト>/.uno/playlogs（エディタ）か %LOCALAPPDATA%\<タイトル>\playlogs（game-dev）
    std::string project;
    std::string projectRoot;            // git HEAD の読み取り用（空なら null）
    std::string engineVersion;
    std::string mode = "editor";        // "editor" | "game-dev"
    std::string scene;                  // 最初のシーン名（パスでも可）
    Settings    settings;
    std::string gpu, cpu, os;
};

// 毎フレームの入力・カメラ・fps（InputSystem / Camera に依存しないよう、Application が詰めて渡す）。
struct FrameInput
{
    bool     keys[256] = {};          // VK ごとの押下
    bool     padConnected = false;
    uint32_t padBits = 0;             // XINPUT のボタンビット（パッド 0）
    float    mouseDx = 0, mouseDy = 0;
    bool     hasCam = false;
    float    camPos[3] = {};
    float    camYaw = 0, camPitch = 0;
    float    fps = 0;
    bool     gameDevMode = false;     // true のときだけ F8 = しおり（エディタは D3 が打つ）
};

struct ShotRequest
{
    double      t = 0;                  // 記録開始からの秒
    std::string kind;                   // "bookmark" | "error" | "hitch" | "anomaly"
    std::string relPath;                // セッションフォルダからの相対（shots/000123.4_bookmark.jpg）
    std::filesystem::path absPath;
};

struct SessionSummary
{
    std::string id, status, startedAt, endedAt, note, endReason, mode, project;
    double durationSec = 0;
    bool   pinned = false;
    int    errors = 0, warnings = 0, hitches = 0, bookmarks = 0, anomalies = 0;
    uint64_t bytes = 0;
};

class PlayRecorder
{
public:
    PlayRecorder();
    ~PlayRecorder();
    PlayRecorder(const PlayRecorder&) = delete;
    PlayRecorder& operator=(const PlayRecorder&) = delete;

    // ---- セッション ----
    // 記録を始める。settings.enabled が false / フォルダが作れないときは false（何もしない）。
    bool Begin(const BeginInfo& info);
    // 閉じる（reason = "stop" | "quit" | "crash"）。台帳へ合流し、保持の上限を適用する。記録中でなければ何もしない。
    void End(const char* reason);
    bool IsRecording() const { return m_active.load(std::memory_order_relaxed); }
    std::string CurrentSessionId() const;
    std::filesystem::path CurrentSessionDir() const;
    void SetProbe(WorldProbe probe);

    // ---- 毎フレーム（シミュレーションが走っているフレームだけ。Application::Update の末尾）----
    void Update(const FrameInput& in);
    // フレームの最後（Present の後）。frameMs = フレーム間隔。ヒッチなら detail を呼んで内訳 {cpuScopeMs, gpuPassMs} を作る。
    void OnFrameEnd(double frameMs, const std::function<void(nlohmann::json&)>& detail);
    // events バスの emit（EventBus のタップから。1 秒 20 件まで）。
    void OnEngineEvent(const EngineEvent& e);

    // ---- 手で足すもの ----
    // 汎用: k = 種類、sev = "info|warn|error"。sig は空なら付けない。
    void AddEvent(const std::string& k, const std::string& sev, const std::string& msg,
                  const nlohmann::json& d, const std::string& sig = {});
    // D5 用: pause / resume / step / timescale など。例 Note("timescale", "0.5 倍", {{"scale", 0.5}})
    void Note(const std::string& kind, const std::string& msg, const nlohmann::json& data);
    // 停止の記録（Lua デバッガの停止 = "lua_break" / F1 の一時停止 = "f1"）。k:"pause" / k:"resume"（d.reason）を書き、
    // 止まっていた時間はプレイ時間（t）とヒッチ判定から外す。再開は対になる停止があるときだけ書く。
    void NotePause(const std::string& reason);
    void NoteResume(const std::string& reason);
    // しおり。note 空でもよい。by = "human" | "ai"。戻り値 = しおり ID（"b1"）。記録中でなければ空。
    // スクショは次の描画で撮られる（PollShotRequest / SubmitShot）。スナップショットは今すぐ書く。
    std::string AddBookmark(const std::string& note, const std::string& by);
    // クラッシュ時の最後の書き出し。クラッシュハンドラから呼ぶ（ロックを待たない）。
    void NotifyCrash(const std::string& reportPath);

    // ---- スクショの口（Application の描画側が使う）----
    // 撮ってほしいものがあれば true（1 回で消える）。
    bool PollShotRequest(ShotRequest& out);
    bool ShotPending() const { return m_shotPending.load(std::memory_order_relaxed); }
    // 読み戻した BGRA（行を詰めた w*4）を渡す。縮小と JPEG 化は書き出しスレッドで行う。
    void SubmitShot(const ShotRequest& req, std::vector<uint8_t>&& bgra, uint32_t w, uint32_t h);

    // 記録中のセッションの meta（status / note / pinned）を書き換える。記録中でなければ false。
    bool PatchActiveMeta(const std::string* status, const std::string* note, const bool* pinned);
    // シーン名を meta.scenes へ足す。
    void NoteScene(const std::string& scene);

    // ---- 統計（計測用）----
    struct Stats { uint64_t linesQueued = 0, linesDropped = 0, bytesWritten = 0; double mainThreadUsTotal = 0; uint64_t updateCalls = 0; };
    Stats GetStats() const;

    struct Impl;
private:
    std::unique_ptr<Impl> m_impl;
    std::atomic<bool> m_active{false};
    std::atomic<bool> m_shotPending{false};
};

// アプリ全体で 1 つ。
PlayRecorder& Recorder();

// SceneLoadPipeline に AddListener するリスナー（シーン切替の段の ms を scene_load として記録する）。
loading::ILoadListener* LoadListenerInstance();

// 開発ビルドのゲームを --playlog で起動したか（main.cpp が立てる。配布ビルドは立てない）。
void SetGameDevRequested(bool on);
bool GameDevRequested();

// クラッシュハンドラ用（記録中でなければ即戻る）。
void NotifyCrash(const char* reportPath);

// ---- セッションの管理（記録中でなくても使える。D3 / MCP 用）----
std::vector<SessionSummary> ListSessions(const std::filesystem::path& baseDir);
// status: "new" | "reviewing" | "resolved" | "discarded"。空なら変えない。pinned / note は null なら変えない。
//   resolved / discarded はセッションのフォルダごと消す（pinned は拒否。記録中のセッションも拒否）。
//   戻り値 = 失敗の理由（成功は空）。deleted が true ならフォルダを消した。
std::string SetSessionStatus(const std::filesystem::path& baseDir, const std::string& sessionId, const std::string& status,
                             const std::string* note, const bool* pinned, bool& deleted, const std::string& activeId);

// 台帳 1 件の状態を書き換える（D3 パネルの「無視」など）。D1 の LedgerLock と同じ手順（ledger.lock → 読み直し → tmp → rename）。
// status: "open" | "resolved" | "ignored"。戻り値 = 失敗の理由（成功は空）。
std::string SetLedgerEntryStatus(const std::filesystem::path& baseDir, const std::string& sig, const std::string& status, const std::string& note);

// 設定の読み取り（settings.json の数値キー。null / 空なら既定）。
Settings SettingsFromValues(double enabled, double maxSessions, double maxMB, double shots);

} // namespace dx12e::playlog
