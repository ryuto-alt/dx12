#pragma once
// 焼いた立体（.uvol）の書式と、時刻からコマを選ぶ計算。GPU に依存しない（tests/vfx_volume_test.cpp が直接使う）。
//   書式は docs/VFX_LAYERS.md「焼いた立体」。作る側は tools/vfx_bake/。
//   版 1（全コマを敷き詰めて持つ）:
//     頭 48B → コマの表 32B × コマ数 → 全コマの濃さ BC4 → 全コマの温度 BC4 → 全コマの動き RGBA8_SNORM
//   版 2（中身のある塊だけ。コマを順に読む）は docs/VFX_VOLUME_FORMAT.md。
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "core/Types.h"

namespace dx12e::vfx
{

struct VolumeFrame   // ファイルの中と同じ並び（32B）。シェーダーも同じ並びで読む（FxCommon.hlsli の FxVolRow）
{
    float t = 0.0f;                                  // 秒
    float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};      // 箱（レイヤーのローカル m）
    float motion = 0.0f;                             // 動きの 1.0 が表す長さ m（版 2 は速さ m/s）
};
static_assert(sizeof(VolumeFrame) == 32);

struct VolumeInfo
{
    u32 frames = 0;
    u32 n[3] = {0, 0, 0};    // 濃さと温度の格子 x y z（x と y は 4 の倍数）
    u32 nv[3] = {0, 0, 0};   // 動きの格子 x y z
    float densityScale = 1.0f, tempScale = 1.0f;
    std::vector<VolumeFrame> table;
    u64 densityOfs = 0, tempOfs = 0, motionOfs = 0, bytes = 0;
    // 版 2 だけ
    struct Body { u64 ofs = 0; u32 packed = 0, raw = 0, blocks[4] = {0, 0, 0, 0}; };   // blocks = 濃さ、温度、速度、土
    u32   version = 1, codec = 0;
    u32   nt[3] = {0, 0, 0};              // 温度と土の格子
    u32   maxBlocks[4] = {0, 0, 0, 0};    // 全コマで最大の塊の数
    float period = 0.0f;                  // 繰り返しの周期（秒。0 = 繰り返さない）
    std::vector<Body> body;
    bool HasSoil() const { return maxBlocks[3] > 0; }
    u64 FrameBlockBytes() const { return u64(n[0] / 4) * (n[1] / 4) * n[2] * 8; }   // BC4 の 1 コマ
    u64 FrameMotionBytes() const { return u64(nv[0]) * nv[1] * nv[2] * 4; }
};

// コマを敷き詰める数（1 枚の 3D テクスチャに全コマを入れる）
struct VolumeTiles { u32 x = 1, y = 1, z = 1; };
inline constexpr u32 kMaxVolumeDim = 2048;           // 3D テクスチャの 1 辺の上限
inline constexpr u32 kMaxVolumeRes = 256, kMaxVolumeMotionRes = 64, kMaxVolumeFrames = 1024;
inline constexpr u64 kMaxVolumeBytes = 512ull << 20;

inline bool TileVolume(const VolumeInfo& v, VolumeTiles& out)
{
    const u32 mz = kMaxVolumeDim / v.n[2], mx = kMaxVolumeDim / v.n[0], my = kMaxVolumeDim / v.n[1];
    const u32 columns = (v.frames + mz - 1) / mz;    // 奥へ積みきれない分だけ横へ並べる（余りの空きが小さい）
    out.x = (std::min)(columns, mx);
    out.y = (columns + out.x - 1) / out.x;
    out.z = (v.frames + out.x * out.y - 1) / (out.x * out.y);
    return out.y <= my && out.z <= mz;
}

