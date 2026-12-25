#include "renderer/vfx/VfxVolumeStore.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <exception>
#include <vector>

#include "core/Logger.h"
#include "core/PathResolver.h"
#include "core/vfs/Compression.h"
#include "core/vfs/Vfs.h"
#include "graphics/DeferredRelease.h"
#include "graphics/DescriptorHeap.h"
#include "renderer/vfx/VfxRuntime.h"

using Microsoft::WRL::ComPtr;

namespace dx12e::vfx
{
namespace
{
constexpr u32 kNone = 0xFFFFFFFFu;
constexpr u64 kCopyBytesPerFrame = 4ull << 20;   // 1 フレームに写す量（読み込みの間もコマを落とさない）
// 版 2: GPU に置く枠。6 コマは必ず持つ（今の 2 コマ + 先読み + 出だしの 2 コマ）。1 種 48MB・素材の合計 256MB まで、置けるだけ増やす（時刻の違う物を並べて置くため）
constexpr u32 kMinSlots = 6, kMaxSlots = 24, kPinned = 2, kAhead = 2;
constexpr u64 kSlotBudget = 48ull << 20, kTotalBudget = 256ull << 20, kLiveFrameBytes = 6ull << 20;   // これより大きいコマ（映像用）は、ふだんは待たずに近いコマで代える
constexpr D3D12_RESOURCE_STATES kReadState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

D3D12_RESOURCE_DESC Tex3D(DXGI_FORMAT f, u32 w, u32 h, u32 d)
{
    D3D12_RESOURCE_DESC r{};
    r.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    r.Width = w; r.Height = h; r.DepthOrArraySize = static_cast<UINT16>(d); r.MipLevels = 1;
    r.Format = f; r.SampleDesc = {1, 0};
    return r;
}
D3D12_RESOURCE_DESC Buffer(u64 size)
{
    D3D12_RESOURCE_DESC r{};
    r.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    r.Width = size; r.Height = 1; r.DepthOrArraySize = 1; r.MipLevels = 1;
    r.SampleDesc = {1, 0}; r.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return r;
}
bool Create(ID3D12Device* dev, D3D12_HEAP_TYPE heap, const D3D12_RESOURCE_DESC& d, D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource>& out)
{
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = heap;
    return SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&out)));
}
} // namespace

VolumeStore::~VolumeStore()
{
    // 記述子は返さない（LayerRenderer のデストラクタと同じ理由: SRV ヒープは先に破棄済み）。読み込み中の future は、ここで終わりを待つ
    for (auto& kv : m_entries)
    {
        if (!kv.second.data) continue;
        Loaded& l = *kv.second.data;
        DeferredRelease::DeferObject(l.tex);
        DeferredRelease::DeferObject(l.motion);
        DeferredRelease::DeferObject(l.temp);
        DeferredRelease::DeferObject(l.table);
        DeferredRelease::DeferObject(l.upload);
        for (auto& j : l.jobs) j.done.wait();
    }
}

