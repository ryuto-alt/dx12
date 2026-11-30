// インスペクターの節の表（W2-A8a。InspectorSectionList.inc の X マクロから InspectorSections() を作る）。
#include "editor/InspectorSectionRegistry.h"

#include <algorithm>
#include <vector>

namespace dx12e
{

// 条件と描画の関数は表から宣言を起こす（本体は節ごとの .cpp）。
#define X(id, order, applies, draw) bool applies(const entt::registry&, const EditorContext&); void draw(InspectorSectionCtx&);
#include "editor/panels/inspector/InspectorSectionList.inc"
#undef X

std::span<const InspectorSectionDesc> InspectorSections()
{
    // 末尾の番兵（表が空でも配列の大きさが 0 にならない）。defaultOrder の昇順（同順位は表の並び）に 1 度だけ並べる。
    static const InspectorSectionDesc kRaw[] = {
#define X(id, order, applies, draw) { id, order, applies, draw },
#include "editor/panels/inspector/InspectorSectionList.inc"
#undef X
        { nullptr, 0, nullptr, nullptr },
    };
    static const std::vector<InspectorSectionDesc> kSorted = []
    {
        std::vector<InspectorSectionDesc> v(kRaw, kRaw + (sizeof(kRaw) / sizeof(kRaw[0]) - 1));
        std::stable_sort(v.begin(), v.end(), [](const InspectorSectionDesc& a, const InspectorSectionDesc& b) { return a.defaultOrder < b.defaultOrder; });
        return v;
    }();
    return std::span<const InspectorSectionDesc>(kSorted.data(), kSorted.size());
}

} // namespace dx12e