// ---- 版 2 ----
inline constexpr u32 kBrick = 16, kBrickIn = 14, kNoBrick = 0xFFFFu, kMaxVolume2Res = 384;
inline constexpr u32 kBcBrickBytes = 2048, kVelBrickBytes = 16384;
inline u32 BrickPages(const u32 n[3]) { return ((n[0] + 13) / 14) * ((n[1] + 13) / 14) * ((n[2] + 13) / 14); }
// コマの頭に並ぶページ表の大きさ（濃さ、温度、速度、土。16B の倍数まで 0 で埋めてある）
inline u32 PageTableBytes(const VolumeInfo& v)
{
    const u32 n = BrickPages(v.n) + BrickPages(v.nt) + BrickPages(v.nv) + (v.HasSoil() ? BrickPages(v.nt) : 0u);
    return (n * 2u + 15u) & ~15u;
}
// GPU へ置くページ表は 1 ページ u32（下の PlaceBricks）
inline u32 GpuPageBytes(const VolumeInfo& v) { return 4u * (BrickPages(v.n) + BrickPages(v.nt) + BrickPages(v.nv) + (v.HasSoil() ? BrickPages(v.nt) : 0u)); }
inline u64 BodyBytes(const VolumeInfo& v, const u32 blocks[4])
{
    return u64(PageTableBytes(v)) + (u64(blocks[0]) + blocks[1] + blocks[3]) * kBcBrickBytes + u64(blocks[2]) * kVelBrickBytes;
}

// 塊を並べる 3D テクスチャ。x × y × l 個で 1 コマぶんの枠、それを奥へ slots 個。x は 8 の倍数（コピーの行の幅が 256B の倍数になる）
struct BrickAtlas { u32 x = 8, y = 1, l = 1; u32 Count() const { return x * y * l; } };
inline BrickAtlas FitAtlas(u32 blocks, u32 slots)
{
    blocks = (std::max)(blocks, 1u);
    BrickAtlas best; u32 cost = 0xFFFFFFFFu;
    for (u32 x = 8; x <= 128; x += 8)
        for (u32 l = 1; l <= 128u / slots; ++l)
        {
            const u32 y = (blocks + x * l - 1) / (x * l);
            if (y <= 128 && x * y * l < cost) { best = {x, y, l}; cost = best.Count(); }
        }
    return best;
}

inline bool ParseUvol2(const u8* data, size_t size, VolumeInfo& v, std::string& err)
{
    constexpr size_t kHead = 128, kRow = 96;
    const auto fail = [&](const std::string& m) { err = m; return false; };
    if (size < kHead) return fail("短すぎる（頭の 128 byte が無い）");
    u32 h[19]; std::memcpy(h, data + 4, sizeof(h));   // 位置 4..79
    float s[3]; std::memcpy(s, data + 52, sizeof(s));
    v = VolumeInfo{};
    v.version = 2; v.frames = h[1]; v.codec = h[2];
    if (v.frames < 1 || v.frames > kMaxVolumeFrames) return fail("コマ数が 1〜" + std::to_string(kMaxVolumeFrames) + " の外");
    if (v.codec > 1) return fail("知らない圧縮 " + std::to_string(v.codec));
    for (int i = 0; i < 3; ++i)
    {
        v.n[i] = h[3 + i]; v.nt[i] = h[6 + i]; v.nv[i] = h[9 + i];
        if (v.n[i] < 32 || v.n[i] > kMaxVolume2Res || v.n[i] % 4 != 0) return fail("格子は 32〜" + std::to_string(kMaxVolume2Res) + " の 4 の倍数");
        if (v.nt[i] != (v.n[i] + 1) / 2 || v.nv[i] != (v.n[i] + 3) / 4) return fail("温度の格子は濃さの半分、速度の格子は 1/4");
    }
    for (float x : s) if (!std::isfinite(x)) return fail("頭の数値が壊れている");
    v.densityScale = s[0]; v.tempScale = s[1]; v.period = (std::max)(s[2], 0.0f);
    for (int i = 0; i < 4; ++i) v.maxBlocks[i] = h[15 + i];
    const u32 pages[4] = { BrickPages(v.n), BrickPages(v.nt), BrickPages(v.nv), BrickPages(v.nt) };
    for (int i = 0; i < 4; ++i) if (v.maxBlocks[i] > pages[i]) return fail("塊の数が格子より多い");
    if (size < kHead + u64(v.frames) * kRow) return fail("コマの表が途中で切れている");
    v.table.resize(v.frames); v.body.resize(v.frames);
    for (u32 f = 0; f < v.frames; ++f)
    {
        const u8* r = data + kHead + size_t(f) * kRow;
        VolumeFrame& t = v.table[f]; VolumeInfo::Body& b = v.body[f];
        std::memcpy(&t, r, 32); std::memcpy(&b.ofs, r + 32, 8); std::memcpy(&b.packed, r + 40, 4); std::memcpy(&b.raw, r + 44, 4); std::memcpy(b.blocks, r + 48, 16);
        const std::string at = "コマ " + std::to_string(f) + " の";
        if (!std::isfinite(t.t) || (f > 0 && t.t <= v.table[f - 1].t)) return fail(at + "時刻が前のコマより後になっていない");
        if (!std::isfinite(t.motion) || t.motion < 0.0f) return fail(at + "速さが壊れている");
        for (int k = 0; k < 3; ++k)
            if (!std::isfinite(t.lo[k]) || !std::isfinite(t.hi[k]) || t.hi[k] - t.lo[k] < 1.0e-5f) return fail(at + "箱が壊れている");
        for (int i = 0; i < 4; ++i) if (b.blocks[i] > v.maxBlocks[i]) return fail(at + "塊の数が、頭の最大より多い");
        if (b.raw != BodyBytes(v, b.blocks)) return fail(at + "元の大きさが塊の数と合わない");
        if (b.ofs > size || b.packed > size - b.ofs || (v.codec == 0 && b.packed != b.raw)) return fail(at + "中身がファイルの外へ出ている");
    }
    v.bytes = size;
    return true;
}

