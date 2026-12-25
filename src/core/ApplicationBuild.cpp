// ===========================================================================
// Application: ゲームビルド（裏ジョブ）
// ---------------------------------------------------------------------------
// ApplicationProject.cpp にあった BuildGame / BakeTexturesIntoPak をここへ移し、
//   ・メインスレッド: PrepareBuildInput（設定・DXC・パスの取り込み）/ StartBuildGame / PollBuildGame
//   ・ワーカー: RunBuildPipeline（ファイル IO・pak 書き出し・テクスチャ事前生成の子プロセス待ち）
// に分けた。ワーカーは Application / PathResolver / エディタの状態を読まない（core/BuildJob.h の BuildInput だけ）。
// 同期版 BuildGame()（CLI --build / UI テスト）も同じ RunBuildPipeline を呼ぶ＝経路は 1 本。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/sub/BuildState.h"
#include "ecs/components/MeshRenderer.h"
#include "core/BuildJob.h"
#include "editor/EditorSfxControl.h"   // W2-BD-B6b: build.ok
#include "core/SafeRemove.h"   // 再帰削除の最後の砦（ルート・ホームなどは消さない）
#include "core/BundledFont.h"        // プロジェクトにフォントが無いとき同梱する日本語フォント
#include "core/VirtualGuard.h"       // 仮想入力モード中は ShellExecute を実行しない
#include "core/vfs/PakWriter.h"
#include "core/vfs/PakArchive.h"
#include "core/vfs/PakInspect.h"
#include "core/vfs/GameSecret.h"
#include "core/vfs/ShippedSettings.h"
#include "core/DataDoc.h"             // アニメグラフの extraClips の洗い出し / __manifest__ のクック
#include "scene/Cook.h"               // 出荷の分類とクック（シーン → UNOS・データ → UNOB・モデル → .unomesh）
#include "scene/CookModel.h"          // ModelCookSession（モデルのクックの作業場）
#include "core/save/PlayerFiles.h"   // キー割り当ての既定をバイナリ形式へ
#include "core/KeyArtSplashLogic.h"   // 起動スプラッシュの画像の検査（サイズ上限）
#include "core/SplashGame.h"          // assets/splash.json の解析
#include "resource/AssetPrewarmer.h"

#include <chrono>
#include <fstream>
#include <iterator>
#include <cstring>
#include <map>
#include <tuple>
#include <unordered_set>

namespace dx12e
{
using namespace appdetail;

namespace
{
namespace fs = std::filesystem;

// 1 つのビルドの実行（ワーカーから呼ぶ。同期版はメインスレッドから）。
struct Pipeline
{
    const BuildInput& in;
    BuildProgress&    prog;
    std::string       err;

    // 作業用の一時フォルダ（exe + DLL + 1 回目の pak を置き、そこでテクスチャの焼き込みを走らせる）。
    // 出力フォルダには最後に 1 回だけ書く（途中で失敗・中断しても前回の出力を半端に壊さない）。
    fs::path          stageDir;
    vfs::GameSecret   secret{};       // このビルドのゲームごとの秘密（stage の exe と出力の exe に同じものを書く）
    bool              bundleDlss = false;
    // 出力フォルダの licenses/ へ置く追加ファイル（フォント同梱時のライセンス文）
    std::vector<std::pair<std::string, std::vector<uint8_t>>> extraLicenses;
    // 焼き込みで得たテクスチャキャッシュ（pak のエントリ名 → 実ファイル）
    std::vector<std::pair<std::string, std::string>> bakedTextures;

    // クックの結果（get_build_status / build_game の cookResults と summary の元）。
    //   kind = cook::AssetClassName（cookScene / cookDataDoc / cookMesh）、result = ok / fallback / error
    struct CookEntry
    {
        std::string rel, kind, result, message;
        uint64_t srcBytes = 0, outBytes = 0;
        bool cacheHit = false;
    };
    std::vector<CookEntry> cookEntries;
    size_t   passThroughCount = 0;
    uint64_t passThroughBytes = 0;
    size_t   meshCacheHits = 0, meshCacheMisses = 0;
    double   cookMs = 0, meshCookMs = 0;
    std::vector<std::string> cookWarnings;
    std::vector<std::pair<std::string, std::string>> fallbackModels;   // クックできず元のモデルを出荷した（rel, 理由）
    std::vector<std::string> keptSourceModels;                         // アニメの読み元などで元のまま出荷したモデル
    std::vector<std::string> packedRels;                               // pak へ入れた論理パス（JSON テキストが残ったときの犯人探し用）
    size_t   sourceJsonTextShipped = 0;                                // 元のまま出荷したもののうち JSON テキストの個数（.gltf。0 であるべき数から差し引く）
    size_t   jsonTextInPak = 0;                                        // 最終の pak を走査した結果（JSON テキストのエントリ数）
    void PublishCookReport(bool ok, const std::string& failure = {});

    bool Cancelled() const { return prog.cancelRequested.load(); }
    bool Fail(const std::string& m) { err = m; return false; }

    bool Run();
    // honorCancel=false は Finalize 用（出力の入れ替え中はキャンセルを見ない）
    bool CopyRuntime(const fs::path& dest, bool honorCancel = true);
    bool PackAssets(const fs::path& pakPath);
    bool BakeTextures();   // false = 失敗（err に理由。DX12E_ALLOW_BAKE_FAILURE=1 なら警告だけで true）
    bool Finalize();
    bool Build(const fs::path& dir);
};

// システムエラーの文言（UTF-8）
std::string SysErrorText(DWORD e)
{
    wchar_t buf[512] = {};
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, buf, 512, nullptr);
    std::string s = PathResolver::WideToUtf8(std::wstring(buf, n));
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return "error " + std::to_string(e) + (s.empty() ? std::string() : ": " + s);
}

// 書き込みで開けない（実行中の exe / 開かれている pak など）なら 0 以外のシステムエラーを返す。存在しなければ 0。
// 「ゲームが起動中」とは限らない（読み取り専用・権限なしでも出る）ので、呼び出し側は断定しない文言にする。
DWORD FileNotWritableError(const fs::path& p)
{
    std::error_code ec;
    if (!fs::exists(p, ec)) return 0;
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        const DWORD e = GetLastError();
        if (e == ERROR_SHARING_VIOLATION || e == ERROR_ACCESS_DENIED || e == ERROR_LOCK_VIOLATION) return e;
        return 0;
    }
    CloseHandle(h);
    return 0;
}

