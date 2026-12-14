#pragma once
// ===========================================================================
// D5-2: Lua の debug.line / sphere / box / arrow / text / text2d の受け皿（純ロジック。GPU 不要でテストできる）。
//
//   * 無効（SetEnabled(false)）の間は Add* が何もしない＝配布ゲーム・表示 OFF では 1 本も溜めない（ゴールデン不変）。
//   * 寿命: sec == 0 は「次のシミュレーション更新まで 1 フレーム」。sec > 0 はその秒数（シミュレーション時間で減る＝
//     一時停止中は消えない / 時間倍率にも従う）。
//   * 本数の上限: 線 kMaxLines / 文字 kMaxTexts。超えた分は黙って捨てる（dropped に数える）。
//   * 描き方（線の展開・色）はここで決め、描画側（PhysicsDebugRenderer / ImGui オーバーレイ）は
//     AppendLines / texts() を読むだけ。
// ===========================================================================
#include "core/Types.h"
#include <DirectXMath.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace dx12e
{

class DebugDrawQueue
{
public:
    static constexpr std::size_t kMaxLines = 20000;   // 線分の本数（頂点バッファ 65536 本のうち物理・ナビと分け合う余裕を残す）
    static constexpr std::size_t kMaxTexts = 256;
    static constexpr std::size_t kMaxTextLen = 160;   // 文字数（バイト）の上限
    static constexpr f32 kMaxSeconds = 600.0f;

    struct Line
    {
        DirectX::XMFLOAT3 a, b, color;
        f32  remain = 0.0f;       // 残り秒（frameOnly のとき未使用）
        bool frameOnly = true;    // sec == 0
        bool depth = false;       // 深度テストあり
    };
    struct Text
    {
        DirectX::XMFLOAT3 pos;    // text: ワールド / text2d: x,y = 画面 px（z 未使用）
        DirectX::XMFLOAT3 color;
        std::string msg;
        f32  remain = 0.0f;
        bool frameOnly = true;
        bool screen = false;      // true = text2d
    };

    void SetEnabled(bool e) { m_enabled = e; if (!e) Clear(); }
    bool Enabled() const    { return m_enabled; }
    bool Empty() const      { return m_lines.empty() && m_texts.empty(); }
    void Clear()            { m_lines.clear(); m_texts.clear(); }

    const std::vector<Line>& lines() const { return m_lines; }
    const std::vector<Text>& texts() const { return m_texts; }
    u32 dropped() const { return m_dropped; }

    // シミュレーション更新の頭で 1 回呼ぶ（Lua を走らせる前）。dt はシミュレーション dt。
    void Tick(f32 dt)
    {
        auto alive = [dt](auto& it) -> bool
        {
            if (it.frameOnly) return false;
            it.remain -= dt;
            return it.remain > 0.0f;
        };
        m_lines.erase(std::remove_if(m_lines.begin(), m_lines.end(), [&](Line& l) { return !alive(l); }), m_lines.end());
        m_texts.erase(std::remove_if(m_texts.begin(), m_texts.end(), [&](Text& t) { return !alive(t); }), m_texts.end());
        m_dropped = 0;
    }

    // ---- 追加（無効なら即 return）----
    void AddLine(const DirectX::XMFLOAT3& a, const DirectX::XMFLOAT3& b, const DirectX::XMFLOAT3& color, f32 sec, bool depth)
    {
        if (!m_enabled) return;
        if (m_lines.size() >= kMaxLines) { ++m_dropped; return; }
        Line l{ a, b, color, 0.0f, true, depth };
        Life(sec, l.remain, l.frameOnly);
        m_lines.push_back(l);
    }

    void AddSphere(const DirectX::XMFLOAT3& c, f32 r, const DirectX::XMFLOAT3& color, f32 sec, bool depth, int segments = 16)
    {
        if (!m_enabled) return;
        if (!(r > 0.0f)) r = 0.0f;
        segments = std::clamp(segments, 6, 64);
        // 3 つの大円（XY / YZ / XZ）
        for (int axis = 0; axis < 3; ++axis)
        {
            DirectX::XMFLOAT3 prev{};
            for (int i = 0; i <= segments; ++i)
            {
                const f32 t = static_cast<f32>(i) / static_cast<f32>(segments) * DirectX::XM_2PI;
                const f32 u = std::cos(t) * r, v = std::sin(t) * r;
                DirectX::XMFLOAT3 p = c;
                if (axis == 0) { p.x += u; p.y += v; }
                else if (axis == 1) { p.y += u; p.z += v; }
                else { p.x += u; p.z += v; }
                if (i > 0) AddLine(prev, p, color, sec, depth);
                prev = p;
            }
        }
    }

    // rotDeg = オイラー角（度。Transform と同じ x,y,z）。
    void AddBox(const DirectX::XMFLOAT3& center, const DirectX::XMFLOAT3& half, const DirectX::XMFLOAT3& rotDeg,
                const DirectX::XMFLOAT3& color, f32 sec, bool depth)
    {
        if (!m_enabled) return;
        using namespace DirectX;
        const XMMATRIX rot = XMMatrixRotationRollPitchYaw(XMConvertToRadians(rotDeg.x), XMConvertToRadians(rotDeg.y), XMConvertToRadians(rotDeg.z));
        XMFLOAT3 p[8];
        for (int i = 0; i < 8; ++i)
        {
            const XMVECTOR o = XMVectorSet((i & 1) ? half.x : -half.x, (i & 2) ? half.y : -half.y, (i & 4) ? half.z : -half.z, 0.0f);
            XMStoreFloat3(&p[i], XMVectorAdd(XMVector3Transform(o, rot), XMLoadFloat3(&center)));
        }
        static const int kEdges[12][2] = { {0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7} };
        for (const auto& e : kEdges) AddLine(p[e[0]], p[e[1]], color, sec, depth);
    }

    // 矢印: from → to。鏃は長さの 1/5（最大 0.5）。
    void AddArrow(const DirectX::XMFLOAT3& from, const DirectX::XMFLOAT3& to, const DirectX::XMFLOAT3& color, f32 sec, bool depth)
    {
        if (!m_enabled) return;
        using namespace DirectX;
        AddLine(from, to, color, sec, depth);
        const XMVECTOR a = XMLoadFloat3(&from), b = XMLoadFloat3(&to);
        const XMVECTOR d = XMVectorSubtract(b, a);
        const f32 len = XMVectorGetX(XMVector3Length(d));
        if (!(len > 1e-5f)) return;
        const XMVECTOR dir = XMVectorScale(d, 1.0f / len);
        const f32 head = std::min(0.5f, len * 0.2f);
        // dir に直交する 2 本
        XMVECTOR ref = (std::fabs(XMVectorGetY(dir)) < 0.99f) ? XMVectorSet(0, 1, 0, 0) : XMVectorSet(1, 0, 0, 0);
        const XMVECTOR u = XMVector3Normalize(XMVector3Cross(dir, ref));
        const XMVECTOR v = XMVector3Cross(dir, u);
        const XMVECTOR baseP = XMVectorSubtract(b, XMVectorScale(dir, head));
        const f32 w = head * 0.45f;
        const XMVECTOR offs[4] = { XMVectorScale(u, w), XMVectorScale(u, -w), XMVectorScale(v, w), XMVectorScale(v, -w) };
        for (const XMVECTOR& o : offs)
        {
            XMFLOAT3 q;
            XMStoreFloat3(&q, XMVectorAdd(baseP, o));
            AddLine(q, to, color, sec, depth);
        }
    }

    void AddText(const DirectX::XMFLOAT3& pos, const std::string& msg, const DirectX::XMFLOAT3& color, f32 sec, bool screen)
    {
        if (!m_enabled) return;
        if (m_texts.size() >= kMaxTexts) { ++m_dropped; return; }
        Text t{ pos, color, msg.substr(0, kMaxTextLen), 0.0f, true, screen };
        Life(sec, t.remain, t.frameOnly);
        m_texts.push_back(std::move(t));
    }

    // 描画側: 深度なし / 深度ありの線を頂点（a, b, color）の並びで出す。戻り値は追加した線の本数。
    template <class Out>
    std::size_t Flatten(bool depth, Out&& emit) const
    {
        std::size_t n = 0;
        for (const Line& l : m_lines)
            if (l.depth == depth) { emit(l.a, l.b, l.color); ++n; }
        return n;
    }

private:
    static void Life(f32 sec, f32& remain, bool& frameOnly)
    {
        if (!(sec > 0.0f)) { frameOnly = true; remain = 0.0f; return; }   // 0 / 負 / NaN は 1 フレーム
        frameOnly = false;
        remain = std::min(sec, kMaxSeconds);
    }

    bool m_enabled = false;
    u32  m_dropped = 0;
    std::vector<Line> m_lines;
    std::vector<Text> m_texts;
};

} // namespace dx12e
