#pragma once
// ===========================================================================
// BarrierBatch（W2-CF2 / F1-a）: バリアを溜めて Flush で 1 回だけ発行する。デストラクタでも Flush する。
//   caps.enhancedBarriers && caps.list7 なら ID3D12GraphicsCommandList7::Barrier（Enhanced Barriers）。
//   無ければ（または forceLegacy / --force-legacy-barriers）、同じ記述を legacy の D3D12_RESOURCE_STATES へ写して ResourceBarrier を 1 回。
//   どちらの経路でも、同じ呼び出し列から同じ依存（実行順序とメモリの可視性）が出ることを狙う。ゴールデンは両経路でビット一致。
//   使うのは VG と InstanceGpu の「内部だけが使うバッファ」。深度やシーンの RT のような共有のリソースは legacy の追跡のまま
//   （同じサブリソースで legacy と Enhanced を混ぜない。境界は COMMON）。
//   1 つのリソースに対しては、そのリソースを持つ側が「最初から最後まで BarrierBatch だけ」で状態を動かす。
// ===========================================================================
#include <Windows.h>

#include <directx/d3d12.h>

#include <array>

#include "core/Types.h"

namespace dx12e
{

struct DeviceCaps;   // DeviceCaps.h（型は .cpp だけが要る）

class BarrierBatch
{
public:
    // 統計の区分（perf_stats の barrierCalls / barriers。VG のバリアの API 呼び出しの増減を見るため）。
    enum class Owner : u32 { Other = 0, Vg = 1, InstanceGpu = 2, Count = 3 };

    // list は Flush まで生きている必要がある。caps は読むだけ（コピーしない。コンストラクタの間だけ参照する）。
    BarrierBatch(ID3D12GraphicsCommandList* list, const DeviceCaps& caps, bool forceLegacy = false, Owner owner = Owner::Other);
    // list だけから caps を引く版（デバイスごとに 1 回だけ問い合わせて覚える）。--force-legacy-barriers はここで効く。
    explicit BarrierBatch(ID3D12GraphicsCommandList* list, Owner owner = Owner::Other);
    ~BarrierBatch();
    BarrierBatch(const BarrierBatch&) = delete;
    BarrierBatch& operator=(const BarrierBatch&) = delete;

    // この Batch が Enhanced の経路か。
    bool IsEnhanced() const { return m_enhanced; }

    // バッファ（レイアウトが無い）。res が nullptr なら何もしない。
    void Buffer(ID3D12Resource* res, D3D12_BARRIER_SYNC sb, D3D12_BARRIER_ACCESS ab, D3D12_BARRIER_SYNC sa, D3D12_BARRIER_ACCESS aa);
    // テクスチャ。legacy の経路では layout を D3D12_RESOURCE_STATES へ写す（表に無い layout は COMMON 扱い）。
    void Texture(ID3D12Resource* res, D3D12_BARRIER_SUBRESOURCE_RANGE range, D3D12_BARRIER_LAYOUT lb, D3D12_BARRIER_LAYOUT la,
                 D3D12_BARRIER_SYNC sb, D3D12_BARRIER_ACCESS ab, D3D12_BARRIER_SYNC sa, D3D12_BARRIER_ACCESS aa);
    // UAV バリア。res == nullptr は「全部」（Enhanced では global バリア。UAV → UAV、全シェーダ段）。
    // res がバッファで、同じ Batch に res の Buffer() が既にあれば、その遷移が UAV の書き込みを含めて覆うので足さない。
    void Uav(ID3D12Resource* res);
    // legacy の状態追跡のまま使うテクスチャ（深度やシーンの RT のように、他の経路と共有するもの）の遷移。
    // Enhanced の経路でも ResourceBarrier のまま発行する（Flush では Barrier() の前に 1 回の ResourceBarrier として出す。
    // 同じ Flush の中の Enhanced のバリアとは別のリソースであること）。ALL_SUBRESOURCES。
    void LegacyTransition(ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);
    // 便利: バッファの legacy 状態 → legacy 状態を、上の表で sync / access へ写して Buffer() する。before == after の UAV は Uav() 扱い。
    void BufferState(ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);

    // 溜めたバリアを発行する。空なら何もしない（API 呼び出しも数えない）。
    void Flush();

    // 溜まっている数（テスト用）。
    u32 Pending() const { return m_count; }

    // ---- 全体の設定 / 統計 ----
    // 起動引数 --force-legacy-barriers / 環境変数 DX12_FORCE_LEGACY_BARRIERS=1（BarrierBatch.cpp が初回に見る。main.cpp は触らない）。立っていると、どの BarrierBatch も legacy の経路を取る。
    static void SetForceLegacyGlobal(bool on);
    static bool ForceLegacyGlobal();

    struct Stats
    {
        u64 calls    = 0;   // Barrier() / ResourceBarrier() の API 呼び出しの数
        u64 barriers = 0;   // 発行したバリアの記述子の数
    };
    static Stats GetStats(Owner owner);
    static void  ResetStats();

    // ---- 写像（テスト用に公開）----
    // legacy の状態 → Enhanced の sync / access（バッファ用）。「before 側」「after 側」で同じ値を使う。
    static void StateToSyncAccess(D3D12_RESOURCE_STATES state, D3D12_BARRIER_SYNC& sync, D3D12_BARRIER_ACCESS& access);
    // Enhanced の access（と sync）→ legacy の状態（バッファ用）。COMMON / NO_ACCESS は COMMON。
    static D3D12_RESOURCE_STATES AccessToState(D3D12_BARRIER_ACCESS access, D3D12_BARRIER_SYNC sync);
    // Enhanced の layout → legacy の状態（テクスチャ用）。
    static D3D12_RESOURCE_STATES LayoutToState(D3D12_BARRIER_LAYOUT layout, D3D12_BARRIER_ACCESS access, D3D12_BARRIER_SYNC sync);

private:
    enum class Kind : u8 { Buffer, Texture, Uav, UavAll, LegacyTex };
    struct Entry
    {
        Kind                           kind = Kind::Buffer;
        ID3D12Resource*                res = nullptr;
        D3D12_BARRIER_SUBRESOURCE_RANGE range{};
        D3D12_BARRIER_LAYOUT           lb = D3D12_BARRIER_LAYOUT_UNDEFINED, la = D3D12_BARRIER_LAYOUT_UNDEFINED;
        D3D12_BARRIER_SYNC             sb = D3D12_BARRIER_SYNC_NONE, sa = D3D12_BARRIER_SYNC_NONE;
        D3D12_BARRIER_ACCESS           ab = D3D12_BARRIER_ACCESS_NO_ACCESS, aa = D3D12_BARRIER_ACCESS_NO_ACCESS;
        D3D12_RESOURCE_STATES          stB = D3D12_RESOURCE_STATE_COMMON, stA = D3D12_RESOURCE_STATE_COMMON;   // LegacyTex 用
    };
    static constexpr u32 kMax = 24;   // 溜める上限（超えたら自動で Flush）

    void Push(const Entry& e);
    void FlushEnhanced();
    void FlushLegacy();

    ID3D12GraphicsCommandList*  m_list = nullptr;
    ID3D12GraphicsCommandList7* m_list7 = nullptr;
    bool                        m_enhanced = false;
    Owner                       m_owner = Owner::Other;
    u32                         m_count = 0;
    std::array<Entry, kMax>     m_e{};
};

} // namespace dx12e