std::string LowerAscii(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// 出力フォルダ（または .new / .old）の中の、このビルドが作ったとは言えないもの。
// 既知: *.exe / game.unopak(.tmp) / 旧 game.pak / *.bat（旧 <製品名>.bat）/ 旧 settings.json・input_bindings.json /
//       *.dll / imgui.ini（ゲームが書く）/ D3D12/ / licenses/。それ以外が 1 つでもあれば置き換え対象にしない。
std::vector<std::string> UnknownEntries(const fs::path& dir)
{
    std::vector<std::string> bad;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
    {
        const std::string n = LowerAscii(PathResolver::WideToUtf8(e.path().filename().wstring()));
        std::error_code tec;
        if (e.is_directory(tec))
        {
            if (n == "d3d12" || n == "licenses") continue;
        }
        else
        {
            const std::string ext = LowerAscii(PathResolver::WideToUtf8(e.path().extension().wstring()));
            if (ext == ".exe" || ext == ".dll" || ext == ".bat") continue;
            if (n == "game.unopak" || n == "game.unopak.tmp" || n == "game.pak" || n == "settings.json"
                || n == "input_bindings.json" || n == "imgui.ini") continue;
        }
        bad.push_back(PathResolver::WideToUtf8(e.path().filename().wstring()));
    }
    return bad;
}

std::string JoinFirst(const std::vector<std::string>& v, size_t maxN = 8)
{
    std::string s;
    for (size_t i = 0; i < v.size() && i < maxN; ++i) s += (i ? ", " : "") + v[i];
    if (v.size() > maxN) s += " ...（他 " + std::to_string(v.size() - maxN) + " 件）";
    return s;
}

// 24 時間より古い dx12e_build_* の一時フォルダ（落ちたビルドの残骸）だけを消す。接頭辞が完全に一致するものに限る。
void CleanStaleBuildTemp()
{
    std::error_code ec;
    const fs::path root = fs::temp_directory_path(ec);
    if (ec || root.empty()) return;
    const auto now = fs::file_time_type::clock::now();
    for (const auto& e : fs::directory_iterator(root, ec))
    {
        std::error_code tec;
        if (!e.is_directory(tec)) continue;
        const std::string n = PathResolver::WideToUtf8(e.path().filename().wstring());
        if (n.rfind("dx12e_build_", 0) != 0) continue;
        const auto lw = fs::last_write_time(e.path(), tec);
        if (tec || now - lw < std::chrono::hours(24)) continue;
        std::error_code rec;
        saferm::RemoveAll(e.path(), rec, root);
        Logger::Info("古いビルド用一時フォルダを消しました: {}", n);
    }
}

// 出力フォルダの兄弟（<out>.new / <out>.old）
fs::path SiblingDir(const fs::path& out, const wchar_t* suffix)
{
    fs::path p = out;
    while (!p.empty() && (p.filename().empty())) p = p.parent_path();   // 末尾の区切りを落とす
    return p.parent_path() / (p.filename().wstring() + suffix);
}
fs::path SiblingDir(const fs::path& out, const char* suffix)
{
    return SiblingDir(out, std::wstring(suffix, suffix + std::strlen(suffix)).c_str());
}

std::uintmax_t DirectoryBytes(const fs::path& dir)
{
    std::uintmax_t total = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
    {
        std::error_code fec;
        if (it->is_regular_file(fec)) { const auto s = it->file_size(fec); if (!fec) total += s; }
    }
    return total;
}

// assets/scenes 配下のどれかのシーンが保存済み taa.upscaler == "dlss" か（nvngx_dlss.dll を同梱するかの判定）。
// 使わないゲームに 56MB の DLL を入れない。実行時に DLL が無い場合は UpscalerPass が DLSS を使えないと
// 判断して TAA へ縮退する（保存値は変えない）。判定は保存済みのディスクの内容＝ビルドが書き出す対象と同じ。
// 重いシーン JSON を全部パースしないよう、先に文字列 "dlss" の有無で足切りする。
bool ProjectUsesDlss(const fs::path& assetsDir)
{
    std::error_code ec;
    const fs::path scenesDir = assetsDir / "scenes";
    if (!fs::is_directory(scenesDir, ec)) return false;
    for (fs::recursive_directory_iterator it(scenesDir, ec), end; !ec && it != end; it.increment(ec))
    {
        if (!it->is_regular_file(ec) || it->path().extension() != ".json") continue;
        std::ifstream f(it->path(), std::ios::binary);
        if (!f) continue;
        const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (text.find("\"dlss\"") == std::string::npos) continue;
        try
        {
            const auto j = nlohmann::json::parse(text, nullptr, /*allow_exceptions*/ false);
            if (j.is_object() && j.contains("taa") && j["taa"].is_object()
                && j["taa"].value("upscaler", std::string()) == "dlss")
                return true;
        }
        catch (...) {}
    }
    return false;
}

// ---- 段 1〜2: 出力先の用意とランタイムのコピー ---------------------------------------------
// dest（出力フォルダ、または作業用の一時フォルダ）へ、GameRuntime.exe（ゲームごとの秘密を書いたもの）・DLL・D3D12/・licenses/ を置く。
// ★DLL・ライセンス文のコピーに失敗したらビルドを失敗にする（以前は失敗を無視して、欠けた配布物が「完了」になっていた）。
bool Pipeline::CopyRuntime(const fs::path& dest, bool honorCancel)
{
    const fs::path runtimeSrc = in.exeDir / "GameRuntime.exe";
    std::error_code ec;
    if (!fs::exists(runtimeSrc, ec))
    {
        Logger::Error("GameRuntime.exe が見つかりません（{}）。先にエンジンをビルドしてください", runtimeSrc.string());
        return Fail("GameRuntime.exe が見つかりません。先にエンジンをビルドしてください");
    }
    fs::create_directories(dest, ec);
    const fs::path exeDst = dest / in.exeName;
    fs::copy_file(runtimeSrc, exeDst, fs::copy_options::overwrite_existing, ec);
    if (ec) return Fail("GameRuntime.exe をコピーできません（使用中の可能性: ゲームの起動中・読み取り専用・権限なし）: " + ec.message());
    {
        // ゲームごとの秘密を書く（PE の .unogs セクション。vfs/GameSecret.h）。ここを飛ばすと pak の鍵が全ゲーム共通の値になるので失敗にする。
        std::string perr;
        if (!vfs::PatchGameSecretInExe(exeDst, secret, perr))
            return Fail("ゲームごとの秘密を exe へ書けません: " + perr);
    }
    Logger::Info("Copied GameRuntime.exe -> {}（ゲームごとの秘密を書き込み済み）", exeDst.string());

    // 同じフォルダの .dll をすべて配布フォルダへ。
    // dxcompiler.dll(実行時シェーダーコンパイル専用、エディタのみ必要)だけ除外する。
    // ゲームは ShaderCompiler::LoadFromFile が game.unopak から .cso を読むだけで実行時コンパイルは
    // 不要なため、同梱すると無駄に容量が増えるだけ(~25MB)。GameRuntime は dxcompiler.dll を
    // delay-load にしてある(ルート CMakeLists.txt)ので、同梱しなくても exe は正常起動する。
    // ※ dxil.dll は除外しない: これは D3D12 ランタイムが CreatePipelineState 時に
    // (Developer Mode OFF の環境で)DXIL署名検証のため内部で LoadLibrary するもので、
    // 我々のコードがリンクしているわけではない delay-load できない実行時依存。
    // 除外するとユーザー環境次第で PSO 生成が失敗するため、常に同梱する。
    // ★tracyclient.dll: 計測ビルド(cmake --preset windows-tracy)のツリーからゲームを
    //   ビルドしたときに、プロファイラのクライアントが配布物へ紛れ込むのを防ぐ。
    static const std::unordered_set<std::string> kDllExcludeList = { "dxcompiler.dll", "tracyclient.dll" };
    // ★nvngx_dlss.dll（56MB）は、どれかのシーンが DLSS を指定しているときだけ同梱する（ProjectUsesDlss）。
    Logger::Info("nvngx_dlss.dll の同梱: {}", bundleDlss ? "する（シーンが DLSS を指定）" : "しない（DLSS を指定するシーンが無い）");
    std::vector<std::string> copiedDlls;
    for (auto& entry : fs::directory_iterator(in.exeDir, ec))
    {
        if (honorCancel && Cancelled()) return false;
        if (!entry.is_regular_file()) continue;
        auto ext = entry.path().extension().string();
        if (ext != ".dll" && ext != ".DLL") continue;
        std::string lowerName = entry.path().filename().string();
        for (char& c : lowerName) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (kDllExcludeList.count(lowerName)) continue;
        if (lowerName == "nvngx_dlss.dll" && !bundleDlss) continue;
        std::error_code cec;
        fs::copy_file(entry.path(), dest / entry.path().filename(), fs::copy_options::overwrite_existing, cec);
        if (cec)
        {
            Logger::Error("DLL のコピーに失敗しました: {} ({})", entry.path().filename().string(), cec.message());
            return Fail("DLL をコピーできません: " + entry.path().filename().string() + "（" + cec.message() + "）");
        }
        copiedDlls.push_back(entry.path().filename().string());
    }
    if (ec) return Fail("実行ファイルのフォルダを走査できません: " + ec.message());
    Logger::Info("Copied {} dll -> {}", copiedDlls.size(), dest.string());

    // ★nvngx_dlss.dll を配るときは NVIDIA のライセンス文もセットで入れる（再頒布条件。DLL だけ配らない）。
    //   ライセンス文は cmake が <exe>/licenses/NVIDIA_DLSS_LICENSE.txt へ置く（third_party/dlss/LICENSE.txt の写し）。
    if (bundleDlss && fs::exists(dest / "nvngx_dlss.dll", ec))
    {
        const fs::path dlssLic = in.exeDir / "licenses" / "NVIDIA_DLSS_LICENSE.txt";
        std::error_code lec;
        if (fs::exists(dlssLic, lec))
        {
            fs::create_directories(dest / "licenses", lec);
            lec.clear();
            fs::copy_file(dlssLic, dest / "licenses" / "NVIDIA_DLSS_LICENSE.txt", fs::copy_options::overwrite_existing, lec);
            if (lec) return Fail("NVIDIA DLSS のライセンス文をコピーできません: " + lec.message());
            Logger::Info("Copied licenses/NVIDIA_DLSS_LICENSE.txt");
        }
        else
        {
            // DLL だけを配る状態は作らない
            fs::remove(dest / "nvngx_dlss.dll", lec);
            Logger::Warn("NVIDIA DLSS のライセンス文が見つからないため nvngx_dlss.dll を同梱しません（{}）", PathResolver::WideToUtf8(dlssLic.wstring()));
        }
    }

    // VFX のシェーダー（shaders/vfx/fx の .cso）が参考にした作品の MIT ライセンス文。.cso を全部入れるので必ず添える（cmake が exe の隣の licenses/ へ置く）。
    for (const char* name : { "GLSL-Studies-MIT.txt", "Nightglass-Afterstrike-MIT.txt" })
    {
        std::error_code lec;
        fs::create_directories(dest / "licenses", lec);
        lec.clear();
        fs::copy_file(in.exeDir / "licenses" / name, dest / "licenses" / name, fs::copy_options::overwrite_existing, lec);
        if (lec) return Fail(std::string("VFX のライセンス文をコピーできません: licenses/") + name + "（" + lec.message() + "）");
    }

    // ★D3D12 Agility のランタイム（<exe>/D3D12/D3D12Core.dll）。D3D12SDKPath が exe の隣の D3D12/ を指すので、
    //   配布物にも同じ場所へ置く。無いまま配ると in-box が古い PC で起動できないので、黙って飛ばさず止める。
    //   d3d12SDKLayers.dll（デバッグレイヤー）は配らない。
    {
        const fs::path agilitySrc = in.exeDir / "D3D12" / "D3D12Core.dll";
        std::error_code aec;
        if (!fs::exists(agilitySrc, aec))
        {
            Logger::Error("D3D12/D3D12Core.dll が見つかりません（{}）。cmake の configure（Agility の取得）とビルドをやり直してください", PathResolver::WideToUtf8(agilitySrc.wstring()));
            return Fail("D3D12/D3D12Core.dll が見つかりません。エンジンをビルドし直してください（Agility SDK のランタイム）");
        }
        fs::create_directories(dest / "D3D12", aec);
        aec.clear();
        fs::copy_file(agilitySrc, dest / "D3D12" / "D3D12Core.dll", fs::copy_options::overwrite_existing, aec);
        if (aec) return Fail("D3D12/D3D12Core.dll をコピーできません: " + aec.message());
        Logger::Info("Copied D3D12/D3D12Core.dll");
        // 再配布条件: ライセンス文を licenses/ へ添える（インストーラ・更新 zip と同じ名前）。
        const fs::path agilityLic = in.exeDir / "D3D12" / "LICENSE.txt";
        if (fs::exists(agilityLic, aec))
        {
            aec.clear();
            fs::create_directories(dest / "licenses", aec);
            aec.clear();
            fs::copy_file(agilityLic, dest / "licenses" / "Microsoft.Direct3D.D3D12-LICENSE.txt", fs::copy_options::overwrite_existing, aec);
            if (aec) return Fail("Agility のライセンス文をコピーできません: " + aec.message());
        }
    }

    // ★input_bindings.json / settings.json は exe の隣へコピーしない（開発機の設定が配布物に混ざる原因だった）。
    //   許可リストの設定の既定値とキー割り当ての既定は PackAssets が pak の中へ入れる（vfs::ReadShippedSettings /
    //   vfs::ReadShippedInputBindings。docs/perf/SETTINGS_ALLOWLIST.md）。
    return !(honorCancel && Cancelled());
}

// クックの結果を JSON にして BuildProgress へ置く（get_build_status / build_game の cookResults）。失敗したビルドでも読める。
void Pipeline::PublishCookReport(bool ok, const std::string& failure)
{
    constexpr size_t kMaxListed = 3000;   // 応答が巨大にならないよう、結果の一覧は先頭だけ（失敗・フォールバックを先に）
    nlohmann::json results = nlohmann::json::array();
    auto add = [&](const CookEntry& e) {
        nlohmann::json j = {{"path", e.rel}, {"kind", e.kind}, {"result", e.result}, {"bytesIn", e.srcBytes}, {"bytesOut", e.outBytes}};
        if (e.kind == "cookMesh") j["cacheHit"] = e.cacheHit;
        if (!e.message.empty()) j["message"] = e.message;
        results.push_back(std::move(j));
    };
    size_t listed = 0, okN = 0, fbN = 0, errN = 0;
    uint64_t inBytes = 0, outBytes = 0;
    for (const CookEntry& e : cookEntries)
    {
        if (e.result == "ok") ++okN; else if (e.result == "fallback") ++fbN; else ++errN;
        inBytes += e.srcBytes; outBytes += e.outBytes;
    }
    for (const CookEntry& e : cookEntries)
        if (e.result != "ok" && listed < kMaxListed) { add(e); ++listed; }
    for (const CookEntry& e : cookEntries)
        if (e.result == "ok" && listed < kMaxListed) { add(e); ++listed; }
    nlohmann::json fb = nlohmann::json::array();
    for (const auto& f : fallbackModels) fb.push_back({{"path", f.first}, {"reason", f.second}});
    nlohmann::json summary = {
        {"ok", ok}, {"cooked", okN}, {"fallback", fbN}, {"error", errN}, {"total", cookEntries.size()},
        {"passThroughFiles", passThroughCount}, {"passThroughBytes", passThroughBytes},
        {"cookedBytesIn", inBytes}, {"cookedBytesOut", outBytes},
        {"meshCacheHits", meshCacheHits}, {"meshCacheMisses", meshCacheMisses},
        {"cookMs", cookMs}, {"meshCookMs", meshCookMs},
        {"fallbackModels", std::move(fb)}, {"keptSourceModels", keptSourceModels},
        {"jsonTextEntries", jsonTextInPak}, {"sourceJsonTextAllowed", sourceJsonTextShipped},
        {"warnings", cookWarnings}, {"truncated", listed < cookEntries.size()},
    };
    if (!failure.empty()) summary["failure"] = failure;
    prog.SetCookReport(nlohmann::json{{"results", std::move(results)}, {"summary", std::move(summary)}}.dump());
}

// ---- 段 3: game.unopak へ assets / scripts / shaders を詰める ---------------------------------
bool Pipeline::PackAssets(const fs::path& pakPath)
{
    // 詰める対象を先に数える（進捗バーの分母）。"." 始まりのフォルダ（.thumbcache / .texcache）は
    // エディタ専用のキャッシュで、出荷 pak に入れても実行時には参照されず容量を食うだけなので丸ごと除外する。
    //   cook = true は出荷の分類（cook::ClassifyAssetForShipping）に通す物（assets とエンジン同梱の assets）。
    //   scripts/ と shaders/ は分類しない（.lua / .cso / .hlsl はそのまま入れる）。
    struct Item { std::string abs, rel; bool cook = false; };
    std::vector<Item> items;
    std::vector<std::string> packFailures;
    {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(in.assetsDir, ec), end; it != end; it.increment(ec))
        {
            // ★ここで break すると assets/ の**残り全部**を諦めたまま成功扱いになる。
            if (ec)
            {
                packFailures.push_back("assets の走査に失敗: " + ec.message());
                break;
            }
            if (it->is_directory(ec))
            {
                const std::string dirName = it->path().filename().string();
                if (!dirName.empty() && dirName[0] == '.')
                    it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec)) continue;
            items.push_back({it->path().string(), it->path().lexically_relative(in.assetsDir).generic_string(), true});
        }
        // エンジンが固定名で読む同梱アセット（engine/noise の STBN・engine/light のクッキー / IES）。
        // これらはプロジェクトの assets には入っていない（エンジン側の assets にある）ので、そのままだと pak に入らず、
        // 配布ゲームでフォグがジッタに落ち・RT 影のデノイザが V1 に落ち・ライトのクッキーが無くなる。
        // プロジェクトが同じ相対パスを持っていればそちらを優先する（上書き）。
        if (!in.engineAssetsDir.empty() && !fs::equivalent(in.engineAssetsDir, in.assetsDir, ec))
        {
            std::unordered_set<std::string> have;
            for (const Item& it : items) have.insert(it.rel);
            for (const char* sub : { "engine/noise", "engine/light", "engine/ltc", "engine/vfx2", "engine/vfx_core" })
            {
                const fs::path dir = in.engineAssetsDir / sub;
                size_t added = 0;
                ec.clear();   // 直前の equivalent / 前のフォルダの失敗を引きずると、下の走査が 1 件も回らない
                if (fs::is_directory(dir, ec))
                    for (fs::recursive_directory_iterator eit(dir, ec), eend; !ec && eit != eend; eit.increment(ec))
                    {
                        if (!eit->is_regular_file(ec)) continue;
                        const std::string rel = eit->path().lexically_relative(in.engineAssetsDir).generic_string();
                        if (have.insert(rel).second) { items.push_back({eit->path().string(), rel, true}); ++added; }
                    }
                Logger::Info("BuildGame: エンジン同梱アセット {} を pak へ追加: {} ファイル（{}）", sub, added, dir.string());
            }
        }
        // scripts/ 配下（"scripts/" プレフィックスを付けて格納）
        if (fs::exists(in.scriptsDir, ec))
            for (auto& entry : fs::recursive_directory_iterator(in.scriptsDir, ec))
            {
                if (!entry.is_regular_file()) continue;
                items.push_back({entry.path().string(),
                                 "scripts/" + entry.path().lexically_relative(in.scriptsDir).generic_string()});
            }
    }
    // shaders/ 配下の .cso（プロジェクトオーバーライドで再コンパイル済みなら baked .cso より優先する）
    std::vector<std::pair<std::string, const std::vector<uint8_t>*>> shaderBlobs;
    {
        std::error_code ec;
        if (fs::exists(in.shadersDir, ec))
            for (auto& entry : fs::recursive_directory_iterator(in.shadersDir, ec))
            {
                if (!entry.is_regular_file()) continue;
                const std::string relPath = "shaders/" + entry.path().lexically_relative(in.shadersDir).generic_string();
                auto ov = in.shaderOverrides.find(relPath);
                if (ov != in.shaderOverrides.end()) shaderBlobs.push_back({relPath, &ov->second});
                else items.push_back({entry.path().string(), relPath});
            }
    }

    prog.SetStage(3, {}, static_cast<int>(items.size() + shaderBlobs.size() + in.blobs.size()));

    vfs::PakWriter pak;
    if (!pak.Open(PathResolver::WideToUtf8(pakPath.wstring()), secret))   // PakWriter / PakArchive のパスは UTF-8
    {
        Logger::Error("{} を書き込み用に開けません: {}", vfs::kPakFileName, pak.Error());
        return Fail(std::string(vfs::kPakFileName) + " を書き込み用に開けません: " + pak.Error());
    }
    // 列挙が要るフォルダ（getBGMList / getSFXList がゲームでも動くように、名前の表を TOC へ入れる）
    pak.AddEnumFolder("audio/bgm");
    pak.AddEnumFolder("audio/sfx");

    // ★AddFile / AddBlob の戻り値は必ず確かめる。読めない・入らないファイルが 1 つあるだけで**そのアセットが欠けた pak が
    //   「ビルド完了」として出荷される**ので、拾って最後に失敗させる。
    auto addBlob = [&](const std::string& rel, const uint8_t* data, std::size_t len) {
        if (!pak.AddBlob(rel, data, len)) packFailures.push_back(rel + "  <- (メモリ上のデータ) " + pak.Error());
    };
    // ---- クック: 出荷するものはすべて出荷の分類（cook::ClassifyAssetForShipping）に通す ----
    //   シーン → UNOS（論理パスは scenes/x.json のまま）・登録済みの JSON → UNOB・モデル → .unomesh（論理パスは models/x.glb のまま。
    //   実行時は ModelLoader::LoadFromFile が pak の中身の先頭 "UNOM" で見分けて、Assimp を通さず復元する）。
    //   クックできなかったモデルは元のファイルのまま入れて警告（実行時は従来どおり Assimp）。登録されていない JSON はビルドエラー。
    cook::ClassifyOptions copt;
    copt.assetsDir = PathResolver::WideToUtf8(in.assetsDir.wstring());
    copt.excludeGlobs.push_back("build_exclude.txt");   // 除外リスト自身は出荷しない
    {
        // assets/build_exclude.txt: 出荷しないゲーム側ツールの JSON（1 行 1 パターン。"*" だけ使える。# で始まる行はコメント）
        std::ifstream ef(in.assetsDir / "build_exclude.txt");
        std::string line;
        while (std::getline(ef, line))
        {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            size_t b = 0;
            while (b < line.size() && (line[b] == ' ' || line[b] == '\t')) ++b;
            line.erase(0, b);
            if (!line.empty() && line[0] != '#') copt.excludeGlobs.push_back(line);
        }
    }
    cook::ProjectCookOptions mopt;
    {
        const fs::path ap = in.assetsDir.has_filename() ? in.assetsDir : in.assetsDir.parent_path();
        mopt.meshCacheDir = PathResolver::WideToUtf8((ap.parent_path() / ".dx12" / "cache" / "meshes").wstring());
    }
    std::unique_ptr<cook::ModelCookSession> meshSession;   // 最初のキャッシュ外れのときだけ作る（温かいビルドは GPU を使わない）
    std::string meshSessionError;
    mopt.meshCooker = [&](const std::string& absU8) -> cook::CookResult {
        if (!meshSession) meshSession = std::make_unique<cook::ModelCookSession>();
        if (!meshSession->Ok())
        {
            meshSessionError = meshSession->Error();
            cook::CookResult r;
            r.errors.push_back("モデルのクック用の GPU セッションを作れません: " + meshSessionError);
            return r;
        }
        return meshSession->Cook(absU8);
    };

    // アニメグラフ（.animfsm）の extraClips と、エンジンが固定名で読む sneakWalk.gltf は、実行時に Assimp で
    // 別のスケルトンへ流し込む（ModelLoader::LoadAnimationsFromFile）ので、クックせず元のまま入れる。
    std::unordered_set<std::string> keepSource = {"models/human/sneakwalk.gltf"};
    auto lowerRel = [](std::string s) {
        for (char& c : s) { if (c == '\\') c = '/'; c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
        return s;
    };
    for (const Item& it : items)
    {
        const std::string lr = lowerRel(it.rel);
        if (!it.cook || lr.size() < 8 || lr.compare(lr.size() - 8, 8, ".animfsm") != 0) continue;
        std::ifstream af(it.abs, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(af)), std::istreambuf_iterator<char>());
        const nlohmann::json j = datadoc::Parse(text, /*allowExceptions*/ false, /*ignoreComments*/ true);
        if (j.is_object() && j.contains("extraClips") && j["extraClips"].is_array())
            for (const auto& ej : j["extraClips"])
                if (ej.is_object() && ej.value("path", std::string()).size() > 0) keepSource.insert(lowerRel(ej.value("path", std::string())));
    }

    const auto tCook0 = std::chrono::steady_clock::now();
    auto sniffIsJsonText = [](const std::string& absAcp) {
        std::ifstream sf(absAcp, std::ios::binary);
        const std::string t((std::istreambuf_iterator<char>(sf)), std::istreambuf_iterator<char>());
        return vfs::SniffContent(reinterpret_cast<const uint8_t*>(t.data()), t.size()) == vfs::ContentKind::JsonText;
    };
    auto fileSize = [](const std::string& absAcp) { std::error_code sec; const auto s = fs::file_size(fs::path(absAcp), sec); return sec ? uint64_t(0) : uint64_t(s); };
    size_t absorbed = 0, excluded = 0;
    int n = 0;
    for (const Item& it : items)
    {
        if (Cancelled()) return false;
        prog.done = ++n;
        if ((n & 63) == 0) prog.SetDetail(std::to_string(n) + " / " + std::to_string(prog.total.load()) + " ファイル");
        cook::AssetClass cls = it.cook ? cook::ClassifyAssetForShipping(it.rel, copt) : cook::AssetClass::PassThrough;
        const std::string kind = cook::AssetClassName(cls);
        const std::string absU8 = PathResolver::WideToUtf8(fs::path(it.abs).wstring());
        CookEntry ce;
        ce.rel = it.rel; ce.kind = kind; ce.srcBytes = fileSize(it.abs);

        if (cls == cook::AssetClass::CookMesh && keepSource.count(lowerRel(it.rel)))
        {
            // 元のまま出荷（アニメの読み元）。情報として残す
            keptSourceModels.push_back(it.rel);
            if (sniffIsJsonText(it.abs)) ++sourceJsonTextShipped;
            cls = cook::AssetClass::PassThrough;
        }

        switch (cls)
        {
        case cook::AssetClass::PassThrough:
            if (!pak.AddFile(it.abs, it.rel)) packFailures.push_back(it.rel + "  <- " + it.abs + "  " + pak.Error());
            else packedRels.push_back(it.rel);
            ++passThroughCount;
            passThroughBytes += ce.srcBytes;
            break;
        case cook::AssetClass::AbsorbedIntoScene: ++absorbed; break;
        case cook::AssetClass::Excluded: ++excluded; break;
        case cook::AssetClass::RejectUnregisteredJson:
            ce.result = "error";
            ce.message = "登録されていない JSON です（ゲーム側ツールの JSON なら assets/build_exclude.txt に書いて出荷から外してください）";
            packFailures.push_back(it.rel + ": " + ce.message);
            cookEntries.push_back(std::move(ce));
            break;
        case cook::AssetClass::CookScene:
        case cook::AssetClass::CookDataDoc:
        case cook::AssetClass::CookMesh:
        {
            cook::CookResult r;
            if (cls == cook::AssetClass::CookScene) r = cook::CookScene(absU8, copt.assetsDir);
            else if (cls == cook::AssetClass::CookDataDoc) r = cook::CookDataDoc(absU8);
            else
            {
                prog.SetDetail("モデルをクック中: " + it.rel);
                const auto tm0 = std::chrono::steady_clock::now();
                cook::MeshCookOutcome mo = cook::CookMeshWithCache(absU8, it.rel, mopt);
                meshCookMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tm0).count();
                r = std::move(mo.result);
                ce.cacheHit = mo.cacheHit;
                if (mo.cacheHit) ++meshCacheHits; else ++meshCacheMisses;
                if (!mo.cacheWriteWarning.empty()) cookWarnings.push_back(it.rel + ": " + mo.cacheWriteWarning);
                if (!r.ok && meshSessionError.empty())
                {
                    // クックできない元のモデル（不正な素材など）: 失敗にはせず、元のファイルのまま出荷する（実行時は Assimp が読む）
                    std::string reason;
                    for (const std::string& e : r.errors) reason += (reason.empty() ? "" : " / ") + e;
                    if (reason.empty()) reason = "クックに失敗しました";
                    if (!pak.AddFile(it.abs, it.rel))
                    {
                        ce.result = "error"; ce.message = reason + "（元のモデルも pak へ入れられません: " + pak.Error() + "）";
                        packFailures.push_back(it.rel + ": " + ce.message);
                    }
                    else
                    {
                        packedRels.push_back(it.rel);
                        ce.result = "fallback"; ce.message = reason; ce.outBytes = ce.srcBytes;
                        fallbackModels.push_back({it.rel, reason});
                        if (sniffIsJsonText(it.abs)) ++sourceJsonTextShipped;
                        Logger::Warn("モデルをクックできないため元のファイルを出荷します: {} ({})", it.rel, reason);
                    }
                    cookEntries.push_back(std::move(ce));
                    break;
                }
            }
            if (!r.ok || r.bytes.size() < 8)
            {
                // GPU セッションの失敗（meshSessionError）もここへ来る＝黙って元のモデルに落とさず、ビルドを止める
                std::string reason;
                for (const std::string& e : r.errors) reason += (reason.empty() ? "" : " / ") + e;
                if (reason.empty()) reason = "クックに失敗しました";
                if (r.notScene) reason = "シーンではない JSON です（scenes/ の下の JSON は entities か parts を持つ必要があります）: " + reason;
                ce.result = "error"; ce.message = reason;
                packFailures.push_back(it.rel + ": " + reason);
                cookEntries.push_back(std::move(ce));
                break;
            }
            // 出荷物にテキストの JSON が紛れないよう、クック結果の先頭の magic を確かめる（UNOS / UNOB / UNOM）
            const bool magic = std::memcmp(r.bytes.data(), "UNOS", 4) == 0 || std::memcmp(r.bytes.data(), "UNOB", 4) == 0
                            || std::memcmp(r.bytes.data(), "UNOM", 4) == 0;
            if (!magic)
            {
                ce.result = "error"; ce.message = "クックの出力が UNOS / UNOB / UNOM ではありません";
                packFailures.push_back(it.rel + ": " + ce.message);
                cookEntries.push_back(std::move(ce));
                break;
            }
            for (const std::string& w : r.warnings) cookWarnings.push_back(it.rel + ": " + w);
            if (!pak.AddBlob(it.rel, reinterpret_cast<const uint8_t*>(r.bytes.data()), r.bytes.size()))
            {
                ce.result = "error"; ce.message = "pak へ入れられません: " + pak.Error();
                packFailures.push_back(it.rel + ": " + ce.message);
            }
            else
            {
                packedRels.push_back(it.rel);
                ce.result = "ok"; ce.outBytes = r.bytes.size();
            }
            cookEntries.push_back(std::move(ce));
            break;
        }
        }
    }
    mopt.meshCacheMaxFiles = 4096;
    cook::TrimMeshCache(mopt);
    cookMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tCook0).count();
    if (absorbed || excluded)
        Logger::Info("クック: 分割保存のセル {} 件はシーンへ統合、除外リストで {} 件を出荷から外しました", absorbed, excluded);
    meshSession.reset();   // 作業用の GPU セッションを閉じる
    for (const auto& sb : shaderBlobs)
    {
        addBlob(sb.first, sb.second->data(), sb.second->size());
        prog.done = ++n;
    }
    for (const auto& b : in.blobs)
    {
        addBlob(b.rel, b.bytes.data(), b.bytes.size());
        prog.done = ++n;
    }

    // 設定の既定値: 開発機の settings.json から「許可リスト（vfs/ShippedSettings.h）のキーだけ」を pak へ入れる。
    // 許可リストに無いキー（エディタ専用・Lua の savePersist の名残）は出荷しない（ログに出す）。
    {
        std::map<std::string, double> shipped;
        std::vector<std::string> notShipped;
        std::error_code sec;
        if (!in.persistSrc.empty() && fs::exists(in.persistSrc, sec))
        {
            try
            {
                std::ifstream f(in.persistSrc);
                const nlohmann::json j = nlohmann::json::parse(f);
                for (auto& [k, v] : j.items())
                {
                    if (!v.is_number()) continue;
                    if (vfs::IsShippedSettingKey(k)) shipped[k] = v.get<double>();
                    else notShipped.push_back(k);
                }
            }
            catch (const std::exception& e)
            {
                Logger::Warn("settings.json を読めないため、設定の既定値は出荷しません: {}", e.what());
            }
        }
        if (!notShipped.empty())
        {
            std::string list;
            for (const auto& k : notShipped) list += (list.empty() ? "" : ", ") + k;
            Logger::Info("出荷しない設定のキー: {}", list);
        }
        const std::vector<uint8_t> blob = vfs::PackShippedSettings(shipped);
        addBlob(vfs::kShippedSettingsEntry, blob.data(), blob.size());
        Logger::Info("設定の既定値を pak へ入れました: {} キー", shipped.size());
    }
    // キー割り当ての既定（input_bindings.json）。以前は exe の隣へコピーしていた。
    {
        std::error_code bec;
        if (!in.bindingsSrc.empty() && fs::exists(in.bindingsSrc, bec))
        {
            std::ifstream f(in.bindingsSrc, std::ios::binary);
            const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            // JSON → 実行時と同じバイナリ形式（input.bin と同じ。save/PlayerFiles.h）へ変換して入れる
            const nlohmann::json j = nlohmann::json::parse(text, nullptr, /*allow_exceptions*/ false);
            if (j.is_object())
            {
                const std::string bin = save::EncodeInputBindings(j);
                addBlob(vfs::kShippedInputEntry, reinterpret_cast<const uint8_t*>(bin.data()), bin.size());
                Logger::Info("キー割り当ての既定を pak へ入れました（バイナリ形式）");
            }
            else if (!text.empty())
                Logger::Warn("input_bindings.json を読めないため、キー割り当ての既定は出荷しません");
        }
    }

    // 1 件でも詰め損ねていたら「完了」と言わない（欠けた配布物を出さない）。
    if (!packFailures.empty())
    {
        PublishCookReport(false);
        std::string msg = std::string(vfs::kPakFileName) + " に入れられなかったファイルがあります。ビルドを中止しました:\n";
        for (std::size_t i = 0; i < packFailures.size() && i < 20; ++i) msg += "  - " + packFailures[i] + "\n";
        if (packFailures.size() > 20) msg += "  ...ほか " + std::to_string(packFailures.size() - 20) + " 件\n";
        Logger::Error("{}", msg);
        return Fail(msg);
    }
    if (Cancelled()) return false;

    // ブートマニフェスト（game.json の代替。GameRuntime は pak からこれを読む）。ビルド設定のタイトル/解像度を反映する。
    {
        // JSON 文字列エスケープ（" と \ のみ。タイトルは UTF-8 のまま格納）
        std::string titleEsc;
        for (char c : in.title)
        {
            if (c == '\\' || c == '"') titleEsc += '\\';
            titleEsc += c;
        }

        // ★UI の既定フォントを決めて manifest に書く。
        //   配布ゲームは今まで C:\Windows\Fonts の Yu Gothic / Meiryo を直読みしていて、
        //   その 2 つが入っていない環境（日本語 SKU 以外の素の Windows）では
        //   ImGui が ProggyClean（ASCII のみ）へ落ち、**日本語 UI が全部消える**。
        //   assets/fonts/ のフォント（dx12_install_font が置く Noto Sans JP 等。pak には既に入っている）を指す。
        //   無ければエンジン同梱の日本語フォント（Noto Sans JP のサブセット・SIL OFL 1.1）を pak へ足して使う。
        std::string uiFontRel;
        {
            std::error_code fec;
            const fs::path fontsDir = in.assetsDir / "fonts";
            if (fs::is_directory(fontsDir, fec))
            {
                std::vector<std::string> found;
                for (auto& de : fs::directory_iterator(fontsDir, fec))
                {
                    if (!de.is_regular_file()) continue;
                    std::string ext = de.path().extension().string();
                    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    if (ext == ".ttf" || ext == ".otf" || ext == ".ttc") found.push_back(de.path().filename().string());
                }
                std::sort(found.begin(), found.end());   // 選択を再現可能にする
                if (!found.empty()) uiFontRel = "fonts/" + found.front();
            }
            if (uiFontRel.empty())
            {
                // ライセンス文は pak の中と、出力フォルダの licenses/ の両方へ置く（OFL は再配布物にライセンス文を添えることを求める）。
                auto readAll = [](const std::string& path) {
                    std::ifstream f(fs::path(PathResolver::Utf8ToWide(path)), std::ios::binary);
                    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                };
                const std::vector<uint8_t> fontBytes = in.bundledFont.empty() ? std::vector<uint8_t>{} : readAll(in.bundledFont);
                if (!fontBytes.empty() && pak.AddBlob(bundled_font::kPakFontRel, fontBytes.data(), fontBytes.size()))
                {
                    uiFontRel = bundled_font::kPakFontRel;
                    const std::vector<uint8_t> lic = in.bundledFontLicense.empty() ? std::vector<uint8_t>{} : readAll(in.bundledFontLicense);
                    if (!lic.empty())
                    {
                        addBlob(bundled_font::kPakLicenseRel, lic.data(), lic.size());
                        // 出力フォルダの licenses/ へは最後（Finalize）に置く（出力フォルダはここでは触らない）
                        extraLicenses.push_back({"NotoSansJP-OFL.txt", lic});
                        static const char kReadme[] =
                            "This game bundles Noto Sans JP (subset), (c) 2014-2021 Adobe, licensed under the SIL Open Font License 1.1.\r\n"
                            "See NotoSansJP-OFL.txt. https://github.com/google/fonts/tree/main/ofl/notosansjp\r\n";
                        extraLicenses.push_back({"README.txt", std::vector<uint8_t>(kReadme, kReadme + sizeof(kReadme) - 1)});
                    }
                    else
                        Logger::Warn("同梱フォントのライセンス文(LICENSE-NotoSansJP-OFL.txt)が見つかりません");
                    Logger::Info("UI 既定フォント: {}（エンジン同梱の Noto Sans JP・プロジェクトにフォントが無いため）", uiFontRel);
                }
                else
                    Logger::Warn("assets/fonts/ にフォントが無く、エンジン同梱の日本語フォントも見つかりません。"
                                 "配布ゲームは OS の Yu Gothic / Meiryo に頼るため、それらが無い環境では日本語 UI が "
                                 "表示されません（dx12_install_font で日本語対応フォントを入れてください）");
            }
            else
                Logger::Info("UI 既定フォント: {}", uiFontRel);
        }

        const std::string manifest =
            std::string("{\n") +
            "  \"title\": \"" + titleEsc + "\",\n" +
            "  \"startScene\": \"" + in.startSceneRel + "\",\n" +
            "  \"uiFont\": \"" + uiFontRel + "\",\n" +
            "  \"windowWidth\": " + std::to_string(in.winW) + ",\n" +
            "  \"windowHeight\": " + std::to_string(in.winH) + "\n" +
            "}\n";
        // 他の JSON 系アセットと同じく UNOB へ（pak に JSON テキストを残さない。読み手は vfs::ReadBootConfig）
        const cook::CookResult manifestCooked = cook::CookDataDocBytes("__manifest__", manifest);
        if (manifestCooked.ok)
            addBlob("__manifest__", reinterpret_cast<const uint8_t*>(manifestCooked.bytes.data()), manifestCooked.bytes.size());
        else
            packFailures.push_back("__manifest__ をクックできません: " + (manifestCooked.errors.empty() ? std::string("理由不明") : manifestCooked.errors[0]));
    }
    if (!packFailures.empty())
    {
        std::string msg = std::string(vfs::kPakFileName) + " にマニフェスト・フォントを入れられませんでした:\n";
        for (const auto& f : packFailures) msg += "  - " + f + "\n";
        Logger::Error("{}", msg);
        return Fail(msg);
    }

    prog.SetDetail("pak を書き出し中");
    if (!pak.Finish())
    {
        Logger::Error("{} の書き出しに失敗しました: {}", vfs::kPakFileName, pak.Error());
        return Fail(std::string(vfs::kPakFileName) + " の書き出しに失敗しました: " + pak.Error());
    }
    Logger::Info("Packed {} (startScene = {}, 重複除去 {} 件)", vfs::kPakFileName, in.startSceneRel, pak.DedupHits());
    {
        size_t okN = 0, fbN = 0, errN = 0;
        for (const CookEntry& e : cookEntries) { if (e.result == "ok") ++okN; else if (e.result == "fallback") ++fbN; else ++errN; }
        Logger::Info("クック: 成功 {} / 元のまま出荷（フォールバック）{} / 失敗 {}、そのまま入れたもの {} 件、モデルのキャッシュ {} 命中 / {} 外れ、全体 {:.0f} ms（モデル {:.0f} ms）",
                     okN, fbN, errN, passThroughCount, meshCacheHits, meshCacheMisses, cookMs, meshCookMs);
    }
    PublishCookReport(true);
    return !Cancelled();
}