// 裏のスレッド
std::unique_ptr<VolumeStore::Loaded> VolumeStore::Load(ID3D12Device* dev, const std::string& path, u64 usedVram)
{
    auto out = std::make_unique<Loaded>();
    try
    {
        const Host& host = Runtime::Get().GetHost();
        std::vector<u8> bytes = host.readAsset ? host.readAsset(host.user, path) : vfs::ReadAsset(path);
        if (bytes.empty()) { out->error = "ファイルが無い / 読めない"; return out; }
        VolumeInfo& v = out->gpu.info;
        VolumeTiles& t = out->gpu.tiles;
        if (!ParseUvol(bytes.data(), bytes.size(), v, out->error)) return out;
        if (v.version == 2)
        {
            out->file = std::make_shared<const std::vector<u8>>(std::move(bytes));
            LoadBricks(dev, path, *out, usedVram);
            return out;
        }
        TileVolume(v, t);

        const D3D12_RESOURCE_DESC td = Tex3D(DXGI_FORMAT_BC5_UNORM, t.x * v.n[0], t.y * v.n[1], t.z * v.n[2]);
        const D3D12_RESOURCE_DESC md = Tex3D(DXGI_FORMAT_R8G8B8A8_SNORM, t.x * v.nv[0], t.y * v.nv[1], t.z * v.nv[2]);
        const u64 tableBytes = v.table.size() * sizeof(VolumeFrame);
        UINT64 texBytes = 0, motionBytes = 0;
        dev->GetCopyableFootprints(&td, 0, 1, 0, &out->texFp, nullptr, nullptr, &texBytes);
        const u64 motionOfs = (texBytes + 511u) & ~511ull;
        dev->GetCopyableFootprints(&md, 0, 1, motionOfs, &out->motionFp, nullptr, nullptr, &motionBytes);
        out->tableOfs = (motionOfs + motionBytes + 255u) & ~255ull;
        const D3D12_RESOURCE_DESC bd = Buffer(tableBytes);
        u8* dst = nullptr;
        const D3D12_RANGE none{0, 0};
        if (!Create(dev, D3D12_HEAP_TYPE_UPLOAD, Buffer(out->tableOfs + tableBytes), D3D12_RESOURCE_STATE_GENERIC_READ, out->upload) ||
            !Create(dev, D3D12_HEAP_TYPE_DEFAULT, td, D3D12_RESOURCE_STATE_COPY_DEST, out->tex) ||
            !Create(dev, D3D12_HEAP_TYPE_DEFAULT, md, D3D12_RESOURCE_STATE_COPY_DEST, out->motion) ||
            !Create(dev, D3D12_HEAP_TYPE_DEFAULT, bd, D3D12_RESOURCE_STATE_COMMON, out->table) ||
            FAILED(out->upload->Map(0, &none, reinterpret_cast<void**>(&dst))))
        {
            out->error = "GPU のメモリを確保できない";
            return out;
        }
        const std::wstring name = PathResolver::Utf8ToWide(path);
        out->tex->SetName((L"UnoFX Volume " + name).c_str());
        out->motion->SetName((L"UnoFX Volume motion " + name).c_str());
        out->table->SetName((L"UnoFX Volume table " + name).c_str());

        const u32 bx = v.n[0] / 4, by = v.n[1] / 4;
        const u64 pitch = out->texFp.Footprint.RowPitch, slice = pitch * (t.y * by);
        const u64 mPitch = out->motionFp.Footprint.RowPitch, mSlice = mPitch * (t.y * v.nv[1]);
        std::vector<u64> row(size_t(bx) * 2);
        for (u32 f = 0; f < v.frames; ++f)
        {
            const u32 tx = f % t.x, ty = f / t.x % t.y, tz = f / (t.x * t.y);
            const u8* d = bytes.data() + v.densityOfs + f * v.FrameBlockBytes();
            const u8* q = bytes.data() + v.tempOfs + f * v.FrameBlockBytes();
            for (u32 z = 0; z < v.n[2]; ++z)
                for (u32 y = 0; y < by; ++y, d += u64(bx) * 8, q += u64(bx) * 8)
                {
                    for (u32 x = 0; x < bx; ++x) { std::memcpy(&row[x * 2], d + x * 8, 8); std::memcpy(&row[x * 2 + 1], q + x * 8, 8); }   // BC5 = 赤の BC4 + 緑の BC4
                    std::memcpy(dst + u64(tz * v.n[2] + z) * slice + u64(ty * by + y) * pitch + u64(tx) * bx * 16, row.data(), row.size() * 8);
                }
            const u8* m = bytes.data() + v.motionOfs + f * v.FrameMotionBytes();
            for (u32 z = 0; z < v.nv[2]; ++z)
                for (u32 y = 0; y < v.nv[1]; ++y, m += u64(v.nv[0]) * 4)
                    std::memcpy(dst + motionOfs + u64(tz * v.nv[2] + z) * mSlice + u64(ty * v.nv[1] + y) * mPitch + u64(tx) * v.nv[0] * 4, m, u64(v.nv[0]) * 4);
        }
        std::memcpy(dst + out->tableOfs, v.table.data(), tableBytes);
        out->upload->Unmap(0, nullptr);
        const D3D12_RESOURCE_DESC all[3] = { td, md, bd };
        for (const D3D12_RESOURCE_DESC& r : all) out->vram += dev->GetResourceAllocationInfo(0, 1, &r).SizeInBytes;
    }
    catch (const std::exception& e) { out->error = std::string("読み込みの途中で失敗: ") + e.what(); }
    return out;
}

