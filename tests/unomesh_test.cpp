// UnoMeshTests — .unomesh（クック済みモデル）と Assimp 経由の ModelData が一致すること（GPU が要る。窓は出さない）。
//   使い方: UnoMeshTests [<モデルファイル or フォルダ>...]   引数なしなら tests/data のモデル全部（スキンありの FBX を含む）。
//   比べるもの: メッシュ数・名前・頂点（Mesh::Initialize 後の頂点キャッシュをバイトで）・インデックス・LOD の本数と各 LOD の本数・AABB・
//     材質の値とテクスチャ（同じ ResourceManager のキャッシュを引くので Texture* の一致で見る）・スケルトン（全ボーン）・
//     アニメのクリップ（全キー）・ノードグラフ・ノードアニメ。
#include "scene/CookModel.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "animation/AnimationClip.h"
#include "animation/NodeAnimationClip.h"
#include "animation/NodeGraph.h"
#include "animation/Skeleton.h"
#include "renderer/Material.h"
#include "renderer/Mesh.h"

using namespace dx12e;
namespace fs = std::filesystem;

static int g_checks = 0, g_failures = 0;
#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            std::printf("FAIL %s:%d: %s -- ", __FILE__, __LINE__, #cond);      \
            std::printf("" __VA_ARGS__);                                       \
            std::printf("\n");                                                 \
        }                                                                      \
    } while (0)

template <class T>
static bool Same(const T& a, const T& b) { return std::memcmp(&a, &b, sizeof(T)) == 0; }

template <class K>
static bool SameKeys(const std::vector<Keyframe<K>>& a, const std::vector<Keyframe<K>>& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].time != b[i].time || !Same(a[i].value, b[i].value)) return false;
    return true;
}

