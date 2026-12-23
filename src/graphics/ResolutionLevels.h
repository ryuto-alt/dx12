#pragma once
// ===========================================================================
// 動的解像度（DRS）の RT の入れ替え。
//
// 方式: 内部解像度を数段階（レベル）に決め、内部解像度の RT 1 枚ごとに「最大レベルが入る大きさの ID3D12Heap」を 1 つ持つ。
//   各レベルの大きさのテクスチャは同じヒープの同じ位置に置く（CreatePlacedResource。D3D12 のエイリアス）。
//   ・VRAM は最大レベルの 1 枚分のまま（レベル数を増やしても増えない）
//   ・切り替えは「どのテクスチャを使うか」の差し替え + エイリアスバリア + DiscardResource だけ。WaitIdle も確保も無い
//   ・シェーダから見える記述子はレベルごとに別の番号（飛行中のフレームが読む記述子を上書きしない）
//   ・全部のシェーダが「RT の全面 = シーン」のまま動く（サブ矩形の UV を足さない = 既存の .cso を変えない）
//
// 履歴（前フレームを読む RT）: エイリアスで中身が消えるので、読む側は「書くとき」まで旧レベルのまま置く（KeepHistory / SyncForWrite）。
//   履歴は UV で引くため、旧レベルの大きさのまま読んで構わない。
//
// OFF のとき（Active() == false）はこのファイルの処理は何も走らず、RenderTarget は従来どおり CreateCommittedResource で作る。
// ===========================================================================
#include <directx/d3d12.h>
#include <wrl/client.h>

#include <functional>
#include <memory>
#include <vector>

#include "core/Types.h"

namespace dx12e
{
class DescriptorHeap;
class GraphicsDevice;
class RenderTarget;

namespace reslevel
{
// ---- 全体の状態（描画スレッドだけが触る）----
// maxW/maxH = 最大レベルの内部解像度。ヒープの大きさを決めるのに使う。
void Begin(u32 maxW, u32 maxH);
void End();
bool Active();
// 準備中（全レベルを順に作っている間）。履歴の RT もその場で作り、中身は捨てる。
void SetWarming(bool on);
// 履歴の RT を Resize で触らず、書く直前まで旧レベルのまま残すべきか（Active かつ準備中でない）。
bool KeepHistory();
// 今のレベルの内部解像度（ヒープの大きさの見積もりに使う: 最大 / 今 の比）
void SetCurrent(u32 w, u32 h);
// 終了処理の始め（GPU アイドル）に呼ぶ。以後は記述子をヒープへ返さない（ヒープの方が先に消えることがある）。
void Shutdown();

// RenderTarget::Resize をレベルの差し替えとして扱う区間。内部解像度の RT を Resize する所だけを囲む
// （ポスト後段・スクリーンシェーダーなど表示解像度の RT は囲まない = 従来どおり）。
struct Scope
{
    Scope();
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};
bool InScope();

// 差し替えたテクスチャの有効化（エイリアスバリア → 遷移 → Discard）をまとめて記録する。
// フレームの先頭（どのパスよりも前）と、フレームの途中で差し替えた直後に呼ぶ。
void Flush(ID3D12GraphicsCommandList* cmd);

// 履歴の RT を、書く直前に今の大きさへ差し替える。差し替えたら true（状態は初期状態へ戻る）。Active でなければ何もしない。
bool SyncForWrite(ID3D12GraphicsCommandList* cmd, GraphicsDevice& device, RenderTarget& rt, u32 w, u32 h);

// End()（GPU アイドル）で呼ばれる後始末。毎フレーム走るとは限らないパス（反応マスク・半解像度の粒子・水面・雲の影・VG）は、
// 動的解像度が終わった後に自分の Ensure が呼ばれないと段階の組を持ち続けるので、ここで手放す。寿命は持ち主と同じ。
struct EndHook
{
    explicit EndHook(std::function<void()> f);
    ~EndHook();
    EndHook(const EndHook&) = delete;
    EndHook& operator=(const EndHook&) = delete;
    std::function<void()> fn;
};

struct Stats { u64 heapBytes = 0; u32 heaps = 0; u32 textures = 0; u64 switches = 0; u64 created = 0; };
Stats GetStats();
} // namespace reslevel

// 1 枚の RT（または UAV / 深度）の、レベルごとのテクスチャの組。
class LeveledTexture
{
public:
    struct Entry
    {
        u32 w = 0, h = 0;
        Microsoft::WRL::ComPtr<ID3D12Resource> res;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;   // 使っていない間の、置いていった状態
        u32 desc = 0xFFFFFFFFu, descCount = 0;                       // シェーダから見える記述子（レベルごと）
    };

    LeveledTexture() = default;
    ~LeveledTexture() { Reset(); }
    LeveledTexture(const LeveledTexture&) = delete;
    LeveledTexture& operator=(const LeveledTexture&) = delete;

    // desc の大きさのテクスチャへ差し替える（無ければ作る）。leaving = 今まで使っていたテクスチャの現在の状態。
    // 戻った後の状態は initial（実際の遷移は次の reslevel::Flush が記録する）。created = 今作った（記述子を書くこと）。
    // descCount > 0 なら srvHeap から記述子をその数だけ確保する。失敗したら nullptr。
    Entry* Use(ID3D12Device* dev, const D3D12_RESOURCE_DESC& desc, const D3D12_CLEAR_VALUE* clear,
               D3D12_RESOURCE_STATES initial, D3D12_RESOURCE_STATES leaving,
               DescriptorHeap* srvHeap, u32 descCount, bool& created);
    Entry* Current() const { return m_cur; }
    bool   Empty() const { return m_entries.empty(); }
    // 全部手放す（GPU が使い終えてから解放。記述子も返す）
    void   Reset();

private:
    Microsoft::WRL::ComPtr<ID3D12Heap>  m_heap;
    u64                                 m_heapSize = 0;
    std::vector<std::unique_ptr<Entry>> m_entries;
    Entry*                              m_cur = nullptr;
    DescriptorHeap*                     m_srvHeap = nullptr;
};

} // namespace dx12e
