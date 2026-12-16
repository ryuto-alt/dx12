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
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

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
    // 空でなければ、分割保存のセル判定に「<名前>.parts/cell_*.json の隣に <名前>.json があるか」を実際に確かめる。
    // （空のときは名前の形だけで判定する）
    std::string assetsDir;
};

// assets からの相対パス（区切りは / でも \ でも可）→ 分類。
//   ・分割保存のセルは「<名前>.parts/cell_*.json」の形で、隣に <名前>.json（シーン）があるものだけ AbsorbedIntoScene。
//     それ以外の .parts 下の .json は普通の .json として扱う。
//   ・scenes/ 下の .json は CookScene 候補。中身が JSON のオブジェクトで entities か parts を持たなければ、
//     クックの段階で RejectUnregisteredJson へ振り直される（CookProjectFolder）。
AssetClass ClassifyAssetForShipping(const std::string& relPath, const ClassifyOptions& opt = {});
const char* AssetClassName(AssetClass c);

// ---- 結果 ----
struct CookResult
{
    bool ok = false;
    std::string bytes;                 // クック済みの中身
    std::vector<std::string> errors;
    std::vector<std::string> warnings;
    bool notScene = false;             // CookScene: JSON として読めたが、シーンではない（entities も parts も無い）
};

// ファイルを一時ファイルへ書いて閉じ、書けたこと（close 後の failbit なし）を確かめてから置き換える。失敗したら一時ファイルを消して false。
bool WriteFileAtomic(const std::string& path, const std::string& bytes);
// 拡張子 ext のキャッシュファイルを、新しい順に maxFiles 個 / maxBytes バイトまで残して古いものから消す。
// 同じフォルダの古い一時ファイル（*.tmp*、10 分より古い）も消す。消した個数を返す。
size_t TrimCacheDir(const std::string& dir, const char* ext, size_t maxFiles, uint64_t maxBytes);
// キャッシュの使用を記録する（最終更新時刻を今にする。LRU の「最近使った」）
void TouchCacheFile(const std::string& path);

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
    // key = その参照が入っていた JSON のキー名（配列の中は親のキー）。テクスチャの種別（法線 / ORM / 色）の判定に使う。
    struct AssetRef { uint64_t pathHash = 0; uint64_t size = 0; std::string path; std::string key; };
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

// .unoscene のヘッダ・文字列表・メタ・アセット参照表・使う機能だけを読む（エンティティの木は作らない）。
// 配布ゲームの先読み（アセット参照の収集）が、シーン全体を復号せずに参照だけを得るための入口。
bool ReadUnosceneInfo(const char* data, size_t n, UnosInfo& info, std::string& err);

// ディスクのシーン（sourcePath = 絶対パス。分割保存・v2 も可）→ .unoscene。
// JSON のオブジェクトでも entities も parts も無いものは notScene=true の失敗にする。
CookResult CookScene(const std::string& sourcePath, const std::string& assetsDir);

// 依存のハッシュ。本文 = ディスクから読んだシーン本文。各欄は長さ付きで混ぜる（境界の曖昧さを無くす）。
//   Full      … 版・既定値の表・本文・分割保存のセル・インスタンスのサイドカー・プレハブ（出荷用ヘッダに入れる記録）
//   TreeOnly  … 版・本文・分割保存のセルだけ（エディタのキャッシュ用）。
//     ★キャッシュに入る木は「パース + セル統合」までの JSON（v2 の展開 InflateScene は復号の後に毎回やる）なので、
//       既定値の表・プレハブ（prefabLink は sourcePath の文字列のまま木に入り、展開はエンティティ生成時）・
//       .inst（個数だけが木に入り、実体は生成時に読む）が変わっても木は変わらない。これらを入れると無駄に作り直す。
enum class HashScope { Full, TreeOnly };
std::string ComputeSceneDependencyHash(const std::string& scenePath, const std::string& sceneText, const std::string& assetsDir,
                                       HashScope scope = HashScope::Full);

// エディタキャッシュ: <プロジェクト>/.dx12/cache/scenes/<シーン名>-<パスの短いハッシュ>-<依存のハッシュ>.unoscene
// （同じシーンの古いキャッシュを探して消せるよう、<シーン名>-<パスの短いハッシュ>- を前置きにする）
std::string EditorCachePath(const std::string& assetsDir, const std::string& scenePath, const std::string& dependencyHash);
// 書いた後の整理: 同じシーンの古いキャッシュを消し、全体を 50 ファイル / 500 MB に収める。
void PruneEditorCache(const std::string& cachePathJustWritten);
constexpr size_t kEditorCacheMaxFiles = 50;
constexpr uint64_t kEditorCacheMaxBytes = 500ull * 1024 * 1024;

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