// 1 コマぶんの転送バッファの並び。[0] 濃さ [1] 温度（後ろに土）[2] 速度、最後にページ表
struct BrickUpload { u64 ofs[3] = {0, 0, 0}, pagesOfs = 0, bytes = 0; u32 pitch[3] = {0, 0, 0}; };
inline BrickUpload LayoutBricks(const VolumeInfo& v, const BrickAtlas a[3])
{
    BrickUpload u;
    for (int i = 0; i < 3; ++i)
    {
        u.pitch[i] = a[i].x * (i == 2 ? kBrick * 4 : kBrick / 4 * 8);
        u.ofs[i] = u.bytes;
        u.bytes = (u.bytes + u64(u.pitch[i]) * (i == 2 ? kBrick : kBrick / 4) * a[i].y * kBrick * a[i].l + 511u) & ~511ull;
    }
    u.pagesOfs = u.bytes;
    u.bytes += GpuPageBytes(v);
    return u;
}
// 展開した 1 コマを、転送バッファ dst へ並べ替える。土の塊は温度の塊の後ろ（番号 + maxBlocks[1]）へ入れる。
// ページ表は、番号を塊の置き場 x | y << 8 | z << 16 に直す（空は 0xFFFFFFFF）
inline bool PlaceBricks(const VolumeInfo& v, u32 frame, const u8* raw, size_t size, const BrickAtlas a[3], const BrickUpload& u, u8* dst, std::string& err)
{
    const VolumeInfo::Body& b = v.body[frame];
    if (size != b.raw) { err = "コマ " + std::to_string(frame) + " を展開した大きさが合わない"; return false; }
    const u32 pages[4] = { BrickPages(v.n), BrickPages(v.nt), BrickPages(v.nv), v.HasSoil() ? BrickPages(v.nt) : 0u };
    std::vector<u32> page(size_t(pages[0]) + pages[1] + pages[2] + pages[3], 0xFFFFFFFFu);
    size_t at = 0;
    for (int k = 0; k < 4; ++k)
        for (u32 i = 0; i < pages[k]; ++i, ++at)
        {
            u16 p; std::memcpy(&p, raw + at * 2, 2);
            if (p != kNoBrick && p >= b.blocks[k]) { err = "コマ " + std::to_string(frame) + " のページ表が、無い塊を指している"; return false; }
            if (p == kNoBrick) continue;
            const BrickAtlas& t = a[k == 3 ? 1 : k];
            const u32 id = p + (k == 3 ? v.maxBlocks[1] : 0u);
            page[at] = (id % t.x) | ((id / t.x % t.y) << 8) | ((id / (t.x * t.y)) << 16);
        }
    std::memcpy(dst + u.pagesOfs, page.data(), page.size() * 4);
    const u8* src = raw + PageTableBytes(v);
    const auto place = [&](int tex, u32 first, u32 count)
    {
        const u32 rows = tex == 2 ? kBrick : kBrick / 4, line = tex == 2 ? kBrick * 4 : kBrick / 4 * 8;
        const u64 slice = u64(u.pitch[tex]) * rows * a[tex].y;
        for (u32 i = first; i < first + count; ++i)
        {
            const u32 x = i % a[tex].x, y = i / a[tex].x % a[tex].y, l = i / (a[tex].x * a[tex].y);
            for (u32 z = 0; z < kBrick; ++z)
                for (u32 r = 0; r < rows; ++r, src += line)
                    std::memcpy(dst + u.ofs[tex] + (u64(l) * kBrick + z) * slice + u64(y * rows + r) * u.pitch[tex] + u64(x) * line, src, line);
        }
    };
    place(0, 0, b.blocks[0]); place(1, 0, b.blocks[1]); place(2, 0, b.blocks[2]); place(1, v.maxBlocks[1], b.blocks[3]);
    return true;
}

