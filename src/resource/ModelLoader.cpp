#include "resource/ModelLoader.h"
#include "core/DataDoc.h"

#include "core/Assert.h"
#include "core/DebugOut.h"
#include "core/Logger.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/Texture.h"
#include "graphics/DescriptorHeap.h"
#include "resource/ResourceManager.h"
#include "resource/TextureLoader.h"
#include "resource/GltfShadingExt.h"   // glTF 拡張シェーディング（clearcoat / sheen / specular / ior / anisotropy）
#include "resource/VfsIOSystem.h"
#include "resource/AssetPrefetch.h"   // 起動の先読み（解析済みの Importer を引き継ぐ）
#include "resource/VgeoProxyLoader.h"
#include "core/vfs/Vfs.h"

#include <cstdlib>
#include <cstring>
#include <cmath>    // 祖先変換が単位行列かの判定
#include <cctype>   // ::tolower(拡張子の小文字化)
#include <nlohmann/json.hpp>
#include <assimp/Importer.hpp>
#include "core/LoadProfile.h"
#include "resource/ModelSceneCache.h"   // 解析済みシーン・LOD のディスクキャッシュ
#include <assimp/scene.h>
#include <assimp/postprocess.h>
#include <assimp/config.h>
#include <assimp/GltfMaterial.h>
#include <algorithm>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <tuple>
#include <functional>      // Probe のノード再帰(ワールド AABB)用
#include <unordered_map>   // マテリアル SRV ブロックの共有
#include <unordered_set>   // Probe のボーン名ユニーク数え上げ用

#include <Windows.h>

using namespace DirectX;

namespace dx12e
{

namespace
{

// FBX の単位系をメートルへ正規化する共通フラグ。
//   FBX は GlobalSettings::UnitScaleFactor で「1単位 = 何 cm か」を宣言する。Blender/Maya/3ds Max
//   の既定書き出しは cm 基準なので、1m の立方体がノード変換 100 倍(= 100 単位)で入ってくる。
//   assimp は既定ではこの単位を解釈しないため、そのまま読むと **100 倍の大きさ** になる。
//   aiProcess_GlobalScale が UnitScaleFactor*0.01 を頂点・ボーンオフセット・ノード平行移動・
//   アニメーションの位置キーへ一括で適用してメートルに揃える。
//   assimp で SetFileScale() を呼ぶインポータは FBX **だけ** なので(v5.4.3 で確認)、
//   glTF/glb・OBJ・STL・PLY・DAE 等には完全な no-op。Collada の <unit meter> は
//   ColladaLoader がルートノード変換へ焼き込み済みなので二重適用にもならない。
//   ★ロード系(LoadFromFile/LoadAnimationsFromFile)と Probe で必ず同じ値を使うこと。
//     片方だけ外すと asset_info の申告サイズと実際の描画サイズがずれる。
constexpr unsigned int kUnitScaleFlag = aiProcess_GlobalScale;

// ★ただしスキンメッシュには掛けてはいけない。
//   assimp の FBX インポータが返すスキン情報は boneGlobal * offsetMatrix のスケールが常に 1
//   になる(= スキンメッシュはメッシュローカル座標のまま描かれ、ノード変換の 100 倍は
//   ボーン側で打ち消される)。そこへ kUnitScaleFlag が頂点だけ k 倍すると、打ち消しが
//   崩れて描画結果がそのまま k 倍ずれる。実測: Blender 既定書き出しの 1m スキンキューブが 1cm。
//   静的メッシュはノード変換を頂点へ焼き込むので、逆に掛けないと 100m になる。
//   → ボーンの有無で出し分ける。判定に使う「k」がこれ。
//   FBX 以外は UnitScaleFactor を持たないので常に 1.0 = 再インポートは起きない。
float UnitScaleFactorOf(const aiScene* scene)
{
    if (!scene || !scene->mMetaData) return 1.0f;
    // ★型は assimp のバージョンで float だったり double だったりする
    //   (v5.4.3 の FBXConverter は GlobalSettings の float をそのまま Set する)。
    //   aiMetadata::Get は型が合わないと黙って false を返すので両方試すこと。
    double unitScale = 0.0;
    float  unitScaleF = 0.0f;
    if (scene->mMetaData->Get("UnitScaleFactor", unitScale)) { /* ok */ }
    else if (scene->mMetaData->Get("UnitScaleFactor", unitScaleF)) unitScale = unitScaleF;
    else return 1.0f;
    if (unitScale == 0.0) return 1.0f;
    return static_cast<float>(unitScale * 0.01);   // assimp の fileScale と同じ式
}

bool SceneHasBones(const aiScene* scene)
{
    for (unsigned i = 0; i < scene->mNumMeshes; ++i)
        if (scene->mMeshes[i]->mNumBones > 0) return true;
    return false;
}

std::wstring ToWideString(const char* str)
{
    if (!str || str[0] == '\0')
    {
        return {};
    }

    const int len = MultiByteToWideChar(CP_UTF8, 0, str, -1, nullptr, 0);
    if (len <= 0)
    {
        return {};
    }

    std::wstring result(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, str, -1, result.data(), len);
    result.pop_back();
    return result;
}

std::filesystem::path ResolveTexturePath(
    const char* rawPath,
    const std::filesystem::path& modelDir)
{
    std::wstring wide = ToWideString(rawPath);
    std::filesystem::path p(wide);

    // ディスクだけでなく VFS(game.unopak) も見る。ゲームモードではルーズファイルが
    // 存在しないため、fs::exists だけだと .mtl の map_Kd 等が全て解決失敗して白くなる。
    auto found = [](const std::filesystem::path& candidate) {
        if (vfs::ExistsAbs(candidate.wstring()))
            return true;
        std::error_code ec;
        return std::filesystem::exists(candidate, ec);
    };

    // ★見つかったパスは必ず正規化して返す。
    //   glTF の uri は "../tex/wall_col.png" のような相対指定なので、素直に
    //   modelDir / p を返すと "models/arch/wall/../tex/wall_col.png" のように
    //   ".." を含んだ文字列がそのまま出る。テクスチャのキャッシュキーは
    //   （メモリ側も .texcache のディスク側も）このパス文字列そのものなので、
    //   同じ画像でもモデルの置き場所が違うだけで別物として扱われていた。
    //   結果:
    //     - 同一画像の BC7 圧縮が置き場所の数だけ繰り返される（1 枚数秒）
    //     - 同一画像の GPU テクスチャが重複して VRAM に載る
    //   実際 Junction では PNG 42 枚に対して .texcache が 52 個できていた。
    //   lexically_normal() は純粋に文字列上の処理なので VFS(game.unopak) 経路でも安全。
    //   区切りは generic("/") に寄せる。エンジン内の他のパスも "/" 表記で統一されている。
    auto normalize = [](const std::filesystem::path& in) {
        return std::filesystem::path(in.lexically_normal().generic_wstring());
    };

    // 1. 絶対パスがそのまま存在する
    if (p.is_absolute() && found(p))
        return normalize(p);

    // 2. モデルと同じディレクトリにファイル名だけで探す
    auto byFilename = modelDir / p.filename();
    if (found(byFilename))
        return normalize(byFilename);

    // 3. モデルディレクトリからの相対パス
    auto relative = modelDir / p;
    if (found(relative))
        return normalize(relative);

    // 4. textures/ サブフォルダ
    auto inTextures = modelDir / "textures" / p.filename();
    if (found(inTextures))
        return normalize(inTextures);

    return {}; // 見つからない
}

DirectX::XMFLOAT4X4 ToXMFLOAT4X4(const aiMatrix4x4& m)
{
    // Assimp: translation in a4,b4,c4 (last column)
    // DirectXMath: translation in _41,_42,_43 (last row)
    // → transpose needed
    return DirectX::XMFLOAT4X4(
        m.a1, m.b1, m.c1, m.d1,
        m.a2, m.b2, m.c2, m.d2,
        m.a3, m.b3, m.c3, m.d3,
        m.a4, m.b4, m.c4, m.d4
    );
}

void CollectBoneNames(const aiScene* scene, std::unordered_map<std::string, const aiBone*>& boneMap)
{
    for (unsigned int mi = 0; mi < scene->mNumMeshes; ++mi)
    {
        const aiMesh* mesh = scene->mMeshes[mi];
        for (unsigned int bi = 0; bi < mesh->mNumBones; ++bi)
        {
            const aiBone* bone = mesh->mBones[bi];
            std::string name(bone->mName.C_Str());
            if (boneMap.find(name) == boneMap.end())
            {
                boneMap[name] = bone;
            }
        }
    }
}

// skippedAncestors: 直近のボーン祖先より下にある「ボーンではないノード」のローカル変換の積
//   （行ベクトル規約 = 子 * 親 の順）。glTF の "Z_UP" / "Armature"、Collada/FBX の軸変換
//   ノードはスケルトンに現れないので、ここで拾って直下のボーンへ畳み込む。
//   これを捨てると Z-up でオーサリングされた glTF（CesiumMan.glb）が寝たまま入る。
//   ★glTF は仕様上 Y-up 固定で、assimp の glTF2 インポータは軸変換を一切足さない
//     （glTF2Importer::ImportNodes を確認済み。aiProcess_ にも該当フラグは無い）。
//     「Z-up の glTF」に見えるものは、ファイル側が変換ノードを持っているだけ。
void BuildSkeletonRecursive(
    const aiNode* node,
    i32 parentIndex,
    DirectX::FXMMATRIX skippedAncestors,
    const std::unordered_map<std::string, const aiBone*>& boneMap,
    Skeleton& skeleton)
{
    std::string nodeName(node->mName.C_Str());
    auto it = boneMap.find(nodeName);

    i32 currentIndex = parentIndex;

    const DirectX::XMFLOAT4X4 localF = ToXMFLOAT4X4(node->mTransformation);
    DirectX::XMMATRIX childSkipped =
        DirectX::XMMatrixMultiply(DirectX::XMLoadFloat4x4(&localF), skippedAncestors);

    if (it != boneMap.end())
    {
        BoneNode boneNode;
        boneNode.name = nodeName;
        boneNode.parentIndex = parentIndex;
        boneNode.inverseBindPose = ToXMFLOAT4X4(it->second->mOffsetMatrix);
        boneNode.localBindPose = localF;

        // 祖先の変換が単位行列でなければ preTransform として持たせる。
        // （単位行列なら hasPreTransform=false のまま = 従来と完全に同じ計算）
        DirectX::XMFLOAT4X4 pre;
        DirectX::XMStoreFloat4x4(&pre, skippedAncestors);
        constexpr float kEps = 1e-6f;
        bool isIdentity = true;
        for (int r = 0; r < 4 && isIdentity; ++r)
            for (int c = 0; c < 4; ++c)
                if (std::fabs(pre.m[r][c] - ((r == c) ? 1.0f : 0.0f)) > kEps) { isIdentity = false; break; }
        if (!isIdentity)
        {
            boneNode.preTransform    = pre;
            boneNode.hasPreTransform = true;
        }

        currentIndex = static_cast<i32>(skeleton.GetBoneCount());
        skeleton.AddBone(std::move(boneNode));
        childSkipped = DirectX::XMMatrixIdentity();
    }

    for (unsigned int ci = 0; ci < node->mNumChildren; ++ci)
    {
        BuildSkeletonRecursive(node->mChildren[ci], currentIndex, childSkipped, boneMap, skeleton);
    }
}

std::unique_ptr<Skeleton> BuildSkeleton(const aiScene* scene)
{
    std::unordered_map<std::string, const aiBone*> boneMap;
    CollectBoneNames(scene, boneMap);

    if (boneMap.empty())
    {
        return nullptr;
    }

    auto skeleton = std::make_unique<Skeleton>();
    BuildSkeletonRecursive(scene->mRootNode, -1, DirectX::XMMatrixIdentity(), boneMap, *skeleton);

    Logger::Info("Skeleton built: {} bones", skeleton->GetBoneCount());

    // FK（ComputeGlobalMatrices）の単一ループは「親が子より前に並んでいる」ことを前提にしている。
    // assimp のノード階層を前順走査で積んでいるので通常は必ず成立するが、
    // 破れたら全ボーンが静かに壊れる（親のグローバル行列が未計算のまま読まれる）ので検証する。
    if (!skeleton->AreBonesCorrectlyOrdered())
    {
        Logger::Warn("Skeleton bones are NOT in parent-before-child order. "
                     "FK will read uninitialized parent matrices and the character will be deformed.");
    }
    // トラックの無いボーンは localBindPose を TRS 分解した値でポーズを埋める。
    // せん断を含む行列は分解できないので、その場合だけバインドポーズがずれる。
    if (skeleton->HasUndecomposableBind())
    {
        Logger::Warn("Skeleton has bone(s) whose localBindPose cannot be decomposed into TRS "
                     "(shear?). Bones without animation tracks may be posed incorrectly.");
    }
    if (skeleton->GetBoneCount() > Skeleton::kMaxBones)
    {
        Logger::Warn("Skeleton has {} bones but the skinning buffer holds only {}. "
                     "Bones beyond the limit will not be uploaded.",
                     skeleton->GetBoneCount(), Skeleton::kMaxBones);
    }
    return skeleton;
}

std::unique_ptr<AnimationClip> BuildAnimationClipFromAnim(
    const aiAnimation* anim, const Skeleton& skeleton)
{
    auto clip = std::make_unique<AnimationClip>();
    clip->SetDuration(static_cast<float>(anim->mDuration));
    clip->SetTicksPerSecond(anim->mTicksPerSecond > 0.0
        ? static_cast<float>(anim->mTicksPerSecond)
        : 25.0f);
    clip->SetName(anim->mName.C_Str());

    for (unsigned int ci = 0; ci < anim->mNumChannels; ++ci)
    {
        const aiNodeAnim* channel = anim->mChannels[ci];
        std::string boneName(channel->mNodeName.C_Str());

        i32 boneIndex = skeleton.FindBoneIndex(boneName);
        if (boneIndex < 0)
        {
            continue;
        }

        BoneTrack track;
        track.boneIndex = static_cast<u32>(boneIndex);

        // Position keys
        track.positionKeys.reserve(channel->mNumPositionKeys);
        for (unsigned int k = 0; k < channel->mNumPositionKeys; ++k)
        {
            const aiVectorKey& key = channel->mPositionKeys[k];
            track.positionKeys.push_back({
                static_cast<float>(key.mTime),
                { key.mValue.x, key.mValue.y, key.mValue.z }
            });
        }

        // Rotation keys: aiQuaternion (w,x,y,z) -> XMFLOAT4 (x,y,z,w)
        track.rotationKeys.reserve(channel->mNumRotationKeys);
        for (unsigned int k = 0; k < channel->mNumRotationKeys; ++k)
        {
            const aiQuatKey& key = channel->mRotationKeys[k];
            track.rotationKeys.push_back({
                static_cast<float>(key.mTime),
                { key.mValue.x, key.mValue.y, key.mValue.z, key.mValue.w }
            });
        }

        // Scale keys
        track.scaleKeys.reserve(channel->mNumScalingKeys);
        for (unsigned int k = 0; k < channel->mNumScalingKeys; ++k)
        {
            const aiVectorKey& key = channel->mScalingKeys[k];
            track.scaleKeys.push_back({
                static_cast<float>(key.mTime),
                { key.mValue.x, key.mValue.y, key.mValue.z }
            });
        }

        clip->AddTrack(std::move(track));
    }

    // ticks → 秒へ正規化（glTF=1000ticks/s(ms)、FBX=30等の単位差をロード時に吸収）
    clip->NormalizeToSeconds();

    Logger::Info("AnimationClip built: '{}' {} tracks, duration={:.2f}s",
                 clip->GetName(), clip->GetTrackCount(), clip->GetDuration());
    return clip;
}

std::vector<std::unique_ptr<AnimationClip>> BuildAllAnimationClips(
    const aiScene* scene, const Skeleton& skeleton)
{
    std::vector<std::unique_ptr<AnimationClip>> clips;

    if (!scene->mAnimations || scene->mNumAnimations == 0)
    {
        return clips;
    }

    for (unsigned int ai = 0; ai < scene->mNumAnimations; ++ai)
    {
        auto clip = BuildAnimationClipFromAnim(scene->mAnimations[ai], skeleton);
        if (clip)
        {
            clips.push_back(std::move(clip));
        }
    }

    return clips;
}

void WriteBoneWeightsToVertices(
    const aiMesh* aiMeshPtr,
    std::vector<Vertex>& vertices,
    const Skeleton& skeleton)
{
    for (unsigned int bi = 0; bi < aiMeshPtr->mNumBones; ++bi)
    {
        const aiBone* bone = aiMeshPtr->mBones[bi];
        i32 boneIndex = skeleton.FindBoneIndex(bone->mName.C_Str());
        if (boneIndex < 0)
        {
            continue;
        }

        for (unsigned int wi = 0; wi < bone->mNumWeights; ++wi)
        {
            const aiVertexWeight& vw = bone->mWeights[wi];
            Vertex& vert = vertices[vw.mVertexId];

            // Find empty slot in boneIndices/boneWeights (weight == 0)
            float* weights = &vert.boneWeights.x;
            u32*   indices = &vert.boneIndices.x;

            for (u32 slot = 0; slot < 4; ++slot)
            {
                if (weights[slot] == 0.0f)
                {
                    indices[slot] = static_cast<u32>(boneIndex);
                    weights[slot] = vw.mWeight;
                    break;
                }
            }
        }
    }

    // Normalize bone weights
    for (auto& vert : vertices)
    {
        float* weights = &vert.boneWeights.x;
        float total = weights[0] + weights[1] + weights[2] + weights[3];
        if (total > 0.0f && std::abs(total - 1.0f) > 1e-6f)
        {
            float invTotal = 1.0f / total;
            weights[0] *= invTotal;
            weights[1] *= invTotal;
            weights[2] *= invTotal;
            weights[3] *= invTotal;
        }
    }
}

// ---------------------------------------------------------------
// Node Animation: ノード階層の構築
// ---------------------------------------------------------------
void BuildNodeGraphRecursive(
    const aiNode* node,
    i32 parentIndex,
    NodeGraph& graph)
{
    SceneNode sn;
    sn.name = node->mName.C_Str();
    sn.parentIndex = parentIndex;

    sn.localDefault = ToXMFLOAT4X4(node->mTransformation);

    for (unsigned int m = 0; m < node->mNumMeshes; ++m)
    {
        sn.meshIndices.push_back(node->mMeshes[m]);
    }

    i32 myIndex = static_cast<i32>(graph.GetNodeCount());
    graph.AddNode(std::move(sn));

    for (unsigned int c = 0; c < node->mNumChildren; ++c)
    {
        BuildNodeGraphRecursive(node->mChildren[c], myIndex, graph);
    }
}

std::unique_ptr<NodeGraph> BuildNodeGraph(const aiScene* scene)
{
    if (!scene->mRootNode)
    {
        return nullptr;
    }

    auto graph = std::make_unique<NodeGraph>();
    BuildNodeGraphRecursive(scene->mRootNode, -1, *graph);

    // 初期グローバル行列の逆行列を計算（inverseBindPose相当）
    graph->ComputeInverseDefaultGlobals();

    Logger::Info("NodeGraph built: {} nodes (root='{}')",
                 graph->GetNodeCount(), scene->mRootNode->mName.C_Str());

    // デバッグ: メッシュ→ノード マッピング状況
    u32 mappedMeshCount = 0;
    for (u32 ni = 0; ni < graph->GetNodeCount(); ++ni)
    {
        const auto& node = graph->GetNode(ni);
        mappedMeshCount += static_cast<u32>(node.meshIndices.size());
        if (!node.meshIndices.empty())
        {
            Logger::Info("  Node[{}] '{}': {} meshes, parent={}",
                         ni, node.name, node.meshIndices.size(), node.parentIndex);
        }
    }
    Logger::Info("  Total mesh-node mappings: {}/{}", mappedMeshCount, scene->mNumMeshes);
    return graph;
}

std::unique_ptr<NodeAnimationClip> BuildNodeAnimClipFromAnim(
    const aiAnimation* anim, const NodeGraph& graph)
{
    auto clip = std::make_unique<NodeAnimationClip>();
    clip->SetDuration(static_cast<float>(anim->mDuration));
    clip->SetTicksPerSecond(anim->mTicksPerSecond > 0.0
        ? static_cast<float>(anim->mTicksPerSecond)
        : 25.0f);
    clip->SetName(anim->mName.C_Str());

    for (unsigned int ci = 0; ci < anim->mNumChannels; ++ci)
    {
        const aiNodeAnim* channel = anim->mChannels[ci];
        std::string nodeName(channel->mNodeName.C_Str());

        i32 nodeIndex = graph.FindNodeIndex(nodeName);
        if (nodeIndex < 0)
        {
            Logger::Warn("  NodeAnim チャンネル '{}' に対応するノードが無いためスキップしました", nodeName);
            continue;
        }

        NodeTrack track;
        track.nodeIndex = static_cast<u32>(nodeIndex);

        // Position keys
        track.positionKeys.reserve(channel->mNumPositionKeys);
        for (unsigned int k = 0; k < channel->mNumPositionKeys; ++k)
        {
            const aiVectorKey& key = channel->mPositionKeys[k];
            track.positionKeys.push_back({
                static_cast<float>(key.mTime),
                { key.mValue.x, key.mValue.y, key.mValue.z }
            });
        }

        // Rotation keys: aiQuaternion (w,x,y,z) -> XMFLOAT4 (x,y,z,w)
        track.rotationKeys.reserve(channel->mNumRotationKeys);
        for (unsigned int k = 0; k < channel->mNumRotationKeys; ++k)
        {
            const aiQuatKey& key = channel->mRotationKeys[k];
            track.rotationKeys.push_back({
                static_cast<float>(key.mTime),
                { key.mValue.x, key.mValue.y, key.mValue.z, key.mValue.w }
            });
        }

        // Scale keys
        track.scaleKeys.reserve(channel->mNumScalingKeys);
        for (unsigned int k = 0; k < channel->mNumScalingKeys; ++k)
        {
            const aiVectorKey& key = channel->mScalingKeys[k];
            track.scaleKeys.push_back({
                static_cast<float>(key.mTime),
                { key.mValue.x, key.mValue.y, key.mValue.z }
            });
        }

        clip->AddTrack(std::move(track));
    }

    // ticks → 秒へ正規化（AnimationClip と同じ規約）
    clip->NormalizeToSeconds();

    Logger::Info("NodeAnimClip built: '{}' {} tracks, duration={:.2f}s",
                 clip->GetName(), clip->GetTrackCount(), clip->GetDuration());
    return clip;
}

std::vector<std::unique_ptr<NodeAnimationClip>> BuildAllNodeAnimClips(
    const aiScene* scene, const NodeGraph& graph)
{
    std::vector<std::unique_ptr<NodeAnimationClip>> clips;

    if (!scene->mAnimations || scene->mNumAnimations == 0)
    {
        return clips;
    }

    for (unsigned int ai = 0; ai < scene->mNumAnimations; ++ai)
    {
        auto clip = BuildNodeAnimClipFromAnim(scene->mAnimations[ai], graph);
        if (clip && clip->GetTrackCount() > 0)
        {
            clips.push_back(std::move(clip));
        }
    }

    return clips;
}

} // anonymous namespace

namespace
{
// glTF の occlusionTexture の読み取り結果（LoadFromFile と ProbeOcclusion が同じ判定を共有する）。
struct OcclusionInfo
{
    bool      has          = false;   // 使える occlusionTexture がある（glTF/GLB・UV0）
    bool      hasMr        = false;   // metallicRoughness テクスチャもある
    bool      sharedWithMR = false;   // 同じ画像（ORM 1 枚）
    float     strength     = 1.0f;
    aiString  occPath, mrPath;
};

// Assimp は glTF の occlusionTexture を aiTextureType_LIGHTMAP の 0 番に入れ、強度を "$tex.file.strength" に置く。
// FBX/OBJ の LIGHTMAP は別物なので glTF/GLB に限る。UV0 以外を指すものは使えない（頂点は UV 1 組だけ）。
OcclusionInfo ReadOcclusionInfo(const aiMaterial* aiMat, const std::filesystem::path& filePath, bool* badUv = nullptr)
{
    OcclusionInfo o;
    if (!aiMat || aiMat->GetTextureCount(aiTextureType_LIGHTMAP) == 0) return o;
    std::string ext = filePath.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext != ".gltf" && ext != ".glb") return o;
    int uv = 0;
    aiMat->Get(AI_MATKEY_UVWSRC(aiTextureType_LIGHTMAP, 0), uv);
    if (aiMat->GetTexture(aiTextureType_LIGHTMAP, 0, &o.occPath) != AI_SUCCESS) return o;
    if (uv != 0) { if (badUv) *badUv = true; return o; }
    o.has = true;
    aiMat->Get("$tex.file.strength", aiTextureType_LIGHTMAP, 0, o.strength);
    o.strength = std::clamp(o.strength, 0.0f, 1.0f);
    o.hasMr = aiMat->GetTexture(aiTextureType_METALNESS, 0, &o.mrPath) == AI_SUCCESS;
    o.sharedWithMR = o.hasMr && o.occPath == o.mrPath;
    return o;
}

// glTF / GLB の拡張シェーディング（KHR_materials_clearcoat 等）を JSON から読む。ParseGltfShading 参照
//   （Assimp は anisotropy を読まず、specularFactor=0 のような値も落とすため JSON を正とする）。
//   glb は大きいので先頭の JSON チャンクだけ読む。ディスクに無ければ vfs（game.unopak）から全部読む。材質の添字は aiMaterial 番号と同じ。
std::vector<GltfShadingEntry> LoadGltfShadingEntries(const std::filesystem::path& filePath)
{
    std::string ext = filePath.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext != ".gltf" && ext != ".glb") return {};
    std::vector<uint8_t> bytes;
    if (std::ifstream f(filePath, std::ios::binary); f)
    {
        if (ext == ".glb")
        {
            uint8_t hdr[20] = {};
            f.read(reinterpret_cast<char*>(hdr), 20);
            uint32_t clen = 0, ctype = 0;
            std::memcpy(&clen, hdr + 12, 4);
            std::memcpy(&ctype, hdr + 16, 4);
            if (f.gcount() == 20 && std::memcmp(hdr, "glTF", 4) == 0 && ctype == 0x4E4F534Au && clen < (256u << 20))
            {
                bytes.resize(clen);
                f.read(reinterpret_cast<char*>(bytes.data()), clen);
                if (static_cast<uint32_t>(f.gcount()) != clen) bytes.clear();
            }
        }
        else
            bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    if (bytes.empty()) bytes = vfs::ReadAssetAbs(filePath.wstring());   // pak 内（glb はそのまま ParseGltfShading が読む）
    return ParseGltfShading(bytes.data(), bytes.size());
}
} // namespace

