#pragma once
// ===== UI v2: 形の層（CPU 側。ImDrawList のコールバックで SDF 図形のバッチを差し込む）=====
//
//   paint::FillRRect(dl, rect, corners, col);   // ImGui の AddRectFilled などと同じ感覚で、描いた順に重なる
//
// 仕組み:
//   ・図形は Shape（80B のインスタンス）として 1 フレーム分を 1 本の配列に積む（ShapeStore）。
//   ・ImDrawList には AddCallback で「バッチ i を描け」を差し込む。連続する図形（間に ImGui の描画が無く、クリップ矩形が同じ）は同じバッチにまとめる。
//   ・コールバックの直後に ImDrawCallback_ResetRenderState を足し、ImGui の PSO / ルートシグネチャ / ビューポートを戻させる。
//   ・実際の描画（PSO・アップロード）は UiV2Renderer.cpp。このファイルは D3D12 を知らない（テストが ImDrawList だけで順序を検査できる）。
//   ・頂点の形式（ImDrawVert）は変えない。
// ★座標・太さ・半径はすべて「物理 px」（ui::Px を通した後の値）。ここでは倍率を掛けない。
// ★ui.v2 が OFF（ShapeStore::Enabled() == false）の間は何も積まず、ImDrawList にも触らない。

#include <imgui.h>

#include <cstdint>
#include <vector>

#include "gui/uiv2/GraphiteTokensV2.h"

namespace dx12e::ui::v2
{

enum class ShapeKind : uint32_t
{
    Fill = 0,           // 角丸矩形の塗り
    Stroke = 1,         // 角丸矩形の縁（prm.x = 太さ, prm.y = 位置 0 内 / 1 中 / 2 外）
    Shadow = 2,         // 外側の影（prm = ぼかし, オフセット x, y, 広がり）
    InnerShadow = 3,    // 内側の影（prm = ぼかし, オフセット x, y）
    TopHighlight = 4,   // 上辺のハイライト（prm.x = 太さ）
    Line = 5,           // 線分（rect = x0,y0,x1,y1。prm.x = 太さ, prm.y = 端 0 丸 / 1 平ら）
    Arc = 6,            // 円弧（rect = 中心 x, y, 半径, 未使用。radii.x/y = 始点・終点の角度。prm.x = 太さ, prm.y = 端）
};

// GPU のインスタンス。UiShapes.hlsl の Shape と一致（StructuredBuffer。80B）。
struct Shape
{
    float rect[4];
    float radii[4];
    float color[4];   // 非乗算の sRGB（0..1）
    float prm[4];
    uint32_t kind;
    uint32_t pad[3];
};
static_assert(sizeof(Shape) == 80, "Shape は 80B（HLSL の StructuredBuffer と一致）");

struct Batch { uint32_t first = 0; uint32_t count = 0; };

struct Rect { float x0 = 0, y0 = 0, x1 = 0, y1 = 0; };
struct Corners
{
    float tl = 0, tr = 0, br = 0, bl = 0;
    static constexpr Corners All(float r) { return Corners{r, r, r, r}; }
};
enum class StrokeAlign : int { Inside = 0, Center = 1, Outside = 2 };
enum class Cap : int { Round = 0, Flat = 1 };

// 1 フレーム分の図形の置き場（UI スレッド専用）。
class ShapeStore
{
public:
    static constexpr uint32_t kMaxShapes = 32768;

    static ShapeStore& Get();

    // ui.v2 の ON/OFF。OFF の間は paint:: が何もしない。
    void SetEnabled(bool on) { m_enabled = on; }
    bool Enabled() const { return m_enabled; }

    // フレームの先頭で呼ぶ（積んだ図形とバッチを捨てる）。
    void Begin();

    const std::vector<Shape>& Shapes() const { return m_shapes; }
    const std::vector<Batch>& Batches() const { return m_batches; }
    uint32_t Overflow() const { return m_overflow; }          // 上限を超えて捨てた図形の数（累計）
    uint32_t ShapesThisFrame() const { return static_cast<uint32_t>(m_shapes.size()); }

