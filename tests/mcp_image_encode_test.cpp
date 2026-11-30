// W2-A13: 画像の返却の縮小（core/mcp/McpImageEncode.*）の単体テスト。窓も GPU も使わない（WIC とファイルだけ）。
// 実行: ctest -R McpImageEncodeTests
//
// 守りたいこと
//   ・format / formats の解析の表（png / jpeg / pfm / exr の全組み合わせ）と、不正の拒否
//   ・quality 50..95、maxEdge（整数 / "std" / "hi"）、crop の境界。pfm / exr だけに maxEdge を付けたら拒否
//   ・縮小の計画: 1920x1080 → std で 1568x882、hi で原寸（拡大しない）、crop の境界
//   ・WIC の符号化（PNG → JPEG / 縮小 PNG / crop）、ワーカー経由、終了時の join
//   ・パスの検査（root の外・".." は拒否）
//   ・BUG-52: 固定 dt の GameClock は実時間に依らず 60 フレームでちょうど 1.0 s
//   ・撮影の経路（ApplicationMcp.cpp）に WaitIdle が 1 件も無い
#include "core/GameClock.h"
#include "core/mcp/McpImageEncode.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <thread>

using namespace dx12e;
using namespace dx12e::mcpimg;
using nlohmann::json;
namespace fs = std::filesystem;

namespace { int g_failures = 0, g_checks = 0; }
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

namespace
{
std::vector<uint8_t> MakeImage(uint32_t w, uint32_t h)
{
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x)
        {
            uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 4];
            p[0] = static_cast<uint8_t>(x * 255 / w);
            p[1] = static_cast<uint8_t>(y * 255 / h);
            p[2] = static_cast<uint8_t>((x ^ y) & 255);
            p[3] = 255;
        }
    return px;
}

bool Parse(const json& j, FormatSel& f, std::string& err) { return ParseFormats(j, f, err); }
}

