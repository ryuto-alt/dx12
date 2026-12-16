#include "gui/uiv2/UiV2Guard.h"

#include <imgui.h>

namespace dx12e::ui::v2::guard
{

bool BatchInRange(uint32_t first, uint32_t count, uint32_t uploaded)
{
    if (count == 0 || first >= uploaded) return false;
    return count <= uploaded - first;   // 引き算は first < uploaded で安全（桁あふれしない）
}

bool DescriptorInRange(uint64_t ptr, uint64_t base, uint32_t stride, uint32_t capacity)
{
    if (base == 0 || stride == 0 || capacity == 0 || ptr < base) return false;
    const uint64_t off = ptr - base;
    return (off % stride) == 0 && (off / stride) < capacity;
}

SanitizeResult SanitizeTextureIds(ImDrawData* dd, uint64_t base, uint32_t stride, uint32_t capacity)
{
    SanitizeResult r;
    if (!dd || base == 0 || stride == 0 || capacity == 0) return r;
    for (int n = 0; n < dd->CmdListsCount; ++n)
    {
        ImDrawList* dl = dd->CmdLists[n];
        for (int i = 0; i < dl->CmdBuffer.Size; ++i)
        {
            ImDrawCmd& c = dl->CmdBuffer[i];
            if (c.UserCallback != nullptr) continue;
            if (c.TexRef._TexData != nullptr) continue;   // ImGui 管理のテクスチャ（バックエンドが同じヒープから作る）
            ++r.checked;
            const uint64_t id = static_cast<uint64_t>(c.TexRef._TexID);
            if (DescriptorInRange(id, base, stride, capacity)) continue;
            if (r.fixed == 0) r.firstBad = id;
            ++r.fixed;
            c.TexRef._TexID = static_cast<ImTextureID>(base);   // ヒープ内の有効な位置（描かないので中身は読まれない）
            c.ElemCount = 0;
        }
    }
    return r;
}

} // namespace dx12e::ui::v2::guard