// ---- 段 4: テクスチャを BC 圧縮済みの形で game.unopak へ焼く --------------------------------
//   BC7 の CPU 圧縮は 1 枚数秒で、プレイヤーの PC の初回起動で全テクスチャ分を払うと 60〜90 秒掛かっていた。
//   キャッシュのキーから絶対パスを外したので（TextureLoader::NormalizeCacheKey）、ここで同じキャッシュを作って
//   pak の "texcache/" に入れておけば、初回から当たる。
//   やり方: 出来上がった Game を隠し窓で 1 回だけ走らせ（DX12E_TEXBAKE_*）、実際に読み込まれた
//   テクスチャの圧縮結果（エディタ側の assets/.texcache の .dds）を使われたものだけ pak へ追記する。
//   失敗しても配布物は正しく動く（プレイヤーの PC で従来どおり初回に圧縮されるだけ）。
bool Pipeline::BakeTextures()
{
    prog.SetStage(4, "ゲームを非表示で 1 回実行して圧縮済みの画像を集めます", 0);
    const auto t0 = std::chrono::steady_clock::now();

    std::error_code ec;
    const fs::path texDir = in.assetsDir / ".texcache";
    fs::create_directories(texDir, ec);

    // 作業フォルダ（リスト・ゲームのユーザーデータ置き場）。一時フォルダの中なので出力フォルダは汚れない
    // （焼き込みの子プロセスは stageDir の exe を stageDir を作業フォルダにして走らせる）。
    const fs::path work = stageDir / "bake";
    saferm::RemoveAll(work, ec);
    fs::create_directories(work / "data", ec);
    const fs::path filesTxt = work / "files.txt";
    const fs::path listTxt  = work / "list.txt";

    // 先読みさせる JSON（シーン / プレハブ / マテリアル）。開始シーンは起動時に読まれるのでそれ以外も含めて全部。
    {
        std::ofstream f(filesTxt, std::ios::binary);
        for (fs::recursive_directory_iterator it(in.assetsDir, ec), end; it != end && !ec; it.increment(ec))
        {
            if (it->is_directory(ec))
            {
                const std::string dn = it->path().filename().string();
                if (!dn.empty() && dn[0] == '.') it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec)) continue;
            std::string ext = it->path().extension().string();
            for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (ext != ".json" && ext != ".dxmat" && ext != ".dxprefab" && ext != ".prefab") continue;
            f << it->path().lexically_relative(in.assetsDir).generic_string() << "\n";
        }
    }

    // 子プロセスへ渡す環境ブロック。このプロセスの環境変数を書き換えない（ワーカースレッドから呼ぶので、
    // SetEnvironmentVariable でプロセス全体を一時的に汚すとエディタの他のスレッドの子プロセスに漏れる）。
    const std::wstring extraVars[] = {
        L"DX12E_TEXBAKE_DIR=" + texDir.wstring(),
        L"DX12E_TEXBAKE_LIST=" + listTxt.wstring(),
        L"DX12E_TEXBAKE_FILES=" + filesTxt.wstring(),
        L"DX12E_DATA_DIR=" + (work / "data").wstring(),
    };
    std::wstring envBlock;
    if (LPWCH cur = GetEnvironmentStringsW())
    {
        for (const wchar_t* p = cur; *p; p += wcslen(p) + 1)
        {
            bool ours = false;
            for (const auto& v : extraVars)
            {
                const size_t eq = v.find(L'=');
                if (_wcsnicmp(p, v.c_str(), eq + 1) == 0) { ours = true; break; }
            }
            if (!ours) { envBlock += p; envBlock.push_back(L'\0'); }
        }
        FreeEnvironmentStringsW(cur);
    }
    for (const auto& v : extraVars) { envBlock += v; envBlock.push_back(L'\0'); }
    envBlock.push_back(L'\0');

    const std::wstring exePath = (stageDir / in.exeName).wstring();
    // 前面に出さない（--background=offscreen,notool）。ユーザーの操作を奪わない。
    std::wstring cmd = L"\"" + exePath + L"\" --background=offscreen,notool";
    STARTUPINFOW si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    const bool started = CreateProcessW(exePath.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                                        // 優先度は NORMAL。BELOW_NORMAL だと他のビルドが CPU を使い切る間ずっと実行待ち（Ready のまま）になり、
                                        // 30 分で打ち切られた（2026-12-14 に確認: 子の CPU 時間が 40 秒で 1 秒しか進まず、スレッドは Ready）。
                                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                                        envBlock.data(), stageDir.wstring().c_str(), &si, &pi) != FALSE;

    bool finished = false, cancelled = false, timedOut = false;
    DWORD childExit = 0;
    // 失敗を許す指定（環境変数 DX12E_ALLOW_BAKE_FAILURE=1）。既定は失敗でビルドを止める
    // （黙って 0 枚で出荷すると、プレイヤーの初回起動が 60〜90 秒遅くなるため）。
    const bool allowBakeFailure = []{ char b[8]{}; return GetEnvironmentVariableA("DX12E_ALLOW_BAKE_FAILURE", b, sizeof(b)) > 0 && b[0] == '1'; }();
    std::string bakeFailure;
    if (!started)
    {
        bakeFailure = "テクスチャ事前生成のゲームを起動できません（CreateProcess エラー " + std::to_string(GetLastError()) + "）";
        Logger::Warn("テクスチャの事前生成を開始できません（初回起動時に圧縮されます）");
    }
    else
    {
        Logger::Info("テクスチャの事前生成: ゲームを非表示で実行します（初回のみ数十秒〜数分）");
        // 30 分で打ち切る（固まったゲームでビルドを止めない）。250ms ごとにキャンセルと経過時間を見る。
        for (;;)
        {
            const DWORD r = WaitForSingleObject(pi.hProcess, 250);
            if (r == WAIT_OBJECT_0) { finished = true; break; }
            const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            if (Cancelled()) { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 5000); cancelled = true; break; }
            if (sec > 30 * 60) { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 5000); timedOut = true; break; }
            prog.SetDetail("経過 " + std::to_string(static_cast<int>(sec)) + " 秒（初回は圧縮に時間がかかります）");
        }
        if (finished) GetExitCodeProcess(pi.hProcess, &childExit);
        if (timedOut) bakeFailure = "テクスチャ事前生成のゲームが 30 分で終わらないため打ち切りました（作業フォルダ: " + stageDir.string() + "）";
        else if (finished && childExit != 0) bakeFailure = "テクスチャ事前生成のゲームが異常終了しました（終了コード " + std::to_string(childExit) + "）";
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }

    // 使われたキャッシュの一覧を集める（pak への書き込みは Finalize が最終の pak を 1 回で書くときに行う）
    size_t added = 0, totalBytes = 0;
    bakedTextures.clear();
    if (finished && !cancelled && fs::exists(listTxt, ec))
    {
        std::ifstream lf(listTxt);
        std::string name;
        while (std::getline(lf, name))
        {
            while (!name.empty() && (name.back() == '\r' || name.back() == ' ')) name.pop_back();
            if (name.empty()) continue;
            const fs::path src = texDir / name;
            std::error_code fec;
            const auto sz = fs::file_size(src, fec);
            if (fec) continue;
            bakedTextures.push_back({"texcache/" + name, src.string()});
            ++added; totalBytes += static_cast<size_t>(sz);
        }
    }
    else if (started && !cancelled)
    {
        if (bakeFailure.empty()) bakeFailure = "テクスチャ事前生成のゲームが使用テクスチャの一覧を書かずに終わりました";
        Logger::Warn("テクスチャの事前生成が完了しませんでした（初回起動時に圧縮されます）");
    }
    // 一覧が書かれても子が異常終了・打ち切りなら、集めた結果は信用しない
    if (!bakeFailure.empty() && !cancelled) bakedTextures.clear();

    saferm::RemoveAll(work, ec);
    const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    Logger::Info("テクスチャの事前生成: {} 枚 ({:.0f} MB) を最終の pak へ入れます ({:.1f} 秒)", added,
                 totalBytes / (1024.0 * 1024.0), sec);
    if (!bakeFailure.empty() && !cancelled)
    {
        if (allowBakeFailure) { Logger::Warn("{}（DX12E_ALLOW_BAKE_FAILURE=1 のため続行します。圧縮済みテクスチャは 0 枚です）", bakeFailure); return true; }
        return Fail(bakeFailure + "。0 枚のまま出荷しないためビルドを止めます（許すときは環境変数 DX12E_ALLOW_BAKE_FAILURE=1）");
    }
    return true;
}

