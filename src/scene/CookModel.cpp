#include "scene/CookModel.h"

#include <cmath>
#include <fstream>
#include <type_traits>
#include <unordered_map>

#include <Windows.h>

#include <directx/d3d12.h>
#include <wrl/client.h>

#include "core/Logger.h"
#include "core/Window.h"
#include "graphics/DeferredRelease.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/Texture.h"
#include "renderer/Material.h"
#include "renderer/Mesh.h"
#include "resource/ResourceManager.h"
#include "resource/TextureLoader.h"
#include "animation/AnimationClip.h"
#include "animation/NodeAnimationClip.h"
#include "animation/NodeGraph.h"
#include "animation/Skeleton.h"

namespace dx12e::cook
{

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

static_assert(std::is_trivially_copyable_v<Vertex>, "Vertex は生のバイト列で保存する");
static_assert(std::is_trivially_copyable_v<ShadingExt>, "ShadingExt は生のバイト列で保存する");
// どちらも float だけで隙間が無い（隙間があると書き出すバイト列が実行ごとに変わりうる）。変えるなら kMaterialLayoutVersion / kUnomeshVersion を上げる
static_assert(sizeof(Vertex) == 96, "Vertex の並びが変わった: .unomesh の版を上げること");
static_assert(sizeof(ShadingExt) == 13 * sizeof(float), "ShadingExt の並びが変わった: kMaterialLayoutVersion を上げること");

namespace
{
std::string ToUtf8(const fs::path& p)
{
    const auto u = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}
fs::path FromUtf8(const std::string& s)
{
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

struct BW
{
    std::string s;
    void Raw(const void* p, size_t n) { s.append(static_cast<const char*>(p), n); }
    template <class T> void Pod(const T& v) { Raw(&v, sizeof(T)); }
    void U32(uint32_t v) { Pod(v); }
    void Str(const std::string& v) { U32(static_cast<uint32_t>(v.size())); Raw(v.data(), v.size()); }
    template <class T> void Vec(const std::vector<T>& v) { U32(static_cast<uint32_t>(v.size())); if (!v.empty()) Raw(v.data(), v.size() * sizeof(T)); }
};

struct BR
{
    const char* p; const char* end; bool ok = true;
    bool Raw(void* dst, size_t n) { if (!ok || static_cast<size_t>(end - p) < n) { ok = false; return false; } std::memcpy(dst, p, n); p += n; return true; }
    // 個数 n の要素列が、残りのバイト数に収まるか（1 要素あたり最低 minElem バイトを使う）。resize の前に必ず通す
    //   （入力の大きさを超える巨大な確保を、壊れた / 悪意のあるファイルに起こさせない）
    bool CountOk(uint64_t n, size_t minElem) { if (!ok || n > static_cast<uint64_t>(end - p) / minElem) { ok = false; return false; } return true; }
    template <class T> T Pod() { T v{}; Raw(&v, sizeof(T)); return v; }
    uint32_t U32() { return Pod<uint32_t>(); }
    std::string Str()
    {
        const uint32_t n = U32();
        if (!ok || static_cast<size_t>(end - p) < n) { ok = false; return {}; }
        std::string r(p, n); p += n; return r;
    }
    template <class T> void Vec(std::vector<T>& v)
    {
        const uint32_t n = U32();
        if (!ok || n > (static_cast<size_t>(end - p) / sizeof(T))) { ok = false; return; }
        v.resize(n);
        if (n) { std::memcpy(v.data(), p, static_cast<size_t>(n) * sizeof(T)); p += static_cast<size_t>(n) * sizeof(T); }
    }
};

void PutClip(BW& w, const CookedClip& c)
{
    w.Str(c.name); w.Pod(c.duration); w.Pod(c.ticksPerSecond);
    w.U32(static_cast<uint32_t>(c.tracks.size()));
    for (size_t i = 0; i < c.tracks.size(); ++i)
    {
        w.U32(c.targets[i]);
        const CookedKeys& k = c.tracks[i];
        w.Vec(k.posT); w.Vec(k.pos); w.Vec(k.rotT); w.Vec(k.rot); w.Vec(k.scaT); w.Vec(k.sca);
    }
}
bool GetClip(BR& r, CookedClip& c)
{
    c.name = r.Str(); c.duration = r.Pod<float>(); c.ticksPerSecond = r.Pod<float>();
    const uint32_t n = r.U32();
    if (!r.ok || !r.CountOk(n, 28)) return false;   // トラック 1 本 = 添字 4 + 6 本の配列の長さ 24 以上
    c.targets.resize(n); c.tracks.resize(n);
    for (uint32_t i = 0; i < n; ++i)
    {
        c.targets[i] = r.U32();
        CookedKeys& k = c.tracks[i];
        r.Vec(k.posT); r.Vec(k.pos); r.Vec(k.rotT); r.Vec(k.rot); r.Vec(k.scaT); r.Vec(k.sca);
        if (!r.ok || k.pos.size() != k.posT.size() * 3 || k.rot.size() != k.rotT.size() * 4 || k.sca.size() != k.scaT.size() * 3) return false;
    }
    return r.ok;
}

template <class KeyT, size_t N>
void PackKeys(const std::vector<Keyframe<KeyT>>& keys, std::vector<float>& t, std::vector<float>& v)
{
    t.reserve(keys.size()); v.reserve(keys.size() * N);
    for (const auto& k : keys)
    {
        t.push_back(k.time);
        const float* f = reinterpret_cast<const float*>(&k.value);
        for (size_t i = 0; i < N; ++i) v.push_back(f[i]);
    }
}
template <class KeyT, size_t N>
void UnpackKeys(const std::vector<float>& t, const std::vector<float>& v, std::vector<Keyframe<KeyT>>& keys)
{
    keys.resize(t.size());
    for (size_t i = 0; i < t.size(); ++i)
    {
        keys[i].time = t[i];
        float* f = reinterpret_cast<float*>(&keys[i].value);
        for (size_t j = 0; j < N; ++j) f[j] = v[i * N + j];
    }
}
} // namespace

// ===================== 符号化 / 復号 =====================
std::string EncodeCookedModel(const CookedModel& m)
{
    BW w;
    w.Raw("UNOM", 4);
    const uint16_t ver = kUnomeshVersion, minr = kUnomeshMinReader;
    w.Pod(ver); w.Pod(minr);
    w.Str(m.sourceName);
    // 生のバイト列で持つ構造体の大きさと材質の並びの版（食い違う .unomesh は読まずに「再クック」を促す）。どちらも隙間（パディング）の無い float だけの構造体
    w.U32(static_cast<uint32_t>(sizeof(Vertex)));
    w.U32(static_cast<uint32_t>(sizeof(ShadingExt)));
    w.U32(kMaterialLayoutVersion);

    w.U32(static_cast<uint32_t>(m.textures.size()));
    for (const CookedTexRef& t : m.textures)
    {
        w.Pod<uint8_t>(t.embedded ? 1 : 0); w.Pod<uint8_t>(t.srgb ? 1 : 0); w.Pod<int32_t>(t.usage);
        w.Str(t.path); w.Str(t.keySuffix); w.Str(t.hint); w.Vec(t.bytes);
    }
    w.U32(static_cast<uint32_t>(m.meshes.size()));
    for (size_t i = 0; i < m.meshes.size(); ++i)
    {
        const CookedMesh& me = m.meshes[i];
        w.Str(me.name); w.Str(me.materialName); w.Vec(me.vertices); w.Vec(me.indices);
        const CookedMaterial& ma = m.materials[i];
        for (int k = 0; k < 4; ++k) w.Pod(ma.tex[k]);
        w.Pod(ma.defaultMetallic); w.Pod(ma.defaultRoughness);
        w.Pod<uint8_t>(ma.occlusionInMR ? 1 : 0); w.Pod(ma.aoStrength);
        for (int k = 0; k < 3; ++k) w.Pod(ma.emissiveColor[k]);
        w.Pod(ma.emissiveIntensity); w.Pod(ma.alphaMode); w.Pod(ma.alphaCutoff); w.Pod(ma.baseColorAlpha);
        w.Pod(ma.shading); w.Pod(ma.aiMaterialIndex);
    }
    w.Pod<uint8_t>(m.hasSkeleton ? 1 : 0);
    w.U32(static_cast<uint32_t>(m.bones.size()));
    for (const CookedBone& b : m.bones)
    {
        w.Str(b.name); w.Pod(b.parentIndex);
        w.Raw(b.inverseBindPose, 64); w.Raw(b.localBindPose, 64); w.Raw(b.preTransform, 64);
        w.Pod<uint8_t>(b.hasPreTransform ? 1 : 0);
    }
    w.U32(static_cast<uint32_t>(m.animClips.size()));
    for (const CookedClip& c : m.animClips) PutClip(w, c);
    w.Pod<uint8_t>(m.hasNodeGraph ? 1 : 0);
    w.U32(static_cast<uint32_t>(m.nodes.size()));
    for (const CookedNode& n : m.nodes)
    {
        w.Str(n.name); w.Pod(n.parentIndex); w.Raw(n.localDefault, 64); w.Raw(n.inverseDefaultGlobal, 64); w.Vec(n.meshIndices);
    }
    w.U32(static_cast<uint32_t>(m.nodeAnimClips.size()));
    for (const CookedClip& c : m.nodeAnimClips) PutClip(w, c);
    w.Vec(m.vgMaterialOfMesh);
    return std::move(w.s);
}

bool DecodeCookedModel(const char* data, size_t n, CookedModel& m, std::string& err)
{
    if (!IsUnomesh(data, n)) { err = "UNOM ではありません"; return false; }
    BR r{data + 4, data + n};
    const uint16_t ver = r.Pod<uint16_t>(), minr = r.Pod<uint16_t>();
    if (minr > kUnomeshVersion) { err = ".unomesh の版が新しすぎます。エンジンを更新してください"; return false; }
    if (ver < kUnomeshMinReader) { err = ".unomesh の形式が古すぎます。再クック（ゲームのビルド）してください"; return false; }
    m.sourceName = r.Str();
    if (r.U32() != sizeof(Vertex)) { err = ".unomesh の頂点の大きさが合いません。再クックしてください"; return false; }
    if (r.U32() != sizeof(ShadingExt) || r.U32() != kMaterialLayoutVersion) { err = ".unomesh の材質の形式が合いません。再クックしてください"; return false; }

    const uint32_t nt = r.U32();
    if (!r.ok || !r.CountOk(nt, 22)) { err = ".unomesh が壊れています（テクスチャ表）"; return false; }
    m.textures.resize(nt);
    for (CookedTexRef& t : m.textures)
    {
        t.embedded = r.Pod<uint8_t>() != 0; t.srgb = r.Pod<uint8_t>() != 0; t.usage = r.Pod<int32_t>();
        t.path = r.Str(); t.keySuffix = r.Str(); t.hint = r.Str(); r.Vec(t.bytes);
    }
    const uint32_t nm = r.U32();
    if (!r.ok || !r.CountOk(nm, 64)) { err = ".unomesh が壊れています（メッシュ数）"; return false; }
    m.meshes.resize(nm); m.materials.resize(nm);
    for (uint32_t i = 0; i < nm; ++i)
    {
        CookedMesh& me = m.meshes[i];
        me.name = r.Str(); me.materialName = r.Str(); r.Vec(me.vertices); r.Vec(me.indices);
        CookedMaterial& ma = m.materials[i];
        for (int k = 0; k < 4; ++k) ma.tex[k] = r.Pod<int32_t>();
        ma.defaultMetallic = r.Pod<float>(); ma.defaultRoughness = r.Pod<float>();
        ma.occlusionInMR = r.Pod<uint8_t>() != 0; ma.aoStrength = r.Pod<float>();
        for (int k = 0; k < 3; ++k) ma.emissiveColor[k] = r.Pod<float>();
        ma.emissiveIntensity = r.Pod<float>(); ma.alphaMode = r.Pod<uint32_t>(); ma.alphaCutoff = r.Pod<float>(); ma.baseColorAlpha = r.Pod<float>();
        ma.shading = r.Pod<ShadingExt>(); ma.aiMaterialIndex = r.Pod<uint32_t>();
        if (!r.ok) break;
        for (int k = 0; k < 4; ++k) if (ma.tex[k] < -1 || ma.tex[k] >= static_cast<int32_t>(nt)) { err = ".unomesh が壊れています（テクスチャの参照）"; return false; }
        for (uint32_t idx : me.indices) if (idx >= me.vertices.size()) { err = ".unomesh が壊れています（インデックス）"; return false; }
    }
    m.hasSkeleton = r.Pod<uint8_t>() != 0;
    const uint32_t nb = r.U32();
    if (!r.ok || !r.CountOk(nb, 200)) { err = ".unomesh が壊れています（ボーン）"; return false; }
    m.bones.resize(nb);
    for (CookedBone& b : m.bones)
    {
        b.name = r.Str(); b.parentIndex = r.Pod<int32_t>();
        r.Raw(b.inverseBindPose, 64); r.Raw(b.localBindPose, 64); r.Raw(b.preTransform, 64);
        b.hasPreTransform = r.Pod<uint8_t>() != 0;
    }
    const uint32_t nc = r.U32();
    if (!r.ok || !r.CountOk(nc, 16)) { err = ".unomesh が壊れています（クリップ）"; return false; }
    m.animClips.resize(nc);
    for (CookedClip& c : m.animClips) if (!GetClip(r, c)) { err = ".unomesh が壊れています（アニメ）"; return false; }
    m.hasNodeGraph = r.Pod<uint8_t>() != 0;
    const uint32_t nn = r.U32();
    if (!r.ok || !r.CountOk(nn, 140)) { err = ".unomesh が壊れています（ノード）"; return false; }
    m.nodes.resize(nn);
    for (CookedNode& nd : m.nodes)
    {
        nd.name = r.Str(); nd.parentIndex = r.Pod<int32_t>(); r.Raw(nd.localDefault, 64); r.Raw(nd.inverseDefaultGlobal, 64); r.Vec(nd.meshIndices);
    }
    const uint32_t nnc = r.U32();
    if (!r.ok || !r.CountOk(nnc, 16)) { err = ".unomesh が壊れています（ノードアニメ）"; return false; }
    m.nodeAnimClips.resize(nnc);
    for (CookedClip& c : m.nodeAnimClips) if (!GetClip(r, c)) { err = ".unomesh が壊れています（ノードアニメ）"; return false; }
    r.Vec(m.vgMaterialOfMesh);
    if (!r.ok) { err = ".unomesh が壊れています（途中で切れています）"; return false; }
    if (r.p != r.end) { err = ".unomesh が壊れています（末尾に余分なバイトがあります）"; return false; }
    return ValidateCookedModel(m, err);
}

// 参照（添字）の検証。読み込み側（Skeleton / NodeGraph / Animator / Mesh）は添字を信用して配列を引くので、範囲外を通さない。
bool ValidateCookedModel(const CookedModel& m, std::string& err)
{
    auto bad = [&](const char* what) { err = std::string(".unomesh が壊れています（") + what + "）"; return false; };
    if (m.materials.size() != m.meshes.size()) return bad("材質の数");
    if (!m.vgMaterialOfMesh.empty() && m.vgMaterialOfMesh.size() != m.meshes.size()) return bad("仮想ジオメトリの材質表");
    const size_t boneCount = m.bones.size(), nodeCount = m.nodes.size();
    if (!m.hasSkeleton && boneCount != 0) return bad("スケルトンの有無");
    if (!m.hasNodeGraph && nodeCount != 0) return bad("ノードグラフの有無");
    for (size_t i = 0; i < m.meshes.size(); ++i)
    {
        if (m.materials[i].alphaMode > 2) return bad("材質の透明モード");
        for (int32_t t : m.materials[i].tex)
            if (t < -1 || t >= static_cast<int32_t>(m.textures.size())) return bad("材質のテクスチャ番号");
        const CookedMesh& me = m.meshes[i];
        for (uint32_t idx : me.indices) if (idx >= me.vertices.size()) return bad("インデックス");
        if (boneCount > 0)
            for (const Vertex& v : me.vertices)
                if (v.boneIndices.x >= boneCount || v.boneIndices.y >= boneCount || v.boneIndices.z >= boneCount || v.boneIndices.w >= boneCount)
                    return bad("頂点のボーン番号");
    }
    for (size_t i = 0; i < boneCount; ++i)
        if (m.bones[i].parentIndex < -1 || m.bones[i].parentIndex >= static_cast<int32_t>(i)) return bad("ボーンの親（親は自分より前）");
    for (size_t i = 0; i < nodeCount; ++i)
    {
        const CookedNode& n = m.nodes[i];
        if (n.parentIndex < -1 || n.parentIndex >= static_cast<int32_t>(i)) return bad("ノードの親（親は自分より前）");
        for (uint32_t mi : n.meshIndices) if (mi >= m.meshes.size()) return bad("ノードのメッシュ番号");
    }
    for (const CookedClip& c : m.animClips)
        for (uint32_t t : c.targets) if (t >= boneCount) return bad("アニメのボーン番号");
    for (const CookedClip& c : m.nodeAnimClips)
        for (uint32_t t : c.targets) if (t >= nodeCount) return bad("ノードアニメのノード番号");
    return true;
}

// ===================== 記録 → CPU の形 =====================
namespace
{
CookedClip CaptureBoneClip(const AnimationClip& c)
{
    CookedClip o;
    o.name = c.GetName(); o.duration = c.GetDuration(); o.ticksPerSecond = c.GetTicksPerSecond();
    for (u32 i = 0; i < c.GetTrackCount(); ++i)
    {
        const BoneTrack& t = c.GetTrack(i);
        o.targets.push_back(t.boneIndex);
        CookedKeys k;
        PackKeys<DirectX::XMFLOAT3, 3>(t.positionKeys, k.posT, k.pos);
        PackKeys<DirectX::XMFLOAT4, 4>(t.rotationKeys, k.rotT, k.rot);
        PackKeys<DirectX::XMFLOAT3, 3>(t.scaleKeys, k.scaT, k.sca);
        o.tracks.push_back(std::move(k));
    }
    return o;
}
CookedClip CaptureNodeClip(const NodeAnimationClip& c)
{
    CookedClip o;
    o.name = c.GetName(); o.duration = c.GetDuration(); o.ticksPerSecond = c.GetTicksPerSecond();
    for (u32 i = 0; i < c.GetTrackCount(); ++i)
    {
        const NodeTrack& t = c.GetTrack(i);
        o.targets.push_back(t.nodeIndex);
        CookedKeys k;
        PackKeys<DirectX::XMFLOAT3, 3>(t.positionKeys, k.posT, k.pos);
        PackKeys<DirectX::XMFLOAT4, 4>(t.rotationKeys, k.rotT, k.rot);
        PackKeys<DirectX::XMFLOAT3, 3>(t.scaleKeys, k.scaT, k.sca);
        o.tracks.push_back(std::move(k));
    }
    return o;
}
} // namespace

bool CaptureCookedModel(const ModelData& model, const ModelCookSink& sink, const fs::path& modelPath, CookedModel& out, std::string& err)
{
    out = CookedModel{};
    out.sourceName = ToUtf8(modelPath.filename());
    if (sink.meshes.size() != model.meshes.size() || model.materials.size() != model.meshes.size())
    {
        err = "記録したメッシュ数と読み込んだメッシュ数が合いません";
        return false;
    }
    const std::string modelStr = modelPath.string();
    const fs::path modelDir = modelPath.parent_path();

    std::unordered_map<const void*, int32_t> texIndex;
    auto texFor = [&](const Texture* t) -> int32_t {
        if (!t) return -1;
        auto it = texIndex.find(t);
        if (it != texIndex.end()) return it->second;
        for (const ModelCookSink::TexNote& n : sink.textures)
        {
            if (n.texture != t) continue;
            CookedTexRef r;
            r.embedded = n.embedded; r.srgb = n.srgb; r.usage = n.usage;
            if (n.embedded)
            {
                if (n.key.compare(0, modelStr.size(), modelStr) != 0) { err = "埋め込みテクスチャの鍵がモデルのパスで始まりません: " + n.key; return -2; }
                r.keySuffix = n.key.substr(modelStr.size());
                r.hint = n.hint; r.bytes = n.bytes;
            }
            else
            {
                std::error_code ec;
                fs::path rel = fs::relative(fs::path(n.path), modelDir, ec);
                r.path = ToUtf8((ec || rel.empty()) ? fs::path(n.path) : rel);
            }
            const int32_t idx = static_cast<int32_t>(out.textures.size());
            out.textures.push_back(std::move(r));
            texIndex[t] = idx;
            return idx;
        }
        err = "テクスチャの出どころを記録できていません";
        return -2;
    };

    for (size_t i = 0; i < model.meshes.size(); ++i)
    {
        const Mesh& me = *model.meshes[i];
        const Material& ma = *model.materials[i];
        CookedMesh cm;
        cm.name = me.GetName(); cm.materialName = me.GetMaterialName();
        cm.vertices = sink.meshes[i].vertices; cm.indices = sink.meshes[i].indices;
        out.meshes.push_back(std::move(cm));
        CookedMaterial c;
        const Texture* slots[4] = {ma.albedoTexture, ma.normalMapTexture, ma.metalRoughnessTexture, ma.emissiveTexture};
        for (int k = 0; k < 4; ++k) { c.tex[k] = texFor(slots[k]); if (c.tex[k] == -2) return false; }
        c.defaultMetallic = ma.defaultMetallic; c.defaultRoughness = ma.defaultRoughness;
        c.occlusionInMR = ma.occlusionInMR; c.aoStrength = ma.aoStrength;
        c.emissiveColor[0] = ma.emissiveColor.x; c.emissiveColor[1] = ma.emissiveColor.y; c.emissiveColor[2] = ma.emissiveColor.z;
        c.emissiveIntensity = ma.emissiveIntensity;
        c.alphaMode = static_cast<uint32_t>(ma.alphaMode); c.alphaCutoff = ma.alphaCutoff; c.baseColorAlpha = ma.baseColorAlpha;
        c.shading = ma.shading; c.aiMaterialIndex = sink.meshes[i].aiMaterialIndex;
        out.materials.push_back(c);
    }
    if (model.skeleton)
    {
        out.hasSkeleton = true;
        for (const BoneNode& b : model.skeleton->GetBones())
        {
            CookedBone cb;
            cb.name = b.name; cb.parentIndex = b.parentIndex;
            std::memcpy(cb.inverseBindPose, &b.inverseBindPose, 64);
            std::memcpy(cb.localBindPose, &b.localBindPose, 64);
            std::memcpy(cb.preTransform, &b.preTransform, 64);
            cb.hasPreTransform = b.hasPreTransform;
            out.bones.push_back(std::move(cb));
        }
    }
    for (const auto& c : model.animClips)
    {
        if (!c->GetEvents().empty()) { err = "アニメイベントを持つクリップはクックできません（イベントは .animfsm から実行時に流し込む）"; return false; }
        out.animClips.push_back(CaptureBoneClip(*c));
    }
    if (model.nodeGraph)
    {
        out.hasNodeGraph = true;
        for (const SceneNode& n : model.nodeGraph->GetNodes())
        {
            CookedNode cn;
            cn.name = n.name; cn.parentIndex = n.parentIndex;
            std::memcpy(cn.localDefault, &n.localDefault, 64);
            std::memcpy(cn.inverseDefaultGlobal, &n.inverseDefaultGlobal, 64);
            cn.meshIndices = n.meshIndices;
            out.nodes.push_back(std::move(cn));
        }
    }
    for (const auto& c : model.nodeAnimClips) out.nodeAnimClips.push_back(CaptureNodeClip(*c));
    out.vgMaterialOfMesh = model.vgMaterialOfMesh;
    return true;
}

// ===================== 実行側: .unomesh → ModelData =====================
ModelData LoadCookedModel(const std::string& bytes, GraphicsDevice& device, ID3D12GraphicsCommandList* cmdList,
                          const fs::path& modelPath, ResourceManager& rm, std::string* err)
{
    CookedModel cm;
    std::string e;
    if (!DecodeCookedModel(bytes.data(), bytes.size(), cm, e))
    {
        if (err) *err = e;
        return {};
    }
    const std::string modelStr = modelPath.string();
    const fs::path modelDir = modelPath.parent_path();

    std::vector<Texture*> textures(cm.textures.size(), nullptr);
    std::vector<bool> loaded(cm.textures.size(), false);
    auto texAt = [&](int32_t i) -> Texture* {
        if (i < 0) return nullptr;
        if (!loaded[static_cast<size_t>(i)])
        {
            loaded[static_cast<size_t>(i)] = true;
            const CookedTexRef& t = cm.textures[static_cast<size_t>(i)];
            const TextureUsage usage = static_cast<TextureUsage>(t.usage);
            if (t.embedded)
                textures[static_cast<size_t>(i)] = rm.GetOrLoadEmbeddedTexture(modelStr + t.keySuffix, t.bytes.data(), t.bytes.size(),
                                                                                t.hint.c_str(), cmdList, t.srgb, usage);
            else
            {
                fs::path p = FromUtf8(t.path);
                if (p.is_relative()) p = (modelDir / p).lexically_normal();
                textures[static_cast<size_t>(i)] = rm.GetOrLoadTexture(p.wstring(), cmdList, t.srgb, usage);
            }
        }
        return textures[static_cast<size_t>(i)];
    };

    ModelData result;
    struct BlockRollback
    {
        DescriptorHeap* heap; std::unordered_map<unsigned int, u32>& blocks; bool committed = false;
        ~BlockRollback() { if (committed || !heap) return; for (const auto& [mi, start] : blocks) heap->FreeBlock(start, kMaterialSrvBlockSize); }
    };
    std::unordered_map<unsigned int, u32> blocks;
    BlockRollback rollback{rm.GetSrvHeap(), blocks};

    for (size_t i = 0; i < cm.meshes.size(); ++i)
    {
        const CookedMesh& me = cm.meshes[i];
        const CookedMaterial& ma = cm.materials[i];
        auto mesh = std::make_unique<Mesh>();
        mesh->Initialize(device, me.vertices, me.indices, cmdList);

        auto material = std::make_unique<Material>();
        material->albedoTexture = texAt(ma.tex[0]);
        material->normalMapTexture = texAt(ma.tex[1]);
        material->metalRoughnessTexture = texAt(ma.tex[2]);
        material->emissiveTexture = texAt(ma.tex[3]);
        material->defaultMetallic = ma.defaultMetallic; material->defaultRoughness = ma.defaultRoughness;
        material->occlusionInMR = ma.occlusionInMR; material->aoStrength = ma.aoStrength;
        material->emissiveColor = {ma.emissiveColor[0], ma.emissiveColor[1], ma.emissiveColor[2]};
        material->emissiveIntensity = ma.emissiveIntensity;
        material->alphaMode = static_cast<AlphaMode>(ma.alphaMode);
        material->alphaCutoff = ma.alphaCutoff; material->baseColorAlpha = ma.baseColorAlpha;
        material->shading = ma.shading;

        // 材質 SRV ブロック（ModelLoader と同じ: 同じ aiMaterial のメッシュで共有。5 連続 = albedo / normal / MR / emissive / height(黒)）
        {
            auto* srvHeap = rm.GetSrvHeap();
            auto* dev = rm.GetDevice();
            Texture* albedo = material->albedoTexture ? material->albedoTexture : rm.GetDefaultWhiteTexture();
            Texture* normal = material->normalMapTexture ? material->normalMapTexture : rm.GetDefaultNormalTexture();
            Texture* mr = material->metalRoughnessTexture ? material->metalRoughnessTexture : rm.GetDefaultMetalRoughnessTexture();
            Texture* emis = material->emissiveTexture ? material->emissiveTexture : rm.GetDefaultBlackTexture();
            u32 blockStart;
            const auto shared = blocks.find(ma.aiMaterialIndex);
            if (shared != blocks.end()) blockStart = shared->second;
            else
            {
                blockStart = srvHeap->AllocateBlock(kMaterialSrvBlockSize);
                blocks.emplace(ma.aiMaterialIndex, blockStart);
                albedo->CreateSRV(*dev, srvHeap->GetCpuHandle(blockStart));
                normal->CreateSRV(*dev, srvHeap->GetCpuHandle(blockStart + 1));
                mr->CreateSRV(*dev, srvHeap->GetCpuHandle(blockStart + 2));
                emis->CreateSRV(*dev, srvHeap->GetCpuHandle(blockStart + 3));
                rm.GetDefaultBlackTexture()->CreateSRV(*dev, srvHeap->GetCpuHandle(blockStart + kMaterialHeightSrvOffset));
            }
            material->srvBlockIndex = blockStart;
        }
        mesh->SetMaterial(material.get());
        mesh->SetName(me.name);
        mesh->SetMaterialName(me.materialName);
        result.meshes.push_back(std::move(mesh));
        result.materials.push_back(std::move(material));
    }
    rollback.committed = true;

    if (cm.hasSkeleton)
    {
        auto sk = std::make_unique<Skeleton>();
        for (const CookedBone& b : cm.bones)
        {
            BoneNode bn;
            bn.name = b.name; bn.parentIndex = b.parentIndex;
            std::memcpy(&bn.inverseBindPose, b.inverseBindPose, 64);
            std::memcpy(&bn.localBindPose, b.localBindPose, 64);
            std::memcpy(&bn.preTransform, b.preTransform, 64);
            bn.hasPreTransform = b.hasPreTransform;
            sk->AddBone(std::move(bn));
        }
        result.skeleton = std::move(sk);
    }
    for (const CookedClip& c : cm.animClips)
    {
        auto clip = std::make_unique<AnimationClip>();
        clip->SetName(c.name); clip->SetDuration(c.duration); clip->SetTicksPerSecond(c.ticksPerSecond);
        for (size_t i = 0; i < c.tracks.size(); ++i)
        {
            BoneTrack t;
            t.boneIndex = c.targets[i];
            UnpackKeys<DirectX::XMFLOAT3, 3>(c.tracks[i].posT, c.tracks[i].pos, t.positionKeys);
            UnpackKeys<DirectX::XMFLOAT4, 4>(c.tracks[i].rotT, c.tracks[i].rot, t.rotationKeys);
            UnpackKeys<DirectX::XMFLOAT3, 3>(c.tracks[i].scaT, c.tracks[i].sca, t.scaleKeys);
            clip->AddTrack(std::move(t));
        }
        result.animClips.push_back(std::move(clip));
    }
    if (cm.hasNodeGraph)
    {
        auto g = std::make_unique<NodeGraph>();
        for (const CookedNode& n : cm.nodes)
        {
            SceneNode sn;
            sn.name = n.name; sn.parentIndex = n.parentIndex;
            std::memcpy(&sn.localDefault, n.localDefault, 64);
            std::memcpy(&sn.inverseDefaultGlobal, n.inverseDefaultGlobal, 64);
            sn.meshIndices = n.meshIndices;
            g->AddNode(std::move(sn));
        }
        result.nodeGraph = std::move(g);
    }
    for (const CookedClip& c : cm.nodeAnimClips)
    {
        auto clip = std::make_unique<NodeAnimationClip>();
        clip->SetName(c.name); clip->SetDuration(c.duration); clip->SetTicksPerSecond(c.ticksPerSecond);
        for (size_t i = 0; i < c.tracks.size(); ++i)
        {
            NodeTrack t;
            t.nodeIndex = c.targets[i];
            UnpackKeys<DirectX::XMFLOAT3, 3>(c.tracks[i].posT, c.tracks[i].pos, t.positionKeys);
            UnpackKeys<DirectX::XMFLOAT4, 4>(c.tracks[i].rotT, c.tracks[i].rot, t.rotationKeys);
            UnpackKeys<DirectX::XMFLOAT3, 3>(c.tracks[i].scaT, c.tracks[i].sca, t.scaleKeys);
            clip->AddTrack(std::move(t));
        }
        result.nodeAnimClips.push_back(std::move(clip));
    }
    result.vgMaterialOfMesh = cm.vgMaterialOfMesh;
    return result;
}

// ===================== クックの作業場 =====================
struct ModelCookSession::Impl
{
    // 先頭に置く(最後に壊れる)。このスレッドの解放を即時にする（メインの DeferredRelease キューへ積まない）。DeferredRelease.h 参照。
    DeferredRelease::ScopedImmediate immediateRelease;
    std::string error;
    bool ok = false;
    std::unique_ptr<Window> window;
    std::unique_ptr<GraphicsDevice> dev;
    ComPtr<ID3D12CommandQueue> q;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    HANDLE ev = nullptr;
    UINT64 fv = 0;
    std::unique_ptr<DescriptorHeap> srvHeap;
    std::unique_ptr<ResourceManager> rm;

