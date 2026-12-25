// 焼いた立体（.uvol）の検算（壊れた・途中で切れたファイルで落ちない）と、時刻からコマを選ぶ計算。GPU 不要。
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "renderer/vfx/VfxVolume.h"

using namespace dx12e;
using namespace dx12e::vfx;

namespace
{
int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } \
    } while (0)

void Put(std::vector<u8>& b, size_t at, const void* p, size_t n) { std::memcpy(b.data() + at, p, n); }
void PutU(std::vector<u8>& b, size_t at, u32 v) { Put(b, at, &v, 4); }
void PutF(std::vector<u8>& b, size_t at, float v) { Put(b, at, &v, 4); }

std::vector<u8> Make()   // 3 コマ、8x4x5、動き 2x2x2
{
    const u32 head[8] = { 1, 3, 8, 4, 5, 2, 2, 2 };
    const float scale[3] = { 0.5f, 1.0f, 1.25f };
    std::vector<u8> b(48 + 3 * 32 + 3 * (2 * 1 * 5 * 8) * 2 + 3 * 8 * 4);
    Put(b, 0, "UVOL", 4); Put(b, 4, head, sizeof(head)); Put(b, 36, scale, sizeof(scale));
    for (u32 i = 0; i < 3; ++i)
    {
        const float f = float(i);
        const VolumeFrame fr{ 0.1f + 0.2f * f, { -1.0f - f, 0.0f, -1.0f }, { 1.0f + f, 2.0f + f, 1.0f }, 0.25f };
        Put(b, 48 + i * 32, &fr, 32);
    }
    return b;
}
bool Bad(const std::vector<u8>& b)
{
    VolumeInfo v; std::string e;
    return !ParseUvol(b.data(), b.size(), v, e) && !e.empty();
}
// 版 2（圧縮なし）。1 コマ目は濃さ 2・温度 1・速度 1・土 1 個、2 コマ目は濃さ 1 個だけ。塊の中身は種類と番号で埋める
std::vector<u8> Make2()
{
    const u32 n[3] = {32, 28 + 8, 32}, nt[3] = {16, 18, 16}, nv[3] = {8, 9, 8};
    const u32 pages[4] = {27, 8, 1, 8}, most[4] = {2, 1, 1, 1}, cnt[2][4] = {{2, 1, 1, 1}, {1, 0, 0, 0}};
    std::vector<u8> b(4096, u8(0));
    std::memcpy(b.data(), "UVOL", 4);
    PutU(b, 4, 2); PutU(b, 8, 2); PutU(b, 12, 0);
    for (u32 i = 0; i < 3; ++i) { PutU(b, 16 + i * 4, n[i]); PutU(b, 28 + i * 4, nt[i]); PutU(b, 40 + i * 4, nv[i]); }
    PutF(b, 52, 1.3f); PutF(b, 56, 1.35f); PutF(b, 60, 0.0f);
    for (u32 i = 0; i < 4; ++i) PutU(b, 64 + i * 4, most[i]);
    for (u32 f = 0; f < 2; ++f)
    {
        const size_t r = 128 + f * 96, at = b.size();
        std::vector<u8> body;
        for (u32 k = 0; k < 4; ++k)
            for (u32 i = 0; i < pages[k]; ++i) { const u32 p = i < cnt[f][k] ? i : 0xFFFFu; body.push_back(u8(p & 255u)); body.push_back(u8(p >> 8)); }
        body.resize((body.size() + 15) & ~size_t(15));
        for (u32 k = 0; k < 4; ++k)
            for (u32 i = 0; i < cnt[f][k]; ++i) body.insert(body.end(), k == 2 ? 16384u : 2048u, static_cast<u8>(16 * (k + 1) + i));
        PutF(b, r, 0.1f * static_cast<float>(f));
        for (u32 i = 0; i < 3; ++i) { PutF(b, r + 4 + i * 4, -1.0f); PutF(b, r + 16 + i * 4, 1.0f); }
        PutF(b, r + 28, 5.0f);
        PutU(b, r + 32, static_cast<u32>(at)); PutU(b, r + 40, static_cast<u32>(body.size())); PutU(b, r + 44, static_cast<u32>(body.size()));
        for (u32 k = 0; k < 4; ++k) PutU(b, r + 48 + k * 4, cnt[f][k]);
        b.insert(b.end(), body.begin(), body.end());
        b.resize((b.size() + 4095) & ~size_t(4095));
    }
    return b;
}
void TestV2()
{
    const std::vector<u8> good = Make2();
    VolumeInfo v; std::string err;
    CHECK(ParseUvol(good.data(), good.size(), v, err));
    if (!err.empty()) { std::printf("%s\n", err.c_str()); return; }
    CHECK(v.version == 2 && v.frames == 2 && v.HasSoil() && v.nt[1] == 18 && v.table[1].motion == 5.0f && v.body[0].blocks[0] == 2 && PageTableBytes(v) == 96);

    for (size_t n = 0; n < 4096; n += 7) CHECK(Bad(std::vector<u8>(good.begin(), good.begin() + static_cast<ptrdiff_t>(n))));
    const std::tuple<size_t, u32> bad[] = { {8, 0u}, {8, 0xFFFFFFFFu}, {8, 1024u}, {12, 2u}, {16, 16u}, {16, 388u}, {16, 34u}, {28, 17u}, {40, 7u}, {64, 28u}, {64, 1u}, {76, 0u},
                                            {128 + 32, 0xFFFFF000u}, {128 + 36, 0xFFFFFFFFu}, {128 + 40, 0xFFFFFFFFu}, {128 + 40, 16u}, {128 + 44, 0u}, {128 + 48, 3u}, {128 + 48, 1u} };
    for (const auto& [at, x] : bad) { auto b = good; PutU(b, at, x); CHECK(Bad(b)); }
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (const size_t at : { size_t(52), size_t(60), size_t(128), size_t(128 + 4), size_t(128 + 28), size_t(128 + 96) }) { auto b = good; PutF(b, at, nan); CHECK(Bad(b)); }

    // 並べ替え: どの塊も決まった場所へ行き、土は温度の後ろ
    const BrickAtlas a[3] = { FitAtlas(v.maxBlocks[0], 6), FitAtlas(v.maxBlocks[1] + v.maxBlocks[3], 6), FitAtlas(v.maxBlocks[2], 6) };
    const BrickUpload u = LayoutBricks(v, a);
    CHECK(u.pitch[0] % 256 == 0 && u.pitch[2] % 256 == 0 && u.ofs[1] % 512 == 0 && u.ofs[2] % 512 == 0);
    std::vector<u8> dst(static_cast<size_t>(u.bytes), u8(0));
    const u8* raw = good.data() + v.body[0].ofs;
    CHECK(PlaceBricks(v, 0, raw, v.body[0].raw, a, u, dst.data(), err));
    CHECK(dst[u.ofs[0]] == 16 && dst[u.ofs[0] + 32] == 17 && dst[u.ofs[0] + 64] == 0);
    CHECK(dst[u.ofs[1]] == 32 && dst[u.ofs[1] + 32] == 64 && dst[u.ofs[2]] == 48);
    CHECK(dst[u.ofs[0] + u64(15) * u.pitch[0] * 4 * a[0].y + 3 * u.pitch[0] + 63] == 17);
    u32 pg[3]; std::memcpy(pg, dst.data() + u.pagesOfs + size_t(27 + 8 + 1 - 1) * 4, sizeof(pg));   // 速度の最後、土の最初の 2 つ
    CHECK(pg[0] == 0 && pg[1] == 1 && pg[2] == 0xFFFFFFFFu);
    // 短い中身、無い塊を指すページ表は断る（GPU で別の塊を読ませない）
    CHECK(!PlaceBricks(v, 0, raw, v.body[0].raw - 1, a, u, dst.data(), err));
    std::vector<u8> broken(raw, raw + v.body[0].raw); broken[0] = 2;
    CHECK(!PlaceBricks(v, 0, broken.data(), broken.size(), a, u, dst.data(), err));

    // 置き場: 3D テクスチャの上限に収まり、全部の塊が入る
    for (const u32 slots : { 6u, 24u })
        for (const u32 blocks : { 0u, 1u, 7u, 300u, 1234u, 5000u, 20000u })
        {
            const BrickAtlas t = FitAtlas(blocks, slots);
            CHECK(t.Count() >= blocks && t.x % 8 == 0 && t.x <= 128 && t.y <= 128 && t.l * slots <= 128);
        }
    v.period = 2.0f;
    CHECK(std::fabs(VolumeTime(v, 4.5f) - 0.5f) < 1.0e-5f && VolumeTime(v, 1.5f) == 1.5f && VolumeTime(v, 2.0f) > 0.0f && VolumeTime(v, 2.0f) < 1.0e-3f);
}
} // namespace