ModelImportOptions ModelImportOptions::Parse(const std::string& jsonText)
{
    ModelImportOptions o;
    const nlohmann::json j = dx12e::datadoc::Parse(jsonText, /*allow_exceptions=*/false);
    if (!j.is_object()) return o;
    if (auto it = j.find("specularIsORM"); it != j.end() && it->is_boolean())
        o.specularIsORM = it->get<bool>();
    if (auto it = j.find("mergeStatic"); it != j.end() && it->is_boolean())
        o.mergeStatic = it->get<bool>();
    if (auto it = j.find("leftHanded"); it != j.end() && it->is_boolean())
        o.leftHanded = it->get<bool>();
    if (auto it = j.find("mergeCellSize"); it != j.end() && it->is_number())
    {
        const double v = it->get<double>();
        if (v > 0.0 && v < 1.0e9) o.mergeCellSize = static_cast<float>(v);   // 0 以下・巨大値は自動
    }
    // 仮想ジオメトリの自動 cook: "auto"（既定）/ "on" / "off"。true / false も受ける（on / off）。不明な値は auto。
    if (auto it = j.find("virtualGeometry"); it != j.end())
    {
        if (it->is_boolean()) o.virtualGeometry = it->get<bool>() ? VgMode::On : VgMode::Off;
        else if (it->is_string())
        {
            const std::string v = it->get<std::string>();
            if (v == "on") o.virtualGeometry = VgMode::On;
            else if (v == "off") o.virtualGeometry = VgMode::Off;
        }
    }
    return o;
}

unsigned int ModelLoader::LoadFlags(const ModelImportOptions& opts)
{
    // ★LoadFromFile の flags と同じ式（変えるときは両方。解析キャッシュの鍵にもなる）
    unsigned int flags = aiProcess_Triangulate | aiProcess_SortByPType | aiProcess_GenNormals | aiProcess_CalcTangentSpace
                       | aiProcess_JoinIdenticalVertices | aiProcess_LimitBoneWeights | aiProcess_PopulateArmatureData
                       | aiProcess_FlipUVs | kUnitScaleFlag;
    if (opts.leftHanded) flags |= aiProcess_MakeLeftHanded | aiProcess_FlipWindingOrder;
    return flags;
}

