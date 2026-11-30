#pragma once
// ===========================================================================
// W2-A13 MCP-03a: 画像の返却の縮小（format:"jpeg" / maxEdge / crop）の部品。
// ---------------------------------------------------------------------------
// 何のためにあるか
//   AI に返す画像が原寸 PNG だとトークンを食う（1920x1080 で約 3MB）。screenshot / screenshot_final /
//   image_encode が「JPEG / 縮小 / 切り出し」を同じ部品で作れるようにする。
//
// 構成（上から下へ依存しない順）
//   1) 純ロジック（引数の解析・検証・縮小の計画）… 標準ライブラリと nlohmann だけ。tests/mcp_image_encode_test.cpp が直接叩く。
//   2) WIC による符号化（IWICBitmapClipper → IWICBitmapScaler(HighQualityCubic) → JPEG または PNG）。
//   3) ワーカースレッド 1 本（符号化はメインスレッドでやらない）と、遅延応答の鍵（client, requestId）で引く要求の表。
//      出来上がりはメインスレッドの完了キューへ戻り、AppAccess::PumpImageEncode が McpBridge へ返す。
//      （McpBridge の送信は必ずメインスレッド。ワーカーは触らない）
//
// ★Application.h（凍結）には何も足さない。状態はこの TU の中（無名の静的）に持つ。
// ★ワーカーは最初の符号化要求で起動し、Shutdown()（または静的デストラクタ）で必ず join する。
// ===========================================================================
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/mcp/McpDeferred.h"

