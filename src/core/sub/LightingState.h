#pragma once
// ===========================================================================
// LightingState（R4 段 5）: クラスタードライティング / デカール / ライトクッキー・IES / IBL セットの LRU。
//   旧 Application のメンバ m_clusteredLighting m_clusterLights m_decalSystem m_decalAtlas* m_decalSrvDirty m_lightCookies
//   m_decalEntries m_decalGpu m_iblCache m_iblParkedEnvTex m_iblParkedEnvSrv m_iblTick（対応表は docs/REFACTOR_MAP.md の R4 段 5）。
//   使う側はこのヘッダだけを include して `Sub<LightingState>()` を呼ぶ。名前は旧メンバから `m_` だけを外した。
//   ★GPU リソース（clusteredLighting / decalSystem / lightCookies / iblParkedEnvTex）を持つ。解放は Application::Shutdown の元の位置
//     （clusteredLighting → decalSystem → … → lightCookies の順。iblParkedEnvTex は ReleaseIblEnvResources）で明示的に行う（順序は変えていない）。
//     decalAtlasTex は ResourceManager のキャッシュが所有する非所有ポインタ。
// ===========================================================================
#include "core/Types.h"
#include "graphics/Texture.h"                 // unique_ptr<Texture>[] のデストラクタに完全型が要る
#include "renderer/ClusteredLightCulling.h"   // unique_ptr のデストラクタ / LightGPU を値で持つ
#include "renderer/DecalSystem.h"             // 同上（DecalGPU）
#include "renderer/IblSetCache.h"             // IblSetCache（値）/ kMaxSets
#include "renderer/LightCookieSystem.h"       // unique_ptr のデストラクタに完全型が要る
#include "renderer/LtcTables.h"               // 同上（W3-C4）

#include <DirectXMath.h>

#include <memory>
#include <string>
#include <vector>

namespace dx12e
{
struct LightingState
{
    // ---- クラスタードライティング（Forward+）----
    std::unique_ptr<ClusteredLightCulling> clusteredLighting;
    // 毎フレームのライト収集バッファ（再確保を避けるためメンバで使い回す）
    std::vector<ClusteredLightCulling::LightGPU> clusterLights;

    // ---- デカール（クラスタードフォワードデカール）----
    std::unique_ptr<DecalSystem> decalSystem;
    // シーン設定 decalAtlas の解決キャッシュ。パスが変わったときだけ SRV を貼り直す。
    std::string decalAtlasLoaded;
    u32         decalAtlasSrvIndex = 0xFFFFFFFFu;
    // t21 の SRV を「宛先へ作り直す」ために実体が要る（ResourceManager のキャッシュが所有者）。
    Texture*    decalAtlasTex      = nullptr;
    bool        decalSrvDirty      = true;
    // 毎フレームのデカール収集バッファ。sortOrder 昇順に並べてから GPU へ送る＝重ね順が「下から上へ」で決まる。
    struct DecalEntry { int sortOrder; DecalSystem::DecalGPU gpu; };
    std::vector<DecalEntry>            decalEntries;
    std::vector<DecalSystem::DecalGPU> decalGpu;

    // ---- スポットのクッキー / IES（slot11 テーブルの t31 / t32）----
    std::unique_ptr<LightCookieSystem> lightCookies;

    // ---- 面光源（W3-C4 / LS-06）: LTC の表（t35。V2 のシーンに面光源が現れた最初のフレームに作る）と、集計（lint / MCP 用）----
    std::unique_ptr<LtcTables> ltcTables;
    bool ltcTableWritten = false;        // 全フレームの t35 へ SRV を書いた
    u32  areaLightsTotal = 0;            // 今フレーム収集した面光源の数（無効を除く）
    u32  areaLightsLtc = 0;              // うち LTC（type 2/3/4）で送った数
    u32  areaLightsRepPoint = 0;         // うち代表点（中心のスポット）へ縮退した数（V2 だが上限超過 / mode=1 / 表なし）
    u32  areaLightsV1Fallback = 0;       // うち V1 のシーンで縮退した数（scene_lint の AREA_LIGHT_V1_FALLBACK）

    // ---- IBL セットの LRU（最大 3 セット。シーン切替で同じ環境へ戻るとき焼き直さない）----
    //   アクティブなセットの環境キューブは Application の m_envCubeTex / m_envCubeSrvIndex。
    //   アクティブでないセットの物はここへ退避する（セットを上書きするまで生かす）。
    IblSetCache              iblCache;
    std::unique_ptr<Texture> iblParkedEnvTex[IblSetCache::kMaxSets];
    u32                      iblParkedEnvSrv[IblSetCache::kMaxSets] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
    u64                      iblTick = 0;
};
}
