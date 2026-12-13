// 配布ゲームでは assets がディスクに無く game.pak の中にある。固定名のアセット・シェーダーを生の ifstream / fopen で
// AssetsDir から読むと、エディタでは動いても配布で黙って壊れる（フォグ・RT スクリーンの STBN ノイズ、ライト cookie、
// 植生・インスタンスのカリング用シェーダーがこれで画質・機能を落としていた）。src/ を走査して新しい直読みを落とす。
//
//   規則 1（src 全体）: 1 つの文の中に「ifstream / fopen / _wfopen」と「AssetsDir( / ASSETS_DIR」が同居するのは禁止。
//                      vfs::ReadAsset / ReadEngineAsset を使うこと。例外は kStatementAllow（理由つき）。
//   規則 2（src/renderer）: ifstream / fopen / _wfopen を使うファイルは kRendererAllow に理由つきで載せる。
//                      載っていないファイルが新しく直読みを足したら落ちる（足すときは「配布ゲームに届くか」を考えて理由を書く）。
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static int g_failures = 0;

struct Allow { const char* file; const char* reason; };

// 規則 1 の例外
static const Allow kStatementAllow[] = {
    { "core/vfs/Vfs.cpp", "vfs 自身の実装（ディスクモードの読み込み）" },
    { "core/mcp/ApplicationMcpLaneB.cpp", "MCP の VFX 参照。ゲームモードでは pak を先に読み、ディスクはエディタ（MCP はゲームでは起動しない）の補助" },
};

// 規則 2 の許可（src/renderer 配下の直読み）
static const Allow kRendererAllow[] = {
    { "renderer/matgraph/ShaderCache.cpp", "ユーザーデータ側のシェーダーキャッシュ（LOCALAPPDATA）。アセットではない" },
    { "renderer/matgraph/GraphIO.cpp", "マテリアルグラフ .dxmg の読み込みはランタイムが ReadAsset で読む。ここはエディタのファイル入出力" },
    { "renderer/GraphMaterialSystem.cpp", "BakeForBuild（ビルド時にディスクを走査）。ゲームでは呼ばれない" },
    { "renderer/pt/PtSceneBuilder.cpp", "パストレーサは MCP（エディタ）からのみ起動。ゲームには届かない" },
    { "renderer/pt/PtImageIO.h", "パストレの画像の入出力（MCP / エディタ）" },
    { "renderer/vg/VgeoFormat.h", "vgeo の読み書き。ゲームモードは VgeoProxyLoader / OpenVgeoSource が vfs(MemorySource) を使う" },
    { "renderer/foliage/FoliageCuller.cpp", ".cso はまず vfs::ReadAssetAbs。ifstream はディスクモードの後方互換" },
    { "renderer/instancegpu/InstanceGpuCuller.cpp", ".cso はまず vfs::ReadAssetAbs。ifstream はディスクモードの後方互換" },
};

