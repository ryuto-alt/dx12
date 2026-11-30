#include "graphics/RenderBackendExt.h"
#include "core/Application.h"   // RenderBackendExtDeleter の宣言
#include "renderer/CsmStaticCache.h"   // W2-C5
#include "graphics/PsoCache.h"         // W2-CF1

namespace dx12e
{
void RenderBackendExtDeleter::operator()(RenderBackendExt* p) const { delete p; }

// W2-C1: 実体（CsmStaticCache / PsoCache / UploadRing）はまだ無いので、メンバーは常に null。
// 実体を作る項目（C5 / CF1 / CF4）が、自分のヘッダをここで include して `delete p;` に差し替える。
void CsmStaticCacheDeleter::operator()(CsmStaticCache* p) const { delete p; }   // W2-C5
void PsoCacheDeleter::operator()(PsoCache* p) const { delete p; }   // W2-CF1
void UploadRingDeleter::operator()(UploadRing* p) const { (void)p; }
} // namespace dx12e
