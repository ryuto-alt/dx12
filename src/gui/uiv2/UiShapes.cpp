#include "gui/uiv2/UiShapes.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dx12e::ui::v2
{

namespace
{
// ImDrawList のコールバック。UserCallbackData = バッチ番号 + 1。
void BatchCallback(const ImDrawList* /*dl*/, const ImDrawCmd* cmd)
{
    ShapeStore& s = ShapeStore::Get();
    const ShapeStore::DrawHook hook = s.GetDrawHook();
    if (!hook) return;
    const uint32_t idx = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cmd->UserCallbackData)) - 1u;
    hook(idx, cmd->ClipRect);
}

bool SameClip(const ImVec4& a, const ImVec4& b) { return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w; }

void SetColor(Shape& s, ImU32 col)
{
    s.color[0] = static_cast<float>((col >> IM_COL32_R_SHIFT) & 0xFF) / 255.0f;
    s.color[1] = static_cast<float>((col >> IM_COL32_G_SHIFT) & 0xFF) / 255.0f;
    s.color[2] = static_cast<float>((col >> IM_COL32_B_SHIFT) & 0xFF) / 255.0f;
    s.color[3] = static_cast<float>((col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
}

Shape* Begin(ImDrawList* dl, ShapeKind kind, ImU32 col)
{
    Shape* s = ShapeStore::Get().Push(dl);
    if (!s) return nullptr;
    std::memset(s, 0, sizeof(Shape));
    s->kind = static_cast<uint32_t>(kind);
    SetColor(*s, col);
    return s;
}

void SetRect(Shape& s, Rect r, Corners c)
{
    s.rect[0] = r.x0; s.rect[1] = r.y0; s.rect[2] = r.x1; s.rect[3] = r.y1;
    s.radii[0] = c.tl; s.radii[1] = c.tr; s.radii[2] = c.br; s.radii[3] = c.bl;
}

bool Degenerate(Rect r) { return !(r.x1 > r.x0) || !(r.y1 > r.y0); }
} // namespace

ShapeStore& ShapeStore::Get()
{
    static ShapeStore s;
    return s;
}

void ShapeStore::Begin()
{
    m_shapes.clear();
    m_batches.clear();
    if (m_shapes.capacity() == 0) m_shapes.reserve(2048);
}

bool ShapeStore::IsBatchCallback(const ImDrawCmd& cmd) { return cmd.UserCallback == &BatchCallback; }

Shape* ShapeStore::Push(ImDrawList* dl)
{
    if (!m_enabled || !dl) return nullptr;
    if (m_shapes.size() >= kMaxShapes) { ++m_overflow; return nullptr; }

    // 直前が「バッチ + ResetRenderState + 空のコマンド」で、図形が連続し、クリップ矩形が同じなら同じバッチへ入れる。
    ImVector<ImDrawCmd>& cmds = dl->CmdBuffer;
    if (cmds.Size >= 3)
    {
        const ImDrawCmd& cur = cmds[cmds.Size - 1];
        const ImDrawCmd& rst = cmds[cmds.Size - 2];
        const ImDrawCmd& bat = cmds[cmds.Size - 3];
        if (cur.ElemCount == 0 && cur.UserCallback == nullptr && rst.UserCallback == ImDrawCallback_ResetRenderState && IsBatchCallback(bat))
        {
            const uint32_t idx = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(bat.UserCallbackData)) - 1u;
            if (idx < m_batches.size())
            {
                Batch& b = m_batches[idx];
                if (b.first + b.count == m_shapes.size() && SameClip(bat.ClipRect, cur.ClipRect))
                {
                    ++b.count;
                    m_shapes.emplace_back();
                    return &m_shapes.back();
                }
            }
        }
    }

    const uint32_t idx = static_cast<uint32_t>(m_batches.size());
    m_batches.push_back(Batch{static_cast<uint32_t>(m_shapes.size()), 1});
    dl->AddCallback(&BatchCallback, reinterpret_cast<void*>(static_cast<uintptr_t>(idx) + 1u));
    dl->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
    m_shapes.emplace_back();
    return &m_shapes.back();
}