static void Compare(ModelData& a, ModelData& b, const std::string& name)
{
    CHECK(a.meshes.size() == b.meshes.size(), "%s: メッシュ数 %zu / %zu", name.c_str(), a.meshes.size(), b.meshes.size());
    if (a.meshes.size() != b.meshes.size()) return;
    CHECK(a.materials.size() == b.materials.size());
    for (size_t i = 0; i < a.meshes.size(); ++i)
    {
        Mesh& ma = *a.meshes[i]; Mesh& mb = *b.meshes[i];
        CHECK(ma.GetName() == mb.GetName() && ma.GetMaterialName() == mb.GetMaterialName(), "%s[%zu]: 名前", name.c_str(), i);
        auto& va = ma.MutableVertices(); auto& vb = mb.MutableVertices();
        CHECK(va.size() == vb.size() && (va.empty() || std::memcmp(va.data(), vb.data(), va.size() * sizeof(Vertex)) == 0), "%s[%zu]: 頂点が違う", name.c_str(), i);
        CHECK(ma.GetIndices() == mb.GetIndices(), "%s[%zu]: インデックスが違う", name.c_str(), i);
        CHECK(ma.GetLodCount() == mb.GetLodCount(), "%s[%zu]: LOD 数", name.c_str(), i);
        for (u32 l = 0; l < ma.GetLodCount() && l < mb.GetLodCount(); ++l)
            CHECK(ma.GetIndexCountLod(l) == mb.GetIndexCountLod(l), "%s[%zu]: LOD%u の本数", name.c_str(), i, l);
        CHECK(Same(ma.GetAABBMin(), mb.GetAABBMin()) && Same(ma.GetAABBMax(), mb.GetAABBMax()), "%s[%zu]: AABB", name.c_str(), i);
        CHECK(ma.GetPositions().size() == mb.GetPositions().size());

        const Material& xa = *a.materials[i]; const Material& xb = *b.materials[i];
        CHECK(xa.albedoTexture == xb.albedoTexture && xa.normalMapTexture == xb.normalMapTexture
              && xa.metalRoughnessTexture == xb.metalRoughnessTexture && xa.emissiveTexture == xb.emissiveTexture, "%s[%zu]: テクスチャ", name.c_str(), i);
        CHECK(xa.defaultMetallic == xb.defaultMetallic && xa.defaultRoughness == xb.defaultRoughness, "%s[%zu]: metallic/roughness", name.c_str(), i);
        CHECK(xa.occlusionInMR == xb.occlusionInMR && xa.aoStrength == xb.aoStrength, "%s[%zu]: AO", name.c_str(), i);
        CHECK(Same(xa.emissiveColor, xb.emissiveColor) && xa.emissiveIntensity == xb.emissiveIntensity, "%s[%zu]: emissive", name.c_str(), i);
        CHECK(xa.alphaMode == xb.alphaMode && xa.alphaCutoff == xb.alphaCutoff && xa.baseColorAlpha == xb.baseColorAlpha, "%s[%zu]: alpha", name.c_str(), i);
        CHECK(xa.shading == xb.shading, "%s[%zu]: shading", name.c_str(), i);
        // 材質 SRV ブロックの共有の形（同じ aiMaterial のメッシュが同じブロックを使う）
        for (size_t j = 0; j < i; ++j)
            CHECK((a.materials[j]->srvBlockIndex == xa.srvBlockIndex) == (b.materials[j]->srvBlockIndex == xb.srvBlockIndex), "%s: SRV ブロックの共有", name.c_str());
    }
    CHECK(static_cast<bool>(a.skeleton) == static_cast<bool>(b.skeleton), "%s: スケルトンの有無", name.c_str());
    if (a.skeleton && b.skeleton)
    {
        CHECK(a.skeleton->GetBoneCount() == b.skeleton->GetBoneCount());
        for (u32 i = 0; i < a.skeleton->GetBoneCount() && i < b.skeleton->GetBoneCount(); ++i)
        {
            const BoneNode& x = a.skeleton->GetBone(i); const BoneNode& y = b.skeleton->GetBone(i);
            CHECK(x.name == y.name && x.parentIndex == y.parentIndex && Same(x.inverseBindPose, y.inverseBindPose)
                  && Same(x.localBindPose, y.localBindPose) && Same(x.preTransform, y.preTransform) && x.hasPreTransform == y.hasPreTransform
                  && Same(x.bindT, y.bindT) && Same(x.bindR, y.bindR) && Same(x.bindS, y.bindS) && x.bindDecomposed == y.bindDecomposed,
                  "%s: ボーン %u", name.c_str(), i);
        }
    }
    CHECK(a.animClips.size() == b.animClips.size(), "%s: クリップ数", name.c_str());
    for (size_t c = 0; c < a.animClips.size() && c < b.animClips.size(); ++c)
    {
        const AnimationClip& x = *a.animClips[c]; const AnimationClip& y = *b.animClips[c];
        CHECK(x.GetName() == y.GetName() && x.GetDuration() == y.GetDuration() && x.GetTicksPerSecond() == y.GetTicksPerSecond() && x.GetTrackCount() == y.GetTrackCount(), "%s: クリップ %zu", name.c_str(), c);
        for (u32 t = 0; t < x.GetTrackCount() && t < y.GetTrackCount(); ++t)
        {
            const BoneTrack& p = x.GetTrack(t); const BoneTrack& q = y.GetTrack(t);
            CHECK(p.boneIndex == q.boneIndex && SameKeys(p.positionKeys, q.positionKeys) && SameKeys(p.rotationKeys, q.rotationKeys) && SameKeys(p.scaleKeys, q.scaleKeys), "%s: クリップ %zu トラック %u", name.c_str(), c, t);
        }
    }
    CHECK(static_cast<bool>(a.nodeGraph) == static_cast<bool>(b.nodeGraph), "%s: ノードグラフの有無", name.c_str());
    if (a.nodeGraph && b.nodeGraph)
    {
        CHECK(a.nodeGraph->GetNodeCount() == b.nodeGraph->GetNodeCount());
        for (u32 i = 0; i < a.nodeGraph->GetNodeCount() && i < b.nodeGraph->GetNodeCount(); ++i)
        {
            const SceneNode& x = a.nodeGraph->GetNode(i); const SceneNode& y = b.nodeGraph->GetNode(i);
            CHECK(x.name == y.name && x.parentIndex == y.parentIndex && Same(x.localDefault, y.localDefault)
                  && Same(x.inverseDefaultGlobal, y.inverseDefaultGlobal) && x.meshIndices == y.meshIndices, "%s: ノード %u", name.c_str(), i);
        }
    }
    CHECK(a.nodeAnimClips.size() == b.nodeAnimClips.size(), "%s: ノードアニメ数", name.c_str());
    for (size_t c = 0; c < a.nodeAnimClips.size() && c < b.nodeAnimClips.size(); ++c)
    {
        const NodeAnimationClip& x = *a.nodeAnimClips[c]; const NodeAnimationClip& y = *b.nodeAnimClips[c];
        CHECK(x.GetName() == y.GetName() && x.GetDuration() == y.GetDuration() && x.GetTicksPerSecond() == y.GetTicksPerSecond() && x.GetTrackCount() == y.GetTrackCount(), "%s: ノードアニメ %zu", name.c_str(), c);
        for (u32 t = 0; t < x.GetTrackCount() && t < y.GetTrackCount(); ++t)
        {
            const NodeTrack& p = x.GetTrack(t); const NodeTrack& q = y.GetTrack(t);
            CHECK(p.nodeIndex == q.nodeIndex && SameKeys(p.positionKeys, q.positionKeys) && SameKeys(p.rotationKeys, q.rotationKeys) && SameKeys(p.scaleKeys, q.scaleKeys), "%s: ノードアニメ %zu トラック %u", name.c_str(), c, t);
        }
    }
    CHECK(a.vgMaterialOfMesh == b.vgMaterialOfMesh);
}