namespace dx12e
{
namespace mcpimg
{

// "std" = 1,568（Claude の画像入力で縮小されない長辺）/ "hi" = 2,576。
constexpr int kMaxEdgeStd = 1568;
constexpr int kMaxEdgeHi  = 2576;
constexpr int kMinEdge    = 16;
constexpr int kMaxEdgeCap = 16384;
constexpr int kQualityMin = 50;
constexpr int kQualityMax = 95;
constexpr int kQualityDefault = 85;

// 出力形式の選択（format / formats の解析結果）。
struct FormatSel
{
    bool png  = false;   // PNG を出す（jpeg だけのときは false。wantPng とは別）
    bool pfm  = false;
    bool exr  = false;
    bool jpeg = false;
    bool Raster() const { return png || jpeg; }
    bool Linear() const { return pfm || exr; }
};

// 切り出し（ビューポートに対する 0〜1 の比）。present=false は全面。
struct CropSpec
{
    bool   present = false;
    double x = 0.0, y = 0.0, w = 1.0, h = 1.0;
};

// 画像の返却の要求（quality / maxEdge / crop）。
struct EncodeParams
{
    int      quality = kQualityDefault;   // jpeg のときだけ
    int      maxEdge = 0;                 // 0 = 縮小しない。長辺（切り出し後）をこの px に収める（拡大はしない）
    CropSpec crop;
    // 旧の呼び出し（引数なし）と区別する。true のときだけ PNG も WIC で作り直す（false の PNG は従来の書き出しでバイト一致）。
    bool HasShaping() const { return maxEdge > 0 || crop.present; }
};

// 縮小の計画（ピクセル単位）。
struct Plan
{
    uint32_t cropX = 0, cropY = 0, cropW = 0, cropH = 0;   // 元画像の中の切り出し矩形
    uint32_t outW = 0, outH = 0;                           // 出力の大きさ
    double   scale = 1.0;                                  // outW / cropW（縮小だけなので <= 1）
};

// ---- 1) 純ロジック ----
// format / formats を解析する。何も無ければ png。不正は false + err。
bool ParseFormats(const nlohmann::json& params, FormatSel& out, std::string& err);
// quality / maxEdge / crop を解析・検証する（fmt は ParseFormats の結果）。
//   maxEdge / crop は png / jpeg のどちらかがあるときだけ。quality は jpeg のときだけ。pfm / exr だけのときは err。
//   範囲外・型違いも err（呼び出し側が E_INVALID_PARAM にする）。
bool ParseEncodeParams(const nlohmann::json& params, const FormatSel& fmt, EncodeParams& out, std::string& err);
// 元画像 srcW x srcH に対する計画。crop が空（面積 0）なら false。
bool PlanEncode(uint32_t srcW, uint32_t srcH, const EncodeParams& p, Plan& out, std::string& err);
// 出力パス: path 引数から拡張子を落とした基準名（.png / .jpg / .jpeg / .pfm / .exr）。
std::string StripImageExt(const std::string& path);
// UTF-8 の文字列 <-> path（C++20 では u8path が非推奨なので WinAPI で変換する）。
std::filesystem::path PathFromUtf8(const std::string& s);
std::string           PathToUtf8(const std::filesystem::path& p);
// root の中（root 自身を含む）か。".." を含むパスは常に false。大文字小文字は区別しない（Windows）。
bool IsInsideRoot(const std::filesystem::path& p, const std::filesystem::path& root);
bool IsInsideAnyRoot(const std::filesystem::path& p, const std::vector<std::filesystem::path>& roots);

// ---- 2) 符号化 ----
struct OutputSpec
{
    std::string path;        // 出力ファイル（UTF-8）
    bool        jpeg = false;
};
struct OutputInfo
{
    std::string path;
    std::string mime;        // "image/jpeg" | "image/png"
    uint32_t    w = 0, h = 0;
    uint64_t    bytes = 0;
    double      scale = 1.0;
};
// BGRA8（行は詰めてある w*4）を切り出し・縮小して 1 ファイルへ。HasShaping でない PNG もここで書ける（原寸になる）。
bool EncodeBgra(const uint8_t* bgra, uint32_t w, uint32_t h, const EncodeParams& p, const OutputSpec& out,
                OutputInfo& info, std::string& err);
// PNG ファイルを BGRA8 へ読む（image_encode の入力）。
bool DecodeImageFile(const std::string& path, std::vector<uint8_t>& bgra, uint32_t& w, uint32_t& h, std::string& err);

// ---- 3) ワーカーと要求の表 ----
// 遅延応答の鍵で引く、撮影のときの符号化の要求。SetupFinalShotOptions が置き、FinishFinalScreenshot が取る。
struct ShotRequest
{
    FormatSel    fmt;
    EncodeParams params;
};
void PutShotRequest(uint64_t client, long long requestId, const ShotRequest& req);
bool TakeShotRequest(uint64_t client, long long requestId, ShotRequest& out);   // 取ったら表から消す
bool PeekShotRequest(uint64_t client, long long requestId, ShotRequest& out);   // 残す
size_t ShotRequestCount();   // テスト用

// 符号化のジョブ。bgra を渡す（inPath が空でないときはワーカーが読む）。
struct Job
{
    McpDeferred                         reply;
    std::string                         inPath;       // 空でなければワーカーが PNG として読む
    std::vector<uint8_t>                bgra;         // inPath が空のときの元画像（ムーブで渡す）
    uint32_t                            srcW = 0, srcH = 0;
    EncodeParams                        params;
    std::vector<OutputSpec>             outputs;
    nlohmann::json                      baseReply;    // 完了のときに encoded* を足して返す土台
};
struct Done
{
    McpDeferred             reply;
    bool                    ok = false;
    std::string             err;
    std::vector<OutputInfo> outputs;
    nlohmann::json          baseReply;
};
// ジョブを積む（ワーカーが無ければ起動）。メインスレッドから。
void Submit(Job&& job);
// 出来上がりを取り出す（メインスレッド）。無ければ false。
bool PopDone(Done& out);
// 積んだが未回収のジョブ数（テスト・終了判定用）。
size_t Pending();
// ワーカーを止めて join する。何度呼んでもよい。終了時にも静的デストラクタが呼ぶ。
void Shutdown();
// 応答 JSON へ encodedW / encodedH / bytes / scale / mime / files を足す（primary = jpeg があれば jpeg、無ければ最初の出力）。
void MergeInfo(nlohmann::json& reply, const std::vector<OutputInfo>& outputs);

} // namespace mcpimg

// AppAccess::QueueImageEncode（lane-A:av）が受ける指定。image_encode の引数そのもの。
struct ImageEncodeOpts
{
    std::string           in;      // 入力 PNG（検査済みの絶対パス）
    std::string           out;     // 出力（検査済みの絶対パス。拡張子は format に合わせて付け直す）
    bool                  jpeg = true;
    mcpimg::EncodeParams  params;
};

} // namespace dx12e