// ---- アセット参照の判定（クックの依存解析・「参照元を表示」・「未使用アセット」が共有する唯一の式）----
// 文字列がアセットのパスに見えるか（既知の拡張子で終わる）。
bool IsAssetPathString(const std::string& s);
// JSON の木の全文字列値から (パス, 入っていたキー名) を集める。配列の中は親のキーを引き継ぐ。
void CollectAssetPathStrings(const nlohmann::json& v, std::set<std::pair<std::string, std::string>>& out);
// 参照の比較用の正規形（小文字・区切りは /・先頭の "./" と "assets/" を落とす）。
std::string NormalizeAssetRef(const std::string& s);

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
    // meshCooker が無いままモデルがあるのは失敗（出荷物にモデルが入らないため）。GPU の無い用途で承知のうえ飛ばすときだけ true。
    bool allowSkipMeshes = false;
    // 空でなければ .unomesh の差分キャッシュを使う（<プロジェクト>/.dx12/cache/meshes）。
    //   鍵 = モデルのバイト列 + 隣の <モデル>.import.json + クッカーの版（meshCookerVersion）。変わらないモデルは再クックしない。
    //   ★外部テクスチャの中身は .unomesh に入らない（パスだけ）ので鍵に含めない。
    std::string meshCacheDir;
    std::string meshCookerVersion = "1";   // クッカーの出力が変わる変更をしたら上げる
    size_t meshCacheMaxFiles = 4096;
    uint64_t meshCacheMaxBytes = 4ull * 1024 * 1024 * 1024;
};

// モデル 1 本をクック（差分キャッシュつき。CookProjectFolder とゲームビルド=ApplicationBuild が共有する）。
// absPath = 絶対パス（UTF-8）、rel = assets からの論理パス（キャッシュ名の前置きに使う）。opt.meshCooker は必須。
// キャッシュに当たれば meshCooker を呼ばない。失敗（result.ok=false）のときの扱い（元のモデルを出荷するか）は呼び出し側が決める。
struct MeshCookOutcome
{
    CookResult result;
    bool cacheHit = false;
    std::string cacheWriteWarning;   // 空でなければキャッシュを書けなかった（クック自体は成功）
};
MeshCookOutcome CookMeshWithCache(const std::string& absPath, const std::string& rel, const ProjectCookOptions& opt);
// 使い終わりの整理: opt.meshCacheDir を meshCacheMaxFiles / meshCacheMaxBytes に収める。
inline void TrimMeshCache(const ProjectCookOptions& opt)
{
    if (!opt.meshCacheDir.empty()) TrimCacheDir(opt.meshCacheDir, ".unomesh", opt.meshCacheMaxFiles, opt.meshCacheMaxBytes);
}

struct ProjectCookReport
{
    struct Item { std::string rel; AssetClass cls = AssetClass::PassThrough; uint64_t srcBytes = 0, outBytes = 0; };
    size_t counts[8] = {};               // AssetClass ごとの個数（インデックスは static_cast<int>(AssetClass)）
    uint64_t srcBytes[8] = {}, outBytes[8] = {};
    std::vector<std::string> failures;   // 読めない・登録されていない JSON など（1 件でもあれば出荷できない）
    std::vector<std::string> warnings;
    size_t meshesSkipped = 0;            // meshCooker 未指定で数えただけのモデル（allowSkipMeshes=false なら failures にも入る）
    // クックできなかった元のモデル（不正な素材など）。失敗にはせず、元のファイルをそのまま出力へ入れる（実行時は Assimp が読む）。
    // 実行時に読めない素材ならクックでも読めないので、出荷物の挙動は変わらない。
    struct Fallback { std::string rel, reason; };
    std::vector<Fallback> fallbackModels;
    size_t meshCacheHits = 0, meshCacheMisses = 0;
    double meshCookMs = 0;               // モデルのクックに掛かった時間（キャッシュの読み出しを含む）
    size_t jsonLeft = 0;                 // 出力の中に、まだ JSON テキストのままの登録済みファイルが何個あるか（0 が合格）
    double ms = 0;
    std::vector<Item> items;
    std::string Summary() const;         // 人が読む 1 ブロック
};

// assetsDir の下を走査して outDir へ書く（出力の相対パスは元と同じ。論理パスは変わらない）。
ProjectCookReport CookProjectFolder(const std::string& assetsDir, const std::string& outDir, const ProjectCookOptions& opt = {});
} // namespace dx12e::cook