// 版 2 の置き場を作り、出だしの 2 コマを展開しておく（裏のスレッド）
void VolumeStore::LoadBricks(ID3D12Device* dev, const std::string& path, Loaded& out, u64 usedVram)
{
    VolumeGpu& g = out.gpu;
    const VolumeInfo& v = g.info;
    const u32 most[3] = { v.maxBlocks[0], v.maxBlocks[1] + v.maxBlocks[3], v.maxBlocks[2] };
    const u64 slotBytes = u64(most[0] + most[1]) * kBcBrickBytes + u64(most[2]) * kVelBrickBytes + 1;
    const u32 slots = static_cast<u32>(std::clamp<u64>((std::min)(kSlotBudget, kTotalBudget - (std::min)(usedVram, kTotalBudget)) / slotBytes, kMinSlots, kMaxSlots));
    D3D12_RESOURCE_DESC d[3];
    const DXGI_FORMAT fmt[3] = { DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_R8G8B8A8_SNORM };
    for (int i = 0; i < 3; ++i)
    {
        g.atlas[i] = FitAtlas(most[i], slots);
        d[i] = Tex3D(fmt[i], g.atlas[i].x * kBrick, g.atlas[i].y * kBrick, g.atlas[i].l * slots * kBrick);
    }
    g.pageStride = GpuPageBytes(v);
    out.layout = LayoutBricks(v, g.atlas);
    const D3D12_RESOURCE_DESC pd = Buffer(u64(g.pageStride) * slots);
    ComPtr<ID3D12Resource>* tex[3] = { &out.tex, &out.temp, &out.motion };
    const std::wstring name = PathResolver::Utf8ToWide(path);
    for (int i = 0; i < 3; ++i)
    {
        if (!Create(dev, D3D12_HEAP_TYPE_DEFAULT, d[i], kReadState, *tex[i])) { out.error = "GPU のメモリを確保できない"; return; }
        (*tex[i])->SetName((L"UnoFX Volume bricks " + name).c_str());
        out.vram += dev->GetResourceAllocationInfo(0, 1, &d[i]).SizeInBytes;
    }
    if (!Create(dev, D3D12_HEAP_TYPE_DEFAULT, pd, D3D12_RESOURCE_STATE_COMMON, out.table)) { out.error = "GPU のメモリを確保できない"; return; }
    out.table->SetName((L"UnoFX Volume pages " + name).c_str());
    out.vram += pd.Width;
    g.slotFrame.assign(slots, -1); out.slotUsed.assign(slots, 0);
    for (u32 f = 0; f < (std::min)(kPinned, v.frames); ++f)
    {
        Loaded::Job j; j.frame = f;
        std::promise<Loaded::Frame> p;
        Loaded::Frame fr = DecodeFrame(dev, out, f);
        if (!fr.error.empty()) { out.error = fr.error; return; }
        p.set_value(std::move(fr)); j.done = p.get_future();
        out.jobs.push_back(std::move(j));
    }
}