    void Submit()
    {
        list->Close();
        ID3D12CommandList* l[] = {list.Get()};
        q->ExecuteCommandLists(1, l);
        ++fv;
        q->Signal(fence.Get(), fv);
        if (fence->GetCompletedValue() < fv) { fence->SetEventOnCompletion(fv, ev); WaitForSingleObject(ev, INFINITE); }
        alloc->Reset();
        list->Reset(alloc.Get(), nullptr);
    }
};

ModelCookSession::ModelCookSession() : m_(std::make_unique<Impl>())
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    try
    {
        m_->window = std::make_unique<Window>();   // 窓は作るだけ（表示しない）
        m_->dev = std::make_unique<GraphicsDevice>();
        m_->dev->Initialize(*m_->window);
        ID3D12Device* d = m_->dev->GetDevice();
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(d->CreateCommandQueue(&qd, IID_PPV_ARGS(&m_->q))) ||
            FAILED(d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_->alloc))) ||
            FAILED(d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_->alloc.Get(), nullptr, IID_PPV_ARGS(&m_->list))) ||
            FAILED(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_->fence))))
        {
            m_->error = "コマンドキューを作れません";
            return;
        }
        m_->ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        m_->srvHeap = std::make_unique<DescriptorHeap>();
        m_->srvHeap->Initialize(*m_->dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 65536, true);
        m_->rm = std::make_unique<ResourceManager>();
        m_->rm->Initialize(m_->dev.get(), m_->srvHeap.get(), m_->list.Get());
        m_->Submit();
        m_->rm->FinishUploads();
        m_->ok = true;
    }
    catch (const std::exception& e) { m_->error = e.what(); }
    catch (...) { m_->error = "GPU デバイスを作れません"; }
}

