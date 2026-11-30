#pragma once
// レンダーバックエンドの拡張メンバの入口（W05-01b では枠だけ。中身は F1〜F3 / W1 の C が書く）。
// Application.h は凍結なので、C のレンダリング状態はここへ足す（Application の private からだけ触る）。
#include "core/Types.h"
#include "graphics/PipelineState.h"

#include <memory>

namespace dx12e
{
// W2-C1: 実体は以後の項目が作る。ここは前方宣言だけ（重いヘッダへ依存を持ち込まない）。
class CsmStaticCache;   // C5（renderer/CsmStaticCache.h。C の所有）
class PsoCache;         // CF1（graphics/PsoCache.h。CF の所有）
class UploadRing;       // CF4（graphics/UploadRing.h。CF の所有）

// 実体が不完全型のうちは unique_ptr の既定の削除が使えない（~RenderBackendExt が不完全型の delete になる）ので、
// 削除だけを RenderBackendExt.cpp へ外出しした deleter を使う。実体を作る項目が、その .cpp で自分のヘッダを include し
// 該当の operator() を `delete p;` に差し替える（それまでは null のまま使われる前提）。
struct CsmStaticCacheDeleter { void operator()(CsmStaticCache* p) const; };
struct PsoCacheDeleter       { void operator()(PsoCache* p) const; };
struct UploadRingDeleter     { void operator()(UploadRing* p) const; };

// フレームの遅延（SwapChain の待ち可能オブジェクト）の状態。CF3 / CF5 が欄を足す。W2-C1 では形だけ（何も読まない）。
struct LatencyState
{
    bool initialized = false;
};

// W1-C6: Epic の動的 CSM（2048 D16 × 3、pancaking）の状態と PSO。epicDynamicCsm が立つまで何も作らない。
struct EpicCsmState
{
    bool  active = false;      // D16 × 3 の影マップへ切り替え済み（m_shadowMapDirty で作り直す）
    bool  psosValid = false;
    float biasScale = 0.0f;    // PSO を作ったときの倍率
    int   depthBias = 0;
    float slopeBias = 0.0f;
    bool  dirty = false;       // シェーダの再読込みなどで作り直しが要る
    bool  buildFailed = false; // PSO を作れなかった（dirty になるまで再試行しない）
    bool  pancake = true;      // PSO を作ったときの pancaking（DepthClip=FALSE と、カリングから near 面を外す）
    bool  sceneV2 = false;     // W2-C6: 今フレーム、適用済みの状態が全面 V2（UpdateEpicCsm が毎フレーム書く。静的層を主の影として読んでよいか）
    std::unique_ptr<PipelineState> stat, inst, skin;            // 静的 / インスタンシング / スキンド
    std::unique_ptr<PipelineState> maskStat, maskInst, maskSkin; // MASK 版
};

struct RenderBackendExt
{
    EpicCsmState epicCsm;
    // ---- W2-C1: 形だけ。C は csmCache、CF は pso / upload / latency の中身だけを実装する（このヘッダは動かさない）。
    //      4 つとも既定は null / 空＝何も作らず、何も読まれない。 ----
    std::unique_ptr<CsmStaticCache, CsmStaticCacheDeleter> csmCache;   // C5
    std::unique_ptr<PsoCache, PsoCacheDeleter>             pso;        // CF1
    std::unique_ptr<UploadRing, UploadRingDeleter>         upload;     // CF4
    LatencyState                                           latency;    // CF3 / CF5
};
} // namespace dx12e