// 1 コマを展開して転送バッファへ並べる（どのスレッドでもよい。Loaded の変わらない欄だけを読む）
VolumeStore::Loaded::Frame VolumeStore::DecodeFrame(ID3D12Device* dev, const Loaded& l, u32 frame)
{
    Loaded::Frame out;
    try
    {
        const VolumeInfo& v = l.gpu.info;
        const VolumeInfo::Body& b = v.body[frame];
        std::vector<u8> plain;
        const u8* raw = l.file->data() + b.ofs;
        if (v.codec == 1)
        {
            if (!vfs::XpressDecompress(raw, b.packed, b.raw, plain)) { out.error = "コマ " + std::to_string(frame) + " を展開できない（壊れている）"; return out; }
            raw = plain.data();
        }
        u8* dst = nullptr;
        const D3D12_RANGE none{0, 0};
        if (!Create(dev, D3D12_HEAP_TYPE_UPLOAD, Buffer(l.layout.bytes), D3D12_RESOURCE_STATE_GENERIC_READ, out.upload) ||
            FAILED(out.upload->Map(0, &none, reinterpret_cast<void**>(&dst)))) { out.error = "転送のメモリを確保できない"; return out; }
        PlaceBricks(v, frame, raw, v.codec == 1 ? plain.size() : size_t(b.packed), l.gpu.atlas, l.layout, dst, out.error);
        out.upload->Unmap(0, nullptr);
    }
    catch (const std::exception& e) { out.error = std::string("展開の途中で失敗: ") + e.what(); }
    return out;
}

// 展開したコマを枠へ写す（前後の状態は呼び出し側が COPY_DEST にしておく）
bool VolumeStore::PutFrame(ID3D12GraphicsCommandList* cmd, Loaded& l, u32 slot, u32 frame, Loaded::Frame& f)
{
    if (!f.error.empty())
    {
        if (l.frameError.empty()) Logger::Warn("UnoFX: 焼いた立体の{}", f.error);
        l.frameError = f.error;
        return false;
    }
    const VolumeInfo::Body& b = l.gpu.info.body[frame];
    const u32 last[3] = { b.blocks[0], b.blocks[3] ? l.gpu.info.maxBlocks[1] + b.blocks[3] : b.blocks[1], b.blocks[2] };
    ID3D12Resource* const tex[3] = { l.tex.Get(), l.temp.Get(), l.motion.Get() };
    for (int i = 0; i < 3; ++i)
    {
        const BrickAtlas& a = l.gpu.atlas[i];
        const u32 layers = (last[i] + a.x * a.y - 1) / (a.x * a.y);
        if (layers == 0) continue;
        D3D12_TEXTURE_COPY_LOCATION d{}, s{};
        d.pResource = tex[i];         d.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        s.pResource = f.upload.Get(); s.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        s.PlacedFootprint.Offset = l.layout.ofs[i];
        s.PlacedFootprint.Footprint = { i == 2 ? DXGI_FORMAT_R8G8B8A8_SNORM : DXGI_FORMAT_BC4_UNORM, a.x * kBrick, a.y * kBrick, layers * kBrick, l.layout.pitch[i] };
        cmd->CopyTextureRegion(&d, 0, 0, slot * a.l * kBrick, &s, nullptr);
    }
    cmd->CopyBufferRegion(l.table.Get(), u64(slot) * l.gpu.pageStride, f.upload.Get(), l.layout.pagesOfs, l.gpu.pageStride);
    DeferredRelease::DeferObject(f.upload);
    l.gpu.slotFrame[slot] = static_cast<int>(frame);
    return true;
}