int main()
{
    // ---- 1) format / formats の表 ----
    {
        struct Row { json in; bool ok; bool png, jpeg, pfm, exr; };
        const Row rows[] = {
            {json::object(),                                   true,  true,  false, false, false},
            {{{"format", "png"}},                              true,  true,  false, false, false},
            {{{"format", "PNG"}},                              true,  true,  false, false, false},
            {{{"format", "jpeg"}},                             true,  false, true,  false, false},
            {{{"format", "jpg"}},                              true,  false, true,  false, false},
            {{{"format", "exr"}},                              true,  false, false, false, true},
            {{{"format", "pfm"}},                              true,  false, false, true,  false},
            {{{"formats", json::array({"exr", "jpeg"})}},      true,  false, true,  false, true},
            {{{"formats", json::array({"png", "pfm", "exr"})}},true,  true,  false, true,  true},
            {{{"formats", json::array({"png", "jpeg"})}},      true,  true,  true,  false, false},
            {{{"formats", "jpeg"}},                            true,  false, true,  false, false},
            {{{"format", "jpeg"}, {"formats", json::array({"png"})}}, true, true, true, false, false},
            {{{"format", "bmp"}},                              false, false, false, false, false},
            {{{"format", 3}},                                  false, false, false, false, false},
            {{{"formats", json::array({"png", 1})}},           false, false, false, false, false},
        };
        for (const Row& r : rows)
        {
            FormatSel f; std::string err;
            const bool ok = Parse(r.in, f, err);
            CHECK(ok == r.ok);
            if (ok) CHECK(f.png == r.png && f.jpeg == r.jpeg && f.pfm == r.pfm && f.exr == r.exr);
            else    CHECK(!err.empty());
        }
    }
    // ---- 2) quality / maxEdge / crop ----
    {
        FormatSel jpg; jpg.jpeg = true;
        FormatSel png; png.png = true;
        FormatSel exr; exr.exr = true;
        FormatSel both; both.exr = true; both.jpeg = true;
        EncodeParams p; std::string err;
        CHECK(ParseEncodeParams(json::object(), jpg, p, err) && p.quality == 85 && p.maxEdge == 0 && !p.crop.present && !p.HasShaping());
        CHECK(ParseEncodeParams({{"quality", 50}}, jpg, p, err) && p.quality == 50);
        CHECK(ParseEncodeParams({{"quality", 95}}, jpg, p, err) && p.quality == 95);
        CHECK(!ParseEncodeParams({{"quality", 49}}, jpg, p, err));
        CHECK(!ParseEncodeParams({{"quality", 96}}, jpg, p, err));
        CHECK(!ParseEncodeParams({{"quality", 85.5}}, jpg, p, err));
        CHECK(!ParseEncodeParams({{"quality", 85}}, png, p, err));   // jpeg のときだけ
        CHECK(ParseEncodeParams({{"maxEdge", "std"}}, png, p, err) && p.maxEdge == 1568 && p.HasShaping());
        CHECK(ParseEncodeParams({{"maxEdge", "HI"}}, jpg, p, err) && p.maxEdge == 2576);
        CHECK(ParseEncodeParams({{"maxEdge", 800}}, jpg, p, err) && p.maxEdge == 800);
        CHECK(!ParseEncodeParams({{"maxEdge", 15}}, jpg, p, err));
        CHECK(!ParseEncodeParams({{"maxEdge", 16385}}, jpg, p, err));
        CHECK(!ParseEncodeParams({{"maxEdge", "big"}}, jpg, p, err));
        CHECK(!ParseEncodeParams({{"maxEdge", 1.5}}, jpg, p, err));
        CHECK(!ParseEncodeParams({{"maxEdge", "std"}}, exr, p, err));   // format:"exr", maxEdge:"std" は拒否
        CHECK(!err.empty());
        CHECK(ParseEncodeParams({{"maxEdge", "std"}}, both, p, err));    // exr + jpeg の組なら jpeg に効く
        CHECK(!ParseEncodeParams({{"crop", {{"x", 0}, {"y", 0}, {"w", 1}, {"h", 1}}}}, exr, p, err));
        CHECK(ParseEncodeParams({{"crop", {{"x", 0.25}, {"y", 0.5}, {"w", 0.75}, {"h", 0.5}}}}, png, p, err) && p.crop.present);
        CHECK(!ParseEncodeParams({{"crop", {{"x", 0.5}, {"y", 0}, {"w", 0.6}, {"h", 1}}}}, png, p, err));   // x+w > 1
        CHECK(!ParseEncodeParams({{"crop", {{"x", 0}, {"y", 0}, {"w", 0}, {"h", 1}}}}, png, p, err));       // 幅 0
        CHECK(!ParseEncodeParams({{"crop", {{"x", -0.1}, {"y", 0}, {"w", 1}, {"h", 1}}}}, png, p, err));
        CHECK(!ParseEncodeParams({{"crop", {{"x", 0}, {"y", 0}, {"w", 1}}}}, png, p, err));                 // h が無い
        CHECK(!ParseEncodeParams({{"crop", 3}}, png, p, err));
    }
    // ---- 3) 縮小の計画 ----
    {
        Plan pl; std::string err;
        EncodeParams p;
        CHECK(PlanEncode(1920, 1080, p, pl, err) && pl.outW == 1920 && pl.outH == 1080 && pl.scale == 1.0);
        p.maxEdge = 1568;
        CHECK(PlanEncode(1920, 1080, p, pl, err) && pl.outW == 1568 && pl.outH == 882);
        p.maxEdge = 2576;
        CHECK(PlanEncode(1920, 1080, p, pl, err) && pl.outW == 1920 && pl.outH == 1080 && pl.scale == 1.0);   // 拡大しない
        p.maxEdge = 1568;
        CHECK(PlanEncode(1080, 1920, p, pl, err) && pl.outW == 882 && pl.outH == 1568);                    // 縦長
        CHECK(PlanEncode(100, 50, p, pl, err) && pl.outW == 100 && pl.outH == 50);
        EncodeParams c;
        c.crop = {true, 0.5, 0.5, 0.5, 0.5};
        CHECK(PlanEncode(1920, 1080, c, pl, err) && pl.cropX == 960 && pl.cropY == 540 && pl.cropW == 960 && pl.cropH == 540);
        c.crop = {true, 1.0, 1.0, 0.0, 0.0};   // 端の外は丸めで 1 画素へ寄せる（空にはならない）
        CHECK(PlanEncode(1920, 1080, c, pl, err) && pl.cropW == 1 && pl.cropH == 1 && pl.cropX == 1919 && pl.cropY == 1079);
        c.crop = {true, 0.999999, 0.0, 0.000001, 1.0};   // 端の 1 画素以下は丸めで空になりうる → 空は拒否
        const bool r = PlanEncode(1920, 1080, c, pl, err);
        CHECK(!r || (pl.cropW >= 1 && pl.cropX + pl.cropW <= 1920));
        c.crop = {true, 0.0, 0.0, 1.0, 1.0};
        c.maxEdge = 960;
        CHECK(PlanEncode(1920, 1080, c, pl, err) && pl.outW == 960 && pl.outH == 540 && pl.scale == 0.5);
    }
    // ---- 4) パス ----
    {
        const fs::path root = fs::temp_directory_path() / "dx12e_a13_root";
        CHECK(IsInsideRoot(root / "a" / "b.png", root));
        CHECK(IsInsideRoot(root, root));
        CHECK(!IsInsideRoot(root.parent_path() / "other.png", root));
        CHECK(!IsInsideRoot(root / ".." / "x.png", root));
        CHECK(!IsInsideRoot(fs::path(), root));
        CHECK(IsInsideAnyRoot(root / "z.png", {fs::path("C:/nonexistent_a13"), root}));
        CHECK(StripImageExt("a/b.jpg") == "a/b" || StripImageExt("a/b.jpg") == "a\\b");
        CHECK(StripImageExt("noext") == "noext");
    }
    // ---- 5) WIC の符号化とワーカー ----
    {
        const fs::path dir = fs::temp_directory_path() / "dx12e_a13_test";
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        const uint32_t W = 1920, H = 1080;
        const auto img = MakeImage(W, H);
        std::string err;

        // 原寸 PNG
        OutputInfo info;
        EncodeParams none;
        CHECK(EncodeBgra(img.data(), W, H, none, {(dir / "full.png").string(), false}, info, err));
        CHECK(info.w == W && info.h == H && info.mime == "image/png" && info.bytes > 0);
        // PNG を読み戻すと同じ画素
        std::vector<uint8_t> back; uint32_t bw = 0, bh = 0;
        CHECK(DecodeImageFile((dir / "full.png").string(), back, bw, bh, err) && bw == W && bh == H && back == img);

        // JPEG std
        EncodeParams std1; std1.maxEdge = kMaxEdgeStd; std1.quality = 85;
        CHECK(EncodeBgra(img.data(), W, H, std1, {(dir / "std.jpg").string(), true}, info, err));
        CHECK(info.w == 1568 && info.h == 882 && info.mime == "image/jpeg" && info.bytes > 0 && info.bytes < 3u * 1024u * 1024u);
        CHECK(DecodeImageFile((dir / "std.jpg").string(), back, bw, bh, err) && bw == 1568 && bh == 882);
        // JPEG hi は原寸
        EncodeParams hi; hi.maxEdge = kMaxEdgeHi;
        CHECK(EncodeBgra(img.data(), W, H, hi, {(dir / "hi.jpg").string(), true}, info, err) && info.w == W && info.h == H);
        // quality が効く（低いほど小さい）
        EncodeParams q50 = hi; q50.quality = 50;
        EncodeParams q95 = hi; q95.quality = 95;
        OutputInfo i50, i95;
        CHECK(EncodeBgra(img.data(), W, H, q50, {(dir / "q50.jpg").string(), true}, i50, err));
        CHECK(EncodeBgra(img.data(), W, H, q95, {(dir / "q95.jpg").string(), true}, i95, err));
        CHECK(i50.bytes < i95.bytes);
        // crop + 縮小の PNG
        EncodeParams cr; cr.crop = {true, 0.0, 0.0, 0.5, 0.5}; cr.maxEdge = 480;
        CHECK(EncodeBgra(img.data(), W, H, cr, {(dir / "crop.png").string(), false}, info, err) && info.w == 480 && info.h == 270 && info.mime == "image/png");
        CHECK(DecodeImageFile((dir / "crop.png").string(), back, bw, bh, err) && bw == 480 && bh == 270);
        // 出力先が書けない
        CHECK(!EncodeBgra(img.data(), W, H, none, {"Z:/no_such_drive_a13/x.png", false}, info, err));

        // ワーカー: ディスク上の PNG を読んで JPEG へ
        {
            Job job;
            job.reply.client = 7; job.reply.requestId = 11;
            job.inPath = (dir / "full.png").string();
            job.params = std1;
            job.outputs.push_back({(dir / "worker.jpg").string(), true});
            job.baseReply = {{"path", "x"}};
            Submit(std::move(job));
            Done d; bool got = false;
            for (int i = 0; i < 4000 && !got; ++i)
            {
                got = PopDone(d);
                if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            CHECK(got && d.ok && d.reply.client == 7 && d.reply.requestId == 11 && d.outputs.size() == 1);
            if (got && d.ok)
            {
                MergeInfo(d.baseReply, d.outputs);
                CHECK(d.baseReply["encodedW"] == 1568 && d.baseReply["encodedH"] == 882 && d.baseReply["mime"] == "image/jpeg");
                CHECK(d.baseReply["bytes"].get<uint64_t>() > 0 && d.baseReply["files"]["jpeg"].is_string());
                CHECK(std::abs(d.baseReply["scale"].get<double>() - 1568.0 / 1920.0) < 1e-9);
            }
            CHECK(Pending() == 0);
        }
        // ワーカー: メモリ上の BGRA、失敗するジョブ
        {
            Job job;
            job.reply.client = 8; job.reply.requestId = 12;
            job.bgra = MakeImage(64, 64); job.srcW = 64; job.srcH = 64;
            job.outputs.push_back({"Z:/no_such_drive_a13/y.jpg", true});
            Submit(std::move(job));
            Done d; bool got = false;
            for (int i = 0; i < 4000 && !got; ++i)
            {
                got = PopDone(d);
                if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            CHECK(got && !d.ok && !d.err.empty());
        }
        // 終了: join できる。何度呼んでもよい。その後にまた使える
        Shutdown();
        Shutdown();
        {
            Job job;
            job.reply.client = 9; job.reply.requestId = 13;
            job.bgra = MakeImage(32, 32); job.srcW = 32; job.srcH = 32;
            job.outputs.push_back({(dir / "after.jpg").string(), true});
            Submit(std::move(job));
            Done d; bool got = false;
            for (int i = 0; i < 4000 && !got; ++i)
            {
                got = PopDone(d);
                if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            CHECK(got && d.ok);
        }
        Shutdown();
        fs::remove_all(dir, ec);
    }
    // ---- 6) 要求の表（遅延応答の鍵）----
    {
        ShotRequest a; a.fmt.jpeg = true; a.params.quality = 70; a.params.maxEdge = 1568;
        PutShotRequest(1, 100, a);
        PutShotRequest(1, 101, a);
        ShotRequest out;
        CHECK(!TakeShotRequest(2, 100, out));
        CHECK(PeekShotRequest(1, 100, out) && out.params.quality == 70);
        CHECK(TakeShotRequest(1, 100, out) && out.fmt.jpeg && out.params.maxEdge == 1568);
        CHECK(!TakeShotRequest(1, 100, out));   // 取ったら消える
        CHECK(TakeShotRequest(1, 101, out));
        CHECK(ShotRequestCount() == 0);
    }
    // ---- 7) BUG-52: 固定 dt は実時間に依らない ----
    {
        GameClock clk;
        clk.Reset();
        clk.SetFixedDelta(1.0f / 60.0f);
        double sum = 0.0;
        for (int i = 0; i < 60; ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(i % 3 == 0 ? 3 : 0));   // 実時間のばらつき
            clk.Tick();
            sum += static_cast<double>(clk.GetDeltaTime());
        }
        CHECK(std::abs(sum - 1.0) < 1e-6);
        clk.ClearFixedDelta();
        CHECK(!clk.HasFixedDelta());
    }
    // ---- 8) 撮影の経路に WaitIdle が無い（ソースの検査）----
    {
        std::ifstream in(DX12E_MCP_CPP, std::ios::binary);
        std::stringstream ss; ss << in.rdbuf();
        const std::string src = ss.str();
        CHECK(!src.empty());
        CHECK(src.find("WaitIdle") == std::string::npos);
        // ワーカーは終了時に join する（デストラクタ）
        std::ifstream in2(DX12E_MCP_ENCODE_CPP, std::ios::binary);
        std::stringstream s2; s2 << in2.rdbuf();
        CHECK(s2.str().find("th.join()") != std::string::npos);
    }

    std::printf("McpImageEncodeTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