// 失敗したら false と理由。大きさは頭の数字から計算し、ファイルの長さと 1 byte も違わないことを確かめる
inline bool ParseUvol(const u8* data, size_t size, VolumeInfo& v, std::string& err)
{
    constexpr size_t kHead = 48;
    const auto fail = [&](const std::string& m) { err = m; return false; };
    if (!data || size < kHead) return fail("短すぎる（頭の 48 byte が無い）");
    if (std::memcmp(data, "UVOL", 4) != 0) return fail("UVOL ではない");
    u32 h[8]; float s[3];
    std::memcpy(h, data + 4, sizeof(h));
    std::memcpy(s, data + 36, sizeof(s));
    if (h[0] == 2u) return ParseUvol2(data, size, v, err);
    if (h[0] != 1u) return fail("版 " + std::to_string(h[0]) + " は読めない（1 と 2 だけ）");
    v = VolumeInfo{};
    v.frames = h[1];
    for (int i = 0; i < 3; ++i) { v.n[i] = h[2 + i]; v.nv[i] = h[5 + i]; }
    if (v.frames < 1 || v.frames > kMaxVolumeFrames) return fail("コマ数が 1〜" + std::to_string(kMaxVolumeFrames) + " の外");
    for (int i = 0; i < 3; ++i)
    {
        if (v.n[i] < 4 || v.n[i] > kMaxVolumeRes || (i < 2 && v.n[i] % 4 != 0)) return fail("格子は 4〜" + std::to_string(kMaxVolumeRes) + "、x と y は 4 の倍数");
        if (v.nv[i] < 2 || v.nv[i] > kMaxVolumeMotionRes || v.nv[i] > v.n[i]) return fail("動きの格子は 2〜" + std::to_string(kMaxVolumeMotionRes) + "、濃さの格子以下");
    }
    for (float x : s) if (!std::isfinite(x)) return fail("頭の数値が壊れている");
    v.densityScale = s[1]; v.tempScale = s[2];
    // 上の範囲を通った数だけを掛けるので、u64 であふれない
    v.densityOfs = kHead + u64(v.frames) * sizeof(VolumeFrame);
    v.tempOfs    = v.densityOfs + v.FrameBlockBytes() * v.frames;
    v.motionOfs  = v.tempOfs + v.FrameBlockBytes() * v.frames;
    v.bytes      = v.motionOfs + v.FrameMotionBytes() * v.frames;
    if (v.bytes > kMaxVolumeBytes) return fail("大きすぎる（" + std::to_string(kMaxVolumeBytes >> 20) + " MB まで）");
    if (v.bytes != size) return fail("大きさが合わない（" + std::to_string(v.bytes) + " byte のはずが " + std::to_string(size) + "。途中で切れたか壊れている）");
    v.table.resize(v.frames);
    std::memcpy(v.table.data(), data + kHead, v.table.size() * sizeof(VolumeFrame));
    for (size_t i = 0; i < v.table.size(); ++i)
    {
        const VolumeFrame& f = v.table[i];
        const std::string at = "コマ " + std::to_string(i) + " の";
        if (!std::isfinite(f.t) || (i > 0 && f.t <= v.table[i - 1].t)) return fail(at + "時刻が前のコマより後になっていない");
        if (!std::isfinite(f.motion) || f.motion < 0.0f) return fail(at + "動きの長さが壊れている");
        for (int k = 0; k < 3; ++k)
            if (!std::isfinite(f.lo[k]) || !std::isfinite(f.hi[k]) || f.hi[k] - f.lo[k] < 1.0e-5f) return fail(at + "箱が壊れている");
    }
    VolumeTiles t;
    if (!TileVolume(v, t)) return fail("コマが多すぎて 1 枚に敷き詰められない");
    return true;
}