    // 実際に描く関数（Renderer が差す）。batchIndex のバッチを clip（ImGui の ClipRect。物理 px）で描く。
    using DrawHook = void (*)(uint32_t batchIndex, const ImVec4& clipRect);
    void SetDrawHook(DrawHook h) { m_hook = h; }
    DrawHook GetDrawHook() const { return m_hook; }

    // 内部: 図形を 1 つ積み、dl の末尾のバッチへ入れる（または新しいバッチを作ってコールバックを差す）。
    Shape* Push(ImDrawList* dl);

    // テスト用: dl の CmdBuffer が「バッチのコールバック」かどうか。
    static bool IsBatchCallback(const ImDrawCmd& cmd);

private:
    bool m_enabled = false;
    std::vector<Shape> m_shapes;
    std::vector<Batch> m_batches;
    DrawHook m_hook = nullptr;
    uint32_t m_overflow = 0;
};

namespace paint
{
// paint:: の引数の型（v2 の名前を paint:: からも引けるようにする）。
using ::dx12e::ui::v2::Rect;
using ::dx12e::ui::v2::Corners;
using ::dx12e::ui::v2::StrokeAlign;
using ::dx12e::ui::v2::Cap;

// 1px に画素合わせした値（四捨五入）。
inline float SnapPx(float v) { return static_cast<float>(static_cast<long>(v + (v >= 0.0f ? 0.5f : -0.5f))); }
inline Rect Snap(Rect r) { return {SnapPx(r.x0), SnapPx(r.y0), SnapPx(r.x1), SnapPx(r.y1)}; }

// 塗り（角ごとの半径）。
void FillRRect(ImDrawList* dl, Rect r, Corners c, ImU32 col);
// 縁。thick <= 1 のときは矩形の座標と太さを整数の画素へ合わせる（1px の線は常にくっきり）。
void StrokeRRect(ImDrawList* dl, Rect r, Corners c, float thick, StrokeAlign align, ImU32 col);
// 外側の影（caster = 影を落とす図形）。ぼかしは SDF の減衰（ガウスではない）。
void Shadow(ImDrawList* dl, Rect caster, Corners c, float dx, float dy, float blur, float spread, ImU32 col);
// 内側の影（入力欄の凹み）。
void InnerShadow(ImDrawList* dl, Rect r, Corners c, float dx, float dy, float blur, ImU32 col);
// 上辺の 1px ハイライト（角丸に沿う）。
void TopHighlight(ImDrawList* dl, Rect r, Corners c, float thick, ImU32 col);
// 線分。
void Line(ImDrawList* dl, float x0, float y0, float x1, float y1, float thick, Cap cap, ImU32 col);
// 円弧（a0 → a1 は角度が増える向き = 時計回り。ラジアン）。
void Arc(ImDrawList* dl, float cx, float cy, float radius, float a0, float a1, float thick, Cap cap, ImU32 col);
// 円（塗り）と輪。
void Circle(ImDrawList* dl, float cx, float cy, float radius, ImU32 col);
void Ring(ImDrawList* dl, float cx, float cy, float radius, float thick, ImU32 col);
// 1px のヘアライン（整数座標に合わせた塗り矩形）。
void HLine(ImDrawList* dl, float x0, float x1, float y, ImU32 col);
void VLine(ImDrawList* dl, float x, float y0, float y1, ImU32 col);

// 浮くもの（e1 / e2 / e3）の影 2 層 + 1px の縁。面の塗りは呼び出し側が後から描く。scale = DPI 倍率。
void Elevated(ImDrawList* dl, Rect r, float radius, const tok::Elevation& e, float scale);
// ボタンの凸（縁 + 上辺ハイライト + 1px の影）。面の塗りは呼び出し側が先に描く。
void RaisedFrame(ImDrawList* dl, Rect r, float radius, float scale);
// 入力欄の凹み（面 + 縁 + 内側の影）。
void WellFrame(ImDrawList* dl, Rect r, float radius, float scale);

// tok の色（0xRRGGBBAA）→ ImU32。
inline ImU32 C(tok::Rgba c) { return tok::ToImU32(c); }
} // namespace paint

} // namespace dx12e::ui::v2
