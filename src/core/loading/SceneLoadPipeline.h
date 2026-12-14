#pragma once
// ===========================================================================
// SceneLoadPipeline — シーン読み込みの状態機械の骨組み（設計書 §3 / §4.7。段 A）
//
//   状態は S0〜S6 を前へ進むだけ（後戻りしない。通らない段は飛ばしてよい）。Application（ApplicationScene.cpp の PumpSceneLoad）が
//   この状態機械を毎フレーム駆動する唯一の経路で、ランタイムの切替（Lua / Trigger / シーケンサー）・Play 中の切替・
//   エディタのシーンを開く、のすべてがここを通る。この層自身は状態の記録・進捗の集計・リスナーへの通知だけを持ち、
//   GPU やシーンには触れない（純ロジック。tests/scene_load_pipeline_test.cpp が単体で検査する）。
//
//   BeginLoading / EndLoading（フック）:
//     ・LoadingOverlay などの表示側は ILoadListener を AddListener で登録し、OnBeginLoading / OnEndLoading /
//       OnStageChanged を受け取る（メインスレッドから呼ばれる）。進捗の数値は Progress()（LoadProgressAggregator）から読む。
//     ・Request() の受付規則（§4.7）: 読み込み中に来た要求は「最後の 1 件だけ残す」（終わったら TakePending() で続けて行う）。
//
//   ■ 呼ぶ側（Application）の約束
//     Request(req)            … 読み込みの要求を受けた（S0）。true = 受理して開始 / false = 読み込み中なので保留
//     AdvanceTo(stage)        … 段に入った（前へだけ。後ろへ戻す・同じ段は false で何も起きない）
//     End(ok)                 … 最初のフレームを描いた（S6 → Idle）。保留があれば TakePending() で取り出す
//   メインスレッド専用（Progress() の報告だけはどのスレッドからでもよい）。
// ===========================================================================
#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include "core/loading/ILoadProgress.h"

namespace dx12e::loading
{

struct LoadRequest
{
    std::string scene;          // assets 相対パス（例 scenes/v7_proto.json）
    bool        runtime = true; // true = Play / 配布ゲームのシーン切替、false = エディタでシーンを開く
    bool        staged  = false;// 段階ロード（ローディング UI つき）の経路に乗ったか
    std::string fullPath;       // シーンの絶対パス（保留された要求が、受理されたとき同じ物を読めるように持つ）
};

// 状態（段と 1 対 1。Idle は読み込みなし）
enum class LoadState : uint8_t
{
    Idle = 0xFF,
    S0_Accept   = 0,
    S1_Cover    = 1,
    S2_Prepare  = 2,
    S3_Register = 3,
    S4_Build    = 4,
    S5_Finish   = 5,
    S6_Reveal   = 6,
};

inline LoadStage ToStage(LoadState s) { return static_cast<LoadStage>(static_cast<uint8_t>(s)); }
inline const char* StateName(LoadState s) { return s == LoadState::Idle ? "idle" : StageName(ToStage(s)); }

// 表示側（LoadingOverlay 等）が実装して登録する。すべてメインスレッドから呼ばれる。
class ILoadListener
{
public:
    virtual ~ILoadListener() = default;
    virtual void OnBeginLoading(const LoadRequest& /*req*/) {}
    virtual void OnStageChanged(LoadState /*from*/, LoadState /*to*/) {}
    virtual void OnEndLoading(const LoadRequest& /*req*/, bool /*ok*/) {}
    // 新しいシーンの最初のフレームが Present された（S6。OnEndLoading の直前に 1 回だけ来る。取り消し・失敗では来ない）。
    // LoadingOverlay はここで不透明度を下げ始める。
    virtual void OnFirstFramePresented(const LoadRequest& /*req*/) {}
};

class SceneLoadPipeline
{
public:
    SceneLoadPipeline() = default;

    bool Request(const LoadRequest& req);
    bool AdvanceTo(LoadState next);
    void End(bool ok);
    // S6 で新シーンの最初のフレームを Present した直後に呼ぶ。リスナーへ OnFirstFramePresented を 1 回だけ通知する
    // （S6 でなければ / 既に通知済みなら false）。続けて End(true) を呼ぶこと。
    bool NotifyFirstFramePresented();
    // 取り消し（窓を閉じた・Play を止めた）: 読み込み中なら End(false) し、保留の要求も捨てる。読み込み中だったら true。
    bool Cancel();

    LoadState State() const { return m_state; }
    bool IsLoading() const { return m_state != LoadState::Idle; }
    // 旧シーンを壊し終えて新シーンがまだ出来ていない区間（S1〜S5）。Lua・物理・アニメ・AI・ネット・シーケンサーの更新と
    // シーンの描画を止め、覆いの 1 フレームだけを描く（§4.7）。S6（最初のフレームを描く間）は含まない。
    bool IsBuilding() const { return m_state != LoadState::Idle && m_state != LoadState::S0_Accept && m_state != LoadState::S6_Reveal; }
    // ウィンドウのリサイズはロード中（S6 の Present まで）遅らせる（§4.7 / §4.4）。Window の resized フラグは立ったまま残り、
    // End の後のフレームで処理される。
    bool BlocksResize() const { return IsLoading(); }
    const LoadRequest* Current() const { return IsLoading() ? &m_current : nullptr; }
    // 保留中の要求（読み込み中に来た最後の 1 件）。取り出すと空になる。
    std::optional<LoadRequest> TakePending();
    bool HasPending() const { return m_pending.has_value(); }

    LoadProgressAggregator&       Progress()       { return m_progress; }
    const LoadProgressAggregator& Progress() const { return m_progress; }

    void AddListener(ILoadListener* l);
    void RemoveListener(ILoadListener* l);

    // 診断（MCP scene_switch_profile / テスト）: 各段に入った時刻（Request からのミリ秒。入らなかった段は -1）と、読み込みの通し番号。
    double StageEnterMs(LoadState s) const;
    uint64_t Generation() const { return m_generation; }   // Request が受理されるたびに増える
    uint32_t CoalescedCount() const { return m_coalesced; } // 保留で上書きされた要求の数（累計）

private:
    using Clock = std::chrono::steady_clock;

    LoadState   m_state = LoadState::Idle;
    LoadRequest m_current;
    std::optional<LoadRequest> m_pending;
    LoadProgressAggregator m_progress;
    std::vector<ILoadListener*> m_listeners;
    Clock::time_point m_t0{};
    double m_enterMs[kLoadStageCount] = {-1, -1, -1, -1, -1, -1, -1};
    uint64_t m_generation = 0;
    uint32_t m_coalesced = 0;
    bool m_firstFrameNotified = false;
};

} // namespace dx12e::loading