ModelCookSession::~ModelCookSession()
{
    if (m_ && m_->ok) { m_->Submit(); }
    if (m_ && m_->ev) CloseHandle(m_->ev);
}

bool ModelCookSession::Ok() const { return m_->ok; }
const std::string& ModelCookSession::Error() const { return m_->error; }
void ModelCookSession::Flush() { if (m_->ok) { m_->Submit(); m_->rm->FinishUploads(); } }

ModelData ModelCookSession::LoadViaAssimp(const fs::path& modelPath)
{
    ModelData d = ModelLoader::LoadFromFile(*m_->dev, m_->list.Get(), modelPath, *m_->rm);
    Flush();
    return d;
}

ModelData ModelCookSession::LoadViaUnomesh(const std::string& bytes, const fs::path& modelPath, std::string* err)
{
    ModelData d = LoadCookedModel(bytes, *m_->dev, m_->list.Get(), modelPath, *m_->rm, err);
    Flush();
    return d;
}

CookResult ModelCookSession::Cook(const std::string& absModelPath)
{
    CookResult r;
    if (!m_->ok) { r.errors.push_back("GPU セッションがありません: " + m_->error); return r; }
    ModelCookSink sink;
    // thread_local のフックは例外で抜けても必ず外す（外し忘れると次のモデルの読み込みが前の sink へ書き込む）
    struct SinkGuard { SinkGuard(ModelCookSink* s) { ModelLoader::SetCookSink(s); } ~SinkGuard() { ModelLoader::SetCookSink(nullptr); } };
    ModelData d;
    try
    {
        SinkGuard guard(&sink);
        d = ModelLoader::LoadFromFile(*m_->dev, m_->list.Get(), fs::path(absModelPath), *m_->rm);
    }
    catch (const std::exception& e)
    {
        Flush();   // 途中までの GPU 記録を流して、次のモデルへ持ち越さない
        r.errors.push_back(std::string("読み込みに失敗: ") + e.what());
        return r;
    }
    Flush();
    if (d.meshes.empty()) { r.errors.push_back("モデルを読めませんでした（メッシュが 0 個）"); return r; }
    CookedModel cm;
    std::string err;
    if (!CaptureCookedModel(d, sink, fs::path(absModelPath), cm, err)) { r.errors.push_back(err); return r; }
    r.bytes = EncodeCookedModel(cm);
    r.ok = true;
    return r;
}

} // namespace dx12e::cook