int main()
{
    TestV2();
    const std::vector<u8> good = Make();
    VolumeInfo v; std::string err;
    CHECK(ParseUvol(good.data(), good.size(), v, err));
    CHECK(v.frames == 3 && v.n[0] == 8 && v.n[1] == 4 && v.n[2] == 5 && v.nv[2] == 2 && v.tempScale == 1.25f && v.table[2].hi[1] == 4.0f);
    CHECK(v.densityOfs == 144 && v.tempOfs == 144 + 240 && v.motionOfs == 144 + 480 && v.bytes == good.size());

    // 途中で切れた: どの長さでも断る。余計に長いものも断る
    for (size_t n = 0; n < good.size(); ++n) CHECK(Bad(std::vector<u8>(good.begin(), good.begin() + static_cast<ptrdiff_t>(n))));
    { auto b = good; b.push_back(0); CHECK(Bad(b)); }
    // 壊れた頭: 大きさの計算があふれる値、0、4 の倍数でない格子
    const std::tuple<size_t, u32> heads[] = { {0, 0u}, {4, 3u}, {8, 0u}, {8, 0xFFFFFFFFu}, {8, 4u}, {12, 6u}, {12, 0u}, {12, 0xFFFFFFFCu}, {16, 0x80000000u},
                                              {20, 0u}, {20, 0xFFFFFFFFu}, {24, 0u}, {24, 16u}, {28, 0xFFFFFFFFu}, {32, 0x40000000u} };
    for (const auto& [at, x] : heads) { auto b = good; PutU(b, at, x); CHECK(Bad(b)); }
    // 壊れた表: 時刻の逆戻り、NaN、つぶれた箱、負の動き
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    const std::tuple<size_t, float> rows[] = { {48 + 32, 0.1f}, {48 + 32, nan}, {48 + 4, inf}, {48 + 16, -1.0f}, {48 + 28, -1.0f}, {48 + 28, nan}, {40, nan} };
    for (const auto& [at, x] : rows) { auto b = good; PutF(b, at, x); CHECK(Bad(b)); }

    // コマの選び方: 端で止まり、コマの境でつながる
    CHECK(PickVolumeFrames(v.table, -1.0f).a == 0 && PickVolumeFrames(v.table, -1.0f).b == 0 && PickVolumeFrames(v.table, nan).a == 0);
    CHECK(PickVolumeFrames(v.table, 9.0f).a == 2 && PickVolumeFrames(v.table, 9.0f).b == 2);
    const VolumePick p = PickVolumeFrames(v.table, 0.2f);
    CHECK(p.a == 0 && p.b == 1 && std::fabs(p.f - 0.5f) < 1.0e-5f);
    const VolumePick e0 = PickVolumeFrames(v.table, std::nextafter(v.table[1].t, 0.0f)), e1 = PickVolumeFrames(v.table, v.table[1].t);
    CHECK(e0.b == 1 && e0.f > 0.999f && e1.a == 1 && e1.f == 0.0f);

    // ならした大きさ: 箱が段で大きくなっても、1/60 秒ごとの変わり方は小さい
    {
        std::vector<VolumeFrame> tb;
        for (u32 i = 0; i < 40; ++i) { const float s = i < 20 ? 5.0f : 8.0f; tb.push_back({ 0.05f * static_cast<float>(i), { -s, 0.0f, -s }, { s, s, s }, 0.0f }); }
        float a4[4], b4[4]; SmoothVolumeSize(tb, 0.5f, a4);
        CHECK(std::fabs(a4[0] - 10.0f) < 1.0e-3f && std::fabs(a4[3] - 5.0f) < 1.0e-3f);
        for (int i = 31; i < 90; ++i)
        {
            SmoothVolumeSize(tb, static_cast<float>(i) / 60.0f, b4);
            CHECK(b4[0] >= a4[0] - 1.0e-3f && b4[0] - a4[0] < 0.6f);
            std::memcpy(a4, b4, sizeof(a4));
        }
        CHECK(std::fabs(a4[0] - 16.0f) < 1.0e-3f);
    }

    // 敷き詰め: 1 辺の上限に収まり、全コマの置き場が別々
    for (u32 frames : { 1u, 25u, 26u, 51u, 300u, 1024u })
    {
        VolumeInfo w = v;
        w.frames = frames; w.n[0] = w.n[1] = w.n[2] = 80;
        VolumeTiles t;
        CHECK(TileVolume(w, t) && t.x * 80 <= kMaxVolumeDim && t.y * 80 <= kMaxVolumeDim && t.z * 80 <= kMaxVolumeDim && t.x * t.y * t.z >= frames);
        std::set<std::tuple<u32, u32, u32>> used;
        for (u32 f = 0; f < frames; ++f) { used.insert({ f % t.x, f / t.x % t.y, f / (t.x * t.y) }); CHECK(f / (t.x * t.y) < t.z); }
        CHECK(used.size() == frames);
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