// 起動スプラッシュ（assets/splash.json の image）の検査。問題があっても警告だけ（ビルドは止めない。起動時は題名 + メーターの画面になる）。
void CheckStartupSplash(const fs::path& assetsDir)
{
    std::error_code ec;
    const fs::path jsonPath = assetsDir / "splash.json";
    if (!fs::is_regular_file(jsonPath, ec)) return;
    std::ifstream f(jsonPath, std::ios::binary);
    const std::string json((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::string rawImage;
    if (!splash::ExtractFlatJsonString(json, "image", rawImage) || rawImage.empty()) return;   // 画像の指定なし
    splash::GameSplashConfig cfg;
    splash::ApplyGameSplashJson(json, cfg);
    if (cfg.image.empty())
    {
        Logger::Warn("起動スプラッシュ: splash.json の image が使えません（assets からの相対パスの .png / .jpg / .jpeg を指定してください）: {}", rawImage);
        return;
    }
    const fs::path imgPath = assetsDir / fs::path(PathResolver::Utf8ToWide(cfg.image));
    std::error_code sec;
    if (!fs::is_regular_file(imgPath, sec))
    {
        Logger::Warn("起動スプラッシュ: splash.json の image のファイルが見つかりません: assets/{}（起動時は題名とメーターの画面になります）", cfg.image);
        return;
    }
    std::ifstream img(imgPath, std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(img)), std::istreambuf_iterator<char>());
    int w = 0, h = 0;
    const char* why = "";
    if (keyart::ImageWithinLimits(bytes.data(), bytes.size(), w, h, &why))
    {
        Logger::Info("起動スプラッシュ: assets/{}（{} x {} px、{} KB）", cfg.image, w, h, bytes.size() / 1024);
        return;
    }
    const std::string reason = std::string(why) == "too-large-bytes"  ? "ファイルが 8MB を超えています"
                             : std::string(why) == "too-large-pixels" ? "4096px を超えています（" + std::to_string(w) + " x " + std::to_string(h) + "）"
                             : std::string(why) == "empty"            ? "空のファイルです"
                                                                      : "PNG / JPEG として読めません";
    Logger::Warn("起動スプラッシュ: assets/{} は使えません: {}。起動時は題名とメーターの画面になります（推奨 1280x720 の PNG）", cfg.image, reason);
}

bool Pipeline::Run()
{
    // 出力フォルダの準備。クリーンアップ（安全策: 既存が「前回ビルド or 空」でなければ消さずに中止＝ユーザーデータ保護）。
    prog.SetStage(1);
    if (const std::string why = saferm::WhyUnsafe(in.outputDir); !why.empty())
    {
        Logger::Error("ビルドを中止しました: 出力先を作り直せない場所です（{}）: {}", why, in.outputDir.string());
        return Fail("出力先を作り直せない場所です（" + why + "）:\n" + in.outputDir.string());
    }
    {
        std::error_code ec;
        // 出力フォルダ（と、前回の入れ替えが途中で残した .new / .old）は「このビルドが作った物だけ」のときだけ置き換え対象にする。
        // 知らないファイルが 1 つでもあれば、何も消さずに中止する（別のフォルダを選ぶか、中身を片づけてもらう）。
        for (const fs::path& d : { in.outputDir, SiblingDir(in.outputDir, ".new"), SiblingDir(in.outputDir, ".old") })
        {
            if (!fs::exists(d, ec)) continue;
            const auto bad = UnknownEntries(d);
            if (!bad.empty())
            {
                Logger::Error("ビルドを中止しました: 出力先にこのビルドが作ったもの以外があります: {} ({})", d.string(), JoinFirst(bad));
                return Fail("出力先にこのビルドが作ったもの以外のファイルがあるため、何も消さずに中止しました。別のフォルダを指定するか、これらを移動・削除してください:\n"
                            + d.string() + "\n" + JoinFirst(bad));
            }
        }
        // 前回の出力が使用中だと exe も pak も置き換えられない。数分かけてから失敗する前に、ここで止める。
        if (fs::exists(in.outputDir, ec))
        {
            std::vector<fs::path> probes = { in.outputDir / in.exeName, in.outputDir / "Game.exe", in.outputDir / vfs::kPakFileName };
            for (const auto& e : fs::directory_iterator(in.outputDir, ec))
                if (LowerAscii(PathResolver::WideToUtf8(e.path().extension().wstring())) == ".exe") probes.push_back(e.path());
            for (const fs::path& p : probes)
                if (const DWORD e = FileNotWritableError(p))
                {
                    Logger::Error("ビルドを中止しました: 出力先のファイルを置き換えられません: {} ({})", p.string(), SysErrorText(e));
                    return Fail("出力先のファイルを置き換えられません。使用中の可能性があります（ゲームの起動中・読み取り専用・権限なし）:\n"
                                + p.string() + "\n" + SysErrorText(e));
                }
        }
    }
    if (Cancelled()) return false;

    // 落ちたビルドが残した 24 時間より古い一時フォルダを片づけ、空き容量を確かめる（必要量: pak 2 つ分 + ランタイム + 余裕）。
    CleanStaleBuildTemp();
    {
        std::error_code ec;
        const std::uintmax_t assetsBytes = DirectoryBytes(in.assetsDir);
        std::uintmax_t exeBytes = 0;
        for (const auto& e : fs::directory_iterator(in.exeDir, ec))
        {
            std::error_code fec;
            const std::string x = LowerAscii(PathResolver::WideToUtf8(e.path().extension().wstring()));
            if (e.is_regular_file(fec) && (x == ".exe" || x == ".dll")) exeBytes += e.file_size(fec);
        }
        const std::uintmax_t need = 2 * assetsBytes + exeBytes + (256ull << 20);
        const fs::path tempRoot = fs::temp_directory_path(ec);
        fs::path outParent = in.outputDir.parent_path();
        std::error_code cec;
        fs::create_directories(outParent, cec);
        const bool sameVol = !tempRoot.empty() && tempRoot.root_name() == outParent.root_name();
        for (const auto& [where, dir, req] : { std::tuple<const char*, fs::path, std::uintmax_t>{"一時フォルダ", tempRoot, sameVol ? need * 2 : need},
                                               std::tuple<const char*, fs::path, std::uintmax_t>{"出力先", outParent, need} })
        {
            if (!sameVol || std::string(where) == "一時フォルダ")
            {
                std::error_code sec;
                const auto sp = fs::space(dir, sec);
                if (!sec && sp.available < req)
                {
                    Logger::Error("ビルドを中止しました: {}の空き容量が足りません", where);
                    return Fail(std::string(where) + "（" + dir.string() + "）の空き容量が足りません。必要の目安 "
                                + std::to_string(req >> 20) + " MB、空き " + std::to_string(sp.available >> 20) + " MB");
                }
            }
        }
    }

    // 作業用の一時フォルダ。出力フォルダには最後に 1 回だけ書く。
    {
        std::error_code ec;
        stageDir = fs::temp_directory_path(ec) / ("dx12e_build_" + std::to_string(GetCurrentProcessId()) + "_"
                   + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count() & 0xFFFFFF));
        saferm::RemoveAll(stageDir, ec);
        ec.clear();
        fs::create_directories(stageDir, ec);
        if (ec) return Fail("作業用の一時フォルダを作れません: " + ec.message());
    }
    if (!vfs::GenerateGameSecret(secret)) return Fail("ゲームごとの秘密の乱数を作れません");
    bundleDlss = ProjectUsesDlss(in.assetsDir);

    CheckStartupSplash(in.assetsDir);
    prog.SetStage(2);
    if (!CopyRuntime(stageDir)) return false;
    if (!PackAssets(stageDir / vfs::kPakFileName)) return false;
    if (Cancelled()) return false;

    if (!BakeTextures()) return false;
    if (Cancelled()) return false;

    prog.SetStage(5);
    if (!Finalize()) return false;
    Logger::Info("Game build complete: {}", in.outputDir.string());
    return true;
}

