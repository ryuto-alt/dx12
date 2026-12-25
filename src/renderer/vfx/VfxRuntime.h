#pragma once
// ===========================================================================
// UnoFX の実行時の窓口（W1-BD4）。renderer（VfxSystem）と、アプリ / MCP（core/mcp/ApplicationMcpLaneB.cpp）の間の口。
//   * Host: アプリが入れるコールバック（レジストリ・フレーム時間・品質プリセット・保留中の配置）。renderer は Application を知らない。
//   * 要求: vfx_seek などが積み、VfxSystem が次のフレームで消化する（メインスレッド専用。ロックなし）。
//   * 統計: VfxSystem が書き、vfx_stats が読む。
// ===========================================================================
#include <entt/entt.hpp>

#include <string>
#include <vector>

#include "core/Types.h"
#include "renderer/vfx/VfxCapture.h"
#include "renderer/vfx/VfxScreenState.h"

namespace dx12e::vfx
{

// 品質プリセットの VFX の追加の構成（W2-D3）。Epic / High は halfRes = true、Cinematic は false（QualityPresetTable.inc の UNO_QP_VFX_EXT）
struct QualityEx
{
    bool halfRes = false;
    bool physicalLights = false;   // 場面のライティング単位が「物理」（灯りの減衰の式が変わる）
};

struct Host
{
    void* user = nullptr;
    entt::registry* (*registry)(void* user) = nullptr;            // 今のシーンのレジストリ（無ければ nullptr）
    float           (*frameDt)(void* user) = nullptr;             // このフレームの実時間の dt（秒）。決定論キャプチャ中は 0
    void            (*quality)(void* user, float& emissionMul, u32& maxParticles) = nullptr;   // 品質プリセットの VFX の行（maxParticles 0 = 上限なし）
    // W2-D3: 品質プリセットの VFX の構成（vfx.halfRes）。null のときは全部既定（halfRes = false = 半解像度にしない）。quality は従来どおり残す。
    void            (*qualityEx)(void* user, QualityEx& out) = nullptr;
    void            (*pollPending)(void* user) = nullptr;         // 保留中の配置（pendingVfxPlace）を消化する
    // assets 相対パスのファイルを読む（プロジェクトに無ければエンジン同梱の assets から。空なら見つからない）。null なら vfs だけ。
    std::vector<u8> (*readAsset)(void* user, const std::string& rel) = nullptr;
    // 撮影・決定論の実行の最中か。true の間は、裏で作っているもの（PSO・立体・ノイズ）を待ってから描く（絵を欠けさせない）。null なら false
    bool            (*mustWait)(void* user) = nullptr;
};

// 使う前に用意しておくエフェクト（assets 相対の .uvfx）
struct PreloadRequest
{
    std::string asset;
    bool        volumes = false;   // 焼いた立体も GPU に置いておく（false = PSO だけ）
};

struct SeekRequest
{
    entt::entity entity = entt::null;   // null = 全部
    double       t = 0.0;               // 秒
    bool         resume = false;        // true なら seek 後に再生を続ける。false なら止めたまま
};

struct InstanceStat
{
    u32    entity = 0;
    u32    emitter = 0;
    u32    cap = 0;
    u32    spawned = 0;       // 通し番号（これまでに放出した数）
    u32    alive = 0;         // GPU が数えた生存数（数フレーム遅れ。wave 集約のアトミック）
    double time = 0.0;
    bool   paused = false;
    bool   finished = false;
};

// layers / lights / events を持つエフェクトの時計（エンティティごとに 1 つ）
struct FxStat
{
    u32    entity = 0;
    double time = 0.0;
    bool   paused = false;
    bool   finished = false;
};

// vfx_probe（W2-D1）: seek の直後などに、粒子の位置・速度・flags を GPU から読み戻した 1 枚の記録。
struct ProbeParticle
{
    float pos[3] = {0, 0, 0};
    float vel[3] = {0, 0, 0};
    float age = 0.0f, life = 0.0f;
    u32   id = 0, flags = 0;
};
struct ProbeInstance
{
    u32  entity = 0, emitter = 0, cap = 0;
    bool truncated = false;           // cap が読み戻しの上限（kProbeMaxParticles）を超えていた
    std::vector<ProbeParticle> alive;   // 生きている粒子（slot の順）
};
struct ProbeSnapshot
{
    bool valid = false;
    u64  computeSerial = 0;           // この記録を取った時点のシミュレーションの回数（Stats::computeSerial と比べて、その後に進んだか分かる）
    std::vector<ProbeInstance> list;
};
inline constexpr u32 kProbeMaxParticles = 16384;   // 1 インスタンスあたりの読み戻しの上限

struct Stats
{
    u64    computeSerial = 0;   // シミュレーションを記録した回数（vfx_probe の鮮度の判定用）
    bool   gpuReady = false;
    bool   gpuFailed = false;   // GPU リソース / パイプラインを作れなかった（lastError に理由）
    u32    poolUsed = 0;
    u32    poolCapacity = 0;
    u32    instances = 0;
    u64    vramBytes = 0;
    // W2-D2（グローバルソート）。sorted = ソート済みの描画へ入れたインスタンスの数、sortOverflow = kSortMax を超えて従来の経路へ回したインスタンスの数、
    // sortCapacity = 今のソートの件数（2 の冪。ソートしていなければ 0）。
    u32    sorted = 0;
    u32    sortOverflow = 0;
    // W2-D3（半解像度の合成）。halfInstances = 半解像度の組へ入れたインスタンスの数、lowResActive = 今フレーム半解像度の合成を記録した、
    // lowResEdgePct = 合成で nearest-depth を選んだ（深度の段差の）画素の全解像度に対する割合（%。数フレーム遅れの読み戻し）、
    // lowResWidth / lowResHeight = 半解像度の RT の大きさ、velocityInstances = 速度を書くインスタンスの数、lowResFallback = 半解像度を要求したが全解像度で描いた。
    u32    halfInstances = 0;
    bool   lowResActive = false;
    float  lowResEdgePct = 0.0f;
    u32    lowResWidth = 0, lowResHeight = 0;
    u32    velocityInstances = 0;
    bool   lowResFallback = false;
    u32    sortCapacity = 0;
    std::vector<InstanceStat> list;
    float  volumeQuality = 1.0f; // 立体が多くて下げた画質（一番低いもの。1 = 下げていない）
    bool   layersHalf = false;   // layers の半解像度の合成をした（主ビュー）
    u32    layersDrawn = 0;   // 主ビューで直近に描いた layers の数
    u32    layersActive = 0;  // 今フレームの時刻に見える layers の数（画面外も数える。反応マスクの要否に使う）
    std::vector<FxStat> fx;
    u32    psoPending = 0;     // 裏で作っている PSO の仕事の数（0 = 全部出来ている）
    u32    layersWaiting = 0;  // 主ビューで直近に、準備が終わらず描かなかった layers の数
    std::string lastError;
};

class Runtime
{
public:
    static Runtime& Get();