// 時刻 t のコマ a と b（= a の次）と、その間の割合 f。最初より前は最初の、最後より後は最後のコマで止まる
struct VolumePick { u32 a = 0, b = 0; float f = 0.0f; };
inline VolumePick PickVolumeFrames(const std::vector<VolumeFrame>& table, float t)
{
    VolumePick p;
    const u32 last = static_cast<u32>(table.size()) - 1u;
    if (!(t > table[0].t)) return p;
    if (t >= table[last].t) { p.a = p.b = last; return p; }
    const auto it = std::upper_bound(table.begin(), table.end(), t, [](float x, const VolumeFrame& f) { return x < f.t; });
    p.b = static_cast<u32>(it - table.begin());
    p.a = p.b - 1u;
    p.f = (t - table[p.a].t) / (table[p.b].t - table[p.a].t);
    return p;
}

// エフェクトの時刻 → 素材の時刻（版 2 の繰り返す素材は周期で回す）
// 0 ちょうどにはしない: コマの組が 1 枚だけになり、流れの速さが 0 に読めて、模様が 1 コマだけずれる
inline float VolumeTime(const VolumeInfo& v, float t) { return v.period > 0.0f ? (std::max)(t >= v.period ? std::fmod(t, v.period) : t, 1.0e-4f) : t; }

// そのころ火が残っているか 0..1（温度の塊の数が 0 でないコマの割合。前後 0.3 秒でならす）。版 1 は数が無いので、2 秒までに消えるとみなす
inline float VolumeHeat(const VolumeInfo& v, float t)
{
    if (v.body.size() != v.table.size()) return std::clamp(2.0f - t, 0.0f, 1.0f);
    float sum = 0.0f, weight = 0.0f;
    for (int k = -9; k <= 9; ++k)
    {
        const float at = t + 0.03f * static_cast<float>(k), w = 1.0f - std::fabs(static_cast<float>(k)) * 0.1f;
        if (at < 0.0f && v.period <= 0.0f) continue;
        const VolumePick p = PickVolumeFrames(v.table, VolumeTime(v, at < 0.0f ? at + v.period : at));
        const float a = v.body[p.a].blocks[1] > 0 ? 1.0f : 0.0f, b = v.body[p.b].blocks[1] > 0 ? 1.0f : 0.0f;
        sum += w * (a + (b - a) * p.f); weight += w;
    }
    return weight > 0.0f ? sum / weight : 0.0f;
}

// 時間の方へならした箱の大きさ（out = 幅 x y z、上の端 y）。焼いた箱はコマごとに切り直すので段で変わる。模様の細かさや高さの目安に使うと、
// 模様が 1 コマで飛ぶ。前後 0.25 秒（出だしは短く）の三角の重みで平均する
inline void SmoothVolumeSize(const std::vector<VolumeFrame>& table, float t, float out[4])
{
    constexpr int kHalf = 12;
    const float w = (std::min)(0.25f, 0.01f + 0.5f * (std::max)(t, 0.0f));
    float sum = 0.0f;
    for (int i = 0; i < 4; ++i) out[i] = 0.0f;
    for (int k = -kHalf; k <= kHalf; ++k)
    {
        const VolumePick p = PickVolumeFrames(table, t + w * static_cast<float>(k) / static_cast<float>(kHalf + 1));
        const VolumeFrame& a = table[p.a];
        const VolumeFrame& b = table[p.b];
        const float g = 1.0f - std::fabs(static_cast<float>(k)) / static_cast<float>(kHalf + 1);
        for (int i = 0; i < 3; ++i) out[i] += g * ((a.hi[i] - a.lo[i]) * (1.0f - p.f) + (b.hi[i] - b.lo[i]) * p.f);
        out[3] += g * (a.hi[1] * (1.0f - p.f) + b.hi[1] * p.f);
        sum += g;
    }
    for (int i = 0; i < 4; ++i) out[i] /= sum;
}

} // namespace dx12e::vfx