static std::string ReadAll(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// // と /* */ を空白に置き換える（文字列リテラルの中の // は見ない簡易版。URL のリテラルは対象のパターンに関係しない）
static std::string StripComments(const std::string& s)
{
    std::string o = s;
    size_t i = 0;
    while (i < o.size())
    {
        if (o[i] == '"')
        {
            ++i;
            while (i < o.size() && o[i] != '"' && o[i] != '\n') { if (o[i] == '\\') ++i; ++i; }
            ++i;
            continue;
        }
        if (o[i] == '/' && i + 1 < o.size() && o[i + 1] == '/')
        {
            while (i < o.size() && o[i] != '\n') o[i++] = ' ';
        }
        else if (o[i] == '/' && i + 1 < o.size() && o[i + 1] == '*')
        {
            const size_t e = o.find("*/", i + 2);
            const size_t end = (e == std::string::npos) ? o.size() : e + 2;
            for (; i < end; ++i) if (o[i] != '\n') o[i] = ' ';
        }
        else ++i;
    }
    return o;
}

static bool Contains(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

static bool Allowed(const Allow* a, size_t n, const std::string& rel)
{
    for (size_t i = 0; i < n; ++i) if (rel == a[i].file) return true;
    return false;
}

static bool UsesDirectRead(const std::string& code)
{
    return Contains(code, "ifstream") || Contains(code, "fopen") || Contains(code, "_wfopen");
}

// 文（; 区切り）に直読み API と AssetsDir が同居するか。
static bool HasStatementViolation(const std::string& code, std::string* snippet)
{
    size_t start = 0;
    while (start < code.size())
    {
        size_t end = code.find(';', start);
        if (end == std::string::npos) end = code.size();
        const std::string st = code.substr(start, end - start);
        if (UsesDirectRead(st) && (Contains(st, "AssetsDir(") || Contains(st, "ASSETS_DIR")))
        {
            if (snippet)
            {
                *snippet = st.substr(0, 160);
                std::replace(snippet->begin(), snippet->end(), '\n', ' ');
            }
            return true;
        }
        start = end + 1;
    }
    return false;
}

static void SelfTest()
{
    std::string sn;
    auto bad = [&](const char* s) { return HasStatementViolation(StripComments(s), &sn); };
    if (!bad("std::ifstream f(PathResolver::AssetsDir() + rel, std::ios::binary);")) { std::printf("FAIL: 直読みを検出できない\n"); ++g_failures; }
    if (!bad("std::ifstream f(std::string(ASSETS_DIR) + rel);")) { std::printf("FAIL: ASSETS_DIR を検出できない\n"); ++g_failures; }
    if (bad("// std::ifstream f(PathResolver::AssetsDir());\nint x;")) { std::printf("FAIL: コメントを誤検出\n"); ++g_failures; }
    if (bad("auto v = vfs::ReadAsset(rel); const auto d = PathResolver::AssetsDir();")) { std::printf("FAIL: vfs 経由を誤検出\n"); ++g_failures; }
}

int main()
{
    SelfTest();

    const fs::path srcDir(DX12E_SRC_DIR);
    std::error_code ec;
    int scanned = 0;
    std::vector<bool> rendererUsed(sizeof(kRendererAllow) / sizeof(kRendererAllow[0]), false);

    for (fs::recursive_directory_iterator it(srcDir, ec), end; !ec && it != end; it.increment(ec))
    {
        if (!it->is_regular_file(ec)) continue;
        const std::string ext = it->path().extension().string();
        if (ext != ".cpp" && ext != ".h") continue;
        const std::string rel = fs::relative(it->path(), srcDir, ec).generic_string();
        const std::string code = StripComments(ReadAll(it->path()));
        ++scanned;

        std::string snippet;
        if (HasStatementViolation(code, &snippet) && !Allowed(kStatementAllow, sizeof(kStatementAllow) / sizeof(kStatementAllow[0]), rel))
        {
            std::printf("FAIL: %s: AssetsDir を生の直読み（ifstream/fopen）で読んでいます。vfs::ReadAsset / ReadEngineAsset を使ってください\n    %s\n",
                        rel.c_str(), snippet.c_str());
            ++g_failures;
        }

        if (rel.rfind("renderer/", 0) == 0 && UsesDirectRead(code))
        {
            bool ok = false;
            for (size_t i = 0; i < sizeof(kRendererAllow) / sizeof(kRendererAllow[0]); ++i)
                if (rel == kRendererAllow[i].file) { ok = true; rendererUsed[i] = true; }
            if (!ok)
            {
                std::printf("FAIL: %s: src/renderer で ifstream/fopen を直接使っています。配布ゲームに届くなら vfs 経由に。"
                            "届かないと判断できるなら tests/vfs_direct_read_lint_test.cpp の kRendererAllow に理由つきで載せてください\n", rel.c_str());
                ++g_failures;
            }
        }
    }

    // 許可表が古くならないように: 載っているのに直読みが無くなったファイルは表から外す
    for (size_t i = 0; i < rendererUsed.size(); ++i)
        if (!rendererUsed[i])
        {
            std::printf("FAIL: kRendererAllow の %s は直読みを使っていません。表から外してください\n", kRendererAllow[i].file);
            ++g_failures;
        }

    if (scanned < 200) { std::printf("FAIL: 走査したファイルが少なすぎます (%d)。DX12E_SRC_DIR を確認\n", scanned); ++g_failures; }
    std::printf("VfsDirectReadLint: %d files scanned, %d failures\n", scanned, g_failures);
    return g_failures == 0 ? 0 : 1;
}
