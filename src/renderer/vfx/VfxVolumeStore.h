#pragma once
// 焼いた立体（.uvol）の読み込みと GPU の置き場。LayerRenderer が 1 つ持つ。
//   * ファイル読み・検算・並べ替え・GPU メモリの確保は裏のスレッド。描画のスレッドは、毎フレーム少しずつ写すコマンドを積むだけ。
//   * パスごとに 1 つ。何個置いても GPU メモリは増えない。
//   * 版 1: 濃さと温度の BC4 を、読み込み時に 1 枚の BC5（R 濃さ、G 温度）へ組み替える。1 回の読み取りで両方取れる。
//   * 版 2（中身のある塊だけ）: 縮めたままのファイルをメモリに持ち、GPU には数コマぶんの枠だけを置く。要るコマを裏のスレッドで展開し、先のコマも読んでおく。
#include <directx/d3d12.h>
#include <wrl/client.h>

#include <future>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "renderer/RenderStageHooks.h"
#include "renderer/vfx/VfxVolume.h"

namespace dx12e::vfx
{

struct VolumeGpu
{
    VolumeInfo  info;
    VolumeTiles tiles;
    u32 texSrv = 0xFFFFFFFFu, motionSrv = 0xFFFFFFFFu, tableSrv = 0xFFFFFFFFu;
    // 版 2: texSrv = 濃さの塊、motionSrv = 速度の塊、tableSrv = ページ表、tempSrv = 温度と土の塊
    u32 tempSrv = 0xFFFFFFFFu, pageStride = 0;
    BrickAtlas atlas[3];             // 濃さ、温度と土、速度
    std::vector<int> slotFrame;      // 枠に入っているコマ（-1 = 空）
    int SlotOf(u32 frame) const { for (size_t i = 0; i < slotFrame.size(); ++i) if (slotFrame[i] == static_cast<int>(frame)) return static_cast<int>(i); return -1; }
};
struct VolumeWant { std::string path; float t = 0.0f; };

class VolumeStore
{
public:
    ~VolumeStore();
    void BeginFrame() { ++m_frame; }
    // 主ビューの更新で毎フレーム呼ぶ。true = もう待たなくてよい（使える、または読めないと分かった）。wait = 終わるまで待って一度に写す（seek と決定論の撮影）
    bool Request(StageCtx& ctx, const std::string& path, u32 assetGen, bool wait);
    // 版 2: これから描く時刻のコマを枠へ入れる。描く直前に、同じコマンドリストで呼ぶ。wait = 大きな素材でも展開を待つ（撮影と seek）
    void Stream(StageCtx& ctx, const std::vector<VolumeWant>& wants, bool wait);
    const VolumeGpu* Find(const std::string& path) const;   // 使えるものだけ
    std::string LastError() const;
    u64 VramBytes() const { return m_vram; }

private:
    struct Loaded
    {
        std::string error;
        VolumeGpu   gpu;
        Microsoft::WRL::ComPtr<ID3D12Resource> tex, motion, table, upload;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT texFp{}, motionFp{};
        u64 tableOfs = 0, vram = 0;
        // 版 2
        std::shared_ptr<const std::vector<u8>> file;
        Microsoft::WRL::ComPtr<ID3D12Resource> temp;
        BrickUpload layout;
        struct Frame { Microsoft::WRL::ComPtr<ID3D12Resource> upload; std::string error; };
        struct Job { u32 frame = 0; std::future<Frame> done; };
        std::vector<Job> jobs;
        std::vector<u32> slotUsed;      // 最後に要ったフレーム（古い枠から使い回す）
        std::string frameError;         // 展開できなかったコマ（1 回だけ知らせる）
    };
    struct Entry
    {
        std::future<std::unique_ptr<Loaded>> future;
        std::unique_ptr<Loaded> data;
        std::string error;
        u32 gen = 0, slice = 0, frame = 0;   // slice = 写し終えた奥行き, frame = 最後に写したフレーム
        bool ready = false;
    };
    static std::unique_ptr<Loaded> Load(ID3D12Device* dev, const std::string& path, u64 usedVram);
    static void LoadBricks(ID3D12Device* dev, const std::string& path, Loaded& out, u64 usedVram);
    static Loaded::Frame DecodeFrame(ID3D12Device* dev, const Loaded& l, u32 frame);
    static bool PutFrame(ID3D12GraphicsCommandList* cmd, Loaded& l, u32 slot, u32 frame, Loaded::Frame& f);
    bool Fail(Entry& e, const std::string& path, const std::string& why);

    std::map<std::string, Entry> m_entries;
    u32 m_frame = 1;
    u64 m_vram = 0;
};

} // namespace dx12e::vfx