// 出力フォルダを作り直し、exe・DLL・licenses を置いて、焼き込み結果を含めた最終の pak を 1 回で書く。
// ここから先はキャンセルしない（途中で止めると出力が半端になる）。
bool Pipeline::Finalize()
{
    std::error_code ec;
    prog.SetDetail("出力を作成中");
    // 完成した出力を兄弟フォルダ <out>.new に作って検証し、最後に 旧 → <out>.old、新 → <out> と入れ替える。
    // どこで失敗しても .new を消すだけで、前回の出力は手つかずで残る。
    const fs::path newDir = SiblingDir(in.outputDir, ".new");
    const fs::path oldDir = SiblingDir(in.outputDir, ".old");
    const fs::path parent = newDir.parent_path();
    bool swapped = false;
    auto cleanup = [&] {
        std::error_code cec;
        if (!swapped) saferm::RemoveAll(newDir, cec, parent);
    };
    for (const fs::path& d : { newDir, oldDir })   // 前回の入れ替えの残り（事前検査で「ビルドの物だけ」と確認済み）
        if (fs::exists(d, ec)) { std::error_code rec; saferm::RemoveAll(d, rec, parent); }
    ec.clear();
    fs::create_directories(newDir, ec);
    if (ec) return Fail("出力用のフォルダを作れません: " + newDir.string() + ": " + ec.message());

    if (!Build(newDir)) { cleanup(); return false; }

    // 入れ替え。出力が空き領域上で使われていないかをここでも確かめる。
    prog.SetDetail("出力を入れ替え中");
    {
        const auto bad = fs::exists(in.outputDir, ec) ? UnknownEntries(in.outputDir) : std::vector<std::string>{};
        if (!bad.empty())
        {
            cleanup();
            return Fail("出力先にこのビルドが作ったもの以外のファイルが現れたため、何も消さずに中止しました:\n" + in.outputDir.string() + "\n" + JoinFirst(bad));
        }
        const bool hadOld = fs::exists(in.outputDir, ec);
        if (hadOld)
        {
            fs::rename(in.outputDir, oldDir, ec);
            if (ec)
            {
                cleanup();
                return Fail("前回の出力を退避できません。使用中の可能性があります（ゲームの起動中・フォルダを開いているアプリ・権限なし）:\n"
                            + in.outputDir.string() + "\n" + ec.message());
            }
        }
        fs::rename(newDir, in.outputDir, ec);
        if (ec)
        {
            const std::string why = ec.message();
            std::error_code bec;
            if (hadOld) fs::rename(oldDir, in.outputDir, bec);   // 元へ戻す
            cleanup();
            return Fail("新しい出力を置けません（前回の出力は元に戻しました）: " + why);
        }
        swapped = true;
        if (hadOld)
        {
            const bool hadLegacy = fs::exists(oldDir / vfs::kLegacyPakFileName, ec) || fs::exists(oldDir / (in.productName + ".bat"), ec);
            std::error_code rec;
            saferm::RemoveAll(oldDir, rec, parent);
            if (rec || fs::exists(oldDir, ec))
                Logger::Warn("前回の出力（{}）を消せませんでした。手で消してください", oldDir.string());
            else if (hadLegacy)
                Logger::Info("前回の旧形式の出力（{} / {}.bat）を消しました", vfs::kLegacyPakFileName, in.productName);
        }
    }
    return true;
}

