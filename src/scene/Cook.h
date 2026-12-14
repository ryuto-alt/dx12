#pragma once
// クック（配布用・エディタキャッシュ用のバイナリ化）。docs/SCENE_LOAD_UNOPAK_DESIGN.md §6.2 / §6.3。
//
//   .unoscene  … シーン 1 本（分割保存のセルは統合）。JSON テキストは持たない。
//   UNOB       … 小さな JSON 系アセットの共通のバイナリ（include/core/DataDoc.h）。
//   .unomesh   … モデル（post-Assimp）。resource 側の CookModel（scene/CookModel.h）。
//
// ここは GPU 不要・ビルドスクリプト（ApplicationBuild.cpp / レーン L2）から呼ばれる純粋な入口。
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/DataDoc.h"

namespace dx12e::cook
{

// ---- 出荷の分類 ----
enum class AssetClass
{
    PassThrough,            // そのまま入れる（画像・音声・.lua・.hlsl・既にバイナリのもの）
    CookScene,              // .json のシーン → .unoscene
    CookDataDoc,            // 登録済みの JSON 系 → UNOB
    CookMesh,               // .glb / .gltf / .fbx / .obj / .dae → .unomesh
    RejectUnregisteredJson, // 登録されていない JSON（ゲーム側ツールの JSON は除外リストで明示する）
    AbsorbedIntoScene,      // 分割保存のセル（foo.parts/cell_*.json）: .unoscene に統合されるので入れない
    Excluded,               // 除外リストで明示されたゲーム側ツールの JSON: 出荷しない
};

struct ClassifyOptions
{
    // 出荷から外す（＝クックも拒否もしない）ゲーム側ツールの JSON。assets からの相対パス。
    // "*" だけ使える（例 "tools/*.json" / "data/balance.json"）。
    std::vector<std::string> excludeGlobs;
};

// assets からの相対パス（区切りは / でも \ でも可）→ 分類。
AssetClass ClassifyAssetForShipping(const std::string& relPath, const ClassifyOptions& opt = {});
const char* AssetClassName(AssetClass c);

// ---- 結果 ----
struct CookResult
{
    bool ok = false;
    std::string bytes;                 // クック済みの中身
    std::vector<std::string> errors;
    std::vector<std::string> warnings;
};

// ---- .unoscene ----
constexpr uint16_t kUnosVersion = 1;
constexpr uint16_t kUnosMinReader = 1;
// シリアライザ（コンポーネントの JSON 形）の版。コンポーネントの保存形を変えたら上げる（古いクックを拒否 / キャッシュ破棄）。
constexpr uint32_t kSerializerVersion = 1;

inline bool IsUnoscene(const char* p, size_t n) { return n >= 32 && std::memcmp(p, "UNOS", 4) == 0; }
inline bool IsUnoscene(const std::string& s) { return IsUnoscene(s.data(), s.size()); }

struct UnosInfo
{
    uint16_t version = 0;
    uint32_t serializerVersion = 0;
    std::string dependencyHash;                 // 32 桁 16 進
    bool hadParts = false;                      // 元が分割保存だった
    std::vector<std::string> features;          // 使う機能（PSO の先読み用）
    struct AssetRef { uint64_t pathHash = 0; uint64_t size = 0; std::string path; };
    std::vector<AssetRef> assets;               // アセット参照表（パスのハッシュとサイズ）
    uint32_t entityCount = 0;
    uint32_t chunkCount = 0;                    // コンポーネント種類ごとのチャンク数
};

// シーンの JSON の木（分割保存は統合済み）→ .unoscene。assetsDir はアセットの大きさを引くだけに使う（空でもよい）。
CookResult BuildUnoscene(const nlohmann::json& mergedRoot, bool hadParts, const std::string& assetsDir,
                         const std::string& dependencyHash, UnosInfo* info = nullptr);

// .unoscene → シーンの JSON の木。古い版・新しすぎる版・壊れたものは false と日本語の理由（「再クックしてください」を含む）。
// expectDependencyHash が空でなければ、ヘッダの依存のハッシュと突き合わせる（エディタのキャッシュ用）。
bool DecodeUnoscene(const char* data, size_t n, nlohmann::json& root, bool& hadParts, std::string& err,
                    UnosInfo* info = nullptr, const std::string& expectDependencyHash = {});

// ディスクのシーン（sourcePath = 絶対パス。分割保存・v2 も可）→ .unoscene。
CookResult CookScene(const std::string& sourcePath, const std::string& assetsDir);

// 依存のハッシュ（本文 = ディスクから読んだシーン本文。分割保存のセル・インスタンスのサイドカー・プレハブ・既定値の表・版を含める）。
std::string ComputeSceneDependencyHash(const std::string& scenePath, const std::string& sceneText, const std::string& assetsDir);

// エディタキャッシュ: <プロジェクト>/.dx12/cache/scenes/<hash>.unoscene
std::string EditorCachePath(const std::string& assetsDir, const std::string& dependencyHash);

// ---- UNOB ----
// 登録済みの JSON 系 1 ファイル → UNOB。path は拡張子/名前で種類を決めるだけに使う（中身はディスクから読む）。
CookResult CookDataDoc(const std::string& absPath);
// 本文を直接渡す版。relPath は種類の判定用。
CookResult CookDataDocBytes(const std::string& relPath, const std::string& bytes);

// ---- 補助 ----
std::string Hash128Hex(const std::string& data);                 // 32 桁 16 進（FNV-1a 64 を 2 本）
class Hasher128
{
public:
    void Update(const void* p, size_t n);
    void UpdateStr(const std::string& s) { Update(s.data(), s.size()); }
    std::string Hex() const;
private:
    uint64_t a = 1469598103934665603ull, b = 0x9E3779B97F4A7C15ull;
};

} // namespace dx12e::cook

// ---- プロジェクトのフォルダをまるごとクック ----
namespace dx12e::cook
{
struct ProjectCookOptions
{
    ClassifyOptions classify;
    bool copyPassThrough = false;   // true: そのまま入れるファイルも出力へコピーする（既定は数えるだけ）
    // .unomesh を作る関数（absPath → 結果）。未指定ならモデルは数えるだけ（GPU の要らない用途）。
    std::function<CookResult(const std::string& absPath)> meshCooker;
};

struct ProjectCookReport
{
    struct Item { std::string rel; AssetClass cls = AssetClass::PassThrough; uint64_t srcBytes = 0, outBytes = 0; };
    size_t counts[8] = {};               // AssetClass ごとの個数（インデックスは static_cast<int>(AssetClass)）
    uint64_t srcBytes[8] = {}, outBytes[8] = {};
    std::vector<std::string> failures;   // 読めない・登録されていない JSON など（1 件でもあれば出荷できない）
    std::vector<std::string> warnings;
    size_t meshesSkipped = 0;            // meshCooker 未指定で数えただけのモデル
    size_t jsonLeft = 0;                 // 出力の中に、まだ JSON テキストのままの登録済みファイルが何個あるか（0 が合格）
    double ms = 0;
    std::vector<Item> items;
    std::string Summary() const;         // 人が読む 1 ブロック
};

// assetsDir の下を走査して outDir へ書く（出力の相対パスは元と同じ。論理パスは変わらない）。
ProjectCookReport CookProjectFolder(const std::string& assetsDir, const std::string& outDir, const ProjectCookOptions& opt = {});
} // namespace dx12e::cook
