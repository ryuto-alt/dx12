#pragma once
// ===========================================================================
// ILoadProgress — シーン読み込みの進捗の報告口（設計書 §3 / §5.1。SCENE_LOAD_UNOPAK_DESIGN.md）
//
//   読み込みの各段（S0〜S6）が「いまどこまで進んだか」をここへ報告する。表示側（LoadingOverlay。別レーン）は
//   LoadProgressAggregator が重み付けして集計した Overall()（0..1・単調増加）と段の名前・件数だけを読む。
//
//   ・報告は【どのスレッドからでも】呼んでよい（ワーカーの Prepare から件数を上げる）。実装はロックを取らない（atomic）。
//   ・表示は単調増加。段の重みは StageWeights（合計 1.0）。重みは実測で後から調整できる（設定可能）。
//   ・このヘッダは標準ライブラリだけに依存する（単体テストが直接インクルードする）。
//
// 段（設計書 §3）:
//   S0 受付 / S1 覆い（閉じる遷移 → 旧シーンの破棄）/ S2 準備（ワーカー: 読み出し・デコード）/
//   S3 登録（メイン: GPU への Commit）/ S4 構築（エンティティ生成）/ S5 仕上げ（IBL・PSO・物理・Lua OnStart）/
//   S6 開く（最初のフレームを描いたら演出を消す）
// ===========================================================================
#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

namespace dx12e::loading
{

enum class LoadStage : uint8_t
{
    S0_Accept   = 0,
    S1_Cover    = 1,
    S2_Prepare  = 2,
    S3_Register = 3,
    S4_Build    = 4,
    S5_Finish   = 5,
    S6_Reveal   = 6,
};
constexpr size_t kLoadStageCount = 7;

inline const char* StageName(LoadStage s)
{
    switch (s)
    {
    case LoadStage::S0_Accept:   return "accept";
    case LoadStage::S1_Cover:    return "cover";
    case LoadStage::S2_Prepare:  return "prepare";
    case LoadStage::S3_Register: return "register";
    case LoadStage::S4_Build:    return "build";
    case LoadStage::S5_Finish:   return "finish";
    case LoadStage::S6_Reveal:   return "reveal";
    }
    return "?";
}

// 各段の重み（合計 1.0）。S2（読み出し・デコード）が最も重い。ゲームごとの上書きは LoadProgressAggregator::SetWeights。
using StageWeights = std::array<float, kLoadStageCount>;
constexpr StageWeights kDefaultStageWeights = {0.02f, 0.03f, 0.45f, 0.20f, 0.15f, 0.13f, 0.02f};

// 報告の口。実装は呼び出しスレッドを問わず安全であること。
class ILoadProgress
{
public:
    virtual ~ILoadProgress() = default;

    // 段に入った。label は画面に出す短い文言（空なら段の名前）。
    virtual void OnStageBegin(LoadStage stage, std::string_view label) = 0;
    // 段の中の進み具合 0..1（単調。戻しても無視される）。
    virtual void OnStageProgress(LoadStage stage, float fraction01) = 0;
    // 件数（done / total）と、いま扱っている物の名前。total が 0 なら件数不明。段の進み具合も done / total から上がる。
    virtual void OnItem(LoadStage stage, std::string_view what, uint32_t done, uint32_t total) = 0;
    // 段が終わった（その段の進みは 1.0 になる）。飛ばした段にも呼んでよい。
    virtual void OnStageEnd(LoadStage stage) = 0;
};

// 重み付けして集計する標準の実装。ロックなし。Overall() は単調増加（イージングは表示側）。
class LoadProgressAggregator final : public ILoadProgress
{
public:
    LoadProgressAggregator() { Reset(); }

    void SetWeights(const StageWeights& w)
    {
        float sum = 0.0f;
        for (float v : w) sum += v > 0.0f ? v : 0.0f;
        for (size_t i = 0; i < kLoadStageCount; ++i)
            m_weights[i] = sum > 0.0f ? (w[i] > 0.0f ? w[i] : 0.0f) / sum : kDefaultStageWeights[i];
    }

    // 新しい読み込みを始める前に 0 へ戻す（メインスレッドだけが呼ぶ。他のスレッドの報告とは重ねない）。
    void Reset()
    {
        for (auto& f : m_stageFrac) f.store(0.0f, std::memory_order_relaxed);
        m_overall.store(0.0f, std::memory_order_relaxed);
        m_current.store(0, std::memory_order_relaxed);
        m_done.store(0, std::memory_order_relaxed);
        m_total.store(0, std::memory_order_relaxed);
        m_weights = kDefaultStageWeights;
        m_seq.fetch_add(1, std::memory_order_relaxed);
    }

    void OnStageBegin(LoadStage stage, std::string_view label) override
    {
        m_current.store(static_cast<uint8_t>(stage), std::memory_order_relaxed);
        m_done.store(0, std::memory_order_relaxed);
        m_total.store(0, std::memory_order_relaxed);
        {
            // ラベルはメインスレッドだけが書く（表示側がメインから読む前提。ワーカーは OnItem の名前を渡さない）
            m_label.assign(label);
        }
        Recompute();
    }
    void OnStageProgress(LoadStage stage, float fraction01) override { Raise(stage, fraction01); }
    void OnItem(LoadStage stage, std::string_view /*what*/, uint32_t done, uint32_t total) override
    {
        m_done.store(done, std::memory_order_relaxed);
        m_total.store(total, std::memory_order_relaxed);
        if (total > 0) Raise(stage, static_cast<float>(done) / static_cast<float>(total));
    }
    void OnStageEnd(LoadStage stage) override { Raise(stage, 1.0f); }

    // 全体の進み 0..1（単調増加）。
    float Overall() const { return m_overall.load(std::memory_order_relaxed); }
    float StageFraction(LoadStage s) const { return m_stageFrac[static_cast<size_t>(s)].load(std::memory_order_relaxed); }
    LoadStage CurrentStage() const { return static_cast<LoadStage>(m_current.load(std::memory_order_relaxed)); }
    uint32_t ItemsDone() const { return m_done.load(std::memory_order_relaxed); }
    uint32_t ItemsTotal() const { return m_total.load(std::memory_order_relaxed); }
    const std::string& Label() const { return m_label; }   // メインスレッドから読むこと
    uint32_t Sequence() const { return m_seq.load(std::memory_order_relaxed); }   // Reset ごとに増える（読み込みの世代）

private:
    void Raise(LoadStage stage, float v)
    {
        if (v < 0.0f) v = 0.0f;
        if (v > 1.0f) v = 1.0f;
        auto& a = m_stageFrac[static_cast<size_t>(stage)];
        float cur = a.load(std::memory_order_relaxed);
        while (v > cur && !a.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {}
        Recompute();
    }
    void Recompute()
    {
        float sum = 0.0f;
        for (size_t i = 0; i < kLoadStageCount; ++i)
            sum += m_weights[i] * m_stageFrac[i].load(std::memory_order_relaxed);
        if (sum > 1.0f) sum = 1.0f;
        float cur = m_overall.load(std::memory_order_relaxed);
        while (sum > cur && !m_overall.compare_exchange_weak(cur, sum, std::memory_order_relaxed)) {}
    }

    std::array<std::atomic<float>, kLoadStageCount> m_stageFrac{};
    StageWeights          m_weights = kDefaultStageWeights;
    std::atomic<float>    m_overall{0.0f};
    std::atomic<uint8_t>  m_current{0};
    std::atomic<uint32_t> m_done{0}, m_total{0};
    std::atomic<uint32_t> m_seq{0};
    std::string           m_label;
};

} // namespace dx12e::loading