    void SetHost(const Host& h) { m_host = h; m_hasHost = true; }
    void ClearHost() { m_host = Host{}; m_hasHost = false; }
    bool HasHost() const { return m_hasHost && m_host.registry != nullptr; }
    const Host& GetHost() const { return m_host; }

    void RequestSeek(const SeekRequest& r) { m_seeks.push_back(r); }
    bool HasSeeks() const { return !m_seeks.empty(); }
    // アセットの世代。置いた（vfx_place / ダブルクリック）ときに進める。VfxSystem は世代が変わるとファイルの内容を見直す
    //   （編集した .uvfx の再読み込み。読めなかったものの再試行）。
    void BumpAssetGeneration() { ++m_assetGen; }
    u32  AssetGeneration() const { return m_assetGen; }
    // true なら保留中の配置はアプリが毎フレームの更新（VfxTick）で消化する。false の間は VfxSystem が従来どおり描画中に消化する
    // 画面の反応（.uvfx の screen[]）。VfxSystem が主ビューの更新で書き、ポストの最後のパスと Application の dt が読む
    void SetScreen(const ScreenState& s) { m_screen = s; }
    const ScreenState& Screen() const { return m_screen; }
    float ScreenTimeScale() const { return m_screen.timeScale; }
    void SetScreenAmount(float a) { m_screenAmount = a >= 0.0f ? (a < 1.0f ? a : 1.0f) : 0.0f; }   // Lua の fx:setScreenAmount
    float ScreenAmount() const { return m_screenAmount; }
    void SetShot(const ShotSample& s) { m_shot = s; }   // 時間をかけて描く撮影の、今のフレームの値（Application が毎フレーム書く）
    const ShotSample& Shot() const { return m_shot; }
    void SetTickDriven(bool v) { m_tickDriven = v; }
    bool TickDriven() const { return m_tickDriven; }
    // W2-D3: VFX の反応マスクの被覆（K8）の opt-in。既定 false（TAA v2 quality=1 にしても被覆は描かず、加算 / sort:none も従来の経路のまま）。
    //   set_taa_v2 vfxCoverage:true で ON。セッション限り（シーンへは保存しない）。残光 30% 削減が未達のため（MAIN 裁定）
    void SetReactiveCoverage(bool v) { m_reactiveCoverage = v; }
    bool ReactiveCoverage() const { return m_reactiveCoverage; }
    // 先読み: 場面を読み込んだとき（使うエフェクトの一覧）と Lua の fx:preload が積み、VfxSystem が裏で用意する。PreloadBusy = まだ終わっていない
    void RequestPreload(PreloadRequest r) { m_preload.push_back(std::move(r)); m_preloadBusy = true; }
    bool HasPreload() const { return !m_preload.empty(); }
    std::vector<PreloadRequest> TakePreload() { std::vector<PreloadRequest> v; v.swap(m_preload); return v; }
    void SetPreloadBusy(bool v) { m_preloadBusy = v || !m_preload.empty(); }
    bool PreloadBusy() const { return m_preloadBusy && !m_stats.gpuFailed; }
    // このフレームは、裏で作っているものを待つ（seek と撮影と決定論の実行。VfxSystem が主ビューの更新で書く）
    void SetWaitGpu(bool v) { m_waitGpu = v; }
    bool WaitGpu() const { return m_waitGpu; }
    std::vector<SeekRequest> TakeSeeks() { std::vector<SeekRequest> v; v.swap(m_seeks); return v; }

