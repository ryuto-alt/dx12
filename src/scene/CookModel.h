#pragma once
// .unomesh — モデル（Assimp の後処理を通した結果）のクック済み形式。docs/SCENE_LOAD_UNOPAK_DESIGN.md §6.3。
//
//   中身: 頂点（Mesh::Initialize に渡す配列そのまま）・インデックス・メッシュ名・材質（スロットごとのテクスチャ参照 +
//         PBR / 発光 / 透明 / 拡張シェーディングの値）・スケルトン・アニメのクリップ・ノードグラフ・ノードアニメ・
//         材質 SRV ブロックの共有の単位（aiMaterial の番号）・埋め込みテクスチャの画像バイト列。
//   LOD と当たり判定用の CPU 頂点（GetPositions / GetIndices / 頂点キャッシュ）は、Mesh::Initialize が同じ入力から
//   決定論で作る（meshoptimizer）ので、入力の頂点・インデックスを保存すれば絵は Assimp 経由と 1 ビットも変わらない。
//   JSON テキストは持たない。
//
//   ★ModelLoader の実行時の経路 / ResourceManager には接続しない（レーン L1 が Prepare / Commit に分割中）。
//     接続の入口として LoadCookedModel を用意してある（同じ ModelData を返す）。
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "resource/ModelLoader.h"
#include "scene/Cook.h"

namespace dx12e::cook
{

constexpr uint16_t kUnomeshVersion = 1;
constexpr uint16_t kUnomeshMinReader = 1;
constexpr uint32_t kMaterialLayoutVersion = 1;   // CookedMaterial / ShadingExt のバイト列の並び

inline bool IsUnomesh(const char* p, size_t n) { return n >= 8 && std::memcmp(p, "UNOM", 4) == 0; }
inline bool IsUnomesh(const std::string& s) { return IsUnomesh(s.data(), s.size()); }

// ---- CPU 上の形（GPU 不要。符号化 / 復号の対象）----
struct CookedTexRef
{
    bool embedded = false;
    std::string path;          // 実ファイル: モデルのフォルダからの相対（取れなければ絶対）。UTF-8
    std::string keySuffix;     // 埋め込み: キャッシュ鍵のうち「モデルのパス」より後ろ
    std::string hint;          // 埋め込み: 形式ヒント
    std::vector<uint8_t> bytes;   // 埋め込み: 圧縮済み画像
    bool srgb = true;
    int  usage = 0;
};

struct CookedMaterial
{
    int32_t tex[4] = {-1, -1, -1, -1};   // albedo / normal / metalRoughness / emissive → textures の添字（-1 = 無し）
    float defaultMetallic = 1.0f, defaultRoughness = 1.0f;
    bool  occlusionInMR = false;
    float aoStrength = 1.0f;
    float emissiveColor[3] = {0, 0, 0};
    float emissiveIntensity = 0.0f;
    uint32_t alphaMode = 0;
    float alphaCutoff = 0.5f, baseColorAlpha = 1.0f;
    ShadingExt shading;
    uint32_t aiMaterialIndex = 0;        // 同じ値のメッシュは材質 SRV ブロックを共有する
};

struct CookedMesh
{
    std::string name, materialName;
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
};

struct CookedBone
{
    std::string name;
    int32_t parentIndex = -1;
    float inverseBindPose[16] = {}, localBindPose[16] = {}, preTransform[16] = {};
    bool hasPreTransform = false;
};

struct CookedKeys
{
    std::vector<float> posT; std::vector<float> pos;    // 時刻 + xyz
    std::vector<float> rotT; std::vector<float> rot;    // 時刻 + xyzw
    std::vector<float> scaT; std::vector<float> sca;    // 時刻 + xyz
};

struct CookedClip
{
    std::string name;
    float duration = 0, ticksPerSecond = 25;
    std::vector<uint32_t> targets;       // トラックごとの boneIndex / nodeIndex
    std::vector<CookedKeys> tracks;
};

struct CookedNode
{
    std::string name;
    int32_t parentIndex = -1;
    float localDefault[16] = {}, inverseDefaultGlobal[16] = {};
    std::vector<uint32_t> meshIndices;
};

struct CookedModel
{
    std::string sourceName;                       // クック元のファイル名（診断用）
    std::vector<CookedTexRef> textures;
    std::vector<CookedMesh> meshes;
    std::vector<CookedMaterial> materials;        // meshes と同じ並び・同じ個数
    bool hasSkeleton = false;
    std::vector<CookedBone> bones;
    std::vector<CookedClip> animClips;
    bool hasNodeGraph = false;
    std::vector<CookedNode> nodes;
    std::vector<CookedClip> nodeAnimClips;
    std::vector<uint32_t> vgMaterialOfMesh;
};

std::string EncodeCookedModel(const CookedModel& m);
bool DecodeCookedModel(const char* data, size_t n, CookedModel& out, std::string& err);
// 参照（添字）の整合性: ボーン / ノードの親・アニメの対象・ノードのメッシュ番号・頂点のボーン番号・材質の透明モードなど。Decode の最後に呼ばれる
bool ValidateCookedModel(const CookedModel& m, std::string& err);

// ModelLoader::LoadFromFile の結果 + 記録口（ModelCookSink）→ CPU の形。
bool CaptureCookedModel(const ModelData& model, const ModelCookSink& sink, const std::filesystem::path& modelPath,
                        CookedModel& out, std::string& err);

// 実行側の入口: .unomesh のバイト列 → ModelData（LoadFromFile と同じ中身）。GPU を使う（cmdList へアップロードを積む）。
// modelPath は論理パス（テクスチャの相対パスと埋め込みテクスチャの鍵の基準）。失敗は空の ModelData と err。
ModelData LoadCookedModel(const std::string& bytes, GraphicsDevice& device, ID3D12GraphicsCommandList* cmdList,
                          const std::filesystem::path& modelPath, ResourceManager& resourceManager, std::string* err = nullptr);

// クックの作業場（隠れた窓 + GPU デバイス + ResourceManager）。窓は表示しない。
class ModelCookSession
{
public:
    ModelCookSession();
    ~ModelCookSession();
    bool Ok() const;
    const std::string& Error() const;
    // モデル 1 本をクック（失敗は errors）。
    CookResult Cook(const std::string& absModelPath);
    // 比較用: 同じセッションで Assimp 経由の ModelData を作る / .unomesh から作る
    ModelData LoadViaAssimp(const std::filesystem::path& modelPath);
    ModelData LoadViaUnomesh(const std::string& bytes, const std::filesystem::path& modelPath, std::string* err = nullptr);
    void Flush();   // 積んだアップロードの完了を待つ
private:
    struct Impl;
    std::unique_ptr<Impl> m_;
};

} // namespace dx12e::cook