// dir に完成した出力（exe・DLL・licenses・最終の pak）を作って検証する。キャンセルは見ない。
bool Pipeline::Build(const fs::path& dir)
{
    std::error_code ec;
    if (!CopyRuntime(dir, /*honorCancel*/ false)) return false;
    if (!extraLicenses.empty())
    {
        fs::create_directories(dir / "licenses", ec);
        for (const auto& [name, bytes] : extraLicenses)
        {
            std::ofstream out(dir / "licenses" / name, std::ios::binary);
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            if (!out) return Fail("licenses/" + name + " を書けません");
        }
    }

    // 最終の pak: 1 回目の pak の blob を引き継ぎ、焼いたテクスチャを足して、.tmp -> FlushFileBuffers -> MoveFileExW で置き換える。
    prog.SetDetail("最終の pak を書き出し中");
    vfs::PakWriter pak;
    const std::string finalPak = PathResolver::WideToUtf8((dir / vfs::kPakFileName).wstring());
    if (!pak.OpenExtending(finalPak, PathResolver::WideToUtf8((stageDir / vfs::kPakFileName).wstring()), secret))
        return Fail(std::string(vfs::kPakFileName) + " を書き出せません: " + pak.Error());
    for (const auto& [rel, src] : bakedTextures)
        if (!pak.AddFile(src, rel))
            Logger::Warn("テクスチャキャッシュを pak へ入れられません（初回起動時に圧縮されます）: {} ({})", rel, pak.Error());
    if (!pak.Finish())
        return Fail(std::string(vfs::kPakFileName) + " の書き出しに失敗しました: " + pak.Error());

    // 出力の検査: 出力の pak を実際に開いて全 blob を認証する（このビルドの exe に書いた秘密で開けること）。
    {
        vfs::GameSecret fromExe{};
        bool patched = false;
        if (!vfs::ReadGameSecretFromExe(dir / in.exeName, fromExe, patched) || !patched || fromExe != secret)
            return Fail("出力の exe にゲームごとの秘密が書かれていません");
        vfs::PakArchive check;
        std::string verr;
        if (!check.Mount(finalPak, fromExe) || !check.VerifyAll(verr))
            return Fail("出力した pak の検証に失敗しました: " + (verr.empty() ? check.Error() : verr));
        Logger::Info("出力した pak を検証しました: {} エントリ、{} blob、重複除去で {} KB 削減",
                     check.Stats().entryCount, check.Stats().blobCount, check.Stats().dedupSaved / 1024);

        // 出荷物に JSON のテキストが 1 つも残っていないこと（unopak_inspect の jsonTextEntries == 0。設計書 A7）。
        //   例外は「元のまま出荷した .gltf」（アニメの読み元・クックできなかったモデル。JSON テキストが正の形式）だけで、その個数は差し引く。
        vfs::InspectOptions io;
        io.sniff = true; io.verify = false;
        const vfs::PakInspectReport rep = vfs::InspectPak(finalPak, PathResolver::WideToUtf8((dir / in.exeName).wstring()), io);
        if (!rep.mounted)
        {
            PublishCookReport(false, "出力した pak を検査できません: " + rep.error);
            return Fail("出力した pak を検査できません: " + rep.error);
        }
        jsonTextInPak = rep.jsonTextEntries;
        if (rep.jsonTextEntries > sourceJsonTextShipped)
        {
            // どのパスが JSON のままか: 入れた論理パスを読み直して中身で調べる
            std::vector<std::string> offenders;
            for (const std::string& rel : packedRels)
            {
                std::vector<uint8_t> bytes;
                if (check.Read(rel, bytes) && vfs::SniffContent(bytes.data(), bytes.size()) == vfs::ContentKind::JsonText)
                {
                    const bool isSourceGltf = std::find(keptSourceModels.begin(), keptSourceModels.end(), rel) != keptSourceModels.end()
                        || std::any_of(fallbackModels.begin(), fallbackModels.end(), [&](const auto& f) { return f.first == rel; });
                    if (!isSourceGltf) offenders.push_back(rel);
                }
            }
            std::string msg = std::string(vfs::kPakFileName) + " に JSON のテキストが " + std::to_string(rep.jsonTextEntries - sourceJsonTextShipped)
                            + " 個残っています（出荷物に JSON を残さない決まりです）:\n";
            if (offenders.empty()) msg += "  （入れたパスからは特定できません: エンジンが直接入れた blob の可能性）\n";
            for (size_t i = 0; i < offenders.size() && i < 20; ++i) msg += "  - " + offenders[i] + "\n";
            if (offenders.size() > 20) msg += "  ...ほか " + std::to_string(offenders.size() - 20) + " 件\n";
            Logger::Error("{}", msg);
            PublishCookReport(false, msg);
            return Fail(msg);
        }
        PublishCookReport(true);
    }
    return true;
}

