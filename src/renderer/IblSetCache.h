#pragma once
// ===========================================================================
// IblSetCache — 焼き済み IBL セット（irradiance + prefiltered）の LRU 管理（設計書 §4.4）。純粋なロジック（D3D 非依存）。
//
//   最大 kMaxSets（3）個のセットを持ち、キー（path + パラメータのハッシュ）で引く。シーン切替で同じ環境マップに戻る
//   とき、焼き直さずにセットを切り替えるだけで済む。
//   ★GPU との安全性:
//     ・焼き込み先は「アクティブでなく、退役フェンスが完了済み」のセットだけ（GPU がまだ読んでいるかもしれないため）。
//     ・セットを非アクティブにしたとき Retire(set, fence) で「このフェンスまでは GPU が読む」と記録する。
//     ・焼き込みコマンドは同じ Direct キューで本体フレームより先に Execute されるので、新しいセットを CPU 側では
//       すぐアクティブにしてよい（GPU 側の順序はキューが保証する）。
//   「揮発」（大気から焼いたセット等）はキャッシュに残さない: 次の焼き込みで最初に潰される。
// ===========================================================================
#include <array>
#include <cstdint>
#include <string_view>

namespace dx12e
{

class IblSetCache
{
public:
    static constexpr int kMaxSets = 3;
    static constexpr int kNone    = -1;

    struct Slot
    {
        uint64_t key        = 0;
        bool     valid      = false;   // 中身がある（焼き済み）
        bool     cacheable  = true;    // false = 揮発（キーで引けない・最初に潰す）
        uint64_t lastUse    = 0;       // LRU の時刻
        uint64_t retireFence = 0;      // このフェンスが完了するまで GPU が読むかもしれない（0 = 読まれていない）
    };

    // FNV-1a 64。path にバージョン接頭辞と焼き込みパラメータ（サイズ等）を混ぜて、パラメータが変われば別キーになる。
    static uint64_t MakeKey(std::string_view path, uint32_t irrSize, uint32_t prefSize, uint32_t prefMips)
    {
        uint64_t h = 1469598103934665603ull;
        auto mix = [&h](unsigned char c) { h ^= c; h *= 1099511628211ull; };
        for (char c : std::string_view("ibl|v1|")) mix(static_cast<unsigned char>(c));
        for (char c : path) mix(static_cast<unsigned char>(c));
        for (uint32_t v : {irrSize, prefSize, prefMips})
            for (int i = 0; i < 4; ++i) mix(static_cast<unsigned char>((v >> (8 * i)) & 0xFF));
        return h;
    }

    int Active() const { return m_active; }
    const Slot& Get(int i) const { return m_slots[static_cast<size_t>(i)]; }

    // キーに一致する有効・キャッシュ可能なセット。無ければ kNone。
    int Find(uint64_t key) const
    {
        for (int i = 0; i < kMaxSets; ++i)
            if (m_slots[i].valid && m_slots[i].cacheable && m_slots[i].key == key) return i;
        return kNone;
    }

    // 焼き込み先を選ぶ。アクティブでなく retireFence <= completedFence のセットから、空き → 揮発 → 最も古い、の順。
    // 無ければ kNone（呼ぶ側は PickOldestNonActive の retireFence を待つ）。
    int PickBakeTarget(uint64_t completedFence) const
    {
        int best = kNone;
        int bestRank = 99;
        uint64_t bestUse = 0;
        for (int i = 0; i < kMaxSets; ++i)
        {
            if (i == m_active) continue;
            const Slot& s = m_slots[i];
            if (s.retireFence > completedFence) continue;
            const int rank = !s.valid ? 0 : (!s.cacheable ? 1 : 2);
            if (best == kNone || rank < bestRank || (rank == bestRank && s.lastUse < bestUse))
            {
                best = i; bestRank = rank; bestUse = s.lastUse;
            }
        }
        return best;
    }

    // フォールバック: 空きが無いとき待つ相手（アクティブでない中で退役フェンスが最小）。
    int PickOldestNonActive() const
    {
        int best = kNone;
        for (int i = 0; i < kMaxSets; ++i)
        {
            if (i == m_active) continue;
            if (best == kNone || m_slots[i].retireFence < m_slots[best].retireFence) best = i;
        }
        return best;
    }

    // セットを焼いた。以後キーで引ける（cacheable=false なら引けない）。
    void MarkBaked(int set, uint64_t key, bool cacheable, uint64_t tick)
    {
        Slot& s = m_slots[static_cast<size_t>(set)];
        s.key = key; s.valid = true; s.cacheable = cacheable; s.lastUse = tick; s.retireFence = 0;
    }

    // セットをアクティブにする。直前のアクティブは退役（lastSignaled までは GPU が読むかもしれない）。
    void Activate(int set, uint64_t tick, uint64_t lastSignaledFence)
    {
        if (set == m_active) { m_slots[static_cast<size_t>(set)].lastUse = tick; return; }
        if (m_active != kNone) m_slots[static_cast<size_t>(m_active)].retireFence = lastSignaledFence;
        m_active = set;
        Slot& s = m_slots[static_cast<size_t>(set)];
        s.lastUse = tick;
        s.retireFence = 0;   // 新しくアクティブになった = これから読まれる（退役の記録は外れた時に付く）
    }

    void Touch(int set, uint64_t tick) { m_slots[static_cast<size_t>(set)].lastUse = tick; }

    // キーのセットを無効化（再読み込み要求・ファイル更新）。アクティブなら中身はそのまま残るが、以後は引けない。
    void Invalidate(uint64_t key)
    {
        for (auto& s : m_slots) if (s.valid && s.key == key) s.cacheable = false;
    }
    void InvalidateAll() { for (auto& s : m_slots) s.cacheable = false; }

private:
    std::array<Slot, kMaxSets> m_slots{};
    int m_active = kNone;
};

} // namespace dx12e