bool ModelLoader::PrefetchImport(const std::filesystem::path& filePath, prefetch::ImportedScene& out)
{
    if (IsVgeoPath(filePath)) return false;
    // ★LoadFromFile の先頭と同じ式（import.json の leftHanded を含めたフラグ → 解析キャッシュ → ReadFile）。
    unsigned int flags =
        aiProcess_Triangulate | aiProcess_SortByPType | aiProcess_GenNormals | aiProcess_CalcTangentSpace |
        aiProcess_JoinIdenticalVertices | aiProcess_LimitBoneWeights | aiProcess_PopulateArmatureData |
        aiProcess_FlipUVs | kUnitScaleFlag;
    const ModelImportOptions importOpts = ModelImportOptions::LoadFor(filePath);
    if (importOpts.leftHanded) flags |= aiProcess_MakeLeftHanded | aiProcess_FlipWindingOrder;

    auto imp = std::make_unique<Assimp::Importer>();
    imp->SetIOHandler(new VfsIOSystem());
    const aiScene* scene = modelcache::TryLoadScene(*imp, filePath, flags);
    const bool fromCache = (scene != nullptr);
    if (!scene) scene = imp->ReadFile(filePath.string(), flags);
    if (!scene || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || !scene->mRootNode) return false;
    out.importer  = std::move(imp);
    out.scene     = scene;
    out.fromCache = fromCache;
    out.flags     = flags;
    return true;
}