void VolumeStore::Stream(StageCtx& ctx, const std::vector<VolumeWant>& wants, bool wait)
{
    ComPtr<ID3D12Device> dev;
    if (FAILED(ctx.cmd->GetDevice(IID_PPV_ARGS(&dev)))) return;
    for (auto& kv : m_entries)
    {
        if (!kv.second.ready || !kv.second.data || kv.second.data->gpu.info.version != 2) continue;
        Loaded& l = *kv.second.data;
        VolumeGpu& g = l.gpu;
        const VolumeInfo& v = g.info;
        std::vector<u32> need, ahead;
        const auto add = [&](std::vector<u32>& to, u32 f) { if (std::find(need.begin(), need.end(), f) == need.end() && std::find(to.begin(), to.end(), f) == to.end()) to.push_back(f); };
        for (const VolumeWant& w : wants)
        {
            if (w.path != kv.first) continue;
            const VolumePick p = PickVolumeFrames(v.table, VolumeTime(v, w.t));
            add(need, p.a); add(need, p.b);
        }
        if (need.empty()) continue;
        const u32 slots = static_cast<u32>(g.slotFrame.size());
        if (need.size() > slots - kPinned) need.resize(slots - kPinned);   // 枠より多くは入らない。残りは近いコマで代える
        for (const u32 f : std::vector<u32>(need)) for (u32 k = 1; k <= kAhead; ++k) if (f + k < v.frames) add(ahead, f + k);
        for (const u32 f : need) if (const int s = g.SlotOf(f); s >= 0) l.slotUsed[s] = m_frame;

        const bool sync = wait || v.maxBlocks[0] * u64(kBcBrickBytes) <= kLiveFrameBytes;
        bool open = false;
        const auto state = [&](bool copy)
        {
            if (open == copy) return;
            open = copy;
            ID3D12Resource* const res[4] = { l.tex.Get(), l.temp.Get(), l.motion.Get(), l.table.Get() };
            D3D12_RESOURCE_BARRIER b[4]{};
            for (int i = 0; i < 4; ++i)
            {
                b[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b[i].Transition.pResource = res[i]; b[i].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                b[i].Transition.StateBefore = copy ? kReadState : D3D12_RESOURCE_STATE_COPY_DEST;
                b[i].Transition.StateAfter  = copy ? D3D12_RESOURCE_STATE_COPY_DEST : kReadState;
            }
            ctx.cmd->ResourceBarrier(4, b);
        };
        const auto put = [&](u32 frame, Loaded::Frame&& f)
        {
            // 出だしの 2 コマは決まった枠に置いたままにする（置いた瞬間から描ける）。ほかは、いま要らない一番古い枠へ
            int slot = -1;
            // 先に番号で決まる枠を見る。枠が変わると、テクスチャ座標の丸めで絵が 1〜2 階調ゆれる（同じ時刻を 2 回撮って一致しない）
            const auto needed = [&](u32 s) { return g.slotFrame[s] >= 0 && std::find(need.begin(), need.end(), static_cast<u32>(g.slotFrame[s])) != need.end(); };
            const u32 home = kPinned + frame % (slots - kPinned);
            if (frame < kPinned) slot = static_cast<int>(frame);
            else if (!needed(home)) slot = static_cast<int>(home);
            else for (u32 s = kPinned; s < slots; ++s)
            {
                if (needed(s)) continue;
                if (slot < 0 || g.slotFrame[s] < 0 || (g.slotFrame[slot] >= 0 && l.slotUsed[s] < l.slotUsed[slot])) slot = static_cast<int>(s);
            }
            if (slot < 0) return;
            if (f.error.empty()) state(true);
            if (PutFrame(ctx.cmd, l, static_cast<u32>(slot), frame, f)) l.slotUsed[slot] = m_frame;
        };
        // 要るコマは待つ（ふだんは先読みが済んでいる）。先読みは、出来ていれば写す
        for (size_t i = 0; i < l.jobs.size();)
        {
            Loaded::Job& j = l.jobs[i];
            const bool must = sync && std::find(need.begin(), need.end(), j.frame) != need.end();
            if (!must && j.done.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { ++i; continue; }
            const u32 frame = j.frame;
            Loaded::Frame f = j.done.get();
            l.jobs.erase(l.jobs.begin() + static_cast<ptrdiff_t>(i));
            if (g.SlotOf(frame) < 0) put(frame, std::move(f)); else DeferredRelease::DeferObject(f.upload);
        }
        const auto busy = [&](u32 f) { return std::any_of(l.jobs.begin(), l.jobs.end(), [&](const Loaded::Job& j) { return j.frame == f; }); };
        const auto start = [&](u32 f)
        {
            Loaded::Job j; j.frame = f;
            const Loaded* p = &l;   // unique_ptr の中身。future を必ず待ってから捨てる
            j.done = std::async(std::launch::async, [dev, p, f] { return DecodeFrame(dev.Get(), *p, f); });
            l.jobs.push_back(std::move(j));
        };
        for (const u32 f : need)
        {
            if (g.SlotOf(f) >= 0) continue;
            if (sync) put(f, DecodeFrame(dev.Get(), l, f));
            else if (!busy(f) && l.jobs.size() < 4) start(f);
        }
        state(false);
        if (!wait)
            for (const u32 f : ahead)
                if (need.size() + kPinned + l.jobs.size() < slots && l.jobs.size() < 4 && g.SlotOf(f) < 0 && !busy(f)) start(f);
    }
}

bool VolumeStore::Fail(Entry& e, const std::string& path, const std::string& why)
{
    e.error = path + ": " + why;
    e.data.reset();
    Logger::Warn("UnoFX: 焼いた立体を読めない。このレイヤーは描かない: {}", e.error);
    return true;
}

bool VolumeStore::Request(StageCtx& ctx, const std::string& path, u32 assetGen, bool wait)
{
    Entry& e = m_entries[path];
    if (e.ready) return true;
    if (!e.error.empty())
    {
        if (e.gen == assetGen) return true;
        e.error.clear();   // 置き直された: もう一度読む
    }
    if (!e.data)
    {
        if (!e.future.valid())
        {
            e.gen = assetGen;
            ComPtr<ID3D12Device> dev;
            if (FAILED(ctx.cmd->GetDevice(IID_PPV_ARGS(&dev)))) return Fail(e, path, "デバイスが無い");
            e.future = std::async(std::launch::async, [dev, path, used = m_vram] { return Load(dev.Get(), path, used); });
        }
        if (!wait && e.future.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        e.data = e.future.get();
        if (!e.data->error.empty()) return Fail(e, path, std::string(e.data->error));
        // 番号は、写すコマンドを積む前に取る（途中で失敗すると、積んだコマンドが解放済みの物を指す）
        u32 srv[3] = { ctx.descriptors->AllocateIndex(), ctx.descriptors->AllocateIndex(), ctx.descriptors->AllocateIndex() };
        if (srv[0] == kNone || srv[1] == kNone || srv[2] == kNone)
        {
            for (u32 s : srv) if (s != kNone) ctx.descriptors->Free(s);
            return Fail(e, path, "SRV ヒープが一杯");
        }
        e.data->gpu.texSrv = srv[0]; e.data->gpu.motionSrv = srv[1]; e.data->gpu.tableSrv = srv[2];
        e.slice = 0;
        m_vram += e.data->vram;
    }
    if (e.data->gpu.info.version == 2)   // 置き場はもう出来ている。中身は Stream が入れる
    {
        ComPtr<ID3D12Device> dev;
        if (FAILED(ctx.cmd->GetDevice(IID_PPV_ARGS(&dev)))) return false;
        Loaded& l = *e.data;
        l.gpu.tempSrv = ctx.descriptors->AllocateIndex();
        if (l.gpu.tempSrv == kNone) return Fail(e, path, "SRV ヒープが一杯");
        const std::pair<ID3D12Resource*, u32> tex[3] = { { l.tex.Get(), l.gpu.texSrv }, { l.temp.Get(), l.gpu.tempSrv }, { l.motion.Get(), l.gpu.motionSrv } };
        for (const auto& [res, srv] : tex)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
            sv.Format = res->GetDesc().Format; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
            sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sv.Texture3D.MipLevels = 1;
            dev->CreateShaderResourceView(res, &sv, ctx.descriptors->GetCpuHandle(srv));
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = DXGI_FORMAT_R32_TYPELESS; sv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Buffer.NumElements = static_cast<UINT>(l.table->GetDesc().Width / 4); sv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        dev->CreateShaderResourceView(l.table.Get(), &sv, ctx.descriptors->GetCpuHandle(l.gpu.tableSrv));
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = l.table.Get(); b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON; b.Transition.StateAfter = kReadState;
        ctx.cmd->ResourceBarrier(1, &b);
        e.ready = true;
        const VolumeInfo& v = l.gpu.info;
        Logger::Info("UnoFX: 焼いた立体 {}（版 2、{} コマ、{}x{}x{}、ファイル {:.1f} MB、GPU {:.1f} MB = {} 枠）", path, v.frames, v.n[0], v.n[1], v.n[2],
                     double(v.bytes) / 1048576.0, double(l.vram) / 1048576.0, l.gpu.slotFrame.size());
        return true;
    }
    if (e.frame == m_frame && !wait) return false;   // 同じ物を何個置いても、写すのは 1 フレームに 1 回
    e.frame = m_frame;

    Loaded& l = *e.data;
    const D3D12_SUBRESOURCE_FOOTPRINT& f = l.texFp.Footprint;
    const u64 sliceBytes = u64(f.RowPitch) * (f.Height / 4);
    const u32 count = wait ? f.Depth : static_cast<u32>((std::max)(kCopyBytesPerFrame / sliceBytes, u64(1)));
    const u32 end = (std::min)(e.slice + count, f.Depth);
    const auto copy = [&](ID3D12Resource* to, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& fp, u32 z0, u32 z1)
    {
        D3D12_TEXTURE_COPY_LOCATION d{}, s{};
        d.pResource = to;             d.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        s.pResource = l.upload.Get(); s.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; s.PlacedFootprint = fp;
        const D3D12_BOX box{0, 0, z0, fp.Footprint.Width, fp.Footprint.Height, z1};
        ctx.cmd->CopyTextureRegion(&d, 0, 0, z0, &s, &box);
    };
    copy(l.tex.Get(), l.texFp, e.slice, end);
    e.slice = end;
    if (e.slice < f.Depth) return false;

    copy(l.motion.Get(), l.motionFp, 0, l.motionFp.Footprint.Depth);
    const u64 tableBytes = l.gpu.info.table.size() * sizeof(VolumeFrame);
    ctx.cmd->CopyBufferRegion(l.table.Get(), 0, l.upload.Get(), l.tableOfs, tableBytes);   // COMMON から自動で COPY_DEST になる
    D3D12_RESOURCE_BARRIER b[3]{};
    ID3D12Resource* const res[3] = { l.tex.Get(), l.motion.Get(), l.table.Get() };
    for (int i = 0; i < 3; ++i)
    {
        b[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[i].Transition.pResource = res[i];
        b[i].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b[i].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST; b[i].Transition.StateAfter = kReadState;
    }
    ctx.cmd->ResourceBarrier(3, b);
    ComPtr<ID3D12Device> dev;
    if (FAILED(ctx.cmd->GetDevice(IID_PPV_ARGS(&dev)))) return false;
    for (int i = 0; i < 2; ++i)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = res[i]->GetDesc().Format; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Texture3D.MipLevels = 1;
        dev->CreateShaderResourceView(res[i], &sv, ctx.descriptors->GetCpuHandle(i == 0 ? l.gpu.texSrv : l.gpu.motionSrv));
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = DXGI_FORMAT_R32_TYPELESS; sv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Buffer.NumElements = static_cast<UINT>(tableBytes / 4); sv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    dev->CreateShaderResourceView(l.table.Get(), &sv, ctx.descriptors->GetCpuHandle(l.gpu.tableSrv));
    DeferredRelease::DeferObject(l.upload);
    l.upload.Reset();
    e.ready = true;
    const VolumeInfo& v = l.gpu.info;
    Logger::Info("UnoFX: 焼いた立体 {}（{} コマ、{}x{}x{}、{:.1f} MB）", path, v.frames, v.n[0], v.n[1], v.n[2], double(l.vram) / 1048576.0);
    return true;
}

const VolumeGpu* VolumeStore::Find(const std::string& path) const
{
    const auto it = m_entries.find(path);
    return it != m_entries.end() && it->second.ready ? &it->second.data->gpu : nullptr;
}

std::string VolumeStore::LastError() const
{
    for (const auto& kv : m_entries) if (!kv.second.error.empty()) return kv.second.error;
    return {};
}

} // namespace dx12e::vfx