// ワーカーの入口 / 同期版の本体。終端の状態（成功・失敗・キャンセル）まで面倒を見る。
void RunBuildJob(const BuildInput& in, BuildProgress& prog)
{
    Pipeline p{in, prog};
    bool ok = false;
    try { ok = p.Run(); }
    catch (const std::exception& e)
    {
        Logger::Error("ビルド中に例外が発生しました: {}", e.what());
        p.err = std::string("ビルド中に例外が発生しました: ") + e.what();
    }
    // 作業用の一時フォルダを片付ける（成功・失敗・キャンセルのどれでも）
    if (!p.stageDir.empty())
    {
        std::error_code ec;
        saferm::RemoveAll(p.stageDir, ec, p.stageDir.parent_path());
    }
    if (!ok && prog.cancelRequested.load())
    {
        // 出力フォルダは最後（Finalize）まで触らないので、キャンセルしても前回の出力は残る
        Logger::Info("ビルドをキャンセルしました");
        prog.Finish(BuildProgress::Cancelled);
        return;
    }
    prog.Finish(ok ? BuildProgress::Succeeded : BuildProgress::Failed, ok ? std::string() : p.err);
}

} // namespace

// ===========================================================================
//  メインスレッド側
// ===========================================================================

bool Application::PrepareBuildInput(BuildInput& in, std::string& err)
{
    namespace fs = std::filesystem;

    // --- 出力パスの非ASCII（日本語フォルダ名等）検出ガード（最優先）---
    // 出力先に非ASCII文字が含まれると、配布した Game.exe が起動時に std::filesystem の
    // UTF-8↔ANSI 誤変換で即クラッシュする（Windows error 1113 "No mapping for the Unicode
    // character..."）。原因不明の「ビルド成功 → 実行時クラッシュ」を防ぐため、ここで明示的に
    // 失敗させる。chosen は生の std::string（UTF-8でもACPでも日本語は >=0x80 を含む）なので
    // fs::path を経由せず（=ここで例外を出さず）バイト走査で判定する。
    {
        const std::string chosen =
            (m_editorCtx && !m_editorCtx->buildConfig.outputDir.empty())
                ? m_editorCtx->buildConfig.outputDir
                : PathResolver::BaseDir();
        bool nonAscii = false;
        for (unsigned char c : chosen) if (c >= 0x80) { nonAscii = true; break; }
        if (nonAscii)
        {
            Logger::Error("ビルドを中止しました: 出力先パスに非ASCII文字（日本語フォルダ名など）が"
                          "含まれています。このままビルドすると起動時にパスエラーで落ちるため、"
                          "半角英数のみのフォルダを指定してください。パス: {}", chosen);
            err = "出力フォルダのパスに日本語など非ASCII文字が含まれています。\n"
                  "このまま配布すると Game.exe が起動時にクラッシュします。\n"
                  "出力先を半角英数字のみのパスにしてください。\n\n" + chosen;
            return false;
        }
    }

    // ビルド出力先。ユーザーがビルド設定で選んだフォルダの中に「製品名_build」サブフォルダを作る。
    // 選んだフォルダ自体を出力先にして remove_all するとユーザーのデータを消す恐れがあるので必ずサブフォルダ化する。
    // 製品名 = ゲーム名をサニタイズ（英数・空白・_- のみ残す）。空なら "Game"。
    std::string productName;
    if (m_editorCtx)
        for (char c : std::string(m_editorCtx->buildConfig.title))
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == ' ')
                productName += c;
    while (!productName.empty() && productName.back()  == ' ') productName.pop_back();
    while (!productName.empty() && productName.front() == ' ') productName.erase(productName.begin());
    if (productName.empty()) productName = "Game";
    in.productName = productName;
    in.exeName     = productName + ".exe";

    if (m_editorCtx && !m_editorCtx->buildConfig.outputDir.empty())
        in.outputDir = fs::path(m_editorCtx->buildConfig.outputDir) / (productName + "_build");
    else
        in.outputDir = fs::path(PathResolver::BaseDir()) / "build" / "game";

    // 開始シーンの相対パス。ビルド設定で明示指定があればそれを最優先。無ければ現在開いているシーンから求める。
    in.startSceneRel = "scenes/default.json";
    if (m_editorCtx && !m_editorCtx->buildConfig.startScene.empty())
    {
        in.startSceneRel = m_editorCtx->buildConfig.startScene;
    }
    else if (m_editorCtx && !m_editorCtx->currentScenePath.empty())
    {
        auto norm = [](std::string s) { for (auto& c : s) if (c == '\\') c = '/'; return s; };
        std::string full = norm(m_editorCtx->currentScenePath);
        std::string base = norm(PathResolver::AssetsDir());
        if (!base.empty() && full.rfind(base, 0) == 0)
            in.startSceneRel = full.substr(base.size());
        else
            in.startSceneRel = fs::path(full).lexically_relative(fs::path(base)).generic_string();

        if (in.startSceneRel.empty() || in.startSceneRel.rfind("..", 0) == 0)
        {
            Logger::Warn("現在のシーンが assets/ の外にあるため、既定の開始シーンを使用します: {}",
                         m_editorCtx->currentScenePath);
            in.startSceneRel = "scenes/default.json";
        }
    }
    if (m_editorCtx)
    {
        in.title = m_editorCtx->buildConfig.title[0] != '\0' ? std::string(m_editorCtx->buildConfig.title) : std::string("Game");
        in.winW = m_editorCtx->buildConfig.width;
        in.winH = m_editorCtx->buildConfig.height;
        in.openFolderAfter = m_editorCtx->buildConfig.openFolderAfterBuild;
    }
    else in.title = "Game";

    // 取り込むものの絶対パス（ビルド中にプロジェクトを開き直しても変わらない）
    {
        wchar_t exePath[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        in.exeDir = fs::path(exePath).parent_path();
    }
    in.assetsDir  = fs::path(PathResolver::Utf8ToWide(PathResolver::AssetsDir()));
    in.scriptsDir = fs::path(PathResolver::Utf8ToWide(PathResolver::ScriptsDir()));
    in.shadersDir = fs::path(PathResolver::ShaderDirW());
    in.engineAssetsDir = fs::path(PathResolver::Utf8ToWide(PathResolver::EngineAssetsDir()));
    // 末尾の '/' 付きのパスは filename() が空になる。lexically_relative / directory_iterator のために正規化する。
    for (fs::path* p : {&in.assetsDir, &in.scriptsDir, &in.shadersDir, &in.engineAssetsDir})
        if (!p->empty() && !p->has_filename()) *p = p->parent_path();
    in.bindingsSrc = fs::path(ActionBindingsPath());
    in.persistSrc  = fs::path(PersistPath());
    in.bundledFont        = bundled_font::JapaneseFontPath();
    in.bundledFontLicense = bundled_font::JapaneseLicensePath();

    // プロジェクト独自シェーダー(上書き/自作)がある場合は実行時再コンパイルして反映する（DXC は ShaderManager /
    // GraphMaterialSystem の状態を触るのでメインスレッドで済ませ、バイト列だけワーカーへ渡す）。
    // コンパイル失敗があれば古い .cso を出荷せずビルド自体を中止する。
    std::error_code ec;
    {
        std::vector<std::string> shaderErrors;
        if (m_shaderManager && !m_shaderManager->RecompileAllForBuild(&shaderErrors))
        {
            std::string msg = "プロジェクトのシェーダーのコンパイルに失敗しました。ビルドを中止しました:\n";
            for (const auto& e : shaderErrors) msg += "  - " + e + "\n";
            Logger::Error("{}", msg);
            err = msg;
            return false;
        }

        if (m_shaderManager && fs::exists(in.shadersDir, ec))
        {
            for (auto& entry : fs::recursive_directory_iterator(in.shadersDir, ec))
            {
                if (!entry.is_regular_file()) continue;
                const std::string relPath = "shaders/" + entry.path().lexically_relative(in.shadersDir).generic_string();
                // プロジェクトオーバーライドで再コンパイル済みなら baked .cso より優先する。
                if (const std::vector<u8>* ov = m_shaderManager->TryGetOverride(entry.path().filename().wstring()))
                    in.shaderOverrides[relPath] = *ov;
            }
        }

        // カスタムシェーダー(Registry外、MeshRenderer::shaderPath 割当用)。
        // キー規約は Application::EnsureCustomPso のゲームモード分岐と一致させること。
        if (m_shaderManager)
        {
            for (const std::string& relPath : m_shaderManager->AllValidCustomRelPaths())
            {
                const std::vector<u8>* vs = m_shaderManager->GetCustomVsBytecode(relPath);
                const std::vector<u8>* ps = m_shaderManager->GetCustomPsBytecode(relPath);
                if (!vs || !ps) continue;
                in.blobs.push_back({"shaders/custom/" + relPath + "_VS.cso", *vs});
                in.blobs.push_back({"shaders/custom/" + relPath + "_PS.cso", *ps});
            }
        }

        // マテリアルグラフ（G2b）: assets 内の全グラフ材質（.dxmat の graph キー）の HLSL を DXC で DXIL にして pak へ焼く。
        //   ゲームモードは DXC を使わない（GraphMaterialSystem は pak の shaders/graph/*.cso から PSO を作る）。
        //   1 つでもコンパイルできなければビルドを止める（壊れたグラフを出荷しない。従来のカスタムシェーダーと同じ方針）。
        if (m_graphMaterials && m_graphMaterials->IsAvailable())
        {
            std::vector<GraphMaterialSystem::BakedBlob> graphBlobs;
            std::vector<std::string> graphErrors;
            if (!m_graphMaterials->BakeForBuild(graphBlobs, graphErrors))
            {
                std::string msg = "マテリアルグラフのシェーダーのコンパイルに失敗しました。ビルドを中止しました:\n";
                for (const auto& e : graphErrors) msg += "  - " + e.substr(0, 400) + "\n";
                Logger::Error("{}", msg);
                err = msg;
                return false;
            }
            for (auto& b : graphBlobs) in.blobs.push_back({b.relPath, std::move(b.bytes)});
            if (!graphBlobs.empty())
                Logger::Info("マテリアルグラフ: {} 個のシェーダーを pak へ焼きました", in.blobs.size());
        }
    }

    // 先読みスレッドが同じ .texcache を書いている最中に読ませない（テクスチャの事前生成が読む）。
    if (m_assetPrewarmer) m_assetPrewarmer->Stop();

    // 完了後に Explorer で開くため、最終的な出力先を控える
    if (m_editorCtx) m_editorCtx->lastBuildDir = in.outputDir.string();
    return true;
}

