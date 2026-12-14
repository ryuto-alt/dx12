#include "resource/ResourceManager.h"

#include "core/Assert.h"
#include "core/Logger.h"
#include "core/LoadProfile.h"
#include "core/SceneSwitchProfile.h"   // シーン切替の計測（キャッシュの当たり外れと、重いアセットの記録）
#include "core/PathResolver.h"
#include "core/vfs/Vfs.h"
#include "graphics/Texture.h"
#include "graphics/UploadRing.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/GraphicsDevice.h"
#include "resource/TextureLoader.h"
#include "resource/ModelLoader.h"
#include "resource/VgAutoCook.h"
#include "renderer/Mesh.h"
#include "renderer/Material.h"

#include <Windows.h>
#include <objbase.h>   // CoInitializeEx（Prepare ジョブのワーカー）

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>

namespace dx12e
{

namespace
{
// サブメッシュに描画順の安定キーを振る（Mesh::SetStableKey の説明を参照）。
// (キャッシュキー = 正規化したパス, サブメッシュ番号) の FNV-1a。キャッシュキーは
// 1 ファイル 1 件なので、同じキーの Mesh が同時に 2 個生きることは無い（読み直しは旧実体を捨てる）。
// ★0 は「鍵なし」の予約値なので避ける。
void StampMeshStableKeys(CachedModel& model, const std::string& cacheKey)
{
    u64 base = 1469598103934665603ull;
    for (unsigned char c : cacheKey) { base ^= c; base *= 1099511628211ull; }
    for (size_t i = 0; i < model.meshes.size(); ++i)
    {
        if (!model.meshes[i]) continue;
        u64 k = base;
        k ^= static_cast<u64>(i) + 1; k *= 1099511628211ull;
        model.meshes[i]->SetStableKey(k ? k : 1ull);
    }
}
} // namespace

void ResourceManager::Initialize(GraphicsDevice* device, DescriptorHeap* srvHeap,
                                  ID3D12GraphicsCommandList* cmdList)
{
    DX_ASSERT(device != nullptr, "device must not be null");
    DX_ASSERT(srvHeap != nullptr, "srvHeap must not be null");

    m_device  = device;
    m_srvHeap = srvHeap;

    // 1x1 白テクスチャ（テクスチャ無しメッシュ用のデフォルト）
    {
        u32 white = 0xFFFFFFFF;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = 1;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        desc.SampleDesc = {1, 0};
        desc.Flags = D3D12_RESOURCE_FLAG_NONE;

        D3D12_SUBRESOURCE_DATA subData{};
        subData.pData = &white;
        subData.RowPitch = 4;
        subData.SlicePitch = 4;

        m_defaultWhite = std::make_unique<Texture>();
        m_defaultWhite->Initialize(*device, cmdList, desc, &subData, 1);

        u32 srvIdx = m_srvHeap->AllocateIndex();
        m_defaultWhite->SetSrvIndex(srvIdx);
        m_defaultWhite->CreateSRV(*device, m_srvHeap->GetCpuHandle(srvIdx));

        Logger::Info("Default white texture created (srvIndex={})", srvIdx);
    }

    // 1x1 デフォルト Normal テクスチャ (128,128,255,255 = flat normal pointing up)
    {
        u32 normalColor = 0xFFFF8080; // RGBA: R=128, G=128, B=255, A=255
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = 1; desc.Height = 1; desc.DepthOrArraySize = 1; desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; // linear (not sRGB)
        desc.SampleDesc = {1, 0};

        D3D12_SUBRESOURCE_DATA subData{};
        subData.pData = &normalColor; subData.RowPitch = 4; subData.SlicePitch = 4;

        m_defaultNormal = std::make_unique<Texture>();
        m_defaultNormal->Initialize(*device, cmdList, desc, &subData, 1);
        u32 nIdx = m_srvHeap->AllocateIndex();
        m_defaultNormal->SetSrvIndex(nIdx);
        m_defaultNormal->CreateSRV(*device, m_srvHeap->GetCpuHandle(nIdx));
    }

    // 1x1 デフォルト MetalRoughness テクスチャ (0,128,0,255 = metallic=0, roughness=0.5)
    {
        u32 mrColor = 0xFF008000; // RGBA: R=0, G=128, B=0, A=255
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = 1; desc.Height = 1; desc.DepthOrArraySize = 1; desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; // linear
        desc.SampleDesc = {1, 0};

        D3D12_SUBRESOURCE_DATA subData{};
        subData.pData = &mrColor; subData.RowPitch = 4; subData.SlicePitch = 4;

        m_defaultMetalRoughness = std::make_unique<Texture>();
        m_defaultMetalRoughness->Initialize(*device, cmdList, desc, &subData, 1);
        u32 mIdx = m_srvHeap->AllocateIndex();
        m_defaultMetalRoughness->SetSrvIndex(mIdx);
        m_defaultMetalRoughness->CreateSRV(*device, m_srvHeap->GetCpuHandle(mIdx));
    }

    // 1x1 デフォルト黒テクスチャ (0,0,0,255) — 自己発光(emissive)の既定。
    // ★材質 SRV ブロックの 4 枚目は「必ず有効なディスクリプタで埋める」必要がある
    //   (ルートシグネチャのテーブルが 4 枚を宣言しているため)。黒を貼っておけば、
    //   万一 pbrFlags のビットが立ったままサンプルされても加算値は 0＝絵は変わらない。
    {
        u32 black = 0xFF000000;   // RGBA: 0,0,0,255
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = 1; desc.Height = 1; desc.DepthOrArraySize = 1; desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;   // emissive は sRGB 扱い(albedo と同じ)
        desc.SampleDesc = {1, 0};

        D3D12_SUBRESOURCE_DATA subData{};
        subData.pData = &black; subData.RowPitch = 4; subData.SlicePitch = 4;

        m_defaultBlack = std::make_unique<Texture>();
        m_defaultBlack->Initialize(*device, cmdList, desc, &subData, 1);
        u32 bIdx = m_srvHeap->AllocateIndex();
        m_defaultBlack->SetSrvIndex(bIdx);
        m_defaultBlack->CreateSRV(*device, m_srvHeap->GetCpuHandle(bIdx));
    }
    // 既定の材質 SRV ブロック。単独テクスチャの SRV をテーブル先頭に張ると、+1..+4 に隣の
    // 無関係なディスクリプタ（StructuredBuffer 等）が読まれてデバッグレイヤーが毎フレーム報告する。
    m_defaultMaterialBlock = m_srvHeap->AllocateBlock(kMaterialSrvBlockSize);
    m_defaultWhite->CreateSRV(*device, m_srvHeap->GetCpuHandle(m_defaultMaterialBlock));
    m_defaultNormal->CreateSRV(*device, m_srvHeap->GetCpuHandle(m_defaultMaterialBlock + 1));
    m_defaultMetalRoughness->CreateSRV(*device, m_srvHeap->GetCpuHandle(m_defaultMaterialBlock + 2));
    m_defaultBlack->CreateSRV(*device, m_srvHeap->GetCpuHandle(m_defaultMaterialBlock + 3));
    m_defaultBlack->CreateSRV(*device, m_srvHeap->GetCpuHandle(m_defaultMaterialBlock + kMaterialHeightSrvOffset));
    m_uploadsPending = true;  // 既定テクスチャのアップロードを初回フレームで確定させる
}

namespace
{
// テクスチャキャッシュのキー。パスだけだと、同じ画像を別の色空間/用途で要求しても
// 先に読まれた方が返ってしまう（法線マップが sRGB 版になる等）。
// ディスク上の更新時刻。取れなければ 0（= 常に「変わった」扱いにはせず force 待ちにする）。
int64_t FileStamp(const std::string& path)
{
    if (path.empty()) return 0;
    std::error_code ec;
    const auto t = std::filesystem::last_write_time(std::filesystem::path(path), ec);
    if (ec) return 0;
    return static_cast<int64_t>(t.time_since_epoch().count());
}

// テクスチャ 1 枚をディスク(VFS 優先)から読む。★初回ロードと dx12_reload_assets の
// 再読込は必ずこの 1 本を通すこと。VFS 経路(LoadFromMemory)と生ファイル経路
// (LoadFromFile)は **BC 圧縮キャッシュのキーの作り方が違う**（前者は元バイト列の
// ハッシュ、後者は パス+サイズ+更新時刻）。経路を分けると、同じ画像に対して
// .texcache が 2 系統でき、再読込のたびに BC7 圧縮をやり直す羽目になる（実際に踏んだ）。
// CPU の部分だけ（ワーカーから呼べる。D3D12 に触れない）。LoadTextureFromDisk の前半。
std::shared_ptr<TextureLoader::PreparedTexture> PrepareTextureFromDisk(const std::wstring& filePath,
                                                                       bool srgb, TextureUsage usage, u32 maxDimension)
{
    // 拡張子から formatHint を決定 (.dds → "dds"、それ以外 → "")
    const auto dotPos = filePath.rfind(L'.');
    const std::string formatHint =
        (dotPos != std::wstring::npos &&
         (filePath.substr(dotPos) == L".dds" || filePath.substr(dotPos) == L".DDS"))
        ? "dds" : "";

    std::vector<uint8_t> bytes;
    {
        loadprof::ScopedLoadTimer lt(loadprof::Slot::TexFileRead);
        bytes = vfs::ReadAssetAbs(filePath);
    }
    if (!bytes.empty())
    {
        auto prepared = TextureLoader::PrepareFromMemory(
            bytes.data(), bytes.size(), formatHint.c_str(), srgb, usage,
            /*cacheKey=*/PathResolver::WideToUtf8(filePath), maxDimension);
        if (prepared) return prepared;
    }
    // VFS が空（ディスクモード / マウント前 / ファイル不在）なら元のファイル読み込みへ
    return TextureLoader::PrepareFromFile(filePath, srgb, usage, maxDimension);
}

std::unique_ptr<Texture> LoadTextureFromDisk(GraphicsDevice& device,
                                             ID3D12GraphicsCommandList* cmdList,
                                             const std::wstring& filePath,
                                             bool srgb, TextureUsage usage, u32 maxDimension)
{
    auto prepared = PrepareTextureFromDisk(filePath, srgb, usage, maxDimension);
    if (!prepared) return nullptr;
    return TextureLoader::CommitPrepared(device, cmdList, *prepared);
}

// ワーカースレッドの COM 初期化（WIC が要求する）。スレッドごとに 1 回。
struct WorkerCom
{
    HRESULT hr;
    WorkerCom() : hr(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~WorkerCom() { if (SUCCEEDED(hr)) CoUninitialize(); }
};

std::wstring MakeTextureCacheKey(const std::wstring& path, bool srgb, TextureUsage usage,
                                 uint32_t maxDim)
{
    return path + (srgb ? L"|s1|u" : L"|s0|u") + std::to_wstring(static_cast<int>(usage))
                + L"|m" + std::to_wstring(maxDim);
}
}

Texture* ResourceManager::GetOrLoadTexture(
    const std::wstring& filePath,
    ID3D12GraphicsCommandList* cmdList,
    bool srgb,
    TextureUsage usage,
    u32 maxDimension)
{
    // ★キーはパスだけではいけない。srgb / usage は「後から効かせる設定」ではなく
    //   テクスチャの実体（SRV フォーマット・BC 圧縮形式・ミップのフィルタ）を変える
    //   （TextureLoader.cpp の SelectViewFormat / SelectCompressedFormat / EnsureMipChain）。
    //   パス単独キーだと、シーン先読み（ApplicationScene.cpp の WarmSceneAssetRef は
    //   srgb=true 既定）やアセットブラウザのサムネイル（srgb=true 固定）が先に読んだだけで、
    //   後から srgb=false / TextureUsage::Normal で要求しても **sRGB 版が返る**。
    //   法線マップがガンマ解除されてライティングが静かに狂う（ログも警告も出ない）。
    //   1 層下のディスク圧縮キャッシュ（TextureLoader.cpp:228）は既に usage を混ぜてある。
    const std::wstring cacheKey = MakeTextureCacheKey(filePath, srgb, usage, maxDimension);

    auto it = m_textureCache.find(cacheKey);
    if (it != m_textureCache.end())
    {
        sceneswitch::NoteCache(false, true);
        return it->second.texture.get();
    }
    sceneswitch::NoteCache(false, false);
    const bool swRec = sceneswitch::Recording();
    const auto swT0 = std::chrono::steady_clock::now();

    // VFS 経由で読み込みを試みる（ゲームモード: pak から復号+展開、ディスクモード: ルーズファイル）。
    // 経路は再読込と共通（LoadTextureFromDisk のコメント参照）。
    // W2-CF4: UploadContext を渡す＝転送を Copy キューへ出し、Direct キューは次の Execute の前に GPU 側で待つ（WaitIdle なし）。
    //   再読込（ReloadChangedAssets）・IBL などのキューブは範囲の外＝従来の同期の経路のまま。
    // 準備中のジョブがあればそれを待って使う（同じ画像を 2 回デコードしない）。無ければここで Prepare + Commit（同期）。
    std::unique_ptr<Texture> texture;
    {
        UploadContext uploadCtx;
        auto pit = m_texPending.find(cacheKey);
        if (pit != m_texPending.end())
        {
            std::shared_ptr<TextureLoader::PreparedTexture> prepared;
            pit->second.job.Wait();
            try { prepared = pit->second.job.Take(); }
            catch (const std::exception& e) { Logger::Warn("テクスチャの準備に失敗: {}", e.what()); }
            m_texPending.erase(pit);   // m_texPendingOrder の残骸は Pump が読み飛ばす
            if (prepared) texture = TextureLoader::CommitPrepared(*m_device, cmdList, *prepared);
        }
        else
        {
            texture = LoadTextureFromDisk(*m_device, cmdList, filePath, srgb, usage, maxDimension);
        }
    }
    const double texLoadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - swT0).count();
    ++m_loadSummary.textures;
    m_loadSummary.textureMs += texLoadMs;
    if (swRec)
        sceneswitch::NoteAsset("texture", PathResolver::WideToUtf8(filePath), texLoadMs);