namespace paint
{

void FillRRect(ImDrawList* dl, Rect r, Corners c, ImU32 col)
{
    if (Degenerate(r) || (col >> IM_COL32_A_SHIFT) == 0) return;
    if (Shape* s = Begin(dl, ShapeKind::Fill, col)) SetRect(*s, r, c);
}

void StrokeRRect(ImDrawList* dl, Rect r, Corners c, float thick, StrokeAlign align, ImU32 col)
{
    if (Degenerate(r) || thick <= 0.0f || (col >> IM_COL32_A_SHIFT) == 0) return;
    if (thick <= 1.0f + 1e-3f)
    {
        r = Snap(r);
        thick = 1.0f;
        if (Degenerate(r)) return;
    }
    if (Shape* s = Begin(dl, ShapeKind::Stroke, col))
    {
        SetRect(*s, r, c);
        s->prm[0] = thick;
        s->prm[1] = static_cast<float>(static_cast<int>(align));
    }
}

void Shadow(ImDrawList* dl, Rect caster, Corners c, float dx, float dy, float blur, float spread, ImU32 col)
{
    if (Degenerate(caster) || (col >> IM_COL32_A_SHIFT) == 0) return;
    if (Shape* s = Begin(dl, ShapeKind::Shadow, col))
    {
        SetRect(*s, caster, c);
        s->prm[0] = blur; s->prm[1] = dx; s->prm[2] = dy; s->prm[3] = spread;
    }
}

void InnerShadow(ImDrawList* dl, Rect r, Corners c, float dx, float dy, float blur, ImU32 col)
{
    if (Degenerate(r) || (col >> IM_COL32_A_SHIFT) == 0) return;
    if (Shape* s = Begin(dl, ShapeKind::InnerShadow, col))
    {
        SetRect(*s, r, c);
        s->prm[0] = blur; s->prm[1] = dx; s->prm[2] = dy;
    }
}

void TopHighlight(ImDrawList* dl, Rect r, Corners c, float thick, ImU32 col)
{
    if (Degenerate(r) || (col >> IM_COL32_A_SHIFT) == 0) return;
    if (Shape* s = Begin(dl, ShapeKind::TopHighlight, col))
    {
        SetRect(*s, r, c);
        s->prm[0] = thick;
    }
}

void Line(ImDrawList* dl, float x0, float y0, float x1, float y1, float thick, Cap cap, ImU32 col)
{
    if (thick <= 0.0f || (col >> IM_COL32_A_SHIFT) == 0) return;
    if (Shape* s = Begin(dl, ShapeKind::Line, col))
    {
        s->rect[0] = x0; s->rect[1] = y0; s->rect[2] = x1; s->rect[3] = y1;
        s->prm[0] = thick; s->prm[1] = static_cast<float>(static_cast<int>(cap));
    }
}

void Arc(ImDrawList* dl, float cx, float cy, float radius, float a0, float a1, float thick, Cap cap, ImU32 col)
{
    if (thick <= 0.0f || radius <= 0.0f || (col >> IM_COL32_A_SHIFT) == 0) return;
    if (Shape* s = Begin(dl, ShapeKind::Arc, col))
    {
        s->rect[0] = cx; s->rect[1] = cy; s->rect[2] = radius;
        s->radii[0] = a0; s->radii[1] = a1;
        s->prm[0] = thick; s->prm[1] = static_cast<float>(static_cast<int>(cap));
    }
}

void Circle(ImDrawList* dl, float cx, float cy, float radius, ImU32 col)
{
    FillRRect(dl, Rect{cx - radius, cy - radius, cx + radius, cy + radius}, Corners::All(radius), col);
}

void Ring(ImDrawList* dl, float cx, float cy, float radius, float thick, ImU32 col)
{
    StrokeRRect(dl, Rect{cx - radius, cy - radius, cx + radius, cy + radius}, Corners::All(radius), thick, StrokeAlign::Center, col);
}

void HLine(ImDrawList* dl, float x0, float x1, float y, ImU32 col)
{
    const float yy = SnapPx(y);
    FillRRect(dl, Rect{SnapPx(x0), yy, SnapPx(x1), yy + 1.0f}, Corners{}, col);
}

void VLine(ImDrawList* dl, float x, float y0, float y1, ImU32 col)
{
    const float xx = SnapPx(x);
    FillRRect(dl, Rect{xx, SnapPx(y0), xx + 1.0f, SnapPx(y1)}, Corners{}, col);
}

void Elevated(ImDrawList* dl, Rect r, float radius, const tok::Elevation& e, float scale)
{
    const Corners c = Corners::All(radius);
    Shadow(dl, r, c, 0.0f, e.wide.dy * scale, e.wide.blur * scale, 0.0f, tok::ToImU32(e.wide.color));
    Shadow(dl, r, c, 0.0f, e.narrow.dy * scale, e.narrow.blur * scale, 0.0f, tok::ToImU32(e.narrow.color));
    // 1px の縁は面の外側に付く（box-shadow: 0 0 0 1px）。
    const float px = std::max(1.0f, std::floor(scale + 0.5f));
    StrokeRRect(dl, r, c, px, StrokeAlign::Outside, tok::ToImU32(e.edge));
}

void RaisedFrame(ImDrawList* dl, Rect r, float radius, float scale)
{
    const Corners c = Corners::All(radius);
    const float px = std::max(1.0f, std::floor(scale + 0.5f));
    Shadow(dl, r, c, 0.0f, 1.0f * scale, 2.0f * scale, 0.0f, tok::ToImU32(0x00000066));
    StrokeRRect(dl, r, c, px, StrokeAlign::Inside, tok::ToImU32(tok::kRaisedRing));
    const Rect in{r.x0 + px, r.y0 + px, r.x1 - px, r.y1 - px};
    TopHighlight(dl, in, Corners::All(std::max(0.0f, radius - px)), px, tok::ToImU32(0xFFFFFF12));
}

void WellFrame(ImDrawList* dl, Rect r, float radius, float scale)
{
    const Corners c = Corners::All(radius);
    const float px = std::max(1.0f, std::floor(scale + 0.5f));
    FillRRect(dl, r, c, tok::ToImU32(tok::kWell));
    const Rect in{r.x0 + px, r.y0 + px, r.x1 - px, r.y1 - px};
    InnerShadow(dl, in, Corners::All(std::max(0.0f, radius - px)), 0.0f, 1.0f * scale, 3.0f * scale, tok::ToImU32(0x0000008C));
    StrokeRRect(dl, r, c, px, StrokeAlign::Inside, tok::ToImU32(tok::kWellRing));
}

} // namespace paint

} // namespace dx12e::ui::v2