bool Application::IsBuildRunning() const
{
    return Sub<BuildState>().buildJob && Sub<BuildState>().buildJob->progress.state.load() == BuildProgress::Running;
}

bool Application::StartBuildGame(bool fromUi, std::string& errOut)
{
    if (IsBuildRunning())
    {
        errOut = "ビルドは既に実行中です";
        return false;
    }
    JoinBuildJob();   // 前回の終わったジョブを回収

    auto job = std::make_shared<BuildJob>();
    if (!PrepareBuildInput(job->input, errOut))
    {
        if (m_editorCtx) m_editorCtx->buildErrorMsg = errOut;
        return false;
    }
    job->input.fromUi = fromUi;
    job->progress.Begin(job->input.outputDir.string());
    job->progress.SetStage(1);
    if (m_editorCtx) { m_editorCtx->buildRunning = true; m_editorCtx->buildErrorMsg.clear(); }

    job->worker = std::thread([job]() {
        // エディタの操作感を落とさない（暗号化・圧縮は重い）
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        RunBuildJob(job->input, job->progress);
    });
    Sub<BuildState>().buildJob = std::move(job);
    Logger::Info("ゲームのビルドを裏で開始しました: {}", Sub<BuildState>().buildJob->input.outputDir.string());
    return true;
}

void Application::PollBuildGame()
{
    if (!Sub<BuildState>().buildJob) return;
    BuildProgress& p = Sub<BuildState>().buildJob->progress;
    const int st = p.state.load();
    if (st == BuildProgress::Running)
    {
        // UI 用に進みを写す（ステータスバー / ビルド設定窓）
        if (m_editorCtx)
        {
            m_editorCtx->buildFraction = p.Fraction();
            const int stage = p.stage.load();
            std::string txt = std::to_string(stage) + "/" + std::to_string(BuildProgress::kStageCount) + " " + BuildProgress::StageName(stage);
            { std::lock_guard<std::mutex> lk(p.mu); if (!p.detail.empty()) txt += "（" + p.detail + "）"; }
            m_editorCtx->buildStatusText = std::move(txt);
        }
        return;
    }
    if (st == BuildProgress::Idle) return;
    if (p.notified.exchange(true)) return;   // 通知は 1 回だけ

    if (Sub<BuildState>().buildJob->worker.joinable()) Sub<BuildState>().buildJob->worker.join();
    if (!m_editorCtx) return;
    m_editorCtx->buildRunning = false;

    if (st == BuildProgress::Succeeded)
    {
        m_editorCtx->buildCompleteFlash = 3.0f;
        if (!m_isGameMode) ui::sfx::Play(ui::sfx::Cue::BuildOk);   // W2-BD-B6b
        m_editorCtx->Notify(ui::ToastKind::Success, "ゲームをビルドしました: " + m_editorCtx->lastBuildDir);
        if (Sub<BuildState>().buildJob->input.fromUi && Sub<BuildState>().buildJob->input.openFolderAfter && !m_editorCtx->lastBuildDir.empty())
            dx12e::guard::ShellExecuteGuarded(nullptr, "open", m_editorCtx->lastBuildDir.c_str(),
                                              nullptr, nullptr, SW_SHOWNORMAL);
    }
    else if (st == BuildProgress::Cancelled)
    {
        m_editorCtx->Notify(ui::ToastKind::Info, "ゲームのビルドをキャンセルしました");
    }
    else
    {
        std::string msg;
        { std::lock_guard<std::mutex> lk(p.mu); msg = p.error; }
        m_editorCtx->buildErrorFlash = 6.0f;
        m_editorCtx->errorMessage = msg.empty()
            ? "ビルドに失敗しました。\n詳細は dx12_engine.log を確認してください。"
            : msg;
        m_editorCtx->buildErrorMsg.clear();   // 次回ビルドへ持ち越さない
        m_editorCtx->errorFlash = 1.0f;       // トーストで通知（ビルド失敗の理由は長いので 8 秒出す）
    }
}

bool Application::CancelBuildGame()
{
    if (!IsBuildRunning()) return false;
    Sub<BuildState>().buildJob->progress.cancelRequested = true;
    Logger::Info("ゲームのビルドのキャンセルを要求しました");
    return true;
}

void Application::JoinBuildJob()
{
    if (!Sub<BuildState>().buildJob) return;
    if (Sub<BuildState>().buildJob->worker.joinable())
    {
        Sub<BuildState>().buildJob->progress.cancelRequested = true;   // 終了時など。走っていれば止めてから回収
        Sub<BuildState>().buildJob->worker.join();
    }
    if (m_editorCtx) m_editorCtx->buildRunning = false;
}

nlohmann::json Application::BuildStatusJson() const
{
    nlohmann::json j;
    if (!Sub<BuildState>().buildJob)
    {
        j["state"] = "idle";
        return j;
    }
    const BuildProgress& p = Sub<BuildState>().buildJob->progress;
    const int st = p.state.load();
    static const char* kNames[] = {"idle", "running", "succeeded", "failed", "cancelled"};
    j["state"] = kNames[std::clamp(st, 0, 4)];
    const int stage = p.stage.load();
    j["stage"] = stage;
    j["stageCount"] = BuildProgress::kStageCount;
    j["stageName"] = BuildProgress::StageName(stage);
    const bool indeterminate = (st == BuildProgress::Running) && p.total.load() == 0 && stage >= 4;
    j["indeterminate"] = indeterminate;
    j["pct"] = static_cast<int>(p.Fraction() * 100.0f + 0.5f);   // 不定の段は段の始まりの値
    j["done"] = p.done.load();
    j["total"] = p.total.load();
    j["elapsedSec"] = p.ElapsedSec();
    {
        std::lock_guard<std::mutex> lk(p.mu);
        j["detail"] = p.detail;
        j["outputDir"] = p.outputDir;
        if (!p.error.empty()) j["error"] = p.error;
    }
    if (st == BuildProgress::Succeeded)
    {
        // 出力の一覧（軽い確認。全 blob の認証と中身の種類別集計は MCP の build_verify_output / unopak_inspect で）
        const std::string dir = j.value("outputDir", std::string());
        if (!dir.empty())
        {
            nlohmann::json v = vfs::ToJson(vfs::VerifyOutputDir(dir, /*verifyBlobs=*/false));
            nlohmann::json s;
            for (const char* k : {"ok", "exe", "totalBytes", "dllCount", "issues", "files", "filesTruncated"})
                if (v.contains(k)) s[k] = v[k];
            j["outputSummary"] = std::move(s);
            vfs::InspectOptions io; io.sniff = false; io.verify = false;
            j["unopakSummary"] = vfs::ToJson(vfs::InspectPak((fs::path(dir) / vfs::kPakFileName).string(), "", io));
        }
    }
    // クックの結果（成功・失敗のどちらでも、段 3 を通っていれば入る）。
    //   cookResults = アセットごと [{path, kind(cookScene|cookDataDoc|cookMesh|rejectUnregisteredJson), result(ok|fallback|error),
    //                              bytesIn, bytesOut, cacheHit(モデルだけ), message?}]。失敗・フォールバックが先頭。
    //   cookSummary = 件数・サイズ・モデルのキャッシュの当たり外れ・所要・フォールバック一覧・元のまま出荷したモデル・警告。
    {
        nlohmann::json report;
        {
            std::lock_guard<std::mutex> lk(p.mu);
            if (!p.cookReportJson.empty()) report = nlohmann::json::parse(p.cookReportJson, nullptr, /*allow_exceptions*/ false);
        }
        if (report.is_object())
        {
            j["cookResults"] = report.value("results", nlohmann::json::array());
            j["cookSummary"] = report.value("summary", nlohmann::json::object());
        }
        else if (st == BuildProgress::Succeeded)
        {
            j["cookResults"] = nlohmann::json::array();
        }
    }
    return j;
}

// 同期版: CLI(--build)と UI テスト。呼び出し側のスレッドで最後まで走らせる。
bool Application::BuildGame()
{
    if (IsBuildRunning())
    {
        if (m_editorCtx) m_editorCtx->buildErrorMsg = "ビルドは既に実行中です";
        return false;
    }
    BuildInput in;
    std::string err;
    if (!PrepareBuildInput(in, err))
    {
        if (m_editorCtx) m_editorCtx->buildErrorMsg = err;
        return false;
    }
    BuildProgress prog;
    prog.Begin(in.outputDir.string());
    RunBuildJob(in, prog);
    const bool ok = prog.state.load() == BuildProgress::Succeeded;
    if (!ok && m_editorCtx)
    {
        std::lock_guard<std::mutex> lk(prog.mu);
        m_editorCtx->buildErrorMsg = prog.error;
    }
    return ok;
}

} // namespace dx12e