ModelImportOptions ModelImportOptions::LoadFor(const std::filesystem::path& modelPath)
{
    std::filesystem::path p = modelPath;
    p += L".import.json";
    std::vector<uint8_t> bytes = vfs::ReadAssetAbs(p.wstring());
    if (bytes.empty())
    {
        std::ifstream f(p, std::ios::binary);
        if (f) bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    if (bytes.empty()) return {};
    return Parse(std::string(bytes.begin(), bytes.end()));
}

std::vector<OcclusionProbe> ModelLoader::ProbeOcclusion(const std::filesystem::path& filePath)
{
    std::vector<OcclusionProbe> out;
    Assimp::Importer importer;
    importer.SetIOHandler(new VfsIOSystem());
    const aiScene* scene = importer.ReadFile(filePath.string(), 0);
    if (!scene) return out;
    for (unsigned i = 0; i < scene->mNumMaterials; ++i)
    {
        const aiMaterial* m = scene->mMaterials[i];
        const OcclusionInfo o = ReadOcclusionInfo(m, filePath);
        OcclusionProbe pr;
        pr.material          = m->GetName().C_Str();
        pr.hasOcclusion      = o.has;
        pr.hasMetalRoughness = o.hasMr;
        pr.sharedWithMR      = o.sharedWithMR;
        pr.strength          = o.strength;
        out.push_back(std::move(pr));
    }
    return out;
}

ModelProbeInfo ModelLoader::Probe(const std::filesystem::path& filePath)
{
    ModelProbeInfo info;
    Assimp::Importer importer;
    // メタ情報だけ欲しいので後処理は最小限。三角形化しないので faces は
    // ポリゴン数(三角形換算前)になる。単位正規化だけは LoadFromFile と揃える
    // (揃えないと asset_info の申告サイズが実際の描画サイズと食い違う)。
    //
    // ★★ここは**スキンメッシュでも kUnitScaleFlag を外さない**。それで正しい。
    //   LoadFromFile はスキン時にフラグを外すので「揃っていない」ように見えるが、
    //   両者は経路が違うだけで結果は一致する:
    //     Probe        … ノード変換(cm ファイルなら 100 倍) × 単位正規化(0.01) = 1 倍
    //     LoadFromFile … ノード変換を頂点へ焼かず(ボーン側で打ち消される) + フラグも外す
    //   2026-07-30 に「揃っていない」と判断して Probe 側でもフラグを外す変更を入れたところ、
    //   `ModelScaleTests` の cube1m_skinned.fbx が 1m → **100m** になって落ちた。
    //   触る前に必ず `ctest -R ModelScaleTests` を通すこと（tests/data に FBX 一式がある）。
    // leftHanded は LoadFromFile と揃える（揃えないと asset_info の AABB が実際の描画と鏡写しで食い違う）
    const unsigned int probeFlags = kUnitScaleFlag
        | (ModelImportOptions::LoadFor(filePath).leftHanded ? (aiProcess_MakeLeftHanded | aiProcess_FlipWindingOrder) : 0u);
    const aiScene* scene = importer.ReadFile(filePath.string(), probeFlags);
    if (!scene || !scene->mRootNode)
    {
        info.error = importer.GetErrorString();
        if (info.error.empty()) info.error = "unknown import error";
        return info;
    }
    info.meshCount     = scene->mNumMeshes;
    info.materialCount = scene->mNumMaterials;

    std::unordered_set<std::string> boneNames;
    for (unsigned i = 0; i < scene->mNumMeshes; ++i)
    {
        const aiMesh* mesh = scene->mMeshes[i];
        info.totalVertices += mesh->mNumVertices;
        info.totalFaces    += mesh->mNumFaces;
        for (unsigned b = 0; b < mesh->mNumBones; ++b)
            boneNames.insert(mesh->mBones[b]->mName.C_Str());
    }
    info.boneCount   = static_cast<uint32_t>(boneNames.size());
    info.hasSkeleton = !boneNames.empty();

    // AABB はノード変換を掛けたワールド空間で出す。メッシュローカルのままだと
    // 「スケールがノード変換側に乗っている」モデル(FBX 全般・Blender 由来の glTF)で
    // 実際の描画サイズと桁違いの値を報告してしまい、サイズ不具合の発見が不可能になる。
    bool anyVertex = false;
    const std::function<void(const aiNode*, const aiMatrix4x4&)> walk =
        [&](const aiNode* node, const aiMatrix4x4& parent)
    {
        const aiMatrix4x4 global = parent * node->mTransformation;
        for (unsigned i = 0; i < node->mNumMeshes; ++i)
        {
            const aiMesh* mesh = scene->mMeshes[node->mMeshes[i]];
            for (unsigned v = 0; v < mesh->mNumVertices; ++v)
            {
                const aiVector3D p = global * mesh->mVertices[v];
                const float c[3] = { p.x, p.y, p.z };
                for (int k = 0; k < 3; ++k)
                {
                    if (!anyVertex) { info.aabbMin[k] = c[k]; info.aabbMax[k] = c[k]; }
                    else
                    {
                        info.aabbMin[k] = (std::min)(info.aabbMin[k], c[k]);
                        info.aabbMax[k] = (std::max)(info.aabbMax[k], c[k]);
                    }
                }
                anyVertex = true;
            }
        }
        for (unsigned c = 0; c < node->mNumChildren; ++c) walk(node->mChildren[c], global);
    };
    walk(scene->mRootNode, aiMatrix4x4());

    for (unsigned a = 0; a < scene->mNumAnimations; ++a)
    {
        const aiAnimation* anim = scene->mAnimations[a];
        const double tps = (anim->mTicksPerSecond != 0.0) ? anim->mTicksPerSecond : 25.0;
        info.animations.push_back({ anim->mName.C_Str(), anim->mDuration / tps });
    }
    info.ok = true;
    return info;
}

// ---- クックの記録口 ----
namespace
{
thread_local ModelCookSink* g_cookSink = nullptr;

Texture* CookLoadEmbedded(ResourceManager& rm, const std::string& key, const uint8_t* data, size_t size, const char* hint,
                          ID3D12GraphicsCommandList* cmd, bool srgb, TextureUsage usage)
{
    Texture* t = rm.GetOrLoadEmbeddedTexture(key, data, size, hint, cmd, srgb, usage);
    if (g_cookSink && t)
    {
        ModelCookSink::TexNote n;
        n.texture = t; n.embedded = true; n.key = key; n.hint = hint ? hint : "";
        n.bytes.assign(data, data + size); n.srgb = srgb; n.usage = static_cast<int>(usage);
        g_cookSink->textures.push_back(std::move(n));
    }
    return t;
}

Texture* CookLoadTexture(ResourceManager& rm, const std::wstring& path, ID3D12GraphicsCommandList* cmd, bool srgb, TextureUsage usage)
{
    Texture* t = rm.GetOrLoadTexture(path, cmd, srgb, usage);
    if (g_cookSink && t)
    {
        ModelCookSink::TexNote n;
        n.texture = t; n.path = path; n.srgb = srgb; n.usage = static_cast<int>(usage);
        g_cookSink->textures.push_back(std::move(n));
    }
    return t;
}
} // namespace

void ModelLoader::SetCookSink(ModelCookSink* sink) { g_cookSink = sink; }

namespace { ModelLoader::CookedModelLoaderFn g_cookedLoader = nullptr; }
void ModelLoader::SetCookedModelLoader(CookedModelLoaderFn fn) { g_cookedLoader = fn; }

ModelData ModelLoader::LoadFromFile(
    GraphicsDevice& device,
    ID3D12GraphicsCommandList* cmdList,
    const std::filesystem::path& filePath,
    ResourceManager& resourceManager)
{
    loadprof::ScopedLoadTimer totalTimer(loadprof::Slot::ModelTotal);
    // .vgeo（仮想ジオメトリ）はプロキシを通常のモデルとして読む（assimp は通らない）。
    if (IsVgeoPath(filePath))
    {
        // プロキシ（≤ 25 万三角形）の LOD も .modelcache に覚える（自動 cook の差し替えで毎回 4 段の簡略化をしない）
        modelcache::LodCacheScope vgLodScope(filePath);
        return LoadVgeoProxy(device, cmdList, filePath, resourceManager);
    }

    // クック済み（.unomesh）: 配布ゲームの pak の中身が UNOM で始まっていれば、Assimp を通さずにそのまま復元する。
    // 論理パスは元のモデルのまま（models/x.glb）。クックできなかったモデルは元のバイト列のまま入っているので下の Assimp 経路へ落ちる。
    if (g_cookedLoader && vfs::InGameMode())
    {
        const std::vector<uint8_t> raw = vfs::ReadAssetAbs(filePath.wstring());
        if (raw.size() >= 8 && std::memcmp(raw.data(), "UNOM", 4) == 0)
        {
            std::string err;
            ModelData cooked = g_cookedLoader(std::string(reinterpret_cast<const char*>(raw.data()), raw.size()),
                                              device, cmdList, filePath, resourceManager, &err);
            if (cooked.meshes.empty())
                Logger::Error("クック済みモデル（.unomesh）を読めません: {} ({})", filePath.string(), err);
            return cooked;
        }
    }

    // スキンメッシュ用の「単位正規化なし再読み」(下記)。Assimp::Importer は
    // 生成だけで全インポータを登録する重いオブジェクトなので、必要になってから作る。
    std::unique_ptr<Assimp::Importer> rawImporter;

    // 全フォーマットで FlipUVs を掛ける(従来挙動)。assimp の glTF インポータは UV を
    // 左下原点(OpenGL流)で返すため、FlipUVs で D3D の左上原点に揃う(実機検証済み)。
    unsigned int flags =
        aiProcess_Triangulate |
        // ★SortByPType: Triangulate だけだと線・点のプリミティブがそのまま残り、
        //   同じインデックスバッファへ 1〜2 個ずつ流し込まれてインデックス数が 3 の倍数で
        //   なくなる（meshopt_generateVertexRemap / meshopt_simplify にも壊れた入力が渡る）。
        //   三角形以外を別メッシュへ分けておけば、下の面ループで自然に弾ける。
        aiProcess_SortByPType |
        aiProcess_GenNormals |
        aiProcess_CalcTangentSpace |
        aiProcess_JoinIdenticalVertices |
        aiProcess_LimitBoneWeights |
        aiProcess_PopulateArmatureData |
        aiProcess_FlipUVs |
        kUnitScaleFlag;
    // 取り込みオプション（<モデル名>.import.json）。無ければ全部既定＝従来どおり。
    // ★フラグを決める前に読む（leftHanded は Assimp の後処理。解析キャッシュの鍵にもフラグが入るので、切り替えれば作り直される）。
    const ModelImportOptions importOpts = ModelImportOptions::LoadFor(filePath);
    if (importOpts.leftHanded) flags |= aiProcess_MakeLeftHanded | aiProcess_FlipWindingOrder;

    // ★解析済みのシーン（assets/.modelcache/）があればそれを読む。FBX / glTF の解析と後処理を丸ごと飛ばせる
    //   （Bistro の FBX 120MB で 3.1 秒）。無ければ普通に読み、関数を抜けるときに裏で書き出す（下の sceneSaver）。
    const aiScene* scene = nullptr;
    bool sceneFromCache = false;
    // 起動の先読みが同じ後処理フラグで解析済みなら、その Importer（と scene）を引き継ぐ。無ければ自分で作って読む。
    prefetch::ImportedScene pre;
    std::unique_ptr<Assimp::Importer> importerOwner;
    {
        loadprof::ScopedLoadTimer lt(loadprof::Slot::AssimpRead);
        if (prefetch::TakeImported(filePath.string(), flags, pre))
        {
            importerOwner  = std::move(pre.importer);
            scene          = pre.scene;
            sceneFromCache = pre.fromCache;
        }
        else
        {
            importerOwner = std::make_unique<Assimp::Importer>();
            importerOwner->SetIOHandler(new VfsIOSystem()); // importer が所有権を持ち dtor で delete する
            scene = modelcache::TryLoadScene(*importerOwner, filePath, flags);
            sceneFromCache = (scene != nullptr);
            if (!scene) scene = importerOwner->ReadFile(filePath.string(), flags);
        }
    }
    Assimp::Importer& importer = *importerOwner;

    if (!scene || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || !scene->mRootNode)
    {
        Logger::Error("モデルの読み込みに失敗しました: {}", filePath.string());
        return {};
    }

    // 初回: 関数を抜けるとき（importer が消える前）にシーンを引き取って裏で書き出す。
    // ★importer より後に宣言すること（先に破棄される＝シーンがまだ生きている）。
    struct SceneCacheSaver
    {
        Assimp::Importer&            imp;
        const std::filesystem::path& path;
        unsigned int                 flags;
        bool                         armed;
        ~SceneCacheSaver()
        {
            if (armed)
                if (aiScene* s = imp.GetOrphanedScene()) modelcache::SaveSceneAsync(s, path, flags);
        }
    } sceneSaver{ importer, filePath, flags, !sceneFromCache && modelcache::IsSceneCacheable(scene) };
    // LOD の簡略化結果もモデル単位でキャッシュする（Mesh::GenerateLods が引く）。
    modelcache::LodCacheScope lodCacheScope(filePath);

    // glTF 拡張シェーディング（JSON）。glTF / GLB 以外は空＝何もしない（OBJ の Ni=1.0 などを ior と誤読しない）
    const bool isGltfFile = [&]() {
        std::string e = filePath.extension().string();
        std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return e == ".gltf" || e == ".glb";
    }();
    const std::vector<GltfShadingEntry> gltfShading = isGltfFile ? LoadGltfShadingEntries(filePath) : std::vector<GltfShadingEntry>{};

    // 単位正規化はスキンメッシュには掛けない(kUnitScaleFlag のコメント参照)。
    // 掛かった形跡(k != 1)があるスキンモデルだけ、フラグを外して読み直す。
    // 再パースが走るのは「ボーン有り かつ cm 基準の FBX」だけ。glTF/OBJ 等は k == 1 なので起きない。
    if (SceneHasBones(scene))
    {
        const float k = UnitScaleFactorOf(scene);
        if (std::fabs(k - 1.0f) > 1e-6f)
        {
            rawImporter = std::make_unique<Assimp::Importer>();
            rawImporter->SetIOHandler(new VfsIOSystem());
            const aiScene* raw = rawImporter->ReadFile(filePath.string(), flags & ~kUnitScaleFlag);
            if (raw && !(raw->mFlags & AI_SCENE_FLAGS_INCOMPLETE) && raw->mRootNode)
            {
                Logger::Info("スキンメッシュのため単位正規化(×{:.4f})を外して読み直しました: {}",
                             k, filePath.filename().string());
                scene = raw;
            }
            else
            {
                Logger::Warn("単位正規化なしの再読み込みに失敗したため正規化済みデータを使います "
                             "(スキンメッシュが {:.4f} 倍で表示される可能性があります): {}",
                             k, filePath.string());
            }
        }
    }

    const std::filesystem::path parentDir = filePath.parent_path();

    // Build skeleton first (needed for bone weight assignment)
    auto skeleton = BuildSkeleton(scene);

    ModelData result;

    // ---------------------------------------------------------------
    // Build nodeGraph + nodeAnimClips BEFORE mesh creation
    // (needed for vertex baking with static animation pose)
    // ---------------------------------------------------------------
    std::unique_ptr<NodeGraph> nodeGraph;
    std::vector<std::unique_ptr<NodeAnimationClip>> nodeAnimClips;
    std::vector<DirectX::XMMATRIX> bakeGlobalMatrices; // per-node bake matrices (empty if not applicable)

    if (!skeleton)
    {
        nodeGraph = BuildNodeGraph(scene);
        if (nodeGraph && scene->mNumAnimations == 0)
        {
            // 静的モデル: ノード階層のデフォルト変換(mTransformation)を頂点へ焼き込む。
            // これが無いと DCC ツール側で回転/移動させたオブジェクトがメッシュローカルの
            // 姿勢のまま出てしまう(例: Blender で90度回転させた円柱が未回転で刺さる)。
            const u32 nodeCount = nodeGraph->GetNodeCount();
            bakeGlobalMatrices.resize(nodeCount, DirectX::XMMatrixIdentity());
            for (u32 i = 0; i < nodeCount; ++i)
            {
                const SceneNode& sceneNode = nodeGraph->GetNode(i);
                const DirectX::XMMATRIX localMatrix = DirectX::XMLoadFloat4x4(&sceneNode.localDefault);
                bakeGlobalMatrices[i] = (sceneNode.parentIndex >= 0)
                    ? localMatrix * bakeGlobalMatrices[static_cast<u32>(sceneNode.parentIndex)]
                    : localMatrix;
            }
        }
        else if (nodeGraph)
        {
            nodeAnimClips = BuildAllNodeAnimClips(scene, *nodeGraph);

            // ---------------------------------------------------------------
            // Compute bake matrices: rest clip at time=0
            // Uses the same S*R*T pipeline as NodeAnimator::ComputeRawNodeMatrices
            // to avoid mismatch with FBX's complex node transforms (Pivot, PreRotation, etc.)
            // ★クリップの選び方は Scene 側(inverseRest を作る所)と必ず同じにすること。
            //   描画は inv(rest) * current なので、違うクリップで焼くと残差が絵に出る。
            //   → 選択は PickRestClip に集約した（以前はここが clips[0] 決め打ちで、
            //     Scene は "static" 優先だったため "static" が先頭でないファイルで食い違った）。
            // ---------------------------------------------------------------
            // ★アニメーションが「在るが使えるトラックが 0 本」だとここが空になる
            //   （glTF のモーフターゲット専用アニメ、空の FBX テイク等。
            //   BuildAllNodeAnimClips は GetTrackCount()==0 のクリップを捨てる）。
            //   以前はその場合ベイクを丸ごと飛ばしていたので、`mNumAnimations == 0` の
            //   分岐にも `nodeAnimClips` 非空の分岐にも入らず **meshNodeTransforms が
            //   一度も作られない** → 各サブメッシュがエンティティ原点へ重なって
            //   「モデルが原点で潰れた山になる」。しかもファイルからアニメを消すと直る、
            //   という理由の分からない壊れ方だった。
            //   使えるクリップが無いなら「アニメ無し」と同じ扱い＝各ノードの既定変換で焼く。
            if (nodeAnimClips.empty())
            {
                Logger::Warn("使えるノードアニメが 1 本もありません（トラック 0 本）。"
                             "静的モデルとして各ノードの既定変換で焼きます: {}", filePath.string());
                const u32 nodeCount = nodeGraph->GetNodeCount();
                bakeGlobalMatrices.resize(nodeCount, DirectX::XMMatrixIdentity());
                for (u32 i = 0; i < nodeCount; ++i)
                {
                    const SceneNode& sceneNode = nodeGraph->GetNode(i);
                    const DirectX::XMMATRIX localMatrix =
                        DirectX::XMLoadFloat4x4(&sceneNode.localDefault);
                    bakeGlobalMatrices[i] = (sceneNode.parentIndex >= 0)
                        ? localMatrix * bakeGlobalMatrices[static_cast<u32>(sceneNode.parentIndex)]
                        : localMatrix;
                }
            }

            if (!nodeAnimClips.empty())
            {
                const NodeAnimationClip* staticClip = PickRestClip(nodeAnimClips);
                u32 nodeCount = nodeGraph->GetNodeCount();
                bakeGlobalMatrices.resize(nodeCount, DirectX::XMMatrixIdentity());

                for (u32 i = 0; i < nodeCount; ++i)
                {
                    const SceneNode& sceneNode = nodeGraph->GetNode(i);
                    const NodeTrack* track = staticClip->FindTrackForNode(i);

                    DirectX::XMMATRIX localMatrix;

                    if (track)
                    {
                        // Use time=0 keyframe values (first key or interpolated at 0)
                        DirectX::XMFLOAT3 pos = { 0.0f, 0.0f, 0.0f };
                        DirectX::XMFLOAT4 rot = { 0.0f, 0.0f, 0.0f, 1.0f };
                        DirectX::XMFLOAT3 scale = { 1.0f, 1.0f, 1.0f };

                        if (!track->positionKeys.empty())
                        {
                            pos = track->positionKeys.front().value;
                        }
                        if (!track->rotationKeys.empty())
                        {
                            rot = track->rotationKeys.front().value;
                        }
                        if (!track->scaleKeys.empty())
                        {
                            scale = track->scaleKeys.front().value;
                        }

                        DirectX::XMMATRIX S = DirectX::XMMatrixScalingFromVector(DirectX::XMLoadFloat3(&scale));
                        DirectX::XMMATRIX R = DirectX::XMMatrixRotationQuaternion(DirectX::XMLoadFloat4(&rot));
                        DirectX::XMMATRIX T = DirectX::XMMatrixTranslationFromVector(DirectX::XMLoadFloat3(&pos));

                        localMatrix = S * R * T;
                    }
                    else
                    {
                        localMatrix = DirectX::XMLoadFloat4x4(&sceneNode.localDefault);
                    }

                    if (sceneNode.parentIndex >= 0)
                    {
                        bakeGlobalMatrices[i] = localMatrix * bakeGlobalMatrices[static_cast<u32>(sceneNode.parentIndex)];
                    }
                    else
                    {
                        bakeGlobalMatrices[i] = localMatrix;
                    }
                }

                Logger::Info("Bake matrices computed from static clip '{}' for {} nodes",
                             staticClip->GetName(), nodeCount);
            }
        }
    }

    // ---------------------------------------------------------------
    // Create meshes (with vertex baking for node animation)
    // ---------------------------------------------------------------
    // ★どの (メッシュ, 焼き込み先ノード) を作るかの一覧。
    //   既定は「aiMesh 1 個につき 1 個」。ただし**静的モデル**（スキンもアニメも無い）は
    //   ノードごとに 1 個ずつ作る。glTF は同じ mesh を複数ノードから参照できるので
    //   （チェスセットの駒、並べた椅子など）、1 個しか作らないと**2 個目以降が丸ごと
    //   消える**（実際 ABeautifulGame.glb は駒が 32 個あるのに 5 個しか出ていなかった）。
    //   焼き込み行列はノードごとに違うので、頂点も個別に持つしかない。
    //   ★ノードアニメ経路（mNumAnimations > 0）はここでは展開しない。あちらは
    //     meshNodeTransforms を描画時に掛ける別の仕組みで、メッシュ枠とノードの対応を
    //     前提にしているため。必要になったらそちらは別途。
    struct MeshBuildRef { unsigned int meshIdx; i32 bakeNode; };
    std::vector<MeshBuildRef> buildRefs;
    const bool expandPerNode = (nodeGraph && !skeleton && scene->mNumAnimations == 0);
    if (expandPerNode)
    {
        for (u32 n = 0; n < nodeGraph->GetNodeCount(); ++n)
            for (u32 mi : nodeGraph->GetNode(n).meshIndices)
                if (mi < scene->mNumMeshes)
                    buildRefs.push_back({mi, static_cast<i32>(n)});
        if (buildRefs.size() > scene->mNumMeshes)
            Logger::Info("同じメッシュを複数ノードが参照しています: {} → 描画単位 {} 個へ展開 ({})",
                         scene->mNumMeshes, buildRefs.size(), filePath.filename().string());

        // ★どのノードからも参照されていないメッシュを取りこぼさない。
        //   ノード走査だけで組を作ると、孤立メッシュが**黙って消える**（従来は全 aiMesh を
        //   作っていたので出ていた）。壊れたファイルで「モデルの一部が無い」を作らないため、
        //   参照が無いものは従来どおり bakeNode=-1 で 1 個作る。
        std::vector<bool> referenced(scene->mNumMeshes, false);
        for (const auto& r : buildRefs) referenced[r.meshIdx] = true;
        for (unsigned int i = 0; i < scene->mNumMeshes; ++i)
            if (!referenced[i]) buildRefs.push_back({i, -1});
    }
    if (buildRefs.empty())
        for (unsigned int i = 0; i < scene->mNumMeshes; ++i)
            buildRefs.push_back({i, -1});

    u32 skippedNonTriMeshes = 0;   // 三角形を 1 枚も持たないメッシュ（線・点・空）

    // aiMaterial 番号 → マテリアル SRV ブロックの先頭（同じ aiMaterial のメッシュで共有する）
    std::unordered_map<unsigned int, u32> materialSrvBlocks;
    // ★途中で例外が出たら確保済みのブロックを返す。返していなかったので、読み込みに失敗する
    //   たびにヒープが減り、再送を重ねると無関係なモデルまで読めなくなっていた。
    struct SrvBlockRollback
    {
        DescriptorHeap* heap;
        std::unordered_map<unsigned int, u32>& blocks;
        bool committed = false;
        ~SrvBlockRollback()
        {
            if (committed || !heap) return;
            for (const auto& [mi, start] : blocks) heap->FreeBlock(start, kMaterialSrvBlockSize);
        }
    } srvBlockRollback{resourceManager.GetSrvHeap(), materialSrvBlocks};

    // ---- 静的メッシュ結合（import.json の mergeStatic）----
    //   同じ aiMaterial × XZ 空間セルごとに頂点を連結して Mesh を減らす（ドローコール削減）。
    //   元の aiMesh ごとの頂点は UV 焼き込みまで済ませてここへ溜め、ループ後に結合する。
    const bool mergeActive = importOpts.mergeStatic && expandPerNode;
    struct PendingMesh
    {
        MeshBuildRef ref;
        std::vector<Vertex> vertices;
        std::vector<u32> indices;
        float cx = 0, cz = 0;   // 焼き込み後の頂点 AABB 中心（XZ）
    };
    std::vector<PendingMesh> pending;

    // ★Mesh + Material を 1 個作って result へ積む。通常は元の aiMesh 1 個（のノード展開）ごとに呼ぶ。
    //   mergeStatic のときだけ、結合済みの頂点・インデックスと代表の aiMesh（マテリアル用）で呼ぶ。
    //   マテリアルの中身は aiMaterial だけで決まるので、同じ aiMaterial の代表 1 個で足りる。
    auto emitMesh = [&](const MeshBuildRef& buildRef, const aiMesh* aiMeshPtr,
                        std::vector<Vertex>& vertices, std::vector<u32>& indices,
                        const std::string* nameOverride)
    {
        // --- Create Mesh ---
        if (g_cookSink) g_cookSink->meshes.push_back({vertices, indices, aiMeshPtr->mMaterialIndex});   // クック: GPU へ渡す前の CPU データ
        auto mesh = std::make_unique<Mesh>();
        mesh->Initialize(device, vertices, indices, cmdList);   // DEFAULT ヒープ(VRAM)常駐

        // --- Create Material ---
        auto material = std::make_unique<Material>();

        if (aiMeshPtr->mMaterialIndex < scene->mNumMaterials)
        {
            const aiMaterial* aiMat = scene->mMaterials[aiMeshPtr->mMaterialIndex];

            // UV Transform は mesh->Initialize より前で処理済み（上のブロック）

            if (aiMat->GetTextureCount(aiTextureType_DIFFUSE) > 0)
            {
                aiString texPath;
                if (aiMat->GetTexture(aiTextureType_DIFFUSE, 0, &texPath) == AI_SUCCESS)
                {
                    {
                        char dbg[512];
                        snprintf(dbg, sizeof(dbg), "[Texture] mat=%u path='%s' embedded=%u\n",
                            aiMeshPtr->mMaterialIndex, texPath.C_Str(), scene->mNumTextures);
                        DebugOutA(dbg);
                    }

                    // Assimp: 埋め込みテクスチャは "*N" か GetEmbeddedTexture で取得
                    const aiTexture* embTex = scene->GetEmbeddedTexture(texPath.C_Str());
                    if (embTex)
                    {
                        // 埋め込みテクスチャ（パスが "*N" でなくても GetEmbeddedTexture で見つかる）
                        std::string key = filePath.string() + "_emb_" + texPath.C_Str();
                        if (embTex->mHeight == 0)
                        {
                            Texture* texture = CookLoadEmbedded(resourceManager, 
                                key,
                                reinterpret_cast<const uint8_t*>(embTex->pcData),
                                embTex->mWidth,
                                embTex->achFormatHint,
                                cmdList, /*srgb=*/true, TextureUsage::BaseColor);
                            if (texture)
                                material->albedoTexture = texture;
                        }
                        else
                        {
                            // ★mHeight != 0 = assimp が非圧縮 ARGB8888 で返した埋め込みテクスチャ。
                            //   ここに else が無く、**何のログも出さずに捨てて**いた。
                            //   結果 albedoTexture が null のまま既定の白テクスチャが張られ、
                            //   「読み込みは成功したのにモデルが真っ白」になる
                            //   （外部パスが見つからない側はちゃんと警告を出しているので、片方だけ無言だった）。
                            Logger::Warn("埋め込みテクスチャが非圧縮形式のため読み込めません "
                                         "({}x{}, hint='{}')。モデルは白いまま描画されます: {}",
                                         embTex->mWidth, embTex->mHeight,
                                         embTex->achFormatHint, filePath.string());
                        }
                    }
                    else if (texPath.C_Str()[0] == '*')
                    {
                        // 埋め込みテクスチャ: "*0", "*1" → インデックス
                        int embIdx = std::atoi(texPath.C_Str() + 1);
                        if (embIdx >= 0 && static_cast<unsigned>(embIdx) < scene->mNumTextures)
                        {
                            const aiTexture* aiTex = scene->mTextures[embIdx];
                            if (aiTex->mHeight == 0)
                            {
                                // 圧縮形式（jpg/png等）: mWidth = バイトサイズ
                                std::string key = filePath.string() + "_emb_" + std::to_string(embIdx);
                                Texture* texture = CookLoadEmbedded(resourceManager, 
                                    key,
                                    reinterpret_cast<const uint8_t*>(aiTex->pcData),
                                    aiTex->mWidth,
                                    aiTex->achFormatHint,
                                    cmdList, /*srgb=*/true, TextureUsage::BaseColor);
                                if (texture)
                                    material->albedoTexture = texture;
                            }
                        }
                    }
                    else
                    {
                        auto resolvedPath = ResolveTexturePath(texPath.C_Str(), parentDir);
                        if (!resolvedPath.empty())
                        {
                            Texture* texture = CookLoadTexture(resourceManager, 
                                resolvedPath.wstring(), cmdList,
                                /*srgb=*/true, TextureUsage::BaseColor);
                            if (texture)
                            {
                                material->albedoTexture = texture;
                            }
                        }
                        else
                        {
                            Logger::Warn("テクスチャが見つかりません: {}", texPath.C_Str());
                        }
                    }
                }
            }

            // --- PBR: Normal Map ---
            // usage は BC 圧縮の形式選択（Normal→BC5_UNORM / NonColor→BC7_UNORM）に使う。
            auto loadPBRTexture = [&](aiTextureType type, bool srgb, TextureUsage usage) -> Texture* {
                if (aiMat->GetTextureCount(type) == 0) return nullptr;
                aiString tp;
                if (aiMat->GetTexture(type, 0, &tp) != AI_SUCCESS) return nullptr;

                const aiTexture* emb = scene->GetEmbeddedTexture(tp.C_Str());
                if (emb && emb->mHeight == 0)
                {
                    std::string key = filePath.string() + "_emb_" + tp.C_Str();
                    return CookLoadEmbedded(resourceManager, 
                        key, reinterpret_cast<const uint8_t*>(emb->pcData),
                        emb->mWidth, emb->achFormatHint, cmdList, srgb, usage);
                }
                if (tp.C_Str()[0] != '*')
                {
                    auto resolved = ResolveTexturePath(tp.C_Str(), parentDir);
                    if (!resolved.empty())
                        return CookLoadTexture(resourceManager, resolved.wstring(), cmdList, srgb, usage);
                }
                return nullptr;
            };

            // Normal map (linear)
            material->normalMapTexture = loadPBRTexture(aiTextureType_NORMALS, false, TextureUsage::Normal);
            if (!material->normalMapTexture)
                material->normalMapTexture = loadPBRTexture(aiTextureType_HEIGHT, false, TextureUsage::Normal);

            // Metalness (linear)
            material->metalRoughnessTexture = loadPBRTexture(aiTextureType_METALNESS, false, TextureUsage::NonColor);
            if (!material->metalRoughnessTexture)
                material->metalRoughnessTexture = loadPBRTexture(aiTextureType_DIFFUSE_ROUGHNESS, false, TextureUsage::NonColor);

            // ★import.json で specularIsORM のモデルだけ: Specular スロットが G=roughness / B=metallic
            //   （glTF の metallicRoughness と同じ詰め方、Falcor 規約）。
            //   ★R は AO として読まない。Falcor の R は「未使用」で、Bistro では全テクスチャが R=0。
            //   AO 扱いにすると環境光が全部消え、日陰が真っ黒に潰れた（2026-10-14 に実測）。
            bool specularAsOrm = false;
            if (importOpts.specularIsORM && !material->metalRoughnessTexture)
            {
                material->metalRoughnessTexture = loadPBRTexture(aiTextureType_SPECULAR, false, TextureUsage::NonColor);
                if (material->metalRoughnessTexture)
                    specularAsOrm = true;
            }

            // ---- マテリアル AO（glTF occlusionTexture）----
            // Assimp は glTF の occlusionTexture を aiTextureType_LIGHTMAP の 0 番に入れ、強度を
            // "$tex.file.strength" に置く。FBX/OBJ の LIGHTMAP は別物なので glTF/GLB に限る。
            //   (a) metallicRoughness と同じ画像（ORM 1 枚）→ MR の R をそのまま AO として読む（フラグだけ）
            //   (b) 別画像 → R へ詰めた ORM を読み込み時に作って metalRoughnessTexture へ差し替える
            // ★AO を持たないモデルはここを通らない＝occlusionInMR=false のまま＝従来と同じ絵。
            if (aiMat->GetTextureCount(aiTextureType_LIGHTMAP) > 0)
            {
                bool badUv = false;
                const OcclusionInfo oi = ReadOcclusionInfo(aiMat, filePath, &badUv);
                if (badUv)
                    Logger::Warn("occlusionTexture は UV0 以外を指しているため無視します ({})", aiMat->GetName().C_Str());
                if (oi.has && oi.sharedWithMR && material->metalRoughnessTexture)
                {
                    material->occlusionInMR = true;                       // (a) ORM 1 枚: MR の R をそのまま AO にする
                    material->aoStrength    = oi.strength;
                }
                else if (oi.has)
                {
                    // (b) 別画像 / MR 無し。エンコード済みバイト列を取り出して R へ詰めた ORM を作る。
                    const bool hasMr = oi.hasMr && material->metalRoughnessTexture;
                    auto readBytes = [&](const aiString& tp, std::vector<uint8_t>& bytes) -> bool {
                        const aiTexture* emb = scene->GetEmbeddedTexture(tp.C_Str());
                        if (emb)
                        {
                            if (emb->mHeight != 0) return false;
                            bytes.assign(reinterpret_cast<const uint8_t*>(emb->pcData),
                                         reinterpret_cast<const uint8_t*>(emb->pcData) + emb->mWidth);
                            return true;
                        }
                        auto resolved = ResolveTexturePath(tp.C_Str(), parentDir);
                        if (resolved.empty()) return false;
                        bytes = vfs::ReadAssetAbs(resolved.wstring());
                        if (bytes.empty())
                        {
                            std::ifstream f(resolved, std::ios::binary);
                            bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
                        }
                        return !bytes.empty();
                    };
                    std::vector<uint8_t> aoBytes, mrBytes, ormPng;
                    std::string err;
                    const bool aoOk = readBytes(oi.occPath, aoBytes);
                    const bool mrOk = hasMr && readBytes(oi.mrPath, mrBytes);
                    if (aoOk && (!hasMr || mrOk)
                        && TextureLoader::ComposeOrmPng(mrOk ? mrBytes.data() : nullptr, mrBytes.size(),
                                                        aoBytes.data(), aoBytes.size(), ormPng, err))
                    {
                        const std::string key = filePath.string() + "_orm_" + (hasMr ? oi.mrPath.C_Str() : "-")
                                              + "+" + oi.occPath.C_Str();
                        Texture* orm = CookLoadEmbedded(resourceManager, 
                            key, ormPng.data(), ormPng.size(), "png", cmdList, /*srgb=*/false, TextureUsage::NonColor);
                        if (orm)
                        {
                            material->metalRoughnessTexture = orm;        // G/B は元の MR（無ければ 1＝係数がそのまま効く）
                            material->occlusionInMR = true;
                            material->aoStrength    = oi.strength;
                        }
                    }
                    else
                        Logger::Warn("occlusionTexture を ORM に詰められませんでした（AO なしで描画）: {} ({}) {}",
                                     oi.occPath.C_Str(), aiMat->GetName().C_Str(), err);
                }
                if (material->occlusionInMR)
                    Logger::Info("マテリアル AO: strength={:.2f} ({}) ({})", material->aoStrength,
                                 oi.sharedWithMR ? "ORM 共有" : "ORM を生成", aiMat->GetName().C_Str());
            }

            // ---- 自己発光（emissive）----
            // ★屋内の絵は天井照明パネル・看板・非常口サインの emissive が作る。ここを読まないと
            //   「光っている面が 1 枚も無い」＝どれだけライトを足しても平坦なままになる。
            //   emissive テクスチャは色なので sRGB（albedo と同じ扱い）。
            material->emissiveTexture = loadPBRTexture(aiTextureType_EMISSIVE, true, TextureUsage::BaseColor);
            {
                aiColor3D ec(0.0f, 0.0f, 0.0f);
                const bool hasColor = (aiMat->Get(AI_MATKEY_COLOR_EMISSIVE, ec) == AI_SUCCESS);
                float strength = 1.0f;
                // KHR_materials_emissive_strength（無ければ 1.0）
                aiMat->Get(AI_MATKEY_EMISSIVE_INTENSITY, strength);

                if (hasColor && (ec.r > 0.0f || ec.g > 0.0f || ec.b > 0.0f))
                    material->emissiveColor = { ec.r, ec.g, ec.b };
                else if (material->emissiveTexture)
                    material->emissiveColor = { 1.0f, 1.0f, 1.0f };   // テクスチャだけの指定＝素通し
                // それ以外は既定の黒のまま。

                // ★強度は「発光する材質」だけに入れる。色が黒でテクスチャも無いのに 1.0 を
                //   入れてしまうと、実効値の解決側（ResolveEmissiveParams）が「強度だけ指定＝白」の
                //   救済に引っかかって **emissive を持たないモデルまで真っ白に光る**。
                const bool emissiveAuthored =
                    (material->emissiveTexture != nullptr)
                    || material->emissiveColor.x > 0.0f || material->emissiveColor.y > 0.0f
                    || material->emissiveColor.z > 0.0f;
                material->emissiveIntensity = emissiveAuthored ? (std::max)(strength, 0.0f) : 0.0f;

                if (material->emissiveIntensity > 0.0f)
                    Logger::Info("マテリアル自己発光: color=({:.2f},{:.2f},{:.2f}) x{:.2f} tex={} ({})",
                                 material->emissiveColor.x, material->emissiveColor.y,
                                 material->emissiveColor.z, material->emissiveIntensity,
                                 material->emissiveTexture ? "あり" : "なし",
                                 aiMat->GetName().C_Str());
            }

            // ---- 拡張シェーディング（クリアコート / 異方性 / シーン / スペキュラ・IOR）----
            // glTF/GLB だけ。JSON が正、無ければ Assimp のキー。拡張が無い材質は Material::shading が既定のまま＝絵は変わらない。
            if (isGltfFile)
            {
                ShadingExt sh;
                const size_t mi = aiMeshPtr->mMaterialIndex;
                bool has = false;
                if (mi < gltfShading.size() && gltfShading[mi].any) { sh = gltfShading[mi].shading; has = true; }
                else if (gltfShading.empty())                        has = ReadAssimpShading(aiMat, sh);
                if (has && !sh.IsDefault())
                {
                    material->shading = sh;
                    Logger::Info("拡張シェーディング: coat={:.2f}/{:.2f} aniso={:.2f}@{:.2f}rad sheen=({:.2f},{:.2f},{:.2f})/{:.2f} "
                                 "specular={:.2f}x({:.2f},{:.2f},{:.2f}) ior={:.3f} ({})",
                                 sh.clearCoat, sh.clearCoatRoughness, sh.anisotropy, sh.anisotropyRotation,
                                 sh.sheenColor[0], sh.sheenColor[1], sh.sheenColor[2], sh.sheenRoughness,
                                 sh.specularFactor, sh.specularColor[0], sh.specularColor[1], sh.specularColor[2], sh.ior,
                                 aiMat->GetName().C_Str());
                }
            }

            // PBR scalar factors
            float metallic = 0.0f, roughness = 0.5f;
            aiMat->Get(AI_MATKEY_METALLIC_FACTOR, metallic);
            aiMat->Get(AI_MATKEY_ROUGHNESS_FACTOR, roughness);
            if (specularAsOrm) { metallic = 1.0f; roughness = 1.0f; }   // テクスチャの値をそのまま効かせる
            material->defaultMetallic = metallic;
            material->defaultRoughness = roughness;

            // ---- 透明（glTF: alphaMode / alphaCutoff / baseColorFactor.a、FBX/OBJ: opacity）----
            // ★これを読まないと「葉・枝カード・角膜・ガラス」が全部不透明な板になる。
            //   既定は Opaque なので、alphaMode を持たないモデルは従来と 1 ピクセルも変わらない。
            {
                aiString alphaMode;
                if (aiMat->Get(AI_MATKEY_GLTF_ALPHAMODE, alphaMode) == AI_SUCCESS)
                {
                    const std::string am = alphaMode.C_Str();
                    if (am == "MASK")       material->alphaMode = AlphaMode::Mask;
                    else if (am == "BLEND") material->alphaMode = AlphaMode::Blend;
                    else                    material->alphaMode = AlphaMode::Opaque;
                }
                float cutoff = 0.5f;
                if (aiMat->Get(AI_MATKEY_GLTF_ALPHACUTOFF, cutoff) == AI_SUCCESS)
                    material->alphaCutoff = cutoff;

                // baseColorFactor.a（glTF）→ 無ければ $mat.opacity（FBX/OBJ/Collada）。
                float alpha = 1.0f;
                aiColor4D baseColor;
                if (aiMat->Get(AI_MATKEY_BASE_COLOR, baseColor) == AI_SUCCESS)
                    alpha = baseColor.a;
                else
                {
                    float op = 1.0f;
                    if (aiMat->Get(AI_MATKEY_OPACITY, op) == AI_SUCCESS) alpha = op;
                }
                material->baseColorAlpha = std::clamp(alpha, 0.0f, 1.0f);

                // ★alphaMode を持たない形式（FBX/OBJ）の救済: opacity が 1 未満なら BLEND とみなす。
                //   glTF は alphaMode が正なので、ここで勝手に上書きしない。
                if (material->alphaMode == AlphaMode::Opaque && material->baseColorAlpha < 0.999f
                    && alphaMode.length == 0)
                    material->alphaMode = AlphaMode::Blend;

                // ★alphaMode を持たない形式（FBX/OBJ）の救済その 2: albedo のアルファに切り抜きがあれば Mask。
                //   葉カードなど、透明がテクスチャのアルファにだけある素材（opacity 値もテクスチャも無い）向け。
                //   glTF（alphaMode を持つ）と、不透明なテクスチャは一切触らない。
                if (material->alphaMode == AlphaMode::Opaque && alphaMode.length == 0
                    && material->albedoTexture && material->albedoTexture->HasTransparentAlpha())
                {
                    material->alphaMode = AlphaMode::Mask;   // alphaCutoff は既定 0.5（上で FBX は設定されない）
                    Logger::Info("albedo のアルファから Mask と判定: {}", aiMat->GetName().C_Str());
                }

                if (material->alphaMode != AlphaMode::Opaque)
                    Logger::Info("マテリアル透明: mode={} cutoff={:.2f} alpha={:.2f} ({})",
                                 (material->alphaMode == AlphaMode::Mask) ? "MASK" : "BLEND",
                                 material->alphaCutoff, material->baseColorAlpha,
                                 aiMat->GetName().C_Str());
            }
        }

        // PBR SRVブロック確保（albedo, normal, metalRoughness, emissive の4連続SRV）
        {
            auto* srvHeap = resourceManager.GetSrvHeap();
            auto* dev = resourceManager.GetDevice();
            Texture* albedo = material->albedoTexture ? material->albedoTexture : resourceManager.GetDefaultWhiteTexture();
            Texture* normal = material->normalMapTexture ? material->normalMapTexture : resourceManager.GetDefaultNormalTexture();
            Texture* mr     = material->metalRoughnessTexture ? material->metalRoughnessTexture : resourceManager.GetDefaultMetalRoughnessTexture();
            Texture* emis   = material->emissiveTexture ? material->emissiveTexture : resourceManager.GetDefaultBlackTexture();

            // albedo/normal/metalRoughness/emissive は連続4スロットでなければならない
            // (描画側が srvBlockIndex 起点のテーブルとして1回でバインドするため。
            //  レジスタは t0,t1,t2 と t24 に飛んでいるがヒープ上は詰まっている＝OFFSET_APPEND)。
            // free-list 化後は個別確保だと連続性が保証されないので必ずブロック確保する。
            // ★同じ aiMaterial のメッシュはブロックを共有する。Material の中身は aiMaterial と
            //   import.json だけで決まる（メッシュに依存しない）ので、張る SRV も同じになる。
            //   メッシュごとに確保していた頃は、都市モデル（PLATEAU 渋谷 1 タイル: 17773 メッシュ /
            //   453 マテリアル）で 17773×4 = 7 万個を要求し、ヒープ（65536）が溢れて読めなかった。
            //   RefreshMaterialSrvBlocks は同じテクスチャで張り直すだけなので共有しても壊れない。
            u32 blockStart;
            const auto shared = materialSrvBlocks.find(aiMeshPtr->mMaterialIndex);
            if (shared != materialSrvBlocks.end())
            {
                blockStart = shared->second;
            }
            else
            {
                blockStart = srvHeap->AllocateBlock(kMaterialSrvBlockSize);
                materialSrvBlocks.emplace(aiMeshPtr->mMaterialIndex, blockStart);

                albedo->CreateSRV(*dev, srvHeap->GetCpuHandle(blockStart));
                normal->CreateSRV(*dev, srvHeap->GetCpuHandle(blockStart + 1));
                mr->CreateSRV(*dev, srvHeap->GetCpuHandle(blockStart + 2));
                emis->CreateSRV(*dev, srvHeap->GetCpuHandle(blockStart + 3));
                // 5 枚目（height / POM）は焼き込みモデルでは使わない。黒で蓋をする（未初期化ディスクリプタを置かない）。
                resourceManager.GetDefaultBlackTexture()->CreateSRV(*dev, srvHeap->GetCpuHandle(blockStart + kMaterialHeightSrvOffset));
            }

            material->srvBlockIndex = blockStart;
        }

        mesh->SetMaterial(material.get());

        // インポート元での呼び名を控える（描画には使わない）。ランタイムのサブメッシュ番号は
        // 上の buildRefs = ノード展開順なので、glTF/FBX の並びとは一致しない。名前を持たせて
        // おかないと「レンズの前玉だけ 3 倍飛んでいる」の "どれ" が特定できない
        // （dx12_get_bounds perSubmesh:true が返す）。
        {
            std::string mn = aiMeshPtr->mName.C_Str();
            if (mn.empty() && buildRef.bakeNode >= 0 && nodeGraph)
                mn = nodeGraph->GetNode(static_cast<u32>(buildRef.bakeNode)).name;
            if (nameOverride) mn = *nameOverride;
            mesh->SetName(std::move(mn));
            if (aiMeshPtr->mMaterialIndex < scene->mNumMaterials)
                mesh->SetMaterialName(scene->mMaterials[aiMeshPtr->mMaterialIndex]->GetName().C_Str());
        }

        result.meshes.push_back(std::move(mesh));
        result.materials.push_back(std::move(material));
    };

    for (const MeshBuildRef& buildRef : buildRefs)
    {
        const unsigned int meshIdx = buildRef.meshIdx;
        const aiMesh* aiMeshPtr = scene->mMeshes[meshIdx];

        // --- Build vertex data ---
        std::vector<Vertex> vertices;
        vertices.reserve(aiMeshPtr->mNumVertices);
        unsigned int invalidTangents = 0;

        for (unsigned int v = 0; v < aiMeshPtr->mNumVertices; ++v)
        {
            Vertex vertex = {};

            // Position
            vertex.position.x = aiMeshPtr->mVertices[v].x;
            vertex.position.y = aiMeshPtr->mVertices[v].y;
            vertex.position.z = aiMeshPtr->mVertices[v].z;

            // Normal
            if (aiMeshPtr->mNormals)
            {
                vertex.normal.x = aiMeshPtr->mNormals[v].x;
                vertex.normal.y = aiMeshPtr->mNormals[v].y;
                vertex.normal.z = aiMeshPtr->mNormals[v].z;
            }

            // Color (white default)
            if (aiMeshPtr->mColors[0])
            {
                vertex.color.x = aiMeshPtr->mColors[0][v].r;
                vertex.color.y = aiMeshPtr->mColors[0][v].g;
                vertex.color.z = aiMeshPtr->mColors[0][v].b;
                vertex.color.w = aiMeshPtr->mColors[0][v].a;
            }
            else
            {
                vertex.color = { 1.0f, 1.0f, 1.0f, 1.0f };
            }

            // TexCoord
            if (aiMeshPtr->mTextureCoords[0])
            {
                vertex.texCoord.x = aiMeshPtr->mTextureCoords[0][v].x;
                vertex.texCoord.y = aiMeshPtr->mTextureCoords[0][v].y;
            }

            // Tangent (PBR normal mapping用)
            if (aiMeshPtr->mTangents)
            {
                vertex.tangent.x = aiMeshPtr->mTangents[v].x;
                vertex.tangent.y = aiMeshPtr->mTangents[v].y;
                vertex.tangent.z = aiMeshPtr->mTangents[v].z;
                vertex.tangent.w = 1.0f;
                if (aiMeshPtr->mBitangents)
                {
                    // handedness 判定
                    XMVECTOR N = XMLoadFloat3(&vertex.normal);
                    XMVECTOR T = XMVectorSet(vertex.tangent.x, vertex.tangent.y, vertex.tangent.z, 0);
                    XMVECTOR B_expected = XMVectorSet(
                        aiMeshPtr->mBitangents[v].x,
                        aiMeshPtr->mBitangents[v].y,
                        aiMeshPtr->mBitangents[v].z, 0);
                    XMVECTOR B_computed = XMVector3Cross(N, T);
                    float dot = XMVectorGetX(XMVector3Dot(B_computed, B_expected));
                    vertex.tangent.w = (dot < 0.0f) ? -1.0f : 1.0f;
                }
                // ★assimp の CalcTangentSpace は UV が潰れた頂点（3 頂点の UV が同一直線上など）の接線を
                //   【NaN】にする。そのまま GPU へ渡すと PerturbNormal の法線が NaN になり、saturate(N·L)=0 で
                //   直射日光だけが消えて「日なたなのに日陰の暗さ」になる（2026-10-17 Bistro の歩道
                //   Pavement_Brick_BLENDSHADER で実測）。法線と平行な接線も同じく基底が作れない。
                //   壊れた接線は 0 にしておき、シェーダが画面微分の接空間へ切り替える（PBR.hlsli の
                //   PerturbNormal / Forward.hlsl の CotangentFrame）。
                {
                    const XMFLOAT4& t = vertex.tangent;
                    const XMFLOAT3& n = vertex.normal;
                    const bool  finite = std::isfinite(t.x) && std::isfinite(t.y) && std::isfinite(t.z);
                    const float len2 = t.x * t.x + t.y * t.y + t.z * t.z;
                    const float tn   = t.x * n.x + t.y * n.y + t.z * n.z;
                    // 法線と平行（Gram-Schmidt で長さがほぼ 0 になる）も無効扱い。法線は単位長の前提
                    if (!finite || !(len2 > 1e-12f) || (len2 - tn * tn) <= 1e-6f * len2)
                    {
                        vertex.tangent = { 0.0f, 0.0f, 0.0f, 1.0f };
                        ++invalidTangents;
                    }
                }
            }

            // boneIndices / boneWeights are zero-initialized by default
            vertices.push_back(vertex);
        }
        if (invalidTangents > 0)
        {
            const char* matName = (aiMeshPtr->mMaterialIndex < scene->mNumMaterials)
                                      ? scene->mMaterials[aiMeshPtr->mMaterialIndex]->GetName().C_Str()
                                      : "";
            Logger::Warn("接線が計算できない頂点 {}/{} を 0 にしました（UV が潰れている。シェーダは画面微分の接空間へ切替）"
                         " mesh='{}' material='{}'",
                         invalidTangents, aiMeshPtr->mNumVertices, aiMeshPtr->mName.C_Str(), matName);
        }

        // Write bone weights if skeleton exists
        if (skeleton && aiMeshPtr->mNumBones > 0)
        {
            WriteBoneWeightsToVertices(aiMeshPtr, vertices, *skeleton);
        }

        // --- Bake vertices with static animation's global matrix ---
        // Transform mesh vertices into model space using the rest pose (time=0)
        // so that inv(rest) * current at render time produces correct results
        if (nodeGraph && !bakeGlobalMatrices.empty())
        {
            // 展開したときは「この描画単位が属するノード」が確定している。
            // していないときだけ従来どおり最初に見つかったノードを使う。
            i32 nodeIdx = (buildRef.bakeNode >= 0) ? buildRef.bakeNode
                                                   : nodeGraph->FindNodeForMesh(meshIdx);
            if (nodeIdx >= 0)
            {
                DirectX::XMMATRIX bakeMatrix = bakeGlobalMatrices[static_cast<u32>(nodeIdx)];
                // ★鏡映（行列式が負）を含むノードでは接空間の利き手が反転する。
                //   tangent.w は法線マップのビタンジェント符号なので、ここで一緒に返さないと
                //   凹凸が逆に見える。
                const float bakeDet =
                    DirectX::XMVectorGetX(DirectX::XMMatrixDeterminant(bakeMatrix));
                const float handednessFlip = (bakeDet < 0.0f) ? -1.0f : 1.0f;

                for (auto& vert : vertices)
                {
                    // Transform position
                    DirectX::XMVECTOR pos = DirectX::XMLoadFloat3(&vert.position);
                    pos = DirectX::XMVector3TransformCoord(pos, bakeMatrix);
                    DirectX::XMStoreFloat3(&vert.position, pos);

                    // Transform normal
                    DirectX::XMVECTOR norm = DirectX::XMLoadFloat3(&vert.normal);
                    norm = DirectX::XMVector3TransformNormal(norm, bakeMatrix);
                    norm = DirectX::XMVector3Normalize(norm);
                    DirectX::XMStoreFloat3(&vert.normal, norm);

                    // ★tangent も変換する。position/normal だけ回して tangent を
                    //   メッシュローカルのまま残していたので、ノードに回転を持つ静的モデル
                    //   （DamagedHelmet.glb はノードに +90°X を持つ）で**法線マップの向きだけ
                    //   狂っていた**。凹凸が斜めに寝る形で出るので「ライティングがなんか変」に
                    //   しか見えず、原因が分かりにくい。
                    DirectX::XMVECTOR tan = DirectX::XMVectorSet(
                        vert.tangent.x, vert.tangent.y, vert.tangent.z, 0.0f);
                    tan = DirectX::XMVector3TransformNormal(tan, bakeMatrix);
                    // 退化（スケール 0 の軸など）で 0 ベクトルになったら元の値を残す
                    if (DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(tan)) > 1.0e-12f)
                    {
                        tan = DirectX::XMVector3Normalize(tan);
                        vert.tangent.x = DirectX::XMVectorGetX(tan);
                        vert.tangent.y = DirectX::XMVectorGetY(tan);
                        vert.tangent.z = DirectX::XMVectorGetZ(tan);
                    }
                    vert.tangent.w *= handednessFlip;
                }
            }
        }

        // --- Build index data ---
        // ★三角形だけを拾う。SortByPType で線・点は別メッシュへ分かれるが、ここで弾かないと
        //   そのメッシュが 1〜2 個ずつのインデックスのまま GPU へ行く。面が 1 枚も無いメッシュは
        //   サイズ 0 のバッファになり CreateResource が E_INVALIDARG で落ち、モデルの生成ごと
        //   失敗していた（PLATEAU の都市 FBX で発生。線・点・空のメッシュが混じる）。
        std::vector<u32> indices;
        indices.reserve(static_cast<size_t>(aiMeshPtr->mNumFaces) * 3);
        for (unsigned int f = 0; f < aiMeshPtr->mNumFaces; ++f)
        {
            const aiFace& face = aiMeshPtr->mFaces[f];
            if (face.mNumIndices != 3) continue;
            indices.insert(indices.end(), face.mIndices, face.mIndices + 3);
        }
        if (indices.empty() || vertices.empty())
        {
            ++skippedNonTriMeshes;
            // 静的モデルは buildRefs がノード展開順＝メッシュ番号に意味が無いので捨ててよい。
            // ノードアニメ経路は result.meshes の番号が aiMesh の番号と対応しているので、
            // 捨てずに見えない三角形 1 枚で埋めて並びを保つ。
            if (expandPerNode) continue;
            if (vertices.empty()) vertices.push_back(Vertex{});
            indices.assign({0u, 0u, 0u});
        }

        // --- UV Transform（タイリング/オフセット）を頂点 UV へ焼く ---
        //
        // ★ここは元々 mesh->Initialize() の**後ろ**にあった。Initialize は入口で
        //   vertices のコピーを取り meshoptimizer で並べ替えてから VRAM へ上げ切るので、
        //   後からローカルの vertices を書き換えても一切反映されない。
        //   それでいて「[UV] scale=(4.00,4.00)」というデバッグ出力だけは出るので、
        //   効いているように見えていた（この関数内で vertices を読む箇所は 979 が最後だった）。
        //   ※アップロード後に m_verticesCache を書き換える方式は不可（並びが変わっている）。
        if (aiMeshPtr->mMaterialIndex < scene->mNumMaterials)
        {
            const aiMaterial* uvMat = scene->mMaterials[aiMeshPtr->mMaterialIndex];
            aiUVTransform uvTransform;
            if (uvMat->Get(AI_MATKEY_UVTRANSFORM(aiTextureType_DIFFUSE, 0), uvTransform) == AI_SUCCESS)
            {
                const float sx = uvTransform.mScaling.x;
                const float sy = uvTransform.mScaling.y;
                const float ox = uvTransform.mTranslation.x;
                const float oy = uvTransform.mTranslation.y;
                if (sx != 1.0f || sy != 1.0f || ox != 0.0f || oy != 0.0f)
                {
                    for (auto& v : vertices)
                    {
                        v.texCoord.x = v.texCoord.x * sx + ox;
                        v.texCoord.y = v.texCoord.y * sy + oy;
                    }
                    char dbg[256];
                    snprintf(dbg, sizeof(dbg), "[UV] scale=(%.2f,%.2f) offset=(%.2f,%.2f)\n",
                             sx, sy, ox, oy);
                    OutputDebugStringA(dbg);
                }
            }
        }


        if (mergeActive)
        {
            PendingMesh pm;
            pm.ref = buildRef;
            float mnx = (std::numeric_limits<float>::max)(), mxx = -mnx, mnz = mnx, mxz = -mnx;
            for (const auto& v : vertices)
            {
                mnx = (std::min)(mnx, v.position.x); mxx = (std::max)(mxx, v.position.x);
                mnz = (std::min)(mnz, v.position.z); mxz = (std::max)(mxz, v.position.z);
            }
            pm.cx = (mnx + mxx) * 0.5f;
            pm.cz = (mnz + mxz) * 0.5f;
            pm.vertices = std::move(vertices);
            pm.indices  = std::move(indices);
            pending.push_back(std::move(pm));
            continue;
        }
        emitMesh(buildRef, aiMeshPtr, vertices, indices, nullptr);
    }

    if (mergeActive && !pending.empty())
    {
        // セル寸法: 指定が無ければモデル AABB の XZ の最大辺 / 8。
        // ★大きすぎると錐台・影カスケードのカリングが粗くなり、小さすぎると結合の効果が減る。
        //   8×8 なら 1 セルが視野・カスケードの 1 枚に対して十分細かく、ドローは (マテリアル数 × 占有セル数) まで落ちる。
        float mnx = (std::numeric_limits<float>::max)(), mxx = -mnx, mnz = mnx, mxz = -mnx;
        for (const auto& pm : pending)
            for (const auto& v : pm.vertices)
            {
                mnx = (std::min)(mnx, v.position.x); mxx = (std::max)(mxx, v.position.x);
                mnz = (std::min)(mnz, v.position.z); mxz = (std::max)(mxz, v.position.z);
            }
        float cell = importOpts.mergeCellSize;
        if (!(cell > 0.0f))
            cell = (std::max)((std::max)(mxx - mnx, mxz - mnz) / 8.0f, 1.0e-3f);

        // (aiMaterial, セルx, セルz) → pending 番号（元の順序を保つ）
        std::map<std::tuple<unsigned int, i32, i32>, std::vector<size_t>> groups;
        for (size_t i = 0; i < pending.size(); ++i)
        {
            const auto& pm = pending[i];
            const i32 gx = static_cast<i32>(std::floor((pm.cx - mnx) / cell));
            const i32 gz = static_cast<i32>(std::floor((pm.cz - mnz) / cell));
            groups[{scene->mMeshes[pm.ref.meshIdx]->mMaterialIndex, gx, gz}].push_back(i);
        }

        constexpr size_t kMaxMergedVertices = 1000000;   // 1 Mesh の頂点数の上限（超えたら分割）
        const size_t before = pending.size();
        u32 after = 0;
        for (auto& [key, members] : groups)
        {
            size_t pos = 0;
            u32 part = 0;
            while (pos < members.size())
            {
                std::vector<Vertex> mv;
                std::vector<u32> mi;
                const size_t first = pos;
                while (pos < members.size())
                {
                    auto& pm = pending[members[pos]];
                    if (pos > first && mv.size() + pm.vertices.size() > kMaxMergedVertices) break;
                    const u32 base = static_cast<u32>(mv.size());
                    mv.insert(mv.end(), pm.vertices.begin(), pm.vertices.end());
                    mi.reserve(mi.size() + pm.indices.size());
                    for (u32 idx : pm.indices) mi.push_back(idx + base);
                    std::vector<Vertex>().swap(pm.vertices);
                    std::vector<u32>().swap(pm.indices);
                    ++pos;
                }
                const PendingMesh& rep = pending[members[first]];
                const aiMesh* repMesh = scene->mMeshes[rep.ref.meshIdx];
                std::string matName = (repMesh->mMaterialIndex < scene->mNumMaterials)
                    ? std::string(scene->mMaterials[repMesh->mMaterialIndex]->GetName().C_Str())
                    : std::string("material") + std::to_string(repMesh->mMaterialIndex);
                std::string name = matName + "#" + std::to_string(std::get<1>(key)) + "_" + std::to_string(std::get<2>(key));
                if (part > 0) name += "." + std::to_string(part);
                ++part;
                emitMesh(rep.ref, repMesh, mv, mi, &name);
                ++after;
            }
        }
        Logger::Info("静的メッシュ結合: {} → {} メッシュ（セル {:.1f}）: {}", before, after, cell,
                     filePath.filename().string());
    }

    srvBlockRollback.committed = true;

    if (skippedNonTriMeshes > 0)
        Logger::Info("三角形を持たないメッシュ（線・点・空）を {} 個除外しました: {}",
                     skippedNonTriMeshes, filePath.filename().string());

    // Build animation clips if skeleton exists
    if (skeleton)
    {
        result.animClips = BuildAllAnimationClips(scene, *skeleton);
    }

    // Move nodeGraph + nodeAnimClips into result
    result.nodeGraph = std::move(nodeGraph);
    result.nodeAnimClips = std::move(nodeAnimClips);

    result.skeleton = std::move(skeleton);

    Logger::Debug("Model loaded: {} ({} meshes)", filePath.string(),
                 static_cast<u32>(result.meshes.size()));

    return result;
}