    // vfx_probe: 要求（次の Update が、その時点のプールを読み戻しへ積む。数フレーム後に PublishProbe）
    void RequestProbe() { m_probeWanted = true; }
    bool TakeProbeWanted() { const bool w = m_probeWanted; m_probeWanted = false; return w; }
    void PublishProbe(ProbeSnapshot&& p) { m_probe = std::move(p); }
    const ProbeSnapshot& GetProbe() const { return m_probe; }

    void PublishStats(Stats&& s) { m_stats = std::move(s); }
    const Stats& GetStats() const { return m_stats; }
    // GPU の初期化に失敗したことを統計へ即座に出す（VfxSystem が失敗した瞬間に 1 回呼ぶ。統計は初期値へ戻して gpuFailed / lastError だけ立てる。PublishStats は上書きなので、以後 gpuFailed を保つのは VfxSystem が作る Stats に m_gpuFailed / m_gpuError を写す側）。
    //   黙って無効にせず、vfx_stats の gpuFailed / lastError で外から見えるようにする（FU-E-19）。
    void ReportGpuFailure(const std::string& reason);
    // 失敗の 1 行説明（ログ・MCP のエラー文・UI 用）。失敗していなければ空。
    std::string DescribeGpuFailure() const;

private:
    Host m_host;
    bool m_hasHost = false;
    bool m_tickDriven = false;
    bool m_reactiveCoverage = false;
    ScreenState m_screen;
    ShotSample m_shot;
    float m_screenAmount = 1.0f;
    u32  m_assetGen = 0;
    std::vector<SeekRequest> m_seeks;
    std::vector<PreloadRequest> m_preload;
    bool m_preloadBusy = false, m_waitGpu = false;
    Stats m_stats;
    bool m_probeWanted = false;
    ProbeSnapshot m_probe;
};

} // namespace dx12e::vfx
