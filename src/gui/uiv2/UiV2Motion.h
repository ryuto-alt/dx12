#pragma once
// ===== UI v2: 動き（ImGuiID ごとの補間ストア）=====
//   float v = ui::v2::motion::Animate(id, hovered ? 1.f : 0.f, tok::kMsHover);      // cubic-bezier(.2,.8,.2,1)
//   float v = ui::v2::motion::Animate(id, open ? 1.f : 0.f, tok::kMsExit, Ease::Exit); // 閉じるときは (.4,0,1,1)
//   float v = ui::v2::motion::Follow(id, target, 80.f);                                // 指数追従（時定数 ms）
//
// ・時間と曲線は GraphiteTokensV2.h（tokens.json の motion）が正。
// ・OS の「視覚効果を減らす」（Reduce Motion）と --ui-deterministic / --background / 仮想入力では即時（行き先をそのまま返す）。
// ・Store は時刻・フレーム・即時かどうかを引数で受ける純ロジック（テストできる）。ImGuiID 版の関数は ui::clock と ui::anim の判定を使う。
// ・既存の ui::anim（W1-A4）とは別の表。R1 以降、v2 のウィジェットだけがこちらを使う。

#include <cstdint>
#include <unordered_map>

#include "gui/uiv2/GraphiteTokensV2.h"

namespace dx12e::ui::v2::motion
{

enum class Ease : unsigned char { Standard, Exit };

// cubic-bezier(x1,y1,x2,y2) の y を、x（0..1）から求める（ニュートン法 + 二分法）。
float BezierY(const tok::Bezier& b, float x);
// t（0..1 に丸める）→ 0..1。Standard = (.2,.8,.2,1)、Exit = (.4,0,1,1)。端点は 0 と 1 ちょうど。
float Apply(Ease e, float t);

class Store
{
public:
    // 行き先 target へ向かう値。初めて呼ぶ id は target を返す（0 から動かない）。行き先が変わったら「現在値から」durMs で再開する。
    // instant = true なら即時。reduced = true なら durMs の代わりに tok::kReducedMotionMs（1ms）。
    float Animate(uint32_t id, float target, float durMs, Ease e, double nowSec, uint64_t frame, bool instant, bool reduced = false);
    // 指数追従。毎回の呼び出し間隔 dt に対して cur += (target - cur) * (1 - exp(-dt / tau))。残りが eps 未満で終点へ。
    float Follow(uint32_t id, float target, float tauMs, double nowSec, uint64_t frame, bool instant, float eps = 0.002f);
    // 動いている途中か（値が行き先に着いていない）。
    bool Active(uint32_t id, double nowSec) const;
    // maxAge フレーム参照されなかった id を捨てる。
    void Collect(uint64_t frame, uint64_t maxAge = 120);
    size_t Size() const { return m_states.size(); }
    void Clear() { m_states.clear(); }

private:
    struct State
    {
        float from = 0, to = 0, cur = 0;
        double startSec = 0, lastSec = 0;
        float durSec = 0;
        Ease ease = Ease::Standard;
        uint64_t lastFrame = 0;
    };
    float Value(const State& s, double nowSec) const;
    std::unordered_map<uint32_t, State> m_states;
};

// ---- ImGui 版（ui::clock の時刻、ui::anim::Instant() / ReduceMotion() の判定、グローバルな Store）。UI スレッド専用 ----
float Animate(uint32_t imguiId, float target, float durMs, Ease e = Ease::Standard);
float Follow(uint32_t imguiId, float target, float tauMs);
bool  Active(uint32_t imguiId);
Store& GlobalStore();
void  Collect();   // フレームの先頭で呼ぶ（ImGuiManager::BeginFrame）

} // namespace dx12e::ui::v2::motion