std::vector<std::unique_ptr<AnimationClip>> ModelLoader::LoadAnimationsFromFile(
    const std::filesystem::path& filePath,
    const Skeleton& skeleton)
{
    Assimp::Importer importer;
    importer.SetIOHandler(new VfsIOSystem()); // importer が所有権を持ち dtor で delete する

    // kUnitScaleFlag は付けない。この関数は既存スケルトンへ流し込む用＝常にスキンメッシュで、
    // LoadFromFile 側もスキンなら正規化を外して読んでいる。ここだけ掛けると位置キーの単位が
    // ボーンとずれてキャラが吹っ飛ぶ。
    const unsigned int flags =
        aiProcess_Triangulate |
        aiProcess_LimitBoneWeights |
        aiProcess_PopulateArmatureData;

    const aiScene* scene = importer.ReadFile(filePath.string(), flags);

    if (!scene || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || !scene->mRootNode)
    {
        Logger::Error("アニメーションの読み込みに失敗しました: {}", filePath.string());
        return {};
    }

    auto clips = BuildAllAnimationClips(scene, skeleton);

    // ファイル名をプレフィックスとしてクリップ名にセット（名前が空の場合）
    std::string filePrefix = filePath.stem().string();
    for (auto& clip : clips)
    {
        if (clip->GetName().empty())
        {
            clip->SetName(filePrefix);
        }
    }

    Logger::Info("Loaded {} animation(s) from {}", clips.size(), filePath.string());
    return clips;
}


