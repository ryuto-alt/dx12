#pragma once

// 物理のレイヤー（Unity 方式: 32 個の名前付きレイヤー + プロジェクト単位の衝突行列）。純ロジック（ヘッダオンリー・Jolt / entt 不要）。
//
//   ユーザーのレイヤー  0..31（RigidBody::layer / CharacterController::layer。既定 0 = "Default"）
//   Jolt の ObjectLayer = (ユーザーのレイヤー << 1) | 動くか（0 = 静的、1 = キネマティック / 動的 / キャラ）
//   BroadPhaseLayer は従来どおり 2 つ（0 = 静的、1 = 動く）。ObjectLayerPairFilter だけが行列を引く。
//
// 衝突するかどうか:
//   ・静的 vs 静的は常に false（従来どおり。Jolt は静的同士を見ない）
//   ・それ以外はレイヤー同士の行列が true のときだけ true（既定は全部 true = 従来の挙動と同じ）
//
// 保存先は assets/physics_layers.json（physics/PhysicsLayersIo.cpp）。ファイルが無ければ既定のまま。

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace dx12e::physlayers
{

constexpr int      kLayerCount = 32;
constexpr int      kObjectLayerCount = kLayerCount * 2;   // Jolt の ObjectLayer の個数
constexpr uint32_t kAllMask = 0xFFFFFFFFu;

// 既定の名前つきレイヤー
constexpr int kDefault       = 0;
constexpr int kPlayer        = 1;
constexpr int kEnemy         = 2;
constexpr int kProjectile    = 3;
constexpr int kTrigger       = 4;
constexpr int kIgnoreRaycast = 5;

// クエリ（レイ / キャスト / オーバーラップ）の mask の既定: 全レイヤーから IgnoreRaycast を除いたもの
constexpr uint32_t kDefaultQueryMask = kAllMask & ~(1u << kIgnoreRaycast);

// ---- ObjectLayer の符号化 ----
constexpr uint32_t ClampLayer(int layer) { return layer < 0 ? 0u : (layer >= kLayerCount ? static_cast<uint32_t>(kLayerCount - 1) : static_cast<uint32_t>(layer)); }
constexpr bool     ValidLayer(int layer) { return layer >= 0 && layer < kLayerCount; }
constexpr uint16_t EncodeObjectLayer(bool moving, int layer) { return static_cast<uint16_t>((ClampLayer(layer) << 1) | (moving ? 1u : 0u)); }
constexpr bool     IsMovingObjectLayer(uint32_t objectLayer) { return (objectLayer & 1u) != 0u; }
constexpr int      UserLayerOf(uint32_t objectLayer) { return static_cast<int>((objectLayer >> 1) & 31u); }
constexpr uint32_t LayerBit(int layer) { return 1u << ClampLayer(layer); }

class LayerTable
{
public:
    LayerTable() { Reset(); }

    // 既定（名前 6 個 + 全部衝突）へ戻す
    void Reset()
    {
        for (auto& n : m_names) n.clear();
        m_names[kDefault]       = "Default";
        m_names[kPlayer]        = "Player";
        m_names[kEnemy]         = "Enemy";
        m_names[kProjectile]    = "Projectile";
        m_names[kTrigger]       = "Trigger";
        m_names[kIgnoreRaycast] = "IgnoreRaycast";
        m_rows.fill(kAllMask);
    }

    // ---- 名前 ----
    const std::string& Name(int i) const { return m_names[ClampLayer(i)]; }   // 未命名は ""
    std::string DisplayName(int i) const   // UI 用。未命名は "Layer 7"
    {
        const std::string& n = Name(i);
        return n.empty() ? "Layer " + std::to_string(ClampLayer(i)) : n;
    }
    bool SetName(int i, const std::string& name)
    {
        if (!ValidLayer(i)) return false;
        m_names[static_cast<size_t>(i)] = name;
        return true;
    }
    // 名前（大文字小文字を区別しない）から番号。無ければ -1。空の名前は引けない。
    int Find(const std::string& name) const
    {
        if (name.empty()) return -1;
        for (int i = 0; i < kLayerCount; ++i)
            if (EqualNoCase(m_names[static_cast<size_t>(i)], name)) return i;
        return -1;
    }
    // "Layer 7" の形も受ける（UI / MCP が未命名レイヤーを指すとき）
    int FindOrIndex(const std::string& s) const
    {
        const int i = Find(s);
        if (i >= 0) return i;
        if (s.size() > 6 && s.compare(0, 6, "Layer ") == 0)
        {
            int v = 0;
            for (size_t k = 6; k < s.size(); ++k)
            {
                if (s[k] < '0' || s[k] > '9') return -1;
                v = v * 10 + (s[k] - '0');
                if (v > 99) return -1;
            }
            return ValidLayer(v) ? v : -1;
        }
        return -1;
    }

    // ---- 衝突行列（対称）----
    bool Collides(int a, int b) const { return (m_rows[ClampLayer(a)] & LayerBit(b)) != 0u; }
    void SetCollides(int a, int b, bool on)
    {
        if (!ValidLayer(a) || !ValidLayer(b)) return;
        const uint32_t ba = LayerBit(a), bb = LayerBit(b);
        if (on) { m_rows[static_cast<size_t>(a)] |= bb;  m_rows[static_cast<size_t>(b)] |= ba; }
        else    { m_rows[static_cast<size_t>(a)] &= ~bb; m_rows[static_cast<size_t>(b)] &= ~ba; }
    }
    // レイヤー a が衝突する相手のビット列（bit j = j と衝突する）
    uint32_t CollisionMask(int a) const { return m_rows[ClampLayer(a)]; }

    // Jolt の ObjectLayerPairFilter が引く判定（Jolt のスレッドから呼ばれる。読み取りだけ）
    bool ShouldCollide(uint32_t objectLayerA, uint32_t objectLayerB) const
    {
        if (!IsMovingObjectLayer(objectLayerA) && !IsMovingObjectLayer(objectLayerB)) return false;   // 静的同士は従来どおり見ない
        return Collides(UserLayerOf(objectLayerA), UserLayerOf(objectLayerB));
    }

    // 名前の並びからビットマスク。未知の名前は unknown へ積む（呼び出し側が警告 / エラーにする）。
    uint32_t MaskOf(const std::vector<std::string>& names, std::vector<std::string>* unknown = nullptr) const
    {
        uint32_t m = 0;
        for (const auto& n : names)
        {
            const int i = FindOrIndex(n);
            if (i >= 0) m |= LayerBit(i);
            else if (unknown) unknown->push_back(n);
        }
        return m;
    }

    // 既定のままか（保存するか・「変更あり」表示の判定）
    bool IsDefault() const
    {
        const LayerTable d;
        return *this == d;
    }

    bool operator==(const LayerTable& o) const { return m_names == o.m_names && m_rows == o.m_rows; }
    bool operator!=(const LayerTable& o) const { return !(*this == o); }

    // 変更のたびに増える番号（デバッグ・UI の再描画判定用）。コピー / 比較には含めない。
    uint32_t Revision() const { return m_revision; }
    void Touch() { ++m_revision; }

private:
    static char Lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }
    static bool EqualNoCase(const std::string& a, const std::string& b)
    {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (Lower(a[i]) != Lower(b[i])) return false;
        return true;
    }

    std::array<std::string, kLayerCount> m_names;
    std::array<uint32_t, kLayerCount>    m_rows{};   // m_rows[i] の bit j = i と j が衝突する
    uint32_t                             m_revision = 0;
};

// プロジェクトのレイヤー表（1 つ。assets/physics_layers.json）。エディタ・物理・Lua・MCP がここを読み書きする。
// ★メインスレッドからだけ書き換える（物理のステップ中に変えない）。
inline LayerTable& Project()
{
    static LayerTable t;
    return t;
}

} // namespace dx12e::physlayers