static bool IsModelFile(const fs::path& p)
{
    std::string e = p.extension().string();
    for (char& c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return e == ".glb" || e == ".gltf" || e == ".fbx" || e == ".obj" || e == ".dae";
}

// GPU を使わない確認: 参照の検証と、巨大な個数の拒否
static void TestDecodeHardening()
{
    cook::CookedModel m;
    m.sourceName = "t";
    cook::CookedMesh me;
    me.name = "m";
    Vertex v{};
    me.vertices.assign(3, v);
    me.indices = {0, 1, 2};
    m.meshes.push_back(me);
    m.materials.resize(1);
    m.hasSkeleton = true;
    m.bones.resize(2);
    m.bones[0].parentIndex = -1;
    m.bones[1].parentIndex = 0;
    m.hasNodeGraph = true;
    m.nodes.resize(2);
    m.nodes[1].parentIndex = 0;
    m.nodes[1].meshIndices = {0};
    std::string err;
    const std::string good = cook::EncodeCookedModel(m);
    cook::CookedModel back;
    CHECK(cook::DecodeCookedModel(good.data(), good.size(), back, err), "正しいモデルが拒否された: %s", err.c_str());

    auto rejects = [&](const char* what, auto mutate) {
        cook::CookedModel x = m;
        mutate(x);
        const std::string b = cook::EncodeCookedModel(x);
        cook::CookedModel y;
        std::string e;
        CHECK(!cook::DecodeCookedModel(b.data(), b.size(), y, e), "%s を受け付けた", what);
    };
    rejects("ボーンの親が後ろ", [](cook::CookedModel& x) { x.bones[0].parentIndex = 1; });
    rejects("ボーンの親が範囲外", [](cook::CookedModel& x) { x.bones[1].parentIndex = 7; });
    rejects("ノードの親が範囲外", [](cook::CookedModel& x) { x.nodes[1].parentIndex = 5; });
    rejects("ノードのメッシュ番号が範囲外", [](cook::CookedModel& x) { x.nodes[1].meshIndices = {3}; });
    rejects("仮想ジオメトリの材質表の長さ違い", [](cook::CookedModel& x) { x.vgMaterialOfMesh = {0, 0, 0}; });
    rejects("透明モードが範囲外", [](cook::CookedModel& x) { x.materials[0].alphaMode = 9; });
    rejects("インデックスが頂点数以上", [](cook::CookedModel& x) { x.meshes[0].indices = {0, 1, 9}; });
    rejects("頂点のボーン番号が範囲外", [](cook::CookedModel& x) { x.meshes[0].vertices[0].boneIndices.x = 2; });
    {
        cook::CookedClip c;
        c.targets = {5};
        c.tracks.resize(1);
        rejects("アニメの対象ボーンが範囲外", [&](cook::CookedModel& x) { x.animClips.push_back(c); });
    }
    // どの 4 バイトを巨大な個数に書き換えても、落ちず・巨大確保せず（= 速やかに）拒否 / 受理のどちらかで返る
    for (size_t off = 0; off + 4 <= good.size(); off += 1)
    {
        std::string b = good;
        const uint32_t big = 0xFFFFFF00u;
        std::memcpy(&b[off], &big, 4);
        cook::CookedModel y;
        std::string e;
        cook::DecodeCookedModel(b.data(), b.size(), y, e);
    }
}

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestDecodeHardening();
    std::vector<fs::path> models;
    auto addPath = [&](const fs::path& p) {
        std::error_code ec;
        if (fs::is_directory(p, ec))
        {
            for (fs::recursive_directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec))
                if (it->is_regular_file() && IsModelFile(it->path())) models.push_back(it->path());
        }
        else if (fs::exists(p, ec)) models.push_back(p);
    };
    if (argc <= 1) addPath(DX12E_TEST_DATA_DIR);
    for (int i = 1; i < argc; ++i) addPath(argv[i]);

    cook::ModelCookSession session;
    if (!session.Ok()) { std::printf("SKIP: GPU デバイスを作れません（%s）\n", session.Error().c_str()); return 0; }

    size_t skinned = 0;
    for (const fs::path& m : models)
    {
        const std::string name = m.filename().string();
        const cook::CookResult r = session.Cook(m.string());
        CHECK(r.ok, "%s: クック失敗 %s", name.c_str(), r.errors.empty() ? "" : r.errors[0].c_str());
        if (!r.ok) continue;
        CHECK(cook::IsUnomesh(r.bytes), "%s: UNOM ではない", name.c_str());
        // CPU 側の往復
        cook::CookedModel cm;
        std::string err;
        CHECK(cook::DecodeCookedModel(r.bytes.data(), r.bytes.size(), cm, err), "%s: 復号 %s", name.c_str(), err.c_str());
        CHECK(cook::EncodeCookedModel(cm) == r.bytes, "%s: 符号化 → 復号 → 符号化で変わった", name.c_str());
        // 途中で切れたものは落ちずに失敗する
        for (size_t n = 0; n < r.bytes.size(); n += (r.bytes.size() / 64 + 1))
        {
            cook::CookedModel t; std::string e;
            CHECK(!cook::DecodeCookedModel(r.bytes.data(), n, t, e), "%s: 切れた入力 (%zu B) を受け付けた", name.c_str(), n);
        }
        // Assimp 経由 vs .unomesh 経由
        ModelData a = session.LoadViaAssimp(m);
        std::string lerr;
        ModelData b = session.LoadViaUnomesh(r.bytes, m, &lerr);
        CHECK(!b.meshes.empty() && lerr.empty(), "%s: .unomesh から読めない %s", name.c_str(), lerr.c_str());
        Compare(a, b, name);
        if (a.skeleton) ++skinned;
        std::printf("%-36s meshes=%zu bones=%u clips=%zu nodes=%u  unomesh %zu B\n", name.c_str(), a.meshes.size(),
                    a.skeleton ? a.skeleton->GetBoneCount() : 0u, a.animClips.size() + a.nodeAnimClips.size(),
                    a.nodeGraph ? a.nodeGraph->GetNodeCount() : 0u, r.bytes.size());
    }
    CHECK(argc > 1 || skinned > 0, "スキンありのモデルが 1 つも無い（tests/data/cube1m_skinned.fbx を期待）");
    std::printf("UNOMESH models=%zu skinned=%zu checks=%d failures=%d\n", models.size(), skinned, g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