// ===========================================================================
// 仮想ジオメトリの自動 cook 用: GPU を使わない取り出し（resource/VgAutoCook.cpp が裏のスレッドから呼ぶ）
// ---------------------------------------------------------------------------
// ★LoadFromFile と同じ規則で頂点を作る（ここを変えたら LoadFromFile も見ること。逆も同じ）:
//   ・後処理フラグ = LoadFlags(import.json)。ただし接線（CalcTangentSpace）と頂点の融合（JoinIdenticalVertices）は使わない
//     （VG は接線を持たない・cooker が位置 + 法線 + UV で融合する。2,097 万三角形の glb で ReadFile の大半がこの 2 つ）。
//     LoadFromFile が作った解析キャッシュ（.modelcache の assbin）があればそちらを読む（同じ頂点・速い）
//   ・静的モデルはノードごとに展開（同じ mesh を複数ノードが参照しても全部出す）し、ノードの既定変換を焼く
//   ・UV 変換（AI_MATKEY_UVTRANSFORM(DIFFUSE)）を焼く / 三角形だけ拾う
//   ・行列式が負のノードは巻き順を反転して「cross(p1-p0, p2-p0) が外向き」（.vgeo の規約 C26）に揃える
//     （フォワードは両面描画なので巻き順を見ないが、VG は法線コーンで裏面を落とすため）
//   材質はテクスチャの出どころ（ファイル / 埋め込みのバイト列 / 合成した ORM）と係数だけ（GPU のテクスチャは作らない）。
//   ★取りこぼし（LoadFromFile との差）: FBX/OBJ の「albedo のアルファに切り抜きがあれば Mask」の救済はしない（画像を
//     デコードしないと分からない）。alphaMode を持たない形式で切り抜きのあるモデルは import.json で virtualGeometry:"off" にする。
// ===========================================================================
namespace
{
std::string LowerExtOf(const std::filesystem::path& p)
{
    std::string e = p.extension().string();
    if (!e.empty() && e[0] == '.') e.erase(0, 1);
    for (char& c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return e;
}

// テクスチャ 1 枚の出どころ（LoadFromFile の albedo / loadPBRTexture と同じ探し方）。見つからなければ空。
StaticTexSource FindTextureSource(const aiScene* scene, const aiMaterial* aiMat, aiTextureType type,
                                  const std::filesystem::path& parentDir, bool allowStarIndex)
{
    StaticTexSource src;
    if (aiMat->GetTextureCount(type) == 0) return src;
    aiString tp;
    if (aiMat->GetTexture(type, 0, &tp) != AI_SUCCESS) return src;
    if (const aiTexture* emb = scene->GetEmbeddedTexture(tp.C_Str()))
    {
        if (emb->mHeight != 0) return src;   // 非圧縮 ARGB の埋め込み（LoadFromFile も読めない = 白）
        src.bytes.assign(reinterpret_cast<const uint8_t*>(emb->pcData),
                         reinterpret_cast<const uint8_t*>(emb->pcData) + emb->mWidth);
        src.ext = emb->achFormatHint[0] ? std::string(emb->achFormatHint) : std::string("png");
        return src;
    }
    if (tp.C_Str()[0] == '*')
    {
        if (!allowStarIndex) return src;
        const int embIdx = std::atoi(tp.C_Str() + 1);
        if (embIdx >= 0 && static_cast<unsigned>(embIdx) < scene->mNumTextures && scene->mTextures[embIdx]->mHeight == 0)
        {
            const aiTexture* t = scene->mTextures[embIdx];
            src.bytes.assign(reinterpret_cast<const uint8_t*>(t->pcData), reinterpret_cast<const uint8_t*>(t->pcData) + t->mWidth);
            src.ext = t->achFormatHint[0] ? std::string(t->achFormatHint) : std::string("png");
        }
        return src;
    }
    const std::filesystem::path resolved = ResolveTexturePath(tp.C_Str(), parentDir);
    if (!resolved.empty()) { src.file = resolved; src.ext = LowerExtOf(resolved); }
    return src;
}

bool ReadTexBytes(const StaticTexSource& s, std::vector<uint8_t>& out)
{
    if (!s.bytes.empty()) { out = s.bytes; return true; }
    if (s.file.empty()) return false;
    out = vfs::ReadAssetAbs(s.file.wstring());
    if (out.empty())
    {
        std::ifstream f(s.file, std::ios::binary);
        out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    return !out.empty();
}

// LoadFromFile の emitMesh の材質部分と同じ規則（テクスチャの探し方・AO・自己発光・係数・透明）
void ExtractMaterialCpu(const aiScene* scene, const aiMaterial* aiMat, const std::filesystem::path& filePath,
                        const ModelImportOptions& importOpts, StaticMaterialCpu& m)
{
    const std::filesystem::path parentDir = filePath.parent_path();
    m.name = aiMat->GetName().C_Str();
    m.albedo = FindTextureSource(scene, aiMat, aiTextureType_DIFFUSE, parentDir, /*allowStarIndex=*/true);
    m.normal = FindTextureSource(scene, aiMat, aiTextureType_NORMALS, parentDir, false);
    if (m.normal.Empty()) m.normal = FindTextureSource(scene, aiMat, aiTextureType_HEIGHT, parentDir, false);
    m.metalRough = FindTextureSource(scene, aiMat, aiTextureType_METALNESS, parentDir, false);
    if (m.metalRough.Empty()) m.metalRough = FindTextureSource(scene, aiMat, aiTextureType_DIFFUSE_ROUGHNESS, parentDir, false);
    bool specularAsOrm = false;
    if (importOpts.specularIsORM && m.metalRough.Empty())
    {
        m.metalRough = FindTextureSource(scene, aiMat, aiTextureType_SPECULAR, parentDir, false);
        specularAsOrm = !m.metalRough.Empty();
    }

    // マテリアル AO（glTF occlusionTexture）。(a) MR と同じ画像 → R をそのまま / (b) 別画像 → R へ詰めた ORM を作る
    if (aiMat->GetTextureCount(aiTextureType_LIGHTMAP) > 0)
    {
        const OcclusionInfo oi = ReadOcclusionInfo(aiMat, filePath);
        if (oi.has && oi.sharedWithMR && !m.metalRough.Empty())
        {
            m.occlusionInMR = true;
            m.aoStrength = oi.strength;
        }
        else if (oi.has)
        {
            const StaticTexSource occ = FindTextureSource(scene, aiMat, aiTextureType_LIGHTMAP, parentDir, false);
            const bool hasMr = oi.hasMr && !m.metalRough.Empty();
            std::vector<uint8_t> aoBytes, mrBytes, ormPng;
            std::string err;
            const bool aoOk = ReadTexBytes(occ, aoBytes);
            const bool mrOk = hasMr && ReadTexBytes(m.metalRough, mrBytes);
            if (aoOk && (!hasMr || mrOk)
                && TextureLoader::ComposeOrmPng(mrOk ? mrBytes.data() : nullptr, mrBytes.size(), aoBytes.data(), aoBytes.size(), ormPng, err))
            {
                m.metalRough = StaticTexSource{};
                m.metalRough.bytes = std::move(ormPng);
                m.metalRough.ext = "png";
                m.occlusionInMR = true;
                m.aoStrength = oi.strength;
            }
        }
    }

    // 自己発光（LoadFromFile と同じ: 色が黒でテクスチャも無いなら強度 0）
    m.emissive = FindTextureSource(scene, aiMat, aiTextureType_EMISSIVE, parentDir, false);
    {
        aiColor3D ec(0.0f, 0.0f, 0.0f);
        const bool hasColor = (aiMat->Get(AI_MATKEY_COLOR_EMISSIVE, ec) == AI_SUCCESS);
        float strength = 1.0f;
        aiMat->Get(AI_MATKEY_EMISSIVE_INTENSITY, strength);
        if (hasColor && (ec.r > 0.0f || ec.g > 0.0f || ec.b > 0.0f)) { m.emissiveColor[0] = ec.r; m.emissiveColor[1] = ec.g; m.emissiveColor[2] = ec.b; }
        else if (!m.emissive.Empty()) { m.emissiveColor[0] = m.emissiveColor[1] = m.emissiveColor[2] = 1.0f; }
        const bool authored = !m.emissive.Empty() || m.emissiveColor[0] > 0.0f || m.emissiveColor[1] > 0.0f || m.emissiveColor[2] > 0.0f;
        m.emissiveIntensity = authored ? (std::max)(strength, 0.0f) : 0.0f;
    }

    float metallic = 0.0f, roughness = 0.5f;
    aiMat->Get(AI_MATKEY_METALLIC_FACTOR, metallic);
    aiMat->Get(AI_MATKEY_ROUGHNESS_FACTOR, roughness);
    if (specularAsOrm) { metallic = 1.0f; roughness = 1.0f; }
    m.metallic = metallic;
    m.roughness = roughness;

    // 透明（glTF alphaMode / alphaCutoff / baseColorFactor.a、FBX/OBJ の opacity < 1 は BLEND）
    {
        aiString alphaMode;
        if (aiMat->Get(AI_MATKEY_GLTF_ALPHAMODE, alphaMode) == AI_SUCCESS)
        {
            const std::string am = alphaMode.C_Str();
            m.alphaMode = (am == "MASK") ? AlphaMode::Mask : (am == "BLEND") ? AlphaMode::Blend : AlphaMode::Opaque;
        }
        float cutoff = 0.5f;
        if (aiMat->Get(AI_MATKEY_GLTF_ALPHACUTOFF, cutoff) == AI_SUCCESS) m.alphaCutoff = cutoff;
        float alpha = 1.0f;
        aiColor4D baseColor;
        if (aiMat->Get(AI_MATKEY_BASE_COLOR, baseColor) == AI_SUCCESS) alpha = baseColor.a;
        else { float op = 1.0f; if (aiMat->Get(AI_MATKEY_OPACITY, op) == AI_SUCCESS) alpha = op; }
        m.baseColorAlpha = std::clamp(alpha, 0.0f, 1.0f);
        if (m.alphaMode == AlphaMode::Opaque && m.baseColorAlpha < 0.999f && alphaMode.length == 0) m.alphaMode = AlphaMode::Blend;
    }
    int twoSided = 0;
    if (aiMat->Get(AI_MATKEY_TWOSIDED, twoSided) == AI_SUCCESS) m.doubleSided = (twoSided != 0);
}
} // namespace

bool ModelLoader::ExtractStaticForVg(const std::filesystem::path& filePath, StaticModelCpu& out, std::string* err, bool countOnly)
{
    out = StaticModelCpu{};
    auto fail = [&](std::string msg) { if (err) *err = std::move(msg); return false; };
    if (IsVgeoPath(filePath)) return fail(".vgeo はそのまま VG で描けるので cook しない");

    const ModelImportOptions importOpts = ModelImportOptions::LoadFor(filePath);
    const unsigned int fullFlags = LoadFlags(importOpts);
    const unsigned int flags = fullFlags & ~static_cast<unsigned int>(aiProcess_CalcTangentSpace | aiProcess_JoinIdenticalVertices
                                                                      | aiProcess_LimitBoneWeights | aiProcess_PopulateArmatureData);
    Assimp::Importer importer;
    importer.SetIOHandler(new VfsIOSystem());
    const aiScene* scene = modelcache::TryLoadScene(importer, filePath, fullFlags);   // LoadFromFile の解析キャッシュ（同じ頂点）
    if (!scene) scene = importer.ReadFile(filePath.string(), flags);
    if (!scene || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || !scene->mRootNode)
        return fail(std::string("Assimp で読めません: ") + importer.GetErrorString());

    out.hasSkin = SceneHasBones(scene);
    out.hasAnimation = scene->mNumAnimations > 0;

    // 焼き込み行列（LoadFromFile の静的モデル経路と同じ: ノードの既定変換を親から順に掛ける）
    std::unique_ptr<NodeGraph> nodeGraph = BuildNodeGraph(scene);
    std::vector<DirectX::XMMATRIX> bake;
    if (nodeGraph)
    {
        const u32 n = nodeGraph->GetNodeCount();
        bake.resize(n, DirectX::XMMatrixIdentity());
        for (u32 i = 0; i < n; ++i)
        {
            const SceneNode& sn = nodeGraph->GetNode(i);
            const DirectX::XMMATRIX local = DirectX::XMLoadFloat4x4(&sn.localDefault);
            bake[i] = (sn.parentIndex >= 0) ? local * bake[static_cast<u32>(sn.parentIndex)] : local;
        }
    }
    struct Ref { unsigned int meshIdx; i32 node; };
    std::vector<Ref> refs;
    if (nodeGraph)
    {
        for (u32 n = 0; n < nodeGraph->GetNodeCount(); ++n)
            for (u32 mi : nodeGraph->GetNode(n).meshIndices)
                if (mi < scene->mNumMeshes) refs.push_back({mi, static_cast<i32>(n)});
        std::vector<bool> referenced(scene->mNumMeshes, false);
        for (const Ref& r : refs) referenced[r.meshIdx] = true;
        for (unsigned i = 0; i < scene->mNumMeshes; ++i) if (!referenced[i]) refs.push_back({i, -1});
    }
    else
        for (unsigned i = 0; i < scene->mNumMeshes; ++i) refs.push_back({i, -1});

    // 拡張シェーディング（LoadFromFile と同じ: glTF / GLB だけ。JSON が正、無ければ Assimp のキー）
    const std::string lowerExt = LowerExtOf(filePath);
    const bool isGltfFile = (lowerExt == "gltf" || lowerExt == "glb");
    const std::vector<GltfShadingEntry> gltfShading = isGltfFile ? LoadGltfShadingEntries(filePath) : std::vector<GltfShadingEntry>{};

    // 材質: aiMaterial 番号 → 出力の材質番号（使われている物だけ・初出順）
    std::unordered_map<unsigned int, u32> matMap;
    std::vector<std::vector<u32>> matIdx;        // 出力材質ごとのインデックス（あとで連結して sections にする）
    auto matFor = [&](unsigned int aiIdx) -> u32
    {
        auto it = matMap.find(aiIdx);
        if (it != matMap.end()) return it->second;
        StaticMaterialCpu m;
        if (aiIdx < scene->mNumMaterials)
        {
            ExtractMaterialCpu(scene, scene->mMaterials[aiIdx], filePath, importOpts, m);
            if (isGltfFile)
            {
                ShadingExt sh;
                bool has = false;
                if (aiIdx < gltfShading.size() && gltfShading[aiIdx].any) { sh = gltfShading[aiIdx].shading; has = true; }
                else if (gltfShading.empty())                              has = ReadAssimpShading(scene->mMaterials[aiIdx], sh);
                if (has && !sh.IsDefault()) m.shading = sh;
            }
        }
        else m.name = "default";
        const u32 k = static_cast<u32>(out.materials.size());
        out.materials.push_back(std::move(m));
        matIdx.emplace_back();
        matMap.emplace(aiIdx, k);
        return k;
    };

    for (const Ref& r : refs)
    {
        const aiMesh* am = scene->mMeshes[r.meshIdx];
        u64 tris = 0;
        for (unsigned f = 0; f < am->mNumFaces; ++f) if (am->mFaces[f].mNumIndices == 3) ++tris;
        if (tris == 0 || am->mNumVertices == 0) continue;
        out.triangles += tris;
        const u32 mk = matFor(am->mMaterialIndex);
        if (countOnly) continue;
        if (am->mColors[0] && !out.hasVertexColor)
            for (unsigned v = 0; v < am->mNumVertices; ++v)
            {
                const aiColor4D& c = am->mColors[0][v];
                if (c.r < 0.999f || c.g < 0.999f || c.b < 0.999f || c.a < 0.999f) { out.hasVertexColor = true; break; }
            }

        const i32 nodeIdx = (r.node >= 0) ? r.node : (nodeGraph ? nodeGraph->FindNodeForMesh(r.meshIdx) : -1);
        const bool doBake = nodeIdx >= 0 && static_cast<size_t>(nodeIdx) < bake.size();
        const DirectX::XMMATRIX M = doBake ? bake[static_cast<u32>(nodeIdx)] : DirectX::XMMatrixIdentity();
        const bool mirrored = doBake && DirectX::XMVectorGetX(DirectX::XMMatrixDeterminant(M)) < 0.0f;
        if (mirrored) ++out.mirroredNodes;

        // UV 変換（LoadFromFile と同じく DIFFUSE の 0 番）
        float usx = 1.0f, usy = 1.0f, uox = 0.0f, uoy = 0.0f;
        if (am->mMaterialIndex < scene->mNumMaterials)
        {
            aiUVTransform uvt;
            if (scene->mMaterials[am->mMaterialIndex]->Get(AI_MATKEY_UVTRANSFORM(aiTextureType_DIFFUSE, 0), uvt) == AI_SUCCESS)
            { usx = uvt.mScaling.x; usy = uvt.mScaling.y; uox = uvt.mTranslation.x; uoy = uvt.mTranslation.y; }
        }

        const u64 base = out.positions.size() / 3;
        if (base + am->mNumVertices > 0xFFFFFFFFull) return fail("頂点が 2^32 個を超えます");
        out.positions.reserve(out.positions.size() + static_cast<size_t>(am->mNumVertices) * 3);
        out.normals.reserve(out.normals.size() + static_cast<size_t>(am->mNumVertices) * 3);
        out.uvs.reserve(out.uvs.size() + static_cast<size_t>(am->mNumVertices) * 2);
        for (unsigned v = 0; v < am->mNumVertices; ++v)
        {
            DirectX::XMFLOAT3 p(am->mVertices[v].x, am->mVertices[v].y, am->mVertices[v].z);
            DirectX::XMFLOAT3 n(0.0f, 0.0f, 0.0f);
            if (am->mNormals) n = DirectX::XMFLOAT3(am->mNormals[v].x, am->mNormals[v].y, am->mNormals[v].z);
            if (doBake)
            {
                DirectX::XMStoreFloat3(&p, DirectX::XMVector3TransformCoord(DirectX::XMLoadFloat3(&p), M));
                DirectX::XMStoreFloat3(&n, DirectX::XMVector3Normalize(DirectX::XMVector3TransformNormal(DirectX::XMLoadFloat3(&n), M)));
            }
            out.positions.insert(out.positions.end(), {p.x, p.y, p.z});
            out.normals.insert(out.normals.end(), {n.x, n.y, n.z});
            float u = 0.0f, w = 0.0f;
            if (am->mTextureCoords[0]) { u = am->mTextureCoords[0][v].x; w = am->mTextureCoords[0][v].y; }
            out.uvs.insert(out.uvs.end(), {u * usx + uox, w * usy + uoy});
        }
        std::vector<u32>& dst = matIdx[mk];
        dst.reserve(dst.size() + static_cast<size_t>(tris) * 3);
        for (unsigned f = 0; f < am->mNumFaces; ++f)
        {
            const aiFace& face = am->mFaces[f];
            if (face.mNumIndices != 3) continue;
            const u32 a = static_cast<u32>(base) + face.mIndices[0];
            const u32 b = static_cast<u32>(base) + face.mIndices[1];
            const u32 c = static_cast<u32>(base) + face.mIndices[2];
            if (mirrored) dst.insert(dst.end(), {a, c, b});
            else          dst.insert(dst.end(), {a, b, c});
        }
    }
    if (out.triangles == 0) return fail("三角形がありません");
    if (countOnly) return true;

    // 材質ごとのインデックスを連結して sections にする（VGSRC と同じく先頭から隙間なく覆う）
    size_t total = 0;
    for (const auto& v : matIdx) total += v.size();
    out.indices.reserve(total);
    for (u32 k = 0; k < static_cast<u32>(matIdx.size()); ++k)
    {
        if (matIdx[k].empty()) continue;
        StaticModelCpu::Section s;
        s.material = k;
        s.firstIndex = static_cast<u32>(out.indices.size());
        s.indexCount = static_cast<u32>(matIdx[k].size());
        out.indices.insert(out.indices.end(), matIdx[k].begin(), matIdx[k].end());
        std::vector<u32>().swap(matIdx[k]);
        out.sections.push_back(s);
    }
    return true;
}

} // namespace dx12e