    return FinishTextureLoad(cacheKey, filePath, srgb, usage, maxDimension, std::move(texture));
}

// 読み込み結果（nullptr = 失敗）をキャッシュへ載せる。GetOrLoadTexture（同期）と PumpTextureCommits（予算つき）の共通の後段。
Texture* ResourceManager::FinishTextureLoad(const std::wstring& cacheKey, const std::wstring& filePath, bool srgb,
                                            TextureUsage usage, u32 maxDimension, std::unique_ptr<Texture> texture)
{
    if (!texture)
    {
        Logger::Warn("テクスチャの読み込みに失敗しました（nullptr をキャッシュし、以後は再試行しません）");
        // 失敗もキャッシュ＝毎フレーム再ロード試行してログが埋まるのを防ぐ。
        // ★パスと更新時刻は控えておく（ファイルを直せば dx12_reload_assets で復帰できる）。
        TextureCacheEntry failed;
        failed.path         = filePath;
        failed.srgb         = srgb;
        failed.usage        = usage;
        failed.maxDimension = maxDimension;
        failed.stamp        = FileStamp(PathResolver::WideToUtf8(filePath));
        m_textureCache[cacheKey] = std::move(failed);
        return nullptr;
    }

    // SRV 作成・インデックス設定
    u32 srvIdx = m_srvHeap->AllocateIndex();
    texture->SetSrvIndex(srvIdx);
    texture->CreateSRV(*m_device, m_srvHeap->GetCpuHandle(srvIdx));

    // キャッシュ登録
    Texture* rawPtr = texture.get();
    TextureCacheEntry entry;
    entry.texture      = std::move(texture);
    entry.path         = filePath;
    entry.srgb         = srgb;
    entry.usage        = usage;
    entry.maxDimension = maxDimension;
    entry.stamp        = FileStamp(PathResolver::WideToUtf8(filePath));
    entry.plain2d      = (rawPtr->GetArraySize() <= 1);
    m_textureCache[cacheKey] = std::move(entry);
    m_pendingUploads.push_back(rawPtr);   // フレーム末尾にステージングを遅延解放
    m_uploadsPending = true;

    Logger::Debug("Texture cached (srvIndex={})", rawPtr->GetSrvIndex());

    return rawPtr;
}

void ResourceManager::BeginTexturePrepare(const std::wstring& filePath, bool srgb, TextureUsage usage, u32 maxDimension)
{
    const std::wstring cacheKey = MakeTextureCacheKey(filePath, srgb, usage, maxDimension);
    if (m_textureCache.count(cacheKey) || m_texPending.count(cacheKey)) return;

    PendingTexture pt;
    pt.path = filePath; pt.srgb = srgb; pt.usage = usage; pt.maxDimension = maxDimension;
    // ★ワーカーは GPU / SRV / キャッシュに触らない。読む → デコード → ミップ → BC 圧縮（1 本にまとめる）→ 解析まで。
    pt.job = jobs::JobSystem::Global().Submit(
        [filePath, srgb, usage, maxDimension]() -> std::shared_ptr<TextureLoader::PreparedTexture>
        {
            thread_local WorkerCom com;   // WIC
            TextureLoader::SetCompressOnWorker(true);
            return PrepareTextureFromDisk(filePath, srgb, usage, maxDimension);
        },
        jobs::Priority::Critical);
    m_texPending.emplace(cacheKey, std::move(pt));
    m_texPendingOrder.push_back(cacheKey);
}

void ResourceManager::CancelTexturePrepares()
{
    for (auto& [key, pt] : m_texPending) pt.job.Cancel();
    m_texPending.clear();
    m_texPendingOrder.clear();
}

bool ResourceManager::IsTextureResolved(const std::wstring& filePath, bool srgb, TextureUsage usage, u32 maxDimension) const
{
    return m_textureCache.count(MakeTextureCacheKey(filePath, srgb, usage, maxDimension)) != 0;
}

size_t ResourceManager::PumpTextureCommits(ID3D12GraphicsCommandList* cmdList, double budgetMs, u64 budgetBytes)
{
    if (!cmdList || m_texPending.empty())
    {
        m_texPendingOrder.clear();
        return m_texPending.size();
    }
    UploadRing* ring = UploadRing::Active();
    const auto t0 = std::chrono::steady_clock::now();
    u64 spent = 0;
    bool any = false;
    // 投げた順に、準備が済んだ物だけ Commit する（未完了は飛ばして次のフレームで見る）
    for (size_t n = m_texPendingOrder.size(); n > 0; --n)
    {
        const std::wstring key = m_texPendingOrder.front();
        m_texPendingOrder.pop_front();
        auto it = m_texPending.find(key);
        if (it == m_texPending.end()) continue;      // GetOrLoadTexture が先に消化した
        if (!it->second.job.IsDone()) { m_texPendingOrder.push_back(key); continue; }

        std::shared_ptr<TextureLoader::PreparedTexture> prepared;
        try { prepared = it->second.job.Get(); }   // 共有の結果のコピー（延期しても中身は残る）
        catch (const std::exception& e) { Logger::Warn("テクスチャの準備に失敗: {}", e.what()); }

        const u64 bytes = prepared ? TextureLoader::PreparedUploadBytes(*prepared) : 0;
        // 予算超過 / リングの空き不足は、1 件も進めていない（any=false）ときだけ無視する（永久に進まなくなるのを防ぐ）。
        // 空きが足りないうちに押し込むと UploadRing が専用 staging を作る＝次のフレームへ回す。
        const bool overBytes = any && (spent + bytes > budgetBytes);
        const bool noRoom    = any && ring && bytes > 0 && ring->FreeBytes() < bytes;
        if (overBytes || noRoom)
        {
            m_texPendingOrder.push_front(key);   // 次のフレームの先頭で最初に見る
            break;
        }

        const PendingTexture pt = std::move(it->second);
        m_texPending.erase(it);
        const std::wstring cacheKey = MakeTextureCacheKey(pt.path, pt.srgb, pt.usage, pt.maxDimension);

        const bool swRec = sceneswitch::Recording();
        const auto c0 = std::chrono::steady_clock::now();
        std::unique_ptr<Texture> texture;
        if (prepared)
        {
            UploadContext uploadCtx;
            texture = TextureLoader::CommitPrepared(*m_device, cmdList, *prepared);
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
        ++m_loadSummary.textures;
        m_loadSummary.textureMs += ms;
        if (swRec) sceneswitch::NoteAsset("texture", PathResolver::WideToUtf8(pt.path), ms);
        FinishTextureLoad(cacheKey, pt.path, pt.srgb, pt.usage, pt.maxDimension, std::move(texture));

        any = true;
        spent += bytes;
        if (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() >= budgetMs) break;
    }
    return m_texPending.size();
}

u32 ResourceManager::GetOrLoadTextureSrvIndex(const std::wstring& filePath,
                                               ID3D12GraphicsCommandList* cmdList,
                                               bool srgb, TextureUsage usage, u32 maxDimension)
{
    Texture* t = GetOrLoadTexture(filePath, cmdList, srgb, usage, maxDimension);
    if (!t || t->GetArraySize() > 1) return kInvalidSrvIndex;   // 失敗 / cube・配列は Texture2D として引けない
    return t->GetSrvIndex();
}

u32 ResourceManager::FindTextureSrvIndex(const std::wstring& filePath, bool srgb, TextureUsage usage,
                                         u32 maxDimension) const
{
    const auto it = m_textureCache.find(MakeTextureCacheKey(filePath, srgb, usage, maxDimension));
    if (it == m_textureCache.end() || !it->second.texture || !it->second.plain2d) return kInvalidSrvIndex;
    return it->second.texture->GetSrvIndex();
}

ResourceManager::SrvIndexAudit ResourceManager::AuditTextureSrvIndices() const
{
    SrvIndexAudit a;
    a.capacity = m_srvHeap ? m_srvHeap->GetCapacity() : 0;
    std::unordered_map<u32, u32> seen;   // 添字 → 何枚が使っているか
    const auto visit = [&](const Texture* t, bool plain2d)
    {
        if (!t) return;
        ++a.textures;
        const u32 idx = t->GetSrvIndex();
        if (idx == kInvalidSrvIndex) { ++a.invalid; return; }
        if (idx >= a.capacity) { ++a.outOfRange; return; }
        if (++seen[idx] > 1) ++a.duplicates;
        if (!plain2d) ++a.notPlain2d;
    };
    for (const auto& [key, entry] : m_textureCache) visit(entry.texture.get(), entry.plain2d);
    visit(m_defaultWhite.get(), true);
    visit(m_defaultNormal.get(), true);
    visit(m_defaultMetalRoughness.get(), true);
    visit(m_defaultBlack.get(), true);
    return a;
}

std::vector<std::pair<std::wstring, u32>> ResourceManager::SnapshotTextureSrvIndices() const
{
    std::vector<std::pair<std::wstring, u32>> out;
    out.reserve(m_textureCache.size());
    for (const auto& [key, entry] : m_textureCache)
        if (entry.texture) out.emplace_back(key, entry.texture->GetSrvIndex());
    std::sort(out.begin(), out.end());
    return out;
}

ResourceManager::LoadSummary ResourceManager::TakeLoadSummary()
{
    LoadSummary s = m_loadSummary;
    m_loadSummary = LoadSummary{};
    return s;
}

bool ResourceManager::IsModelCached(const std::string& filePath)
{
    std::string key;
    {
        std::lock_guard<std::mutex> lk(m_normKeyMutex);
        const auto nk = m_normKeyCache.find(filePath);
        if (nk == m_normKeyCache.end()) return false;
        key = nk->second;
    }
    const auto it = m_modelCache.find(key);
    return it != m_modelCache.end() && it->second.model != nullptr;
}

const CachedModel* ResourceManager::GetOrLoadModel(
    const std::string& filePath,
    ID3D12GraphicsCommandList* cmdList)
{
    // キャッシュキーはパス正規化して作る。同じファイルでも D&D 配置(バックスラッシュ
    // 絶対パス)と Play→Stop のシーン復元(AssetsDir + 相対 = スラッシュ区切り)で
    // 文字列が異なりキャッシュミスし、Stop のたびにディスクから再ロードして編集中と
    // 別ジオメトリ(外部ツールで書き換わった後の内容等)を拾うバグがあった。
    std::string key;
    {
        std::lock_guard<std::mutex> lk(m_normKeyMutex);
        auto nk = m_normKeyCache.find(filePath);
        if (nk != m_normKeyCache.end()) key = nk->second;
    }
    if (key.empty()) key = NormalizeModelKey(filePath);

    auto it = m_modelCache.find(key);
    if (it != m_modelCache.end())
    {
        if (it->second.model)
        {
            std::lock_guard<std::mutex> lk(m_normKeyMutex);
            m_normKeyCache.emplace(filePath, key);   // 読み込み済み＝ファイルは実在するので結果は安定
        }
        sceneswitch::NoteCache(true, true);
        return it->second.model.get();
    }
    sceneswitch::NoteCache(true, false);

    // ---- 仮想ジオメトリの自動 cook（resource/VgAutoCook）----
    //   ハイポリの静的モデルは通常メッシュ（96 B 頂点の CPU 複製 + 4 段 LOD）を作らず、cook 済みの .vgeo のプロキシを読む。
    //   cook がまだなら裏で始めて仮の箱を返す（メインスレッドで Assimp も LOD 生成もしない = 2,097 万三角形で約 100 秒固まっていた所）。
    if (m_device && !vfs::InGameMode())
    {
        const std::filesystem::path fp(PathResolver::Utf8ToWide(filePath));
        const vgauto::QueryResult q = vgauto::Cooker::Get().Query(fp);
        if (q.state == vgauto::State::Ready)
        {
            auto vgData = ModelLoader::LoadFromFile(*m_device, cmdList, std::filesystem::path(PathResolver::Utf8ToWide(q.vgeoPath)), *this);
            if (!vgData.meshes.empty())
            {
                auto cached = std::make_unique<CachedModel>();
                cached->meshes           = std::move(vgData.meshes);
                cached->materials        = std::move(vgData.materials);
                cached->vgMaterialOfMesh = std::move(vgData.vgMaterialOfMesh);
                cached->vgAutoVgeo       = q.vgeoPath;
                StampMeshStableKeys(*cached, key);
                const CachedModel* rawPtr = cached.get();
                ModelCacheEntry entry;
                entry.model = std::move(cached);
                entry.path  = filePath;
                entry.stamp = FileStamp(filePath);
                m_modelCache[key] = std::move(entry);
                {
                    std::lock_guard<std::mutex> lk(m_normKeyMutex);
                    m_normKeyCache.emplace(filePath, key);
                }
                for (auto& mesh : rawPtr->meshes) m_pendingMeshUploads.push_back(mesh.get());
                m_uploadsPending = true;
                Logger::Info("仮想ジオメトリ: 自動 cook 済みの .vgeo を使います（{} → {}。プロキシ {} メッシュ）", filePath, q.vgeoPath,
                             rawPtr->meshes.size());
                return rawPtr;
            }
            Logger::Warn("仮想ジオメトリ: 自動 cook 済みの .vgeo を読めないので通常のモデルとして読みます: {}", q.vgeoPath);
        }
        else if (q.state == vgauto::State::Pending)
        {
            // ★キャッシュには入れるが、cook が終わったら PumpVgAuto が捨てて読み直す（vgPlaceholder）
            auto cached = MakeVgPlaceholder(q.bmin, q.bmax, cmdList);
            const CachedModel* rawPtr = cached.get();
            ModelCacheEntry entry;
            entry.model = std::move(cached);
            entry.path  = filePath;
            entry.stamp = FileStamp(filePath);
            m_modelCache[key] = std::move(entry);
            for (auto& mesh : rawPtr->meshes) m_pendingMeshUploads.push_back(mesh.get());
            m_uploadsPending = true;
            return rawPtr;
        }
        // Ineligible（小さい / 静的でない / アルファ材質 …）は通常の読み込みへ。理由は vg_stats.autoCook.skipped に出る
    }

    const bool swRecM = sceneswitch::Recording();
    const auto swT0M = std::chrono::steady_clock::now();
    auto modelData = ModelLoader::LoadFromFile(*m_device, cmdList,
                                               std::filesystem::path(filePath), *this);
    const double modelLoadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - swT0M).count();
    ++m_loadSummary.models;
    m_loadSummary.modelMs += modelLoadMs;
    if (swRecM)
        sceneswitch::NoteAsset("model", filePath, modelLoadMs);

    if (modelData.meshes.empty())
    {
        Logger::Warn("モデルの読み込みに失敗しました（nullptr をキャッシュし、以後は再試行しません）: {}", filePath);
        // 失敗もキャッシュ＝毎フレーム再ロード試行してログが埋まるのを防ぐ
        ModelCacheEntry failed;
        failed.path  = filePath;
        failed.stamp = FileStamp(filePath);
        m_modelCache[key] = std::move(failed);
        return nullptr;
    }

    auto cached = std::make_unique<CachedModel>();
    cached->meshes        = std::move(modelData.meshes);
    cached->materials     = std::move(modelData.materials);
    cached->skeleton      = std::move(modelData.skeleton);
    cached->animClips     = std::move(modelData.animClips);
    cached->nodeGraph     = std::move(modelData.nodeGraph);
    cached->nodeAnimClips = std::move(modelData.nodeAnimClips);
    cached->vgMaterialOfMesh = std::move(modelData.vgMaterialOfMesh);   // .vgeo を直接読んだときのプロキシ → 材質番号
    StampMeshStableKeys(*cached, key);

    const CachedModel* rawPtr = cached.get();
    ModelCacheEntry entry;
    entry.model = std::move(cached);
    entry.path  = filePath;
    entry.stamp = FileStamp(filePath);
    m_modelCache[key] = std::move(entry);
    {
        std::lock_guard<std::mutex> lk(m_normKeyMutex);
        m_normKeyCache.emplace(filePath, key);
    }
    // メッシュの VB/IB ステージングをフレーム末尾に遅延解放（テクスチャと同じ経路）
    for (auto& mesh : rawPtr->meshes)
        m_pendingMeshUploads.push_back(mesh.get());
    m_uploadsPending = true;

    Logger::Debug("Model cached: {} ({} meshes)", filePath, rawPtr->meshes.size());
    return rawPtr;
}

Texture* ResourceManager::GetOrLoadEmbeddedTexture(
    const std::string& key,
    const uint8_t* data, size_t dataSize,
    const char* formatHint,
    ID3D12GraphicsCommandList* cmdList,
    bool srgb,
    TextureUsage usage)
{
    // wstring キーに変換してキャッシュ検索（UTF-8正変換。バイトコピーだと
    // 日本語キーが壊れて wstring パス経由のキャッシュと不一致になる）
    // 埋め込みテクスチャは常に等倍（サムネイル経路が無い）
    std::wstring wkey = MakeTextureCacheKey(PathResolver::Utf8ToWide(key), srgb, usage, 0);
    auto it = m_textureCache.find(wkey);
    if (it != m_textureCache.end())
        return it->second.texture.get();

    std::unique_ptr<Texture> texture;
    {
        UploadContext uploadCtx;   // W2-CF4: Copy キューへの転送（GetOrLoadTexture と同じ）
        texture = TextureLoader::LoadFromMemory(*m_device, cmdList, data, dataSize, formatHint,
                                                srgb, usage, /*cacheKey=*/key);
    }
    if (!texture) return nullptr;

    u32 srvIdx = m_srvHeap->AllocateIndex();
    texture->SetSrvIndex(srvIdx);
    texture->CreateSRV(*m_device, m_srvHeap->GetCpuHandle(srvIdx));
    auto* rawPtr = texture.get();
    TextureCacheEntry entry;
    entry.texture = std::move(texture);
    entry.plain2d = (rawPtr->GetArraySize() <= 1);
    // path は空のまま = 埋め込みテクスチャ。ディスク上に実体が無いのでホットリロードの対象外
    //（モデル本体を読み直せば一緒に更新される）。
    m_textureCache[wkey] = std::move(entry);
    m_pendingUploads.push_back(rawPtr);   // フレーム末尾にステージングを遅延解放
    m_uploadsPending = true;
    return rawPtr;
}

void ResourceManager::DeferPendingUploads()
{
    // Texture/Mesh::FinishUpload は DeferredRelease 有効時、フェンス連動の遅延解放になる
    for (Texture* t : m_pendingUploads)
        t->FinishUpload();
    m_pendingUploads.clear();
    for (Mesh* m : m_pendingMeshUploads)
        m->FinishUpload();
    m_pendingMeshUploads.clear();
    m_uploadsPending = false;

    // 再読込で置き換えられた古いモデル / SRV ブロックの保留を 1 フレーム進め、期限切れを実解放する
    for (auto& r : m_retiredModels) if (r.framesLeft > 0) --r.framesLeft;
    m_retiredModels.erase(
        std::remove_if(m_retiredModels.begin(), m_retiredModels.end(),
                       [](const RetiredModel& r) { return r.framesLeft == 0; }),
        m_retiredModels.end());
    for (auto& b : m_retiredSrvBlocks) if (b.framesLeft > 0) --b.framesLeft;
    for (const auto& b : m_retiredSrvBlocks)
        if (b.framesLeft == 0 && m_srvHeap) m_srvHeap->FreeBlock(b.start, kMaterialSrvBlockSize);
    m_retiredSrvBlocks.erase(
        std::remove_if(m_retiredSrvBlocks.begin(), m_retiredSrvBlocks.end(),
                       [](const RetiredSrvBlock& b) { return b.framesLeft == 0; }),
        m_retiredSrvBlocks.end());
}

std::string ResourceManager::NormalizeModelKey(const std::string& filePath)
{
    // ★GetOrLoadModel のキーと必ず同じ式であること。ズレると「読み直したのに
    //   MeshRenderer が古い実体を指したまま」になる（絵が変わらない = 元の痛みに逆戻り）。
    std::error_code ec;
    std::string key = std::filesystem::weakly_canonical(
        std::filesystem::path(filePath), ec).generic_string();
    if (ec || key.empty())
        key = std::filesystem::path(filePath).lexically_normal().generic_string();
    return key;
}

const CachedModel* ResourceManager::FindModel(const std::string& key) const
{
    auto it = m_modelCache.find(key);
    return (it == m_modelCache.end()) ? nullptr : it->second.model.get();
}

void ResourceManager::RefreshMaterialSrvBlocks()
{
    // Material::srvBlockIndex は albedo/normal/metalRoughness/emissive の SRV を**コピーではなく
    // その場で作った**ものなので、テクスチャの ID3D12Resource を差し替えたら張り直しが要る。
    // 張り直さないと「テクスチャ単体を見る dx12_view_texture は新しいのに、
    // モデルに貼られた絵だけ古い」という最悪の食い違いになる。
    if (!m_device || !m_srvHeap) return;
    for (auto& [key, entry] : m_modelCache)
    {
        if (!entry.model) continue;
        for (auto& mat : entry.model->materials)
        {
            if (!mat || mat->srvBlockIndex == 0xFFFFFFFFu) continue;
            Texture* albedo = mat->albedoTexture         ? mat->albedoTexture         : m_defaultWhite.get();
            Texture* normal = mat->normalMapTexture      ? mat->normalMapTexture      : m_defaultNormal.get();
            Texture* mr     = mat->metalRoughnessTexture ? mat->metalRoughnessTexture : m_defaultMetalRoughness.get();
            Texture* emis   = mat->emissiveTexture       ? mat->emissiveTexture       : m_defaultBlack.get();
            if (!albedo || !normal || !mr || !emis) continue;
            albedo->CreateSRV(*m_device, m_srvHeap->GetCpuHandle(mat->srvBlockIndex));
            normal->CreateSRV(*m_device, m_srvHeap->GetCpuHandle(mat->srvBlockIndex + 1));
            mr    ->CreateSRV(*m_device, m_srvHeap->GetCpuHandle(mat->srvBlockIndex + 2));
            emis  ->CreateSRV(*m_device, m_srvHeap->GetCpuHandle(mat->srvBlockIndex + 3));
            m_defaultBlack->CreateSRV(*m_device, m_srvHeap->GetCpuHandle(mat->srvBlockIndex + kMaterialHeightSrvOffset));
        }
    }
}

AssetReloadResult ResourceManager::ReloadChangedAssets(ID3D12GraphicsCommandList* cmdList,
                                                       const std::string& prefixUtf8, bool force)
{
    AssetReloadResult out;
    if (!m_device || !m_srvHeap || !cmdList) return out;

    const std::string prefix = prefixUtf8.empty()
        ? std::string()
        : std::filesystem::path(prefixUtf8).lexically_normal().generic_string();
    auto matches = [&](const std::string& p)
    {
        if (prefix.empty()) return true;
        const std::string n = std::filesystem::path(p).lexically_normal().generic_string();
        // フォルダ指定でも 1 ファイル指定でも同じ前方一致で拾う
        return n.size() >= prefix.size() && _strnicmp(n.c_str(), prefix.c_str(), prefix.size()) == 0;
    };

    // ---- 1) テクスチャ（同じ Texture / 同じ SRV インデックスのまま中身だけ差し替える）----
    bool anyTexture = false;
    for (auto& [key, entry] : m_textureCache)
    {
        if (entry.path.empty()) continue;                 // 埋め込み = ディスクに実体が無い
        const std::string u8 = PathResolver::WideToUtf8(entry.path);
        if (!matches(u8)) continue;
        ++out.checkedTextures;

        std::error_code ec;
        if (!std::filesystem::exists(std::filesystem::path(entry.path), ec)) continue;
        const int64_t now = FileStamp(u8);
        if (!force && (now == 0 || now == entry.stamp)) continue;

        if (entry.texture && !entry.plain2d)
        {
            out.skipped.push_back(u8 + ": cube/array テクスチャは張り直せない(シーンを開き直すこと)");
            continue;
        }

        auto fresh = LoadTextureFromDisk(*m_device, cmdList, entry.path,
                                         entry.srgb, entry.usage, entry.maxDimension);
        if (!fresh)
        {
            out.skipped.push_back(u8 + ": 読み込みに失敗(古い実体のまま)");
            continue;
        }

        if (entry.texture)
        {
            // 実体だけ差し替え、SRV は自分のスロットへ張り直す。
            // これで Material の SRV ブロック以外（スプライト / UI / スカイ）は何も直さずに済む。
            entry.texture->AdoptFrom(*fresh);
            entry.texture->CreateSRV(*m_device, m_srvHeap->GetCpuHandle(entry.texture->GetSrvIndex()));
        }
        else
        {
            // 失敗キャッシュだった枠 = 初めて実体が入る。SRV インデックスを新規に払い出す。
            const u32 srvIdx = m_srvHeap->AllocateIndex();
            fresh->SetSrvIndex(srvIdx);
            fresh->CreateSRV(*m_device, m_srvHeap->GetCpuHandle(srvIdx));
            entry.texture = std::move(fresh);
        }
        entry.plain2d = (entry.texture->GetArraySize() <= 1);
        entry.stamp   = now;
        m_pendingUploads.push_back(entry.texture.get());
        m_uploadsPending = true;
        anyTexture = true;
        out.textures.push_back(u8);
    }
    if (anyTexture) RefreshMaterialSrvBlocks();

    // ---- 2) モデル（CachedModel ごと作り直す＝Mesh*/Material* が全部変わる）----
    //  ★参照の張り替えは呼び出し側（Application::McpReloadAssets）。ここで返す models を
    //    見て MeshRenderer を再バインドし、BLAS キャッシュを捨てるまでが 1 セット。
    for (auto& [key, entry] : m_modelCache)
    {
        if (entry.path.empty() || !matches(entry.path)) continue;
        ++out.checkedModels;

        std::error_code ec;
        if (!std::filesystem::exists(std::filesystem::path(entry.path), ec)) continue;
        const int64_t now = FileStamp(entry.path);
        if (!force && (now == 0 || now == entry.stamp)) continue;
        // ★仮想ジオメトリの自動 cook 済み / cook 中のモデルは、ここで普通に読み直すと 2,000 万三角形の glb をメインスレッドで
        //   読むことになる（固まる）。読み直しは見送り、中身が変わっていれば次に読み込んだとき（シーンを開き直す）に裏で cook し直す。
        if (entry.model && (!entry.model->vgAutoVgeo.empty() || entry.model->vgPlaceholder))
        {
            out.skipped.push_back(entry.path + ": 仮想ジオメトリの自動 cook 済み（読み直すにはシーンを開き直す。裏で cook し直す）");
            continue;
        }

        auto data = ModelLoader::LoadFromFile(*m_device, cmdList,
                                              std::filesystem::path(entry.path), *this);
        if (data.meshes.empty())
        {
            out.skipped.push_back(entry.path + ": モデルの読み込みに失敗(古い実体のまま)");
            continue;
        }
        auto rebuilt = std::make_unique<CachedModel>();
        rebuilt->meshes        = std::move(data.meshes);
        rebuilt->materials     = std::move(data.materials);
        rebuilt->skeleton      = std::move(data.skeleton);
        rebuilt->animClips     = std::move(data.animClips);
        rebuilt->nodeGraph     = std::move(data.nodeGraph);
        rebuilt->nodeAnimClips = std::move(data.nodeAnimClips);
        StampMeshStableKeys(*rebuilt, key);

        for (auto& mesh : rebuilt->meshes) m_pendingMeshUploads.push_back(mesh.get());
        m_uploadsPending = true;

        // ★ここで古い CachedModel が死ぬ = 既存の MeshRenderer.meshes/materials と
        //   Mesh::m_material が全部ぶら下がる。呼び出し側は **同じ MCP コマンドの中で**
        //   （= 次の描画が始まる前に）必ず再バインドすること。
        //   今フレーム読んだばかりの古いメッシュがステージング待ち行列に残っていると
        //   死んだポインタを FinishUpload することになるので先に抜く。
        if (entry.model)
        {
            // 古いマテリアルが握っていた 4 連続 SRV ブロックを返す。Material は POD で
            // デストラクタが無いので、返さないと読み直すたびにディスクリプタが 4×マテリアル数
            // ずつ減り続ける(Mesh は自前で VB/IB の SRV を返すので対象外)。
            // ★解放は **新しい実体を作り終えてから**。先に返すと同じブロックが即再確保され、
            //   今フレームの GPU がまだ読んでいる SRV を書き換えることになる。
            //   さらに返却自体も kRetireFrames フレーム遅らせる（フライト中のフレームが古い SRV を
            //   読んでいる間に、同じブロックが再確保されて書き換わるのを防ぐ）。
            for (auto& oldMat : entry.model->materials)
                if (oldMat && oldMat->srvBlockIndex != 0xFFFFFFFFu)
                    m_retiredSrvBlocks.push_back({oldMat->srvBlockIndex, kRetireFrames});
            for (auto& oldMesh : entry.model->meshes)
                m_pendingMeshUploads.erase(
                    std::remove(m_pendingMeshUploads.begin(), m_pendingMeshUploads.end(),
                                oldMesh.get()),
                    m_pendingMeshUploads.end());
        }
        // 古い実体は即破棄せず保留キューへ（上の kRetireFrames のコメント参照）
        if (entry.model) m_retiredModels.push_back({std::move(entry.model), kRetireFrames});
        entry.model = std::move(rebuilt);
        ++m_modelGeneration;
        entry.stamp = now;
        out.models.push_back(entry.path);
    }
    return out;
}

void ResourceManager::FinishUploads()
{
    if (m_defaultWhite) m_defaultWhite->FinishUpload();
    if (m_defaultNormal) m_defaultNormal->FinishUpload();
    if (m_defaultMetalRoughness) m_defaultMetalRoughness->FinishUpload();
    if (m_defaultBlack) m_defaultBlack->FinishUpload();
    for (auto& [key, entry] : m_textureCache)
    {
        if (entry.texture) entry.texture->FinishUpload();   // 失敗キャッシュ(null)はスキップ
    }
    for (auto& [key, entry] : m_modelCache)
    {
        if (!entry.model) continue;   // 失敗キャッシュ(null)はスキップ(テクスチャ側と同じ)
        for (auto& mesh : entry.model->meshes)
        {
            mesh->FinishUpload();
        }
    }
    m_uploadsPending = false;
}

// ---- 仮想ジオメトリの自動 cook ----------------------------------------------------
// cook 中の仮表示: 範囲（glTF の accessor。無ければ 1 m の箱）を覆う灰色の箱 1 個。面ごとに頂点を分けた 24 頂点。
std::unique_ptr<CachedModel> ResourceManager::MakeVgPlaceholder(const float bmin[3], const float bmax[3], ID3D12GraphicsCommandList* cmdList)
{
    auto model = std::make_unique<CachedModel>();
    model->vgPlaceholder = true;
    const float lo[3] = {bmin[0], bmin[1], bmin[2]};
    float hi[3] = {bmax[0], bmax[1], bmax[2]};
    for (int k = 0; k < 3; ++k) if (!(hi[k] > lo[k])) hi[k] = lo[k] + 1e-3f;
    std::vector<Vertex> v;
    std::vector<u32> idx;
    v.reserve(24);
    // 6 面: 法線軸 a、符号 sgn。面の 4 隅は残りの 2 軸 (b, c)
    for (int a = 0; a < 3; ++a)
        for (int sgn = 0; sgn < 2; ++sgn)
        {
            const int b = (a + 1) % 3, c = (a + 2) % 3;
            const u32 base = static_cast<u32>(v.size());
            for (int q = 0; q < 4; ++q)
            {
                Vertex x{};
                float p[3];
                p[a] = sgn ? hi[a] : lo[a];
                p[b] = (q == 1 || q == 2) ? hi[b] : lo[b];
                p[c] = (q >= 2) ? hi[c] : lo[c];
                x.position = {p[0], p[1], p[2]};
                float n[3] = {0, 0, 0};
                n[a] = sgn ? 1.0f : -1.0f;
                x.normal = {n[0], n[1], n[2]};
                x.color = {1, 1, 1, 1};
                x.texCoord = {(q == 1 || q == 2) ? 1.0f : 0.0f, (q >= 2) ? 1.0f : 0.0f};
                x.tangent = {0, 0, 0, 1};
                v.push_back(x);
            }
            // 両面描画なので巻き順はどちらでもよい（フォワードは CULL_NONE）
            idx.insert(idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        }
    auto mesh = std::make_unique<Mesh>();
    mesh->Initialize(*m_device, v, idx, cmdList);
    auto material = std::make_unique<Material>();
    material->defaultMetallic  = 0.0f;
    material->defaultRoughness = 0.9f;
    const u32 blockStart = m_srvHeap->AllocateBlock(kMaterialSrvBlockSize);
    m_defaultWhite->CreateSRV(*m_device, m_srvHeap->GetCpuHandle(blockStart));
    m_defaultNormal->CreateSRV(*m_device, m_srvHeap->GetCpuHandle(blockStart + 1));
    m_defaultMetalRoughness->CreateSRV(*m_device, m_srvHeap->GetCpuHandle(blockStart + 2));
    m_defaultBlack->CreateSRV(*m_device, m_srvHeap->GetCpuHandle(blockStart + 3));
    m_defaultBlack->CreateSRV(*m_device, m_srvHeap->GetCpuHandle(blockStart + kMaterialHeightSrvOffset));
    material->srvBlockIndex = blockStart;
    mesh->SetMaterial(material.get());
    mesh->SetName("vg_cooking");
    mesh->SetMaterialName("vg_cooking");
    model->meshes.push_back(std::move(mesh));
    model->materials.push_back(std::move(material));
    return model;
}

std::vector<std::pair<std::string, std::string>> ResourceManager::PumpVgAuto()
{
    std::vector<std::pair<std::string, std::string>> retired;
    if (!m_device) return retired;
    const std::vector<std::string> done = vgauto::Cooker::Get().TakeFinished();
    for (const std::string& model : done)
    {
        const std::string key = NormalizeModelKey(model);
        auto it = m_modelCache.find(key);
        if (it == m_modelCache.end() || !it->second.model) continue;   // 誰も読んでいない（手動 cook だけ）/ 読み込み失敗
        CachedModel& cur = *it->second.model;
        // 外すのは: 仮の箱（cook の成否に関係なく）/ 通常のモデルだが cook 済みになった（手動 vg_cook）
        bool swap = cur.vgPlaceholder;
        if (!swap && cur.vgAutoVgeo.empty())
            swap = vgauto::Cooker::Get().Query(std::filesystem::path(PathResolver::Utf8ToWide(it->second.path))).state == vgauto::State::Ready;
        if (!swap) continue;
        for (auto& oldMesh : cur.meshes)
            m_pendingMeshUploads.erase(std::remove(m_pendingMeshUploads.begin(), m_pendingMeshUploads.end(), oldMesh.get()),
                                       m_pendingMeshUploads.end());
        retired.emplace_back(key, it->second.path);
        m_vgRetiredModels.push_back(std::move(it->second.model));   // ★GPU が使い終わるまで生かす（ReleaseRetiredModels）
        m_modelCache.erase(it);
    }
    if (!retired.empty()) ++m_modelGeneration;   // 植生など Mesh* を握る側に張り替えを知らせる
    return retired;
}

void ResourceManager::ReleaseRetiredModels()
{
    for (auto& m : m_vgRetiredModels)
    {
        if (!m) continue;
        for (auto& mat : m->materials)
            if (mat && mat->srvBlockIndex != 0xFFFFFFFFu) m_srvHeap->FreeBlock(mat->srvBlockIndex, kMaterialSrvBlockSize);
    }
    m_vgRetiredModels.clear();
}

} // namespace dx12e
