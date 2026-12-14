#pragma once
// ===========================================================================
// .unopak の検査（MCP unopak_inspect）と、出力フォルダの検査（MCP build_verify_output）。設計書 §8 / §9 / A7。
//   ・SniffContent … 平文の先頭（マジック）から種類を判定する純関数。pak の TOC はパス名を持たない（FNV の値だけ）ので、種類は【中身】で決める。
//                    JSON の文字列（{ または [ で始まり、JSON として読めるもの）は JsonText。配布の pak には 0 個であるべき（A7）。
//   ・InspectPak   … 件数・種類別の大きさ・重複除去で減った量・圧縮率・全 blob と TOC の認証を確かめた結果。
//   ・ClassifyOutputFiles … 出力フォルダのファイル一覧（相対パス）から、想定外のものを見つける純関数（ディスクに触れない）。
//   ・VerifyOutputDir     … ディスクを走査して ClassifyOutputFiles + exe の秘密と pak の一致を確かめる。
// ===========================================================================
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace dx12e::vfs
{

enum class ContentKind : uint8_t { Scene, Mesh, Texture, DataDoc, Audio, Shader, JsonText, Other };
constexpr int kContentKindCount = 8;
const char* ContentKindName(ContentKind k);

// 平文の先頭 n バイトから種類を決める。
//   Texture: DDS / PNG / JPEG / KTX2 / BMP。 Audio: RIFF(WAVE) / OggS / ID3 / fLaC / MP3 の同期。 Shader: DXBC。 Mesh: glTF バイナリ / FBX バイナリ。
//   Scene / DataDoc / Mesh(.unomesh): クック済みの形式（.unoscene "UNOS" / UNOB "UNOB" / .unomesh "UNOM"。マジックは下の定数。scene/Cook.h・scene/CookModel.h と同じ値）。
//   JsonText: BOM と空白を飛ばした先頭が { か [ で、全体が JSON として読めるもの（scene は JSON のまま入っているかの検出に使う）。
//   それ以外は Other。
ContentKind SniffContent(const uint8_t* data, size_t n);
// クック済み形式のマジック（L3 の実際の値）
inline constexpr char kSceneMagic[4]   = {'U', 'N', 'O', 'S'};   // .unoscene
inline constexpr char kDataDocMagic[4] = {'U', 'N', 'O', 'B'};   // UNOB
inline constexpr char kMeshMagic[4]    = {'U', 'N', 'O', 'M'};   // .unomesh

struct KindTotals
{
    uint32_t entries = 0;        // この種類のエントリ数（重複込み）
    uint32_t uniqueBlobs = 0;    // 重複除去後の blob 数
    uint64_t originalBytes = 0;  // 平文の合計（重複込み）
    uint64_t storedBytes = 0;    // blob（暗号文）の合計（重複除去後）
};

struct PakInspectReport
{
    bool mounted = false;
    std::string error;                       // 開けなかった理由
    std::string pakPath;
    uint64_t fileLength = 0;
    uint32_t entryCount = 0, blobCount = 0, emptyCount = 0, compressedCount = 0;
    uint64_t totalOriginal = 0;              // 全エントリの平文の合計（重複込み）
    uint64_t uniqueOriginal = 0;             // 重複除去後の平文の合計
    uint64_t uniqueStored = 0;               // blob 領域の実サイズ（圧縮後・暗号文）
    uint64_t dedupSavedBytes = 0;            // 重複除去で減った blob の合計
    double   dedupRatio = 0.0;               // dedupSavedBytes / (uniqueStored + dedupSavedBytes)
    double   compressionRatio = 1.0;         // uniqueStored / uniqueOriginal（小さいほど縮んでいる）
    KindTotals kinds[kContentKindCount];     // sniff したときだけ。ContentKind の添字
    bool sniffed = false;
    bool verified = false;                   // 全 blob と TOC の認証を行った
    bool integrityOk = false;                // verified のときだけ意味がある
    std::string integrityError;
    uint32_t jsonTextEntries = 0;            // 中身が JSON の文字列のエントリ数（重複込み）。0 であるべき
    bool noJsonText() const { return sniffed && jsonTextEntries == 0; }
};

struct InspectOptions
{
    bool sniff = true;     // 全エントリを復号して種類別に集計する
    bool verify = true;    // VerifyAll（全 blob の認証 + 隙間 0）
};

// pakPath を開いて検査する。exePath = ゲームの exe（ゲームごとの秘密が埋まっている）。空なら pak と同じフォルダの *.exe から探す。
PakInspectReport InspectPak(const std::string& pakPath, const std::string& exePath, const InspectOptions& opt = {});

// ---------------------------------------------------------------- 出力フォルダ

struct OutputIssue
{
    std::string severity;   // "error" / "warning"
    std::string code;       // legacy_bat / legacy_pak / dev_settings / extra_dll / unknown_file / missing_exe / missing_pak / missing_d3d12core / missing_licenses / multiple_exe ...
    std::string path;
    std::string message;
};

struct OutputFile { std::string rel; uint64_t size = 0; };   // '/' 区切り・大文字小文字は保持

struct OutputClassifyOptions
{
    std::set<std::string> allowedDlls;   // 小文字。空なら kDefaultAllowedDlls
    bool dlssBundled = false;            // nvngx_dlss.dll があるか（licenses の要否に使う。ClassifyOutputFiles が自分で見るので入力は不要）
};

// ビルドが出力する DLL（GameRuntime の隣の .dll から dxcompiler / tracyclient を除いたもの + 任意の nvngx_dlss.dll）
const std::set<std::string>& DefaultAllowedDlls();

struct OutputClassifyResult
{
    std::vector<OutputIssue> issues;
    std::string exeName;                 // 見つかった exe（1 個のとき）
    bool hasExe = false, hasPak = false, hasD3D12Core = false, hasLicenses = false;
    int dllCount = 0;
};
OutputClassifyResult ClassifyOutputFiles(const std::vector<OutputFile>& files, const OutputClassifyOptions& opt = {});

struct OutputVerifyReport
{
    std::string dir;
    bool dirExists = false;
    OutputClassifyResult classified;
    std::vector<OutputFile> files;       // 先頭 500 件（相対パス・サイズ）
    bool filesTruncated = false;
    uint64_t totalBytes = 0;
    bool secretPatched = false;          // exe に秘密が書き込まれている
    bool secretMatchesPak = false;       // その秘密で pak の TOC が開けた
    bool pakVerified = false;            // 全 blob の認証まで通った
    std::string pakError;
    bool Ok() const
    {
        if (!dirExists) return false;
        for (const OutputIssue& i : classified.issues) if (i.severity == "error") return false;
        return secretPatched && secretMatchesPak && pakVerified;
    }
};
// verifyBlobs = true で pak の全 blob を認証する（false なら TOC までの確認）
OutputVerifyReport VerifyOutputDir(const std::string& dir, bool verifyBlobs = true);

// MCP 用の JSON 化（unopak_inspect / build_verify_output / build_game の結果に載せる）
nlohmann::json ToJson(const PakInspectReport& r);
nlohmann::json ToJson(const OutputVerifyReport& r);

} // namespace dx12e::vfs
