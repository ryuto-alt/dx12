// ===========================================================================
// Application: フレーム描画（Render とその下請け）
// ---------------------------------------------------------------------------
// Application.cpp から機械分割した実装 TU。分割の全体像は ApplicationInternal.h。
// ===========================================================================

#include "core/ApplicationRenderInternal.h"
#include "renderer/QualityLimits.h"

namespace dx12e
{
using namespace appdetail;

namespace
{


// FU-E-21: StageCtx::depthDsvReadOnly 用の読み取り専用 DSV。ステージの呼び出しごとに小さな CPU 専用 DSV ヒープの次の枠へ
// 作り直す（CPU ハンドルは記録時に消費されるので、数枠の輪で足りる）。ヒープは Application.h を変えないよう、ここに 1 つだけ持つ。
// 作れない深度（D32_FLOAT 以外・MSAA など）と失敗時は ptr==0。
D3D12_CPU_DESCRIPTOR_HANDLE AcquireStageReadOnlyDsv(ID3D12Device* dev, ID3D12Resource* depth)
{
    constexpr u32 kSlots = 8;
    static Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> s_heap;
    static ID3D12Device* s_dev = nullptr;
    static u32 s_next = 0;
    D3D12_CPU_DESCRIPTOR_HANDLE h{};
    if (!dev || !depth) return h;
    if (!dx12e::CanMakeReadOnlyDsv(depth->GetDesc())) return h;
    if (!s_heap || s_dev != dev)
    {
        s_heap.Reset();
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        hd.NumDescriptors = kSlots;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&s_heap)))) return h;
        s_dev = dev;
        s_next = 0;
    }
    h = s_heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T(s_next) * dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    s_next = (s_next + 1) % kSlots;
    const D3D12_DEPTH_STENCIL_VIEW_DESC dv = dx12e::MakeReadOnlyDsvDesc();
    dev->CreateDepthStencilView(depth, &dv, h);
    return h;
}

} // namespace

// フレーム末（Present/EndFrame 後）に1回。perf リング履歴の記録と benchmark の収集・完了を行う。
void Application::RecordPerfFrame()
{
    const auto now = std::chrono::high_resolution_clock::now();
    PerfFrame f{};
    f.frameMs = m_perfPrevFrameValid
        ? std::chrono::duration<f32, std::milli>(now - m_perfPrevFrame).count() : 0.0f;
    m_perfPrevFrame = now;
    m_perfPrevFrameValid = true;
    f.workMs      = std::chrono::duration<f32, std::milli>(now - m_frameStart).count();
    f.fenceWaitMs = m_perfFenceWaitMs;
    f.presentMs   = m_perfPresentMs;
    f.draws  = m_statDraws;
    f.culled = m_statCulled;
    f.tris   = m_statTris;
    f.passMain   = m_passMain;
    f.passShadow = m_passShadow;
    // gpuMs は先頭 kPerfGpuScopes 本だけ（worstFrames の内訳用）。全スコープの平均は GpuTimer の履歴から出す。
    for (u32 s = 0; s < kPerfGpuScopes && s < GpuTimer::Count; ++s)
        f.gpuMs[s] = m_gpuTimer ? m_gpuTimer->GetMs(static_cast<GpuTimer::Scope>(s)) : 0.0f;
    if (m_gpuTimer) m_gpuTimer->RecordHistory();
    for (u32 s = 0; s < CpuScopeCount; ++s) { f.cpuMs[s] = m_cpuMs[s]; m_cpuMs[s] = 0.0f; }
    // GpuTimer の履歴窓と PerfFrame の履歴窓は同じ長さでなければならない（perf_stats が窓 n を AverageHistory(n) に渡す）。
    static_assert(GpuTimer::kHistory == Application::kPerfHistory, "GpuTimer::kHistory と Application::kPerfHistory がずれている");
    m_perfHistory[static_cast<size_t>(m_perfTotalFrames % kPerfHistory)] = f;
    ++m_perfTotalFrames;
    if (f.frameMs > 0.0f) AppAccess::PlaylogFrameEnd(*this, static_cast<double>(f.frameMs));   // プレイ記録のヒッチ検出

    // benchmark 収集中: サンプルを貯め、満了したら遅延応答を返す
    if (m_benchFramesLeft > 0 && f.frameMs > 0.0f)
    {
        m_benchSamples.push_back(f.frameMs);
        // スパイクの内訳: 平均に畳むと「どの処理が一瞬だけ重くなったか」が消えるので、
        // 遅いフレームは丸ごと控えておく（frameMs の降順・上位 kBenchWorstFrames 件）。
        if (m_benchWorst.size() < kBenchWorstFrames || f.frameMs > m_benchWorst.back().frameMs)
        {
            auto it = std::upper_bound(m_benchWorst.begin(), m_benchWorst.end(), f,
                [](const PerfFrame& a, const PerfFrame& b) { return a.frameMs > b.frameMs; });
            m_benchWorst.insert(it, f);
            if (m_benchWorst.size() > kBenchWorstFrames) m_benchWorst.pop_back();
        }
        m_benchDraws += f.draws; m_benchCulled += f.culled; m_benchTris += f.tris;
        m_benchWork += f.workMs; m_benchFence += f.fenceWaitMs; m_benchPresent += f.presentMs;
        if (m_gpuTimer) m_gpuTimer->BenchAdd();   // 全スコープぶんの集計は GpuTimer 側（m_benchGpu は 24 本で足りない）
        for (u32 s = 0; s < CpuScopeCount; ++s)  m_benchCpu[s] += f.cpuMs[s];

        if (--m_benchFramesLeft == 0)
        {
            const size_t n = m_benchSamples.size();
            PerfSummary sum{};
            sum.samples = static_cast<int>(n);
            if (n > 0)
            {
                double total = 0; for (f32 v : m_benchSamples) total += v;
                sum.frameMs = total / static_cast<double>(n);
                sum.fps = (sum.frameMs > 0.0) ? 1000.0 / sum.frameMs : 0.0;
                std::vector<f32> tmp = m_benchSamples;
                sum.frameMsP95 = PerfPercentile(tmp, 0.95);   // 内部でソート
                sum.frameMsMin = tmp.front();
                sum.frameMsMax = tmp.back();
                const double inv = 1.0 / static_cast<double>(n);
                sum.workMs = m_benchWork * inv; sum.fenceWaitMs = m_benchFence * inv;
                sum.presentMs = m_benchPresent * inv;
                sum.draws = m_benchDraws * inv; sum.culled = m_benchCulled * inv;
                sum.tris = m_benchTris * inv;
                float benchMs[GpuTimer::Count] = {};
                if (m_gpuTimer) m_gpuTimer->BenchAverage(benchMs);
                for (u32 s = 0; s < GpuTimer::Count; ++s) sum.gpuMs[s] = benchMs[s];
                for (u32 s = 0; s < CpuScopeCount; ++s)  sum.cpuMs[s] = m_benchCpu[s] * inv;
            }
            nlohmann::json rep = PerfReportJson(sum, m_useVsync, m_fpsLimit);
            rep["frames"] = static_cast<int>(n);
            {   // W05-26: 予算ゲート（perf_gate）が葉の合計を読めるように、perf_stats と同じ葉の内訳を出す
                float msf[GpuTimer::Count];
                for (u32 g = 0; g < GpuTimer::Count; ++g) msf[g] = static_cast<float>(sum.gpuMs[g]);
                const u64 multi = m_gpuTimer ? m_gpuTimer->MultiWriteMask() : 0ull;
                GpuTimer::LeafEntry le[GpuTimer::kMaxScopes];
                const u32 ln = GpuTimer::LeafEntries(msf, multi, le);
                nlohmann::json leaf = nlohmann::json::object();
                for (u32 k = 0; k < ln; ++k)
                    leaf[std::string(GpuTimer::Name(le[k].scope)) + (le[k].self ? ".self" : "")] =
                        std::round(static_cast<double>(le[k].ms) * 100.0) / 100.0;
                rep["gpuLeafMs"]    = std::move(leaf);
                rep["gpuLeafSumMs"] = std::round(static_cast<double>(GpuTimer::LeafSumMs(msf, multi)) * 100.0) / 100.0;
            }
            rep["instancing"] = m_instancingEnabled;
            rep["clustered"]  = m_clusteredEnabled;
            rep["occlusion"]  = OcclusionReportJson();
            rep["upscaler"]   = UpscalerJson();   // 時間方向アップスケーラ（off/taa/dlss・内部/出力解像度）。gpuPassMs.upscale が DLSS の GPU 時間
            if (Sub<VgState>().vg) rep["virtualGeometry"] = VirtualGeometryStatsJson();   // 仮想ジオメトリ P2（有効化した後だけ出る）
            if (m_foliage) rep["foliage"] = FoliageStatsJson();               // 植生 F1（FoliageLayer があるときだけ出る）
            if (m_water) rep["water"] = WaterStatsJson();                    // 水面 W1（WaterBody があるときだけ出る）
            rep["renderScale"]      = m_renderScale;      // #16。GPU 時間の A/B ではここも見ること
            rep["depthPrepass"]     = m_forceDepthPrepass;
            rep["renderResolution"] = {{"width", m_renderW}, {"height", m_renderH}};
            // uncap で外していた FPS 上限/VSync を元に戻す（レポートには計測時の値=解除後を載せる）
            if (m_benchRestore)
            {
                m_benchRestore = false;
                m_fpsLimit = m_benchSavedFpsLimit;
                m_useVsync = m_benchSavedVsync;
                rep["uncapped"] = true;
            }
            // 1% low FPS（p99 フレーム時間の逆数。スパイクの体感指標）
            {
                std::vector<f32> tmp = m_benchSamples;
                const double p99 = PerfPercentile(tmp, 0.99);
                rep["fps1PercentLow"] = (p99 > 0.0) ? std::round(100000.0 / p99) / 100.0 : 0.0;
            }
            // 遅いフレームの内訳（0.05ms 未満の項は省く）。gpuPassMs は GpuTimer の読み戻しが
            // 数フレーム遅れるので、GPU 側のスパイクは前後のフレームにずれて出ることがある。
            {
                auto r2 = [](double v) { return std::round(v * 100.0) / 100.0; };
                nlohmann::json worst = nlohmann::json::array();
                for (const PerfFrame& w : m_benchWorst)
                {
                    nlohmann::json cpu = nlohmann::json::object();
                    for (u32 s = 0; s < CpuScopeCount; ++s)
                        if (w.cpuMs[s] >= 0.05f) cpu[appdetail::CpuScopeName(s)] = r2(w.cpuMs[s]);
                    nlohmann::json gpu = nlohmann::json::object();
                    for (u32 s = 0; s < kPerfGpuScopes && s < GpuTimer::Count; ++s)   // 先頭 24 本（旧 22 本 + shadowCsm/Local）だけ
                        if (w.gpuMs[s] >= 0.05f) gpu[GpuTimer::Name(s)] = r2(w.gpuMs[s]);
                    worst.push_back({{"frameMs", r2(w.frameMs)}, {"workMs", r2(w.workMs)},
                                     {"fenceWaitMs", r2(w.fenceWaitMs)}, {"presentMs", r2(w.presentMs)},
                                     {"drawCalls", w.draws}, {"cpuScopeMs", cpu}, {"gpuPassMs", gpu}});
                }
                rep["worstFrames"] = std::move(worst);
            }
            if (m_benchReply.client != 0)
                CompleteMcp(Sub<McpIoState>().bridge.get(), m_benchReply, std::move(rep));
            m_benchReply = {};
            m_benchSamples.clear();
            m_benchWorst.clear();
        }
    }
}

// ---------------------------------------------------------------------------
// 知覚層（dx12_perceive）の ID パス。流れの全体は core/mcp/McpPerceive.h。
// ---------------------------------------------------------------------------
// ★深度プリパス（RenderDepthOnlyScene）と同じ m_drawItems を同じ LOD・同じ透明の扱いで回す:
//   ・半透明（マテリアル由来 alphaClass==2 / カスタムシェーダ sortKey==3）は【不透明の後に】描く。
//     深度テストあり・深度を書く＝「手前に見えている面」として ID を取る（JUNCTION の未完成の破片は
//     半透明の幽霊表示なので、除外すると肝心の対象が 0 画素になる）。includeTransparent:false なら
//     深度プリパスと同じく描かない
//   ・MASK（アルファクリップ）は同じ SRV・同じ cutoff・同じ UV で抜く（bindMaskMaterial と同じ優先順）
//   ・スキンドは同じフレームのボーン SRV、ノードアニメはサブメッシュの姿勢を掛ける
//   ・インスタンシングはしない（ID をドローごとに変えるため。要求時だけなので 1 体 1 ドローで足りる）
// ★呼ばれるのは Pending のフレームだけ。それ以外では 1 命令も積まない（＝最終画は変わらない）。
void Application::RecordPerceptionIds(ID3D12GraphicsCommandList* cmd, ID3D12Resource* backBuffer,
                                      D3D12_CPU_DESCRIPTOR_HANDLE rtv, u32 vpX, u32 vpY, u32 vpW, u32 vpH,
                                      u32 frameIndex)
{
    if (!Sub<McpJobState>().perceive || Sub<McpJobState>().perceive->phase != McpPerceiveJob::Phase::Pending) return;
    if (!cmd || !backBuffer || !m_perceptionPass || !m_scene || !m_camera) return;
    using namespace DirectX;
    McpPerceiveJob& job = *Sub<McpJobState>().perceive;
    const auto t0 = std::chrono::high_resolution_clock::now();

    auto fail = [&](const std::string& why)
    {
        FailMcp(Sub<McpIoState>().bridge.get(), job.reply, McpErr::Internal, "perceive: " + why);
        job.reply = {};
        EndPerception();
    };

    // ---- 解析解像度（既定 = 表示矩形。片方だけならアスペクトを保って決める）----
    u32 w = job.width, h = job.height;
    if (vpW == 0 || vpH == 0) { fail("viewport rect is empty"); return; }
    if (w == 0 && h == 0)  { w = vpW; h = vpH; }
    else if (h == 0)       h = (std::max)(1u, static_cast<u32>(std::lround(static_cast<double>(w) * vpH / vpW)));
    else if (w == 0)       w = (std::max)(1u, static_cast<u32>(std::lround(static_cast<double>(h) * vpW / vpH)));
    job.analysisW = w;
    job.analysisH = h;

    // ---- 対象（名前で指定）→ 描画アイテム（自分 + 子孫）----
    auto& reg = m_scene->GetRegistry();
    const u32 targetCount = static_cast<u32>(job.targetEntities.size());
    job.groupItems.assign(targetCount, {});
    job.groups.assign(targetCount, {});
    for (u32 t = 0; t < targetCount; ++t)
    {
        const entt::entity te = job.targetEntities[t];
        perception::Group& g = job.groups[t];
        g.name = job.targetNames[t];
        XMVECTOR mn = XMVectorReplicate(FLT_MAX), mx = XMVectorReplicate(-FLT_MAX);
        for (u32 i = 0; i < static_cast<u32>(m_drawItems.size()); ++i)
        {
            const DrawItem& it = m_drawItems[i];
            if (!reg.valid(te) || (it.e != te && !McpIsDescendantOf(reg, it.e, te))) continue;
            job.groupItems[t].push_back(i);
            g.ids.push_back(i + 1);
            mn = XMVectorMin(mn, XMLoadFloat3(&it.aabbMin));
            mx = XMVectorMax(mx, XMLoadFloat3(&it.aabbMax));
            g.hasAabb = true;
        }
        if (g.hasAabb)
        {
            XMFLOAT3 a, b;
            XMStoreFloat3(&a, mn);
            XMStoreFloat3(&b, mx);
            g.aabbMin = { a.x, a.y, a.z };
            g.aabbMax = { b.x, b.y, b.z };
        }
    }
    job.isolationUsed = targetCount;

    try { m_perceptionPass->EnsureTargets(*m_graphicsDevice, w, h, (std::max)(1u, targetCount)); }
    catch (const std::exception& e) { fail(std::string("render target alloc failed: ") + e.what()); return; }

    std::string err;
    if (!m_perceptionPass->CaptureColor(cmd, backBuffer, vpX, vpY, vpW, vpH, err)) { fail(err); return; }

    // ---- カメラ（ジッタなし。TAA の解決後の最終画と同じ視点）----
    const XMMATRIX viewProj = m_camera->GetViewProjMatrix();
    const XMFLOAT3 camPos   = m_camera->GetPosition();
    {
        XMFLOAT4X4 vp;
        XMStoreFloat4x4(&vp, viewProj);
        std::memcpy(job.camera.viewProj, &vp, sizeof(job.camera.viewProj));
        job.camera.position = { camPos.x, camPos.y, camPos.z };
        job.camForward = m_camera->GetForward();
        job.camFovDeg  = XMConvertToDegrees(m_camera->GetFovY());
    }
    const auto white = m_srvHeap->GetGpuHandle(m_resourceManager->GetDefaultWhiteTexture()->GetSrvIndex());
    m_perceptionPass->BeginIds(cmd, m_srvHeap->GetHeap(), viewProj, camPos, white);

    // MASK 用の albedo SRV（RenderDepthOnlyScene の bindMaskMaterial と同じ優先順）
    auto maskAlbedo = [&](entt::entity e, u32 mi, const MeshRenderer& r, const Mesh* m)
    {
        const Material* mat = m ? m->GetMaterial() : nullptr;
        const MaterialAssetManager::Entry* matAsset = nullptr;
        if (m_materialAssetManager && r.HasMaterialAsset(mi))
        {
            const auto* loaded = m_materialAssetManager->GetOrLoad(
                r.MaterialAssetOf(mi), cmd);
            if (loaded && loaded->valid) matAsset = loaded;
        }
        const u32 ovBlock = EnsureMaterialOverrideSrv(e, mi, r, mat, cmd);
        if (matAsset)                                      return m_srvHeap->GetGpuHandle(matAsset->srvBlockStart);
        if (ovBlock != 0xFFFFFFFFu)                        return m_srvHeap->GetGpuHandle(ovBlock);
        if (mat && mat->srvBlockIndex != 0xFFFFFFFFu)      return m_srvHeap->GetGpuHandle(mat->srvBlockIndex);
        Texture* tex = (mat && mat->albedoTexture) ? mat->albedoTexture : m_resourceManager->GetDefaultWhiteTexture();
        return m_srvHeap->GetGpuHandle(tex->GetSrvIndex());
    };
    auto drawItem = [&](const DrawItem& item, u32 id)
    {
        const MeshRenderer& r = *item.renderer;
        const XMMATRIX world = XMLoadFloat4x4(&item.world);
        D3D12_GPU_DESCRIPTOR_HANDLE bones = white;
        if (item.skin) bones = m_srvHeap->GetGpuHandle(item.skin->GetSrvIndex(frameIndex));
        float uv[4];
        ComputeMeshUvScaleOffset(r, uv[0], uv[1], uv[2], uv[3]);
        for (u32 mi = 0; mi < static_cast<u32>(r.meshes.size()); ++mi)
        {
            const Mesh* mesh = r.meshes[mi];
            if (!mesh) continue;
            XMMATRIX meshWorld = world;
            if (item.hasNodeAnim && mi < static_cast<u32>(r.meshNodeTransforms.size()))
                meshWorld = XMLoadFloat4x4(&r.meshNodeTransforms[mi]) * world;
            const AlphaParams ap = ResolveAlphaParams(mesh->GetMaterial(), r.alphaModeOverride,
                                                      r.alphaCutoffOverride, r.opacity);
            const bool mask = (ap.mode == AlphaMode::Mask);
            const D3D12_GPU_DESCRIPTOR_HANDLE albedo = mask ? maskAlbedo(item.e, mi, r, mesh) : white;
            m_perceptionPass->SetDraw(cmd, item.skin != nullptr, meshWorld, id, mask, ap.cutoff, uv, albedo, bones);
            const D3D12_VERTEX_BUFFER_VIEW vbv = mesh->GetVertexBuffer().GetView();
            const D3D12_INDEX_BUFFER_VIEW  ibv = mesh->GetIndexBufferLod(item.lod).GetView();
            cmd->IASetVertexBuffers(0, 1, &vbv);
            cmd->IASetIndexBuffer(&ibv);
            cmd->DrawIndexedInstanced(mesh->GetIndexCountLod(item.lod), 1, 0, 0, 0);
            ++job.drawCalls;
        }
    };
    auto isTransparent = [](const DrawItem& it) { return it.alphaClass == 2u || it.sortKey == 3u; };

    // ---- 1) ID パス（見えている物）。不透明 → 半透明の順（半透明は手前の面として上書きする）----
    const Frustum frustum = Frustum::FromViewProj(viewProj);
    for (int phase = 0; phase < 2; ++phase)
    {
        for (u32 i = 0; i < static_cast<u32>(m_drawItems.size()); ++i)
        {
            const DrawItem& it = m_drawItems[i];
            if (isTransparent(it) != (phase == 1)) continue;
            if (phase == 1)
            {
                ++job.transparentCount;
                if (!job.includeTransparent) continue;
            }
            if (!frustum.SphereVisible(XMLoadFloat3(&it.center), it.radius)) continue;
            drawItem(it, i + 1);
        }
    }
    m_perceptionPass->EndIds(cmd);

    // ---- 2) 被覆マスク（対象だけを深度なしで。遮蔽率の分母）----
    for (u32 t = 0; t < targetCount; ++t)
    {
        m_perceptionPass->BeginIsolation(cmd, t);
        for (u32 i : job.groupItems[t])
            if (job.includeTransparent || !isTransparent(m_drawItems[i])) drawItem(m_drawItems[i], 1u);
        m_perceptionPass->EndIsolation(cmd, t);
    }

    // ---- 後段（ImGui）のためにメインの状態へ戻す ----
    m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
    m_commandList->SetRootSignature(*m_rootSignature);
    m_commandList->SetRenderTarget(rtv);
    m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());

    job.phase    = McpPerceiveJob::Phase::Captured;
    job.recordMs = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t0).count();
}

// ===========================================================================
// Render() の分割
// ---------------------------------------------------------------------------
// 以前は Render() 1 関数（約 5,400 行）に「遅延コマンドの消化 / フレームの準備 / 全パス /
// エディタ UI / 送信」が同居していた。ここでは振る舞いを 1 ビットも変えずに段へ分けてある
// （tools/bench/golden.mjs で bitExact を確認済み）。段の間で受け渡す値は RenderFrameContext。
// ===========================================================================

// W2-RQ-C4: 機能登録簿に "EditorIcons" があるか（Render() の初回に決める）
static bool s_editorIconsFeature = false;

void Application::Render()
{
    // W05-25: ステージフックの登録簿（初回のフレームで 1 回だけ作る。登録 0 件なら以後のフックは何も記録しない）
    if (!m_features)
    {
        m_features.reset(new FeatureRegistry());
        RegisterAllFeatures(*m_features);
        // W2-RQ-C4: "EditorIcons"（AV A6 の EditorIconsFeature の Name()）が登録されたか。登録時に 1 回だけ調べる（ヘッダは触らない）。
        s_editorIconsFeature = false;
        for (u32 st = 0; st < kStageCount && !s_editorIconsFeature; ++st)
            for (const char* n : m_features->OrderOf(static_cast<Stage>(st)))
                if (n && std::strcmp(n, "EditorIcons") == 0) { s_editorIconsFeature = true; break; }
    }
    AppAccess::WaitUploadPendingOnDirect(*this);   // W2-RQ-C16（CF4）: Copy キューの転送を Direct キューが GPU 側で待つ（このフレームのコマンドを積む前。CPU は待たない）
    RenderFrameContext frame{};
    BeginRenderFrame(frame);
    // ★MCP / エディタの遅延コマンド（生成・削除・複製・Undo・シーンロード等）のドレインは
    //   必ずここ＝Render のトップレベルから無条件に呼ぶこと。エディタ UI の分岐（ランチャー
    //   表示中は通らない）の中へ移すと、ランチャー表示中に MCP の遅延応答が返らず永久に
    //   待たせる（前例あり）。
    ProcessFrameBoundaryCommands(frame.cmd);   // ここでシーン読み込みの状態機械（PumpSceneLoad）が進む
    if (SceneBuilding())
    {
        // シーン読み込み中（S1〜S5）: 旧シーンは壊れ、新シーンはまだ無い。シーンは描かず、覆いの 1 フレーム（黒 + ImGui のローディング UI）だけを
        // 毎フレーム Present し続ける（メッセージポンプ・入力・窓の「応答なし」回避のため）。§4.7
        RenderCoverFrame(frame);
        RenderImGuiFrame(frame);
        SubmitFrame(frame);
        return;
    }
    PrepareFrame(frame);
    RenderView(MakeMainViewDesc(frame), frame);
    RenderSplitViews(frame);   // 画面分割: 区画 2..N（無効なら何もしない）
    RenderCameraRenderTargets(frame);   // カメラのレンダーターゲット rt:<name>（無ければ何もしない）。主ビューは前フレームまでの絵を読む
    RenderReflectionProbeCaptures(frame);   // 反射プローブ: 焼き待ちを撮る（無ければ何もしない）
    RenderViewportOverlays(frame);
    RenderImGuiFrame(frame);
    SubmitFrame(frame);
    SceneLoadReveal();   // S6: 新しいシーンの最初のフレームを Present した。表示側へ通知して読み込みを終える（読み込み中でなければ何もしない）
}

// シーン読み込み中の覆いの 1 フレーム。RenderView（ポスト → バックバッファ）の代わりに、バックバッファを PRESENT → RENDER_TARGET へ遷移して黒で塗る。
// 以降の RenderImGuiFrame / SubmitFrame が必要とする frame の値（表示矩形・バックバッファ・RTV）をここで埋める。
void Application::RenderCoverFrame(RenderFrameContext& frame)
{
    ID3D12GraphicsCommandList* const cmd = frame.cmd;
    frame.frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    frame.totalTime  = m_gameClock.GetTotalTime();
    u32 vpLeft, vpTop, vpW, vpH;
    GetDisplayViewport(vpLeft, vpTop, vpW, vpH);
    frame.vpLeft = vpLeft;  frame.vpTop = vpTop;  frame.vpW = vpW;  frame.vpH = vpH;
    frame.backBuffer = m_swapChain->GetCurrentBackBuffer();
    frame.rtv        = m_swapChain->GetCurrentRTV();
    frame.mainViewValid = false;

    GpuMarker::Begin(cmd, m_gpuTimer.get(), GpuTimer::UI);   // RenderViewportOverlays が開く計測と同じ（SubmitFrame が閉じる）
    m_commandList->TransitionResource(frame.backBuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    cmd->ClearRenderTargetView(frame.rtv, black, 0, nullptr);
    m_commandList->SetRenderTarget(frame.rtv);
    m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
    m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());   // ImGui のバックエンドは SRV ヒープが張ってある前提で描く
}

// フェンス待ち → コマンドリストを開く → GPU 計測の開始 → ホットリロード監視。
// Skybox の再ベイク（専用 cmdList + WaitIdle）はコマンドリストを開く前にここで済ませる。
void Application::BeginRenderFrame(RenderFrameContext& frame)
{
    using namespace DirectX;

    // シーンの Skybox 設定 → ランタイム値を毎フレーム引き直す。
    // 以前は「Skybox / IBL 窓を開いている間」と再ベイク時しか同期しておらず、
    // ライティング・パネル / Lua の scene:setSkybox / MCP set_scene_settings で
    // 強度や背景 ON/OFF を変えても再ベイクするまで絵に出なかった（値の反映だけなので安い）。
    if (m_scene)
    {
        const auto& skyNow = m_scene->GetSkyboxSettings();
        m_iblIntensity    = skyNow.iblIntensity;
        m_skyboxIntensity = skyNow.skyboxIntensity;
        m_drawSkybox      = skyNow.drawSkybox;
    }
    // ライティング・パネルの「環境マップを適用 / 再ベイク」要求（envMapPath を変えた時だけ必要）
    if (m_editorCtx && m_editorCtx->pendingSkyboxRebake)
    {
        m_editorCtx->pendingSkyboxRebake = false;
        ForceSkyboxRebake();   // 旧パス一致による再ロードスキップを防ぐ + キャッシュを使わない
    }

    // スポットのクッキー / IES: 新しい画像が増えたときだけ WaitIdle して作る（Skybox 再ベイクと同じ作法）。
    SyncLightCookies();

    // Skybox 再ベイク要求（シーン切替 / エディタでパス変更時）。
    //   ★設計書 §4.4: 同じ環境なら何もしない / 焼き済みのセットがあれば切り替えるだけ（GPU 作業なし）。焼き直しが要るときだけ
    //   専用 cmdList を作り、WaitIdle はしない（焼き込み先は GPU が読んでいないセット。cmdList は同じ Direct キューで本体フレームより
    //   先に実行されるので GPU の順序はキューが保証する）。物理大気が環境の元のときだけ従来どおり WaitIdle で包む（大気の空キューブは
    //   毎フレーム書き換わるため、この変更では触らない）。
    if (m_skyboxDirty && m_iblBaker)
    {
        m_skyboxDirty = false;
        if (ResolveSkybox() == SkyAction::NeedBake)
        {
            loadprof::ScopedTrackedTimer iblTimer(loadprof::Slot::IblBake);   // 段 0 の計測（このブロックの終わりまで）
            sceneswitch::NoteIblBake();
            const bool atmoWait = AtmosphereWantsEnvironment() || m_loadedSkyboxPath == kAtmosphereSkyPath;
            if (atmoWait) m_commandQueue->WaitIdle();   // 前フレームの GPU 完了を待ってから SRV を入れ替える
            auto* bakeCmd = m_frameResources->BeginFrame(*m_commandQueue);
            LoadSkyboxIfNeeded(bakeCmd);
            ThrowIfFailed(bakeCmd->Close());
            m_commandQueue->ExecuteCommandList(bakeCmd);
            if (atmoWait) m_commandQueue->WaitIdle();
            m_frameResources->EndFrame(*m_commandQueue);
            if (m_envCubeTex) m_envCubeTex->FinishUpload();
            m_resourceManager->FinishUploads();
        }
    }

    // フェンス待ち時間を計測（GPU がフレームを消化しきれていないとここが伸びる＝GPUバウンドの指標）
    const auto perfFenceT0 = std::chrono::high_resolution_clock::now();
    // ★ここが長い = GPU バウンド（CPU が GPU の完了を待っている）。
    //   Update/記録より長いなら CPU 最適化をしても FPS は上がらない、の判断材料。
    auto* nativeCmdList = [&] {
        DX12_PROFILE_ZONE_N("Wait/Fence");
        return m_frameResources->BeginFrame(*m_commandQueue);
    }();
    m_perfFenceWaitMs = std::chrono::duration<f32, std::milli>(
        std::chrono::high_resolution_clock::now() - perfFenceT0).count();
    m_commandList->Wrap(nativeCmdList);

    // GPU パス計測: このスロットの前回結果（約3フレーム前）を読み戻してから今フレームの計測開始
    // ※ PerfFrame::gpuMs は 24 本固定（Application.h は凍結）。全スコープぶんの履歴 / ベンチ集計は GpuTimer が持つ。
    m_gpuTimer->NewFrame(m_swapChain->GetCurrentBackBufferIndex());
    GpuMarker::Begin(nativeCmdList, m_gpuTimer.get(), GpuTimer::Total);
    AppAccess::DrsFrameBegin(*this, nativeCmdList, m_swapChain->GetCurrentBackBufferIndex());   // 動的解像度（OFF のときはフレーム時間の履歴を記録するだけ）
    // オクルージョン統計も同じタイミングで回収する（このスロットの GPU 作業は
    // 上のフェンス待ちで完了済み。表示専用で描画には使わない）。
    if (m_occlusionCull)
        m_occlusionCull->CollectStats(m_swapChain->GetCurrentBackBufferIndex());

    // マテリアルアセット(.dxmat)のホットリロード監視。エディタのみ(内部で0.5秒間隔にスロットリング)。
    if (!m_isGameMode && m_materialAssetManager)
        m_materialAssetManager->PollHotReload(m_gameClock.GetDeltaTime(), nativeCmdList);
    // マテリアルグラフ（G2b）: ワーカー（DXC + PSO）の結果の取り込み・旧版 → 新版の切り替え・.dxmg のホットリロード・プールの複写。
    if (m_graphMaterials)
        m_graphMaterials->Update(m_gameClock.GetDeltaTime(), m_swapChain->GetCurrentBackBufferIndex(), nativeCmdList);
    // 地形レイヤーセット(.terrainlayers)のホットリロード監視（同上）。
    if (!m_isGameMode && m_terrainLayerSets)
        m_terrainLayerSets->PollHotReload(m_gameClock.GetDeltaTime(), nativeCmdList);

    frame.cmd = nativeCmdList;
}

// ---------------------------------------------------------------------------
// メインカメラの ViewDesc。PrepareFrame が確定したカメラ・ジッタ・解像度をそのまま詰める
// （行列は PrepareFrame が Camera から 1 回だけ取った値＝旧コードが各所で Camera から
//  取り直していた値とビット単位で同じ）。
// ---------------------------------------------------------------------------
ViewDesc Application::MakeMainViewDesc(const RenderFrameContext& frame) const
{
    ViewDesc v{};
    v.name             = "main";
    v.view             = frame.camView;
    v.proj             = frame.camProj;
    v.viewProj         = frame.camVP;
    v.position         = frame.camPos;
    v.nearZ            = frame.camNear;
    v.farZ             = frame.camFar;
    v.orthographic     = frame.camOrtho;
    v.jitterNdc        = frame.jitterNdc;
    v.viewProjJittered = frame.camVPJ;
    v.width            = frame.rW;
    v.height           = frame.rH;
    v.sceneColor       = m_sceneRT.get();
    v.depth            = m_depthBuffer.Get();
    v.depthDsv         = m_dsvHandle;
    v.depthSrvIndex    = m_depthSrvIndex;
    v.perFrameCB       = m_perFrameCB.get();
    v.outputToBackBuffer = true;
    v.outX = frame.mainOutX;  v.outY = frame.mainOutY;  v.outW = frame.mainOutW;  v.outH = frame.mainOutH;
    if (OffscreenCaptureFrame())   // Q2: 出力はオフスクリーン RT の全面（RenderPostChain が出力先を差し替える）
    { v.outX = 0; v.outY = 0; v.outW = Sub<McpIoState>().finalShot.offW; v.outH = Sub<McpIoState>().finalShot.offH; }
    v.features   = kViewAllFeatures;
    v.primary    = true;
    v.isGameView = (m_isGameMode || m_engineMode == EngineMode::Playing);
    return v;
}

// ---------------------------------------------------------------------------
// 1 ビューを描く: 影 → 深度プリパス群 → クラスタ / DDGI / デカール / フォグ →
// スカイ → Forward+ → デバッグ線 → パーティクル → ワールドスプライト → render_debug →
// ポスト（TAA → … → uber）→ 出力先。
// 何を走らせるかは view.features、フレームで 1 回だけの仕事（計測 / 統計 / シーン側の更新 /
// 履歴）は view.primary が決める（renderer/ViewDesc.h）。メインカメラは全部立てて呼ぶ。
// ---------------------------------------------------------------------------
void Application::RenderView(const ViewDesc& view, RenderFrameContext& frame)
{
    using namespace DirectX;
    ID3D12GraphicsCommandList* const nativeCmdList = frame.cmd;

    // MASK（アルファクリップ）マテリアルを影パスでも抜くための PSO 束。
    // ★これを渡さないと「葉は抜けているのに影は板」になる。ShadowMask.hlsl 参照。
    const DepthMaskPsos shadowMaskPsos{ m_shadowMaskPSO.get(), m_shadowMaskPSOInst.get(),
                                        m_shadowMaskPSOSkinned.get() };

    // ---- このビューの視点（Camera は読まない。ViewDesc だけが真実）----
    const XMMATRIX camView  = XMLoadFloat4x4(&view.view);
    const XMMATRIX camProj  = XMLoadFloat4x4(&view.proj);
    const XMFLOAT3 viewPos  = view.position;
    const f32      viewNear = view.nearZ;
    const f32      viewFar  = view.farZ;
    const bool     viewOrtho = view.orthographic;
    const bool     primary   = view.primary;
    // 仮想ジオメトリ P3: プロキシの skip は主ビューの深度プリパス〜フォワードの間だけ（影パスや別ビューへ漏らさない。どの出口でも戻す）。
    Sub<VgState>().skipProxies = false;
    struct VgSkipReset { bool& f; ~VgSkipReset() { f = false; } } vgSkipReset{Sub<VgState>().skipProxies};

    // PrepareFrame / ViewDesc が確定した値（名前は旧 Render() のローカル変数に揃えてある）
    const u32 frameIndex = frame.frameIndex;
    const f32 totalTime  = frame.totalTime;
    // 出力矩形（旧: 表示矩形 vpLeft/vpTop/vpW/vpH）とレンダー解像度（旧: rW/rH）
    const u32 vpLeft = view.outX, vpTop = view.outY, vpW = view.outW, vpH = view.outH;
    const u32 rW = view.width, rH = view.height;
    RenderTarget* const               sceneRT  = view.sceneColor;
    ID3D12Resource* const             depthRes = view.depth;
    const D3D12_CPU_DESCRIPTOR_HANDLE depthDsv = view.depthDsv;
    const u32                         depthSrvIndex = view.depthSrvIndex;
    const XMFLOAT3 lightDirF3   = frame.lightDirF3;
    const XMFLOAT3 lightColorF3 = frame.lightColorF3;
    const float    lightAmbient = frame.lightAmbient;
    // TAA は主ビューの履歴に紐づく（副ビューには履歴も速度バッファも無い）。
    const bool     taaActive    = frame.taaActive && primary
                               && view.Has(kViewScreenSpace | kViewPostChain);
    const XMFLOAT2 jitterNdc    = view.jitterNdc;
    const XMMATRIX camVP  = XMLoadFloat4x4(&view.viewProj);
    const XMMATRIX camVPJ = XMLoadFloat4x4(&view.viewProjJittered);
    const bool     rtAoActive   = frame.rtAoActive;
    const bool     ddgiTlasOk   = frame.ddgiTlasOk;
    const D3D12_GPU_VIRTUAL_ADDRESS ddgiTlas    = frame.ddgiTlas;
    const D3D12_GPU_VIRTUAL_ADDRESS ddgiGeoInfo = frame.ddgiGeoInfo;

    // GPU / CPU の計測と描画統計は主ビューだけ（GpuTimer は 1 スコープにつきフレーム 1 組しか
    // 記録できないので、副ビューが同じスコープを開くと主ビューの値を壊す）。
    auto gpuBegin = [&](GpuTimer::Scope s) { if (primary) GpuMarker::Begin(nativeCmdList, m_gpuTimer.get(), s); };
    auto gpuEnd   = [&](GpuTimer::Scope s) { if (primary) GpuMarker::End(nativeCmdList, m_gpuTimer.get(), s); };
    auto cpuSlot  = [&](CpuScope s) -> f32* { return primary ? &m_cpuMs[s] : nullptr; };

    // パス（renderer/RenderPass.h）が共有する実行文脈。深度はこのビューが追いかける（パスは入口で
    // 要る状態を Require する。追跡の外のコードへ渡す前にビューが DEPTH_WRITE へ戻す）。
    // ★深度プリパス群（まだパスになっていない）は生の遷移で往復して DEPTH_WRITE に戻して抜けるので、
    //   追跡の値（DEPTH_WRITE）とずれない。
    TrackedState depthState{depthRes, D3D12_RESOURCE_STATE_DEPTH_WRITE};
    RenderPassContext passCtx{};
    passCtx.cmd        = m_commandList.get();
    passCtx.native     = nativeCmdList;
    passCtx.srvHeap    = m_srvHeap.get();
    passCtx.frameIndex = frameIndex;
    passCtx.timer      = primary ? m_gpuTimer.get() : nullptr;
    passCtx.depth      = &depthState;

    // ---- W05-25: ステージフック（登録 0 件のステージは何も記録しない）----
    // b1 を作る前（影・深度プリパス）のステージでは perFrame は 0 / null。
    const FrameConstantsData* stagePfCpu = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS stagePfVa  = 0;
    // 機能から受け取るもの（灯・速度プリパス要求・コンタクトシャドウ差し込み）と、ステージで有効な資源の旗。
    struct StageWiring
    {
        Application*              app = nullptr;
        std::vector<ClusterLight> lights;          // AppendClusterLights の受け皿（ライト収集の後で Sub<LightingState>().clusterLights へ足す）
        bool                      velocityReq = false;
        ContactShadowWriter       contactShadow;
        bool                      sceneValid  = false;   // sceneRT が RENDER_TARGET で描画済みの位置か
        bool                      depthValid  = false;   // 今フレームの深度が出来ている位置か
        bool                      prepassActive = false; // 深度プリパスが走ったフレームか（PSO の LESS / LESS_EQUAL）
        u32                       hiZSrv      = 0xFFFFFFFFu;
        u32                       velocitySrv = 0xFFFFFFFFu;
        VolumetricFogView         fog{};                 // W2-C7: V2 が動いたフレームだけ（StageCtx::fog へ）
        bool                      fogValid    = false;
    } wiring;
    wiring.app = this;
    struct StageStateOps { CommandList* cl; RenderTarget* rt; TrackedState* depth; RenderTarget* vel; } stateOps{m_commandList.get(), sceneRT, &depthState, nullptr};   // vel: W2-C1（RQ-C13）AfterTranslucent の速度 RT
    auto runStage = [&](Stage st)
    {
        if (!m_features || m_features->Empty(st)) return;
        StageCtx sc{};
        sc.cmd        = nativeCmdList;
        sc.view       = &view;
        sc.internalW  = rW;  sc.internalH = rH;
        sc.outW       = m_postW; sc.outH = m_postH;
        sc.frameIndex = frameIndex;
        sc.primary    = primary;
        if (primary && m_backendExt && m_backendExt->csmCache) sc.csmStatic = m_backendExt->csmCache->View();   // W2-C5（null = 静的層なし）
        if (primary && wiring.fogValid) sc.fog = &wiring.fog;   // W2-C7（積分の SRV。V2 が動いたフレームだけ。null = 従来）
        // sceneColor は RENDER_TARGET に遷移してクリアした後（BeforeForwardOpaque 以降）だけ有効。それ以前は読み取り状態で未描画。
        if (wiring.sceneValid)
        {
            sc.sceneColor      = sceneRT->GetResource();
            sc.sceneRtv        = sceneRT->GetRtv();
            sc.sceneColorState = sceneRT->GetState();
            sc.TransitionSceneColorFn = [](void* u, D3D12_RESOURCE_STATES to)
            { auto* o = static_cast<StageStateOps*>(u); o->rt->Transition(*o->cl, to); };
        }
        if (wiring.depthValid)
        {
            sc.depth         = depthRes;
            sc.depthResState = depthState.state;
            if (depthSrvIndex != 0xFFFFFFFFu) sc.depthSrv = m_srvHeap->GetGpuHandle(depthSrvIndex);
            sc.TransitionDepthFn = [](void* u, D3D12_RESOURCE_STATES to)
            { auto* o = static_cast<StageStateOps*>(u); o->depth->Require(*o->cl, to); };
        }
        sc.stateUser = &stateOps;
        // FU-E-21: AfterTranslucent だけ、読み取り専用 DSV を渡す（VFX のハードウェア深度テスト用）。
        if (st == Stage::AfterTranslucent && wiring.depthValid && depthRes && m_graphicsDevice)
            sc.depthDsvReadOnly = AcquireStageReadOnlyDsv(m_graphicsDevice->GetDevice(), depthRes);
        if (wiring.hiZSrv != 0xFFFFFFFFu)      sc.hiZSrv      = m_srvHeap->GetGpuHandle(wiring.hiZSrv);
        if (wiring.velocitySrv != 0xFFFFFFFFu) sc.velocitySrv = m_srvHeap->GetGpuHandle(wiring.velocitySrv);
        // W2-C1 / RQ-C13: AfterTranslucent の主ビューで、速度プリパスがあるフレームだけ速度 RT へ書く口を渡す（読み取り専用 DSV と同じ場所）。
        //   入口は読み取り状態（velocitySrv と同じ）。機能は RequireVelocity(RENDER_TARGET) で遷移し、出口でここが入口の状態へ戻す。
        RenderTarget* const stageVelRt = (st == Stage::AfterTranslucent && primary && wiring.velocitySrv != 0xFFFFFFFFu && m_taaPass)
                                             ? m_taaPass->GetVelocityRT() : nullptr;
        const D3D12_RESOURCE_STATES entryVelState = stageVelRt ? stageVelRt->GetState() : D3D12_RESOURCE_STATE_COMMON;
        stateOps.vel = stageVelRt;
        if (stageVelRt)
        {
            sc.velocityRtv   = stageVelRt->GetRtv();
            sc.velocityState = entryVelState;
            sc.TransitionVelocityFn = [](void* u, D3D12_RESOURCE_STATES to)
            { auto* o = static_cast<StageStateOps*>(u); o->vel->Transition(*o->cl, to); };
        }
        sc.perFrameGpuVa = stagePfVa;
        sc.perFrameCpu   = stagePfCpu;   // const（読み取り専用）
        sc.descriptors   = m_srvHeap.get();
        if (m_iblReady && m_iblBaker && m_iblBaker->HasEnvironment()) sc.skyIrradianceSrv = m_iblBaker->GetIrradianceSrv();
        sc.timer         = passCtx.timer;
        // コンタクトシャドウの差し込み口 / 今のフォワード PSO の選び方
        sc.contactShadow = &wiring.contactShadow;
        ForwardPsoProvider fpp;
        {
            auto P = [](const PipelineState* p) -> ID3D12PipelineState* { return p ? p->Get() : nullptr; };
            fpp.staticMesh = {P(m_pipelineState.get()), P(m_pipelineStateLEqual.get()), P(m_pipelineStateMask.get()),
                              P(m_pipelineStateMaskLEqual.get()), P(m_pipelineStateBlend.get())};
            fpp.skinned    = {P(m_skinnedPipelineState.get()), P(m_skinnedPipelineStateLEqual.get()), P(m_skinnedPipelineStateMask.get()),
                              P(m_skinnedPipelineStateMaskLEqual.get()), P(m_skinnedPipelineStateBlend.get())};
            fpp.depthPrepassActive = wiring.prepassActive;
        }
        sc.forwardPso = &fpp;
        // 灯の追加 / ミップバイアス / 速度プリパス要求。ライト収集・b1・速度判定より前のステージだけ効く（ヘッダに記載）。
        sc.self = &wiring;
        if (primary)
        {
            sc.AppendClusterLights = [](void* self, const ClusterLight* l, u32 n)
            { auto* w = static_cast<StageWiring*>(self); for (u32 i = 0; i < n; ++i) w->lights.push_back(l[i]); };
            sc.SetTexMipBiasFn = [](void* self, float b)
            { auto* w = static_cast<StageWiring*>(self); w->app->m_texMipBias = b; };
            sc.velocityPrepassRequest = &wiring.velocityReq;
        }
        const D3D12_RESOURCE_STATES entrySceneState = sceneRT->GetState();
        const D3D12_RESOURCE_STATES entryDepthState = depthState.state;
        m_features->Run(st, sc);
        // 機能が遷移していたら入口の状態へ戻す（後段の既存コードは入口の状態を前提にしている）。
        if (wiring.depthValid) depthState.Require(*m_commandList, entryDepthState);
        if (wiring.sceneValid) sceneRT->Transition(*m_commandList, entrySceneState);
        if (stageVelRt) stageVelRt->Transition(*m_commandList, entryVelState);   // W2-C1: 速度 RT も入口の状態へ（Transition は同じ状態なら何もしない）
        stateOps.vel = nullptr;
        // 機能が張り替えたかもしれないので、後段のために SRV ヒープだけ張り直す。
        m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
    };
    if (primary && m_features) m_features->SyncResize(rW, rH, m_postW, m_postH);

    // ===== 物理ベース大気 A1: LUT 更新 + IBL 増分再ベイク（主ビューだけ・影パスより前）=====
    // ★atmosphere.enabled=false（既定）なら即 return ＝ コマンドは 1 命令も増えない。IBL の派生（t5..t7）は影・フォワード・SSGI・DDGI より前に更新される。
    if (primary) AtmosphereRecordFrame(view, frameIndex, nativeCmdList);

    // ===== GI S4: DDGI のカメラ追従（スクロール格子 + 2 カスケード）と更新の間引きの計画（主ビューだけ。b1 を書く前）=====
    // GI モード New のときだけ窓を動かす。Legacy は何もしない（従来の固定格子）。
    if (primary && m_ddgi)
    {
        // 前方向 = ビュー行列（LH・行優先）の第 3 列。窓を地面寄りへ置く地面レイが使う。
        const XMFLOAT3 viewFwd{view.view._13, view.view._23, view.view._33};
        m_ddgi->SetDeterministic(Sub<PlayState>().deterministicCapture);   // DF-W1-R1B-03: 撮影中は GPU 時間の実測で更新プローブ数を決めない
        m_ddgi->PlanFrame(qualitytuning::Ddgi(m_scene->GetDdgiSettings()), m_scene->GetGiSettings().mode == GiMode::New, viewPos, viewFwd,
                          m_gpuTimer ? m_gpuTimer->GetMs(GpuTimer::Ddgi) : 0.0f);
    }

    // ===== 植生 F1: レイヤー収集 + GPU カリング（主ビュー + 影カスケード 0/1）。影パスより前 =====
    // ★FoliageLayer が 1 つも無いシーンでは foliageOn が false ＝ 以降の植生の呼び出しは全部スキップされ、コマンドは 1 命令も増えない。
    const bool foliageOn = FoliageActive();
    if (foliageOn)
    {
        const bool foliageShadows = view.Has(kViewShadows) && m_scene && m_scene->GetShadowsEnabled() && !viewOrtho;
        FoliageBeginAndCull(nativeCmdList, view, frameIndex, totalTime, foliageShadows);
    }

    // 点光源の影の中身の鍵（灯の位置・range と、範囲に入る描画物）。同じ間は影マップを描き直さない。dynamic = 範囲で何かが動いている
    auto pointShadowKey = [this](const XMFLOAT3& pos, f32 range, bool& dynamic) -> u64
    {
        auto fnv = [](u64 h, const void* p, size_t n) {
            const u8* b = static_cast<const u8*>(p);
            for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
            return h;
        };
        u64 h = 1469598103934665603ull;
        h = fnv(h, &pos, sizeof(pos));
        h = fnv(h, &range, sizeof(range));
        u64 itemSum = 0;
        const XMVECTOR lp = XMLoadFloat3(&pos);
        for (const DrawItem& it : m_drawItems)
        {
            if (it.alphaClass == 2u) continue;
            if (it.renderer && !it.renderer->castShadows) continue;   // 影に入らない物は動いても描き直さない
            const f32 d = XMVectorGetX(XMVector3Length(XMVectorSubtract(XMLoadFloat3(&it.center), lp)));
            if (d > range + it.radius) continue;
            // ★描画リストの並び順に依存させない（1 個ずつのハッシュを足し合わせる）。並びは同点の
            //   ソートで毎フレーム揺れることがあり、順に混ぜると鍵が毎フレーム変わって 16 灯 × 6 面を
            //   全部描き直していた（UE 版の建築 3,472 体を入れたシーンで影の描画コール 5 万/フレーム）。
            u64 hi = fnv(1469598103934665603ull, &it.guid, sizeof(it.guid));
            hi = fnv(hi, &it.world, sizeof(it.world));
            itemSum += hi * 0x9E3779B97F4A7C15ull + (hi >> 29);
            if (it.skin || it.hasNodeAnim
                || std::memcmp(&it.world, &it.prevWorld, sizeof(it.world)) != 0)
                dynamic = true;
        }
        return fnv(h, &itemSum, sizeof(itemSum));
    };
    // 点光源の影の 6 面（D3D キューブ面順: +X,-X,+Y,-Y,+Z,-Z）
    auto pointShadowSlices = [this](XMVECTOR pos, f32 range, u32 slot, ShadowMapPass::Slice* out)
    {
        static const XMFLOAT3 kFaceDir[6] = {
            { 1,  0,  0}, {-1,  0,  0}, { 0,  1,  0}, { 0, -1,  0}, { 0,  0,  1}, { 0,  0, -1},
        };
        static const XMFLOAT3 kFaceUp[6] = {
            {0, 1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {0, 1, 0}, {0, 1, 0},
        };
        const XMMATRIX faceProj = XMMatrixPerspectiveFovLH(XM_PIDIV2, 1.0f, 0.1f, range);
        for (u32 f = 0; f < 6; ++f)
        {
            const XMMATRIX faceView = XMMatrixLookToLH(pos, XMLoadFloat3(&kFaceDir[f]), XMLoadFloat3(&kFaceUp[f]));
            out[f].dsv = m_pointShadowDsvHandles[slot * 6 + f];
            XMStoreFloat4x4(&out[f].viewProj, faceView * faceProj);
        }
    };

    if (view.Has(kViewShadows))
    {
        // ===== スポットライト影スロット割当（castShadows なライトをカメラに近い順で最大kMaxShadowSpot灯）=====
        // 結果は m_spotShadowViewProj[] / m_spotShadowEntity[] に格納し、直後の影パス描画と
        // 後段のライト収集(shadowIndex書き込み)の両方で使う。
        m_numSpotShadowSlots = 0;
        {
            auto& reg = m_scene->GetRegistry();
            struct SpotShadowCandidate { entt::entity e; f32 distSq; };
            std::vector<SpotShadowCandidate> candidates;
            XMFLOAT3 camPosF3 = viewPos;
            XMVECTOR camPos = XMLoadFloat3(&camPosF3);
            auto slView = reg.view<const dx12e::SpotLight, const Transform>();
            for (auto [e, sl, tf] : slView.each())
            {
                if (!sl.castShadows) continue;
                XMMATRIX world = (tf.parent != entt::null)
                    ? ComputeWorldMatrix(reg, e) : tf.GetWorldMatrix();
                XMVECTOR d = XMVectorSubtract(world.r[3], camPos);
                candidates.push_back({e, XMVectorGetX(XMVector3LengthSq(d))});
            }
            std::sort(candidates.begin(), candidates.end(),
                     [](const auto& a, const auto& b) { return a.distSq < b.distSq; });

            const u32 n = (std::min)(static_cast<u32>(candidates.size()), kMaxShadowSpot);
            for (u32 i = 0; i < n; ++i)
            {
                entt::entity e = candidates[i].e;
                const auto& sl = reg.get<const dx12e::SpotLight>(e);
                const auto& tf = reg.get<const Transform>(e);
                XMMATRIX world = (tf.parent != entt::null)
                    ? ComputeWorldMatrix(reg, e) : tf.GetWorldMatrix();
                XMVECTOR pos = world.r[3];
                XMVECTOR dir = XMVector3Normalize(XMLoadFloat3(&sl.direction));
                // dir がワールドYにほぼ平行だと LookToLH の up ベクトルが縮退するので切り替える。
                XMVECTOR up = (std::fabs(XMVectorGetY(dir)) > 0.99f)
                    ? XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f) : XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);

                f32 outerDeg = (std::max)(sl.outerConeDeg, sl.innerConeDeg);
                f32 fov = (std::min)(XMConvertToRadians(outerDeg) * 2.0f * 1.02f, XMConvertToRadians(170.0f));
                f32 range = (std::max)(sl.range, 0.2f);

                XMMATRIX lightView = XMMatrixLookToLH(pos, dir, up);
                XMMATRIX lightProj = XMMatrixPerspectiveFovLH(fov, 1.0f, 0.1f, range);
                XMStoreFloat4x4(&m_spotShadowViewProj[i], lightView * lightProj);
                m_spotShadowEntity[i] = e;
            }
            m_numSpotShadowSlots = n;
        }

        runStage(Stage::BeforeShadows);
        gpuBegin(GpuTimer::Shadows);
        m_passBucket = primary ? &m_passShadow : &m_passOther;
        // ヒープ / ルートシグネチャ / 遷移 / ビューポート / クリアは ShadowMapPass が張る
        // （RenderPass.h の状態の契約）。ここは「どのスライスをどの viewProj で描くか」だけ。
        // 描く中身は 3 種とも RenderDepthOnlyScene（影 PSO / 1 段粗い LOD / MASK は ShadowMask）。
        // W1-C6: epic=true は Epic の動的 CSM 用の D16 / DepthClip=FALSE の PSO 束（UpdateEpicCsm が作る）で描く。
        EpicCsmState* const epicSt = (m_backendExt && m_backendExt->epicCsm.active && m_backendExt->epicCsm.psosValid) ? &m_backendExt->epicCsm : nullptr;
        const DepthMaskPsos epicMaskPsos{ epicSt ? epicSt->maskStat.get() : nullptr, epicSt ? epicSt->maskInst.get() : nullptr,
                                          epicSt ? epicSt->maskSkin.get() : nullptr };
        auto shadowDepth = [&](bool skipRtCovered, bool epic = false)
        {
            return [&, skipRtCovered, epic](const ShadowMapPass::Slice& s)
            {
                if (epic && epicSt)
                {
                    RenderDepthOnlyScene(XMLoadFloat4x4(&s.viewProj), *epicSt->stat, *epicSt->skin,
                                         /*updateSkinning*/ false, frameIndex, /*lodBias*/ 1,
                                         epicSt->inst.get(), /*prepass*/ nullptr,
                                         skipRtCovered, /*cascadeTexelWorld*/ s.texelWorld,
                                         &epicMaskPsos);
                    return;
                }
                RenderDepthOnlyScene(XMLoadFloat4x4(&s.viewProj),
                                     *m_shadowPipelineState, *m_shadowSkinnedPipelineState,
                                     /*updateSkinning*/ false, frameIndex, /*lodBias*/ 1,
                                     m_shadowPipelineStateInst.get(), /*prepass*/ nullptr,
                                     skipRtCovered, /*cascadeTexelWorld*/ s.texelWorld,
                                     &shadowMaskPsos);
            };
        };

        // ===== スポットライト影パス =====
        if (m_scene && m_scene->GetShadowsEnabled() && m_numSpotShadowSlots > 0)
        {
            std::array<ShadowMapPass::Slice, kMaxShadowSpot> slices{};
            for (u32 i = 0; i < m_numSpotShadowSlots; ++i)
            {
                slices[i].dsv      = m_spotShadowDsvHandles[i];
                slices[i].viewProj = m_spotShadowViewProj[i];
            }
            ShadowMapPass::Inputs si{};
            si.name       = "SpotShadows";
            si.map        = m_spotShadowMap.Get();
            si.size       = kSpotShadowMapSize;
            si.rootSig    = m_rootSignature.get();
            si.slices     = slices.data();
            si.sliceCount = m_numSpotShadowSlots;
            si.drawDepth  = shadowDepth(/*skipRtCovered*/ false);
            ShadowMapPass(std::move(si)).Execute(passCtx);
        }

        // ===== ポイントライト影スロット割当 + 静的キャッシュ（2026-11-06 作り直し）=====
        // 旧: castShadows な灯をカメラに近い順で 2 灯、毎フレーム 12 面を描き直していた。
        //     → 屋内の天井灯 50 灯のうち影が付くのは 2 灯だけで、残りは壁を抜けて隣の部屋まで照らしていた。
        // 新: 最大 kMaxShadowPoint(16) 灯。スロットは詰めずに居座らせ、中身（灯の位置・range・範囲に入る
        //     描画物の guid とワールド行列）が前回と同じなら描き直さない。動く物・スキンドが範囲に入って
        //     いる灯だけ毎フレーム描く（上限 kMaxDynamicPointPerFrame 灯。超えた分は前の絵のまま）。
        // 優先度は「カメラが灯の影響球からどれだけ外にいるか」(max(0, dist - range))。中にいる灯が最優先。
        m_numPointShadowSlots = kMaxShadowPoint;
        m_pointShadowRenderedFaces = 0;
        std::array<bool, kMaxShadowPoint> pointNeedsRender{};
        {
            auto& reg = m_scene->GetRegistry();
            struct PointShadowCandidate { entt::entity e; f32 prio; XMFLOAT3 pos; f32 range; };
            std::vector<PointShadowCandidate> candidates;
            XMFLOAT3 camPosF3 = viewPos;
            XMVECTOR camPos = XMLoadFloat3(&camPosF3);
            auto plShadowView = reg.view<const dx12e::PointLight, const Transform>();
            for (auto [e, pl, tf] : plShadowView.each())
            {
                if (!pl.castShadows) continue;
                if (eflags::IsDisabled(reg, e)) continue;
                XMMATRIX world = (tf.parent != entt::null)
                    ? ComputeWorldMatrix(reg, e) : tf.GetWorldMatrix();
                PointShadowCandidate c{};
                c.e = e;
                XMStoreFloat3(&c.pos, world.r[3]);
                c.range = (std::max)(pl.range, 0.2f);
                const f32 dist = XMVectorGetX(XMVector3Length(XMVectorSubtract(world.r[3], camPos)));
                c.prio = (std::max)(0.0f, dist - c.range) * 1000.0f + dist;   // 球の外までの距離が主、実距離で同点を割る
                candidates.push_back(c);
            }
            std::sort(candidates.begin(), candidates.end(),
                      [](const auto& a, const auto& b) { return a.prio < b.prio; });
            if (candidates.size() > kMaxShadowPoint) candidates.resize(kMaxShadowPoint);

            // 居座り: 選ばれ続けている灯は前と同じスロット。外れた灯のスロットを空けて新顔へ回す。
            std::array<int, kMaxShadowPoint> slotOfCand; slotOfCand.fill(-1);
            std::array<bool, kMaxShadowPoint> slotTaken{};
            for (size_t ci = 0; ci < candidates.size(); ++ci)
                for (u32 s = 0; s < kMaxShadowPoint; ++s)
                    if (m_pointShadowCache[s].e == candidates[ci].e && !slotTaken[s])
                    { slotOfCand[ci] = static_cast<int>(s); slotTaken[s] = true; break; }
            for (size_t ci = 0; ci < candidates.size(); ++ci)
            {
                if (slotOfCand[ci] >= 0) continue;
                for (u32 s = 0; s < kMaxShadowPoint; ++s)
                    if (!slotTaken[s])
                    {
                        slotOfCand[ci] = static_cast<int>(s); slotTaken[s] = true;
                        m_pointShadowCache[s] = {candidates[ci].e, 0, false};
                        break;
                    }
            }
            for (u32 s = 0; s < kMaxShadowPoint; ++s)
            {
                if (!slotTaken[s]) m_pointShadowCache[s] = {};   // 空き（e=null で shadowIndex が付かない）
                m_pointShadowEntity[s] = m_pointShadowCache[s].e;
            }

            // 中身のハッシュ（FNV-1a 64）。範囲に入る描画物だけを見る（半透明 = alphaClass 2 は影に入らない）。
            constexpr u32 kMaxDynamicPointPerFrame = 6;
            u32 dynamicBudget = kMaxDynamicPointPerFrame;
            for (size_t ci = 0; ci < candidates.size(); ++ci)   // 優先度順 = 動的の予算も近い灯から使う
            {
                const auto& c = candidates[ci];
                const u32 s = static_cast<u32>(slotOfCand[ci]);
                bool dynamic = false;
                const u64 h = pointShadowKey(c.pos, c.range, dynamic);
                auto& cache = m_pointShadowCache[s];
                if (!cache.valid || cache.key != h)
                    pointNeedsRender[s] = true;                    // 新顔・配置が変わった（静的でも 1 回は描く）
                else if (dynamic && dynamicBudget > 0)
                {
                    pointNeedsRender[s] = true;                    // 中で何かが動いている（スキンド等）
                    --dynamicBudget;
                }
                cache.key = h;
            }
        }

        // ===== ポイントライト影パス（灯ごとに6面。D3Dキューブ面順: +X,-X,+Y,-Y,+Z,-Z）=====
        // 描くのは pointNeedsRender のスロットだけ。描かないスロットのスライスは前フレームの中身が残る
        // （ShadowMapPass はスライスごとにクリアするので、描かないスライスには触れない）。
        if (m_scene && m_scene->GetShadowsEnabled())
        {
            std::array<ShadowMapPass::Slice, kMaxShadowPoint * 6> slices{};
            u32 sliceCount = 0;
            auto& reg = m_scene->GetRegistry();
            for (u32 i = 0; i < kMaxShadowPoint; ++i)
            {
                if (!pointNeedsRender[i]) continue;
                entt::entity e = m_pointShadowEntity[i];
                if (e == entt::null || !reg.valid(e)) continue;
                const auto& pl = reg.get<const dx12e::PointLight>(e);
                const auto& tf = reg.get<const Transform>(e);
                XMMATRIX world = (tf.parent != entt::null)
                    ? ComputeWorldMatrix(reg, e) : tf.GetWorldMatrix();
                XMVECTOR pos = world.r[3];
                pointShadowSlices(pos, (std::max)(pl.range, 0.2f), i, &slices[sliceCount]);
                sliceCount += 6;
                m_pointShadowCache[i].valid = true;
            }
            if (sliceCount > 0)
            {
                ShadowMapPass::Inputs pi{};
                pi.name       = "PointShadows";
                pi.map        = m_pointShadowMap.Get();
                pi.size       = kPointShadowMapSize;
                pi.rootSig    = m_rootSignature.get();
                pi.slices     = slices.data();
                pi.sliceCount = sliceCount;
                pi.drawDepth  = shadowDepth(/*skipRtCovered*/ false);
                ShadowMapPass(std::move(pi)).Execute(passCtx);
            }
            m_pointShadowRenderedFaces = sliceCount;
        }

        // ===== シャドウパス（CSM: カスケード毎に kNumCascades 回描画）=====
        // シーンで影 OFF / 正射カメラのときは丸ごとスキップ＝(全アクティブ敵 × 4カスケード)の
        // ドローと 2048²×4 のデプスフィルを撤廃（lv35 の主因）。m_shadowMap は生成時 PSR のまま＝
        // forward の t4 バインドは有効（センチネルで読まれないので未クリアでも安全）。
        if (m_scene && m_scene->GetShadowsEnabled() && !viewOrtho)
        {
            // W2-C5: 静的層（キャッシュ）の更新。mode 0（既定）は csmCache が null で何もしない。描くのは CsmStaticCache が決めた片だけ。
            if (primary && m_backendExt && m_backendExt->csmCache)
                AppAccess::CsmStaticCacheRecord(*this, nativeCmdList, frameIndex, lightDirF3, view.view, view.position, viewNear);
            // skinningBuffer はフレーム先頭で全 SkeletalAnimation を一括 Update 済み
            // （シャドウパスは影OFF/正射カメラでスキップされるため、ここでは更新しない）。
            // ★RT サン影が有効なフレームは、CSM は「RT が担当できないもの」だけを描く
            //   （スキンド / 半透明）。担当を排他にすることで、フォワードの min() 合成が
            //   静的ジオメトリのアクネ・peter-panning・カスケード境界を完全に消す。
            //   副産物として CSM のドロー数も大きく減る。
            // texelWorld = このカスケードの 1 テクセルが何メートルか。遠カスケードほど大きくなり、
            //   そこへフル解像度のメッシュを投げる無駄を passLod が落とす。
            const u32 csmCount = epiccsm::CascadeCount(epicSt != nullptr);   // Epic = 3（D16）、旧経路 = 4（D32）
            std::array<ShadowMapPass::Slice, kNumCascades> slices{};
            for (u32 ci = 0; ci < csmCount; ++ci)
            {
                slices[ci].dsv        = m_shadowDsvHandles[ci];
                slices[ci].viewProj   = m_cascadeViewProj[ci];
                slices[ci].texelWorld = 2.0f * m_cascadeRadius[ci] / static_cast<f32>(m_shadowMapSize);
            }
            ShadowMapPass::Inputs csmIn{};
            csmIn.name       = "Csm";
            csmIn.map        = m_shadowMap.Get();
            csmIn.size       = m_shadowMapSize;
            csmIn.rootSig    = m_rootSignature.get();
            csmIn.slices     = slices.data();
            csmIn.sliceCount = csmCount;
            csmIn.drawDepth  = shadowDepth(/*skipRtCovered*/ m_rtShadowActiveThisFrame, /*epic*/ epicSt != nullptr);
            // 植生: 近距離の 2 カスケードへ ExecuteIndirect で描く（遠い LOD は影を落とさない）。ShadowMapPass はスライスを 0..n-1 の順に呼ぶ。
            u32 foliageCsmSlice = 0;
            if (foliageOn)
            {
                auto baseDraw = csmIn.drawDepth;
                const bool epicMapOn = (epicSt != nullptr);
                csmIn.drawDepth = [this, nativeCmdList, baseDraw, &foliageCsmSlice, epicMapOn](const ShadowMapPass::Slice& sl)
                {
                    baseDraw(sl);
                    // PSO の DSV 形式が影マップ（D16 / D32）と合わないときは描かない（作成直後の 1 フレームの追従遅れ。UpdateEpicCsm が次の先頭で追いつく）
                    if (foliageCsmSlice < 2 && m_foliage && m_foliage->ShadowEpicOn() == epicMapOn) FoliageDrawShadow(nativeCmdList, foliageCsmSlice, sl.viewProj);
                    ++foliageCsmSlice;
                };
            }
            CpuScopeTimer _tShadow(cpuSlot(CpuShadowRec)); DX12_PROFILE_ZONE_N("Rec/Shadows");
            // 仮想ジオメトリの影（2026-11-10）: VG の物は CSM へ VG の実ジオメトリで描く（プロキシは外す）。
            //   ★RT サン影のフレームは CSM が静的物を描かない（skipRtCovered）＝ VG の影も描かない（RT は TLAS のプロキシ）。
            const bool vgShadow = primary && !m_rtShadowActiveThisFrame && PrepareVirtualGeometryShadow(viewPos);
            Sub<VgState>().shadowSkipProxies = vgShadow;
            Sub<VgState>().shadowSlice = 0;
            if (vgShadow)
            {
                // スライス番号（= カスケード番号）を RenderDepthOnlyScene へ渡す（そのカスケードで VG が描く物のプロキシを外す）
                auto inner = csmIn.drawDepth;
                csmIn.drawDepth = [this, inner, slice = 0u](const ShadowMapPass::Slice& sl) mutable { Sub<VgState>().shadowSlice = slice++; inner(sl); };
            }
            // W2-C5: 静的層が全カスケード有効なら、動的 CSM は静的な物を描かない（C6 が読む側を結んだときだけ true。C5 は常に false）
            CsmStaticCache* const csmCacheW = (m_backendExt && m_backendExt->csmCache) ? m_backendExt->csmCache.get() : nullptr;
            // W2-C6: High（mode 2）は、静的層を読む側（V2 のフォワード系）が全部そろっているときだけ動的 CSM から静的な物を外す。
            //   水とフォグ（froxel）は今は動的 CSM しか読まない（C7 が静的層を読むまで）ので、どちらかがあるフレームは外さない（影が消えない側へ倒す）。
            if (csmCacheW)
            {
                const ShadowPcssSettings& pcsC6 = m_scene->GetShadowPcssSettings();
                csmCacheW->SetDynamicSkipsStatic(epiccsm::StaticLayerReceives(epicSt != nullptr && pcsC6.epicDynamicCsm && AppAccess::EpicCsmSceneV2(), pcsC6.staticCacheMode, csmCacheW->Mode(), csmCacheW->Created())
                                                 && !m_water && !m_scene->GetVolumetricFogSettings().enabled);
            }
            if (csmCacheW && csmCacheW->DynamicSkipsStatic()) csmCacheW->Override().filter = CsmStaticCache::PassOverride::Filter::ExcludeStatic;
            ShadowMapPass(std::move(csmIn)).Execute(passCtx);
            if (csmCacheW) csmCacheW->Override() = CsmStaticCache::PassOverride{};
            Sub<VgState>().shadowSkipProxies = false;
            Sub<VgState>().shadowActiveThisFrame = false;
            if (vgShadow)
            {
                m_commandList->TransitionResource(m_shadowMap.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                gpuBegin(GpuTimer::VgShadow);
                Sub<VgState>().shadowActiveThisFrame = RunVirtualGeometryShadowCsm(nativeCmdList, frameIndex);
                gpuEnd(GpuTimer::VgShadow);
                m_commandList->TransitionResource(m_shadowMap.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                // VG は専用のルートシグネチャ / ビューポートを張ったまま返る。以降のパスは自分で張り直す（DepthPrepassPass ほか）が、念のため戻す
                m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
                m_commandList->SetRootSignature(*m_rootSignature);
            }
        }

        gpuEnd(GpuTimer::Shadows);
        m_passBucket = &m_passOther;
        runStage(Stage::AfterShadows);
    }   // kViewShadows

    // ===== メインパス（オフスクリーン RT へ描画）=====

    // ===== 深度プリパス → SSAO / コンタクトシャドウ（透視のみ。2D 正射ビューや無効時は素通し）=====
    // どちらもカメラ視点の深度を m_depthBuffer へ先に完成させてから、その深度を読んで作る。
    // プリパスは 1 回だけ走らせて 2 つのパスで共有する。
    const SSAOSettings& ssaoCfg = m_scene->GetSSAOSettings();
    const ContactShadowSettings& csCfg = m_scene->GetContactShadowSettings();
    // SSAO は透視前提（深度線形化が透視射影に依存）。正射カメラ（俯瞰ゲーム/2Dビュー）では
    // AO 計算が壊れて全面 AO≈0 になり、ambient を黒く潰す（ゲームだけ真っ暗の原因）。→ 正射は無効化。
    // コンタクトシャドウもビュー空間でレイを飛ばす＝同じ理由で透視限定。
    // ★view2D はエディタの主ビューの状態（2D ビューのトグル）なので主ビューにだけ効かせる。
    const bool screenSpaceOn = view.Has(kViewScreenSpace);
    const bool viewSupportsScreenSpace = screenSpaceOn
                                       && !(primary && m_editorCtx && m_editorCtx->view2D)
                                       && !viewOrtho;
    // DXR（計画09）。深度からワールドを復元してレイを飛ばすので、こちらも深度プリパスが要る。
    // ★m_rtShadowActiveThisFrame / rtAoActive は BuildDrawList 直後の TLAS 構築ブロックで
    //   既に確定している（CSM の排他描画の判定に先に必要だったため）。ここで作り直さないこと。
    // ★RT の画面パスの出力は主ビューの解像度で 1 枚ずつしか無いので、画面空間の機能が
    //   無いビュー（カメラプレビュー等）では走らせない（＝RT 影 / RT-AO の枠は白のまま）。
    const bool useRtShadow = screenSpaceOn && m_rtShadowActiveThisFrame && m_rtScene && m_rtScene->IsReady();
    // W3-C5 / LS-07: SSILVB（ssgi.algorithm=1）。t8（AO）と t17（間接拡散）の両方を 1 本で作るので、走るフレームは SSAO・SSGI・RT-AO を止める。
    //   用意できない（V2 でない / 正射 / 副ビュー / シェーダが読めない）ときは false = 従来の経路のまま。
    const bool useSsilvb = primary && viewSupportsScreenSpace && m_screenSpaceGi && m_gbufferRT && m_taaPass && m_taaPass->GetVelocityRT()
                         && m_velocityPSO && m_velocityPSOSkinned
                         && rW == m_gbufferRT->GetWidth() && rH == m_gbufferRT->GetHeight()
                         && AppAccess::SsilvbWanted(*this) && m_screenSpaceGi->Lighting().Prepare(nativeCmdList);
    if (primary && m_screenSpaceGi && !useSsilvb) m_screenSpaceGi->Lighting().MarkIdle();
    const bool useRtAo     = screenSpaceOn && rtAoActive && m_rtScene && m_rtScene->IsReady() && !useSsilvb;
    const bool useRtDebug  = screenSpaceOn && view.Has(kViewDebugDraw)
                           && m_rtScene && m_rtScene->IsReady() && m_rtScreenPass
                           && (m_renderDebugMode == static_cast<u32>(RenderDebugMode::RtHit)
                            || m_renderDebugMode == static_cast<u32>(RenderDebugMode::RtDiff)
                                || m_renderDebugMode == static_cast<u32>(RenderDebugMode::RtAlbedo));

    // ★RT-AO が走るフレームは SSAO を走らせない（どちらも同じ t8 枠へ書くので後勝ちになるだけ）。
    //   ただし aoCombineWithSsao のときは min 合成の相手として SSAO の結果が要るので走らせる。
    const bool useSSAO = ssaoCfg.enabled && m_ssaoPass && m_ssaoPass->IsReady()
                       && viewSupportsScreenSpace && !useSsilvb
                       && (!useRtAo || m_scene->GetRtSettings().aoCombineWithSsao);
    // ★RT 影が走るフレームはコンタクトシャドウを走らせない。どちらも同じ t11 枠へ書くので
    //   先に書いた方が捨てられるだけ（RT 影は接地の遮蔽も正しく拾うので上位互換）。
    const bool useContactShadow = (csCfg.enabled || csCfg.localLights) && m_contactShadowPass
                                && m_contactShadowPass->IsReady()
                                && viewSupportsScreenSpace && (!useRtShadow || csCfg.mode == 1);   // W2-RQ-C17: mode=1（LS-03）は RT 影と併用できる
    // 雲の影（atmosphere.clouds.enabled && shadows）。深度から世界位置を出して影マスク(t11)に掛けるので深度プリパスが要る。
    // RT 影 / コンタクトシャドウが無いフレームでも、このパスが作る R8 を t11 にする（フォワードのシェーダは無改造）。
    const bool useCloudShadow = primary && viewSupportsScreenSpace && AtmosphereCloudShadowWanted(view);
    // SSR / SSGI（計画04）。G-Buffer と前フレームカラーが要るので、有効なら速度プリパスを走らせる。
    const SsrSettings&  ssrCfg  = m_scene->GetSsrSettings();
    const SsgiSettings& ssgiCfg = m_scene->GetSsgiSettings();
    // m_iblBaker は SSGI のミス時フォールバック（TextureCube t5）のバインドに必須。
    // 未ベイクでも SRV ブロックは有効なので、居るかどうかだけ見る。
    const bool ssGiReady = m_screenSpaceGi && m_screenSpaceGi->IsReady()
                         && viewSupportsScreenSpace && m_iblBaker != nullptr;
    const bool useSsr    = ssrCfg.enabled  && ssGiReady;
    const bool useSsgi   = ssgiCfg.enabled && ssGiReady && !useSsilvb;
    // RT 反射（R2）。SSR の後段（DDGI 更新のあと）で、t16 と同じ形式の SSR + RT 合成を作る。主ビューだけ。
    // G-Buffer・速度が要るので速度プリパスを要求する。TLAS が建っていない / DXR 非対応 / 正射 / 2D ビューでは走らない。
    const bool useRtRefl = primary && viewSupportsScreenSpace && ddgiTlasOk
                         && m_scene->GetRtSettings().reflectionsEnabled
                         && m_rtReflection && m_rtReflection->IsReady() && m_ddgi
                         && m_rtScene && m_rtScene->IsReady() && m_gbufferRT && m_taaPass;

    // ★TAA 有効時は SSAO/コンタクトシャドウが無効でも必ずプリパスを走らせる（速度バッファのため）。
    //   新しく深度を要求するパスを足したら、この行に OR で足すこと（00-COORDINATION §2 H2）。
    // ★m_forceDepthPrepass（settings.json "render_depth_prepass" / MCP set_depth_prepass）は
    //   「深度プリパス単独の損得」を測るための A/B スイッチ（計画10 A2）。
    //   viewSupportsScreenSpace を必ず掛けること（正射 / 2D ビューでプリパスを走らせても
    //   意味が無く、LESS_EQUAL の PSO 選択だけが変わって z-fight の温床になる）。
    // Hi-Z オクルージョンカリング。プリパスの深度からピラミッドを作るのでプリパスが前提。
    const bool useHiZ = m_occlusionCulling && m_hiZPass && m_hiZPass->IsReady()
                      && viewSupportsScreenSpace;
    // ★Hi-Z を除いてもプリパスが要るか（診断用。ここが false のときに Hi-Z を ON にすると
    //   オクルージョンのためだけにプリパスが走って描画コールが増える＝損になる）。
    // 機能の速度プリパス要求（BeforeShadows / AfterShadows で RequestVelocityPrepass された）。TAA が無い / 2D ビューでは無視。
    const bool stageVelocityReq = wiring.velocityReq && m_taaPass && viewSupportsScreenSpace;
    const bool prepassWithoutHiZ = useSSAO || useContactShadow || taaActive || useSsr || useSsgi || useSsilvb || useRtRefl
                                 || useRtShadow || useRtAo || useRtDebug || useCloudShadow
                                 || (m_forceDepthPrepass && viewSupportsScreenSpace) || stageVelocityReq;
    // 仮想ジオメトリ P2（GPU カリング・統計のみ）。既定 OFF。HZB の入力に深度が要るのでプリパスを走らせる。
    const bool useVgCull = viewSupportsScreenSpace && VirtualGeometryCullWanted(primary);
    // P3: メッシュシェーダで VG 本体を可視性バッファ + 深度へ描く（対応 GPU + raster=true）。true の間だけプロキシ（DrawItem::vg）を主ビューから外す。
    const bool useVgRaster = useVgCull && VirtualGeometryRasterWanted(primary);
    const bool useDepthPrepass = prepassWithoutHiZ || useHiZ || useVgCull;
    Sub<VgState>().skipProxies = useVgRaster;
    if (primary)
    {
        m_diagPrepassWithoutHiZ = prepassWithoutHiZ;
        m_diagOcclusionActive   = useHiZ;
    }
    // 速度＋G-Buffer モードで走らせるか（PSO 3 本が揃っていることが条件）。
    // ★SSR/SSGI は G-Buffer が必要なので TAA が OFF でもこのモードで走らせる。
    //   速度バッファは書かれるが TAA が読まないだけ（fp16×2ch のフィル 1 枚ぶん ≒ 0.05ms）。
    //   PSO を 3 モードに分けるより安い（00-COORDINATION §5.5）。
    // ★RT-AO も G-Buffer の法線を使う（レイ方向とデノイザの bilateral 重み）。
    //   ここに足さないと G-Buffer が書かれず、AO は ddx/ddy 法線へ落ち、
    //   空間デノイザは丸ごとスキップされる。
    // ★RT 影デノイザ（shadowDenoise）も速度（時間蓄積の再投影）と G-Buffer（空間フィルタの法線）を使う。
    const bool useRtShadowDenoise = useRtShadow && m_scene->GetRtSettings().shadowDenoise && m_taaPass;
    VelocityPrepassReasons velNow;   // 判定は renderer/VelocityPolicy.h（PrepareFrame の前ワールド追跡と同じ関数）
    velNow.taa = taaActive; velNow.stage = stageVelocityReq; velNow.ssr = useSsr; velNow.ssgi = useSsgi || useSsilvb;
    velNow.rtAo = useRtAo; velNow.rtReflections = useRtRefl; velNow.rtShadowDenoise = useRtShadowDenoise;
    const bool velocityPrepass = WantsVelocityPrepass(velNow)
                               && m_velocityPSO && m_velocityPSOSkinned;
    // TAA 解決まで走らせるか。速度が書かれていないフレームでは絶対に解決しない
    // （履歴を速度なしで再投影すると全面がゴーストする）。
    // ★taaActive を必ず併記すること。SSR だけ ON のときに TAA が勝手に効いてしまう。
    // DLSS は主ビューだけ（PrepareFrame が m_dlssThisFrame を決める）。DLSS で解決するフレームは TAA の解決を走らせない。
    const bool dlssResolveActive = primary && m_dlssThisFrame && taaActive && velocityPrepass && m_upscaler != nullptr;
    const bool taaResolveActive = taaActive && velocityPrepass && m_taaPass->IsResolveReady() && !dlssResolveActive
                               && !(primary && Sub<McpIoState>().finalShot.Accumulating());   // 撮影の平均の最中は、履歴を混ぜない
    // 走らないフレームでは履歴を捨てる。TAA を OFF→ON したり 2D ビューを往復したときに
    // 何十フレームも前の絵が半透明で残るのを防ぐ。★履歴は主ビューのものなので主ビューだけが触る。
    if (primary && !taaResolveActive && m_taaPass) m_taaPass->InvalidateHistory();
    // 乱数・ディザを毎フレーム変えるための番号（影・AO・反射のレイの向き、影の円盤の回転）。
    //   決定論キャプチャ中は 0 に固定してビット再現させる。
    //   ただし時間をかけて描く撮影（accumulate）の平均の最中は、何枚目かを使う。0 のままだと全部の標本が同じ粒になり、
    //   何枚平均しても粒が消えない。番号の並びは毎回同じなので「同じ設定なら同じ絵」は変わらない。
    const bool accumNoise = primary && Sub<McpIoState>().finalShot.Accumulating();
    const u32  noiseSeq   = accumNoise ? static_cast<u32>(Sub<McpIoState>().finalShot.accumIndex)
                          : Sub<PlayState>().deterministicCapture ? 0u : static_cast<u32>(m_perfTotalFrames & 0xFFFFull);
    const f32  noisePhase = (taaActive || accumNoise) ? std::fmod(static_cast<f32>(noiseSeq) * 0.61803398875f, 1.0f) : 0.0f;
    u32 aoSrv = m_ssaoWhiteSrvIndex;  // 既定 = 白（AO=1.0 素通し）
    u32 csSrv = m_ssaoWhiteSrvIndex;  // 既定 = 白（遮蔽なし素通し。SSAO と同じ 1x1 白を共用）
    u32 ssrSrv  = DescriptorHeap::kInvalidIndex;   // 無効 = 黒ダミー（RenderSceneMeshes が差し替える）
    u32 ssgiSrv = DescriptorHeap::kInvalidIndex;
    u32 rtDebugSrv = DescriptorHeap::kInvalidIndex;   // render_debug の rt / rtDiff 用
    ScreenSpaceLightingPass::Desc lvbDesc;             // SSILVB（下の生成と、不透明の直後の色の退避で同じ物を使う）
    bool lvbRan = false;

    // ★RAII で囲まない: この関数の残り全部が生存範囲になり、後続の lights 等と
    //   二重計上になる（実際に踏んだ。lights+prepass の合計が workMs を超えた）。
    //   計りたいのは GpuTimer::PrepassSSAO の Begin..End と同じ区間なので明示的に取る。
    const auto _prepassT0 = std::chrono::high_resolution_clock::now();
    gpuBegin(GpuTimer::PrepassSSAO);
    if (primary && !useHiZ) m_foliageHzbValid = false;   // 植生: HZB を作らないフレームでは履歴を捨てる
    if (useDepthPrepass)
    {
        // --- 深度プリパス（カメラ視点で深度へ書く）---
        // ★ラスタライズは camVPJ（ジッタあり）。ここをジッタなしにするとフォワードと
        //   深度がビット一致せず LESS_EQUAL で面が欠落する。
        // 半透明（sortKey==3）はカメラのプリパスから除外する（00-COORDINATION §6 B3）。
        // 影パスは従来どおり半透明も描く＝影の見た目は不変。
        PrepassParams pp{};
        pp.skipTransparent = true;
        pp.jitterNdc       = jitterNdc;
        if (velocityPrepass)
        {
            // 前フレームは「ジッタなし」viewProj。履歴が無い初回は現フレームを使う＝速度0。
            pp.mode = PrepassMode::DepthVelocityGBuffer;
            XMStoreFloat4x4(&pp.prevViewProj,
                m_prevViewProjNJValid ? XMLoadFloat4x4(&m_prevViewProjNoJitter) : camVP);
        }
        {
            DepthPrepassPass::Inputs dp{};
            dp.rootSig         = m_rootSignature.get();
            dp.depthDsv        = depthDsv;
            dp.width           = rW;
            dp.height          = rH;
            dp.velocityGBuffer = velocityPrepass;
            dp.gbuffer         = m_gbufferRT.get();
            dp.taa             = m_taaPass.get();
            dp.drawDepth = [&]()
            {
                // ★MASK は速度パスでも抜くこと。抜かないと板の深度が書かれ、葉の隙間の背後が
                //   forward の LESS_EQUAL で弾かれて真っ黒になる（TAA を入れた時だけ出る不具合）。
                // skinningBuffer は毎フレーム1回どこかで Update されていれば良い（ここでは false）。
                if (velocityPrepass)
                {
                    const DepthMaskPsos velocityMaskPsos{ m_velocityMaskPSO.get(),
                                                          m_velocityMaskPSOInst.get(),
                                                          m_velocityMaskPSOSkinned.get() };
                    RenderDepthOnlyScene(camVPJ, *m_velocityPSO, *m_velocityPSOSkinned,
                                         /*updateSkinning*/ false, frameIndex, /*lodBias*/ 0,
                                         m_velocityPSOInst.get(), &pp,
                                         /*skipRtCovered*/ false, /*cascadeTexelWorld*/ 0.0f,
                                         &velocityMaskPsos);
                }
                else
                {
                    const DepthMaskPsos prepassMaskPsos{ m_depthPrepassMaskPSO.get(),
                                                         m_depthPrepassMaskPSOInst.get(),
                                                         m_depthPrepassMaskPSOSkinned.get() };
                    RenderDepthOnlyScene(camVPJ, *m_depthPrepassPSO, *m_depthPrepassSkinnedPSO,
                                         /*updateSkinning*/ false, frameIndex, /*lodBias*/ 0,
                                         m_depthPrepassPSOInst.get(), &pp,
                                         /*skipRtCovered*/ false, /*cascadeTexelWorld*/ 0.0f,
                                         &prepassMaskPsos);
                }
                // 植生: 深度（速度モードなら速度 + G-Buffer も）。本体と同じ位置・同じディザで描く（穴が開かないように）。
                if (foliageOn) FoliageDrawDepth(nativeCmdList, camVPJ, velocityPrepass, pp.prevViewProj, jitterNdc);
            };
            DepthPrepassPass(std::move(dp)).Execute(passCtx);
        }

        const D3D12_GPU_DESCRIPTOR_HANDLE depthSrvGpuPre = m_srvHeap->GetGpuHandle(depthSrvIndex);

        // --- Hi-Z 深度ピラミッド構築（オクルージョンカリングの入力）---
        // ★ここで作るピラミッドは「今フレーム・今のカメラ」の完全な不透明深度から来る。
        //   深度プリパスは前方パスとビット厳密に一致する（同じ m_drawItems / 同じジッタ付き
        //   camVPJ / 同じ LOD）ので、前フレーム深度の再投影も 2 フェーズ方式も要らない。
        if (useHiZ && primary)
        {
            // 植生の GPU カリングが次フレームの HZB（今フレームの深度から作る）を使えるよう、作った時のジッタ付き VP を覚える
            m_foliageHzbValid = true;
            XMStoreFloat4x4(&m_foliageHzbVP, camVPJ);
        }
        if (useHiZ)
        {
            HiZOcclusionPass::Inputs hz{};
            hz.hiz      = m_hiZPass.get();
            hz.depthSrv = depthSrvGpuPre;
            if (m_occlusionCull && m_occlusionCull->IsReady())
            {
                hz.occlusion = m_occlusionCull.get();
                hz.device    = m_graphicsDevice.get();
                hz.bounds    = &m_occlusionBounds;
                // ★プリパスと同じジッタ付き VP を渡すこと。素の VP を使うと半テクセルずれて、
                //   細い物（手すり・柵・ワイヤ）が明滅する。
                XMStoreFloat4x4(&hz.params.viewProj, camVPJ);
                hz.params.vpX = 0.0f;  hz.params.vpY = 0.0f;
                hz.params.vpW = static_cast<f32>(rW);
                hz.params.vpH = static_cast<f32>(rH);
                hz.params.hzbW = static_cast<f32>(m_hiZPass->GetWidth());
                hz.params.hzbH = static_cast<f32>(m_hiZPass->GetHeight());
                hz.params.mipCount = m_hiZPass->GetMipCount();
            }
            HiZOcclusionPass(hz).Execute(passCtx);
        }

        // --- 仮想ジオメトリ P2: GPU カリング（統計のみ・描かない。既定 OFF）---
        // 専用ルートシグネチャ・専用ヒープの compute。終わったらアプリのヒープを張り直す（中で）。
        if (useVgCull)
        {
            depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            gpuBegin(GpuTimer::VgCull);   // ★P3 以降は「VG 全体」（カリング + ラスタ + HZB 再構築）。内訳は vg_stats.cullGpuMs / raster.gpuMs
            VgRasterIn vgRaster;
            if (useVgRaster)
            {
                vgRaster.active = true;
                vgRaster.depth  = depthRes;
                vgRaster.dsv    = depthDsv;
                vgRaster.toRaster = [&](ID3D12GraphicsCommandList*) { depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_DEPTH_WRITE); };
                vgRaster.toSample = [&](ID3D12GraphicsCommandList*) { depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE); };
            }
            RunVirtualGeometryCull(nativeCmdList, view, frameIndex, depthSrvGpuPre, /*depthReady*/ true, useVgRaster ? &vgRaster : nullptr);
            gpuEnd(GpuTimer::VgCull);
            // 仮想ジオメトリ P4（H2）: VG 画素の速度 + G-Buffer（プリパスが速度 + G-Buffer モードのフレームだけ）。
            //   SSAO / コンタクト / RT / SSR / SSGI / TAA が VG 画素を正しく扱うため、この後ろの全パスより前に書く。
            if (useVgRaster && velocityPrepass) RunVirtualGeometryGBuffer(frameIndex);
        }

        // --- SSAO 生成（depth SRV を読み AO→Blur）---
        if (useSSAO)
        {
            gpuBegin(GpuTimer::SsLighting);
            SsaoGeneratePass::Inputs si{};
            si.ssao     = m_ssaoPass.get();
            si.settings = &ssaoCfg;
            si.depthSrv = depthSrvGpuPre;
            si.proj     = view.proj;
            si.zNear    = viewNear;
            si.zFar     = viewFar;
            si.width    = rW;
            si.height   = rH;
            si.frameSeq = (taaActive || accumNoise) ? noiseSeq : 0u;
            SsaoGeneratePass ssaoPass(si);
            ssaoPass.Execute(passCtx);
            gpuEnd(GpuTimer::SsLighting);
            aoSrv = ssaoPass.ResultSrv();
            // 生成失敗（未準備）時は白ダミー(AO=1.0)へフォールバック。誤テクスチャの読み出しを防ぐ。
            if (aoSrv == DescriptorHeap::kInvalidIndex)
                aoSrv = m_ssaoWhiteSrvIndex;
        }

        // --- コンタクトシャドウ生成（同じ深度を太陽方向へレイマーチ）---
        if (useContactShadow)
        {
            ContactShadowGeneratePass::Inputs ci{};
            ci.pass     = m_contactShadowPass.get();
            ci.settings = &csCfg;
            ci.depthSrv = depthSrvGpuPre;
            ci.view     = view.view;
            ci.proj     = view.proj;
            ci.lightDir = lightDirF3;
            ci.width    = rW;
            ci.height   = rH;
            // ローカル光（影付きスポット / ポイントの先頭 3 灯）。G/B/A に出る。主ビューだけが灯の割当を持つ。
            ContactLocalLight localLights[3];
            BuildContactLocalLights(csCfg.localLights && primary);
            for (u32 li = 0; li < m_contactLocalCount; ++li)
            {
                localLights[li].posWorld = {m_contactLocalPosRange[li].x, m_contactLocalPosRange[li].y, m_contactLocalPosRange[li].z};
                localLights[li].range    = m_contactLocalPosRange[li].w;
            }
            ci.sunEnabled = csCfg.enabled;
            ci.locals     = localLights;
            ci.localCount = m_contactLocalCount;
            ContactShadowGeneratePass csPass(ci);
            csPass.Execute(passCtx);
            csSrv = csPass.ResultSrv();
            if (csSrv == DescriptorHeap::kInvalidIndex)
                csSrv = m_ssaoWhiteSrvIndex;
            else
                m_contactLocalSrv = csSrv;
        }

        // --- DXR: RT サン影 / RT-AO / RT デバッグ（同じ深度 + TLAS）---
        // ★出力先は既存の枠。RT 影 → コンタクトシャドウ枠(t11)、RT-AO → SSAO 枠(t8)。
        //   ルートシグネチャも b1 も 1 ビットも増えない。フォワード PS は無改造のまま。
        if (useRtShadow || useRtAo || useRtDebug)
        {
            RtScreenPass::GenerateDesc rd;
            rd.depthSrv  = depthSrvGpuPre;
            // SSAO が実際に生成されていれば min 合成の相手にする。
            // 白 1x1 ダミーのままだと範囲外 Load が 0 を返して画面が真っ黒になるので、
            // ssaoValid を必ず添えること。
            rd.ssaoSrv   = m_srvHeap->GetGpuHandle(aoSrv);
            rd.ssaoValid = (aoSrv != m_ssaoWhiteSrvIndex);
            rd.tlas      = m_rtScene->GetTlasAddress();
            rd.view      = camView;
            rd.proj      = camProj;   // ★ジッタなし
            rd.viewProjJittered = camVPJ;   // 深度プリパスと同じ行列（影デノイザ V2 のトレース用）
            rd.cameraPos = viewPos;
            rd.lightDir  = lightDirF3;
            rd.zNear     = viewNear;
            rd.zFar      = viewFar;
            rd.vpLeft = 0; rd.vpTop = 0; rd.vpW = rW; rd.vpH = rH;
            rd.frameIndex  = frameIndex;
            // 時間ディザは TAA が有効なときだけ回す（無効時に回すとチラつくだけ。PCSS と同じ方針）。
            //   決定論キャプチャ中は 0 に固定（DF-W1-R1B-03: 影デノイザの時間ディザが 2 回の撮影でずれていた）。
            rd.frameJitter = noisePhase;
            rd.debugRange  = m_renderDebugDepthRange;
            // G-Buffer（xy=oct 法線）。velocityPrepass が走ったフレームだけ中身が正しい。
            rd.gbufferSrv   = m_gbufferRT ? m_srvHeap->GetGpuHandle(m_gbufferRT->GetSrvIndex())
                                          : rd.depthSrv;
            rd.gbufferValid = velocityPrepass && m_gbufferRT != nullptr;
            // ★TAA の有無に関係なく必ず回す連番。frameJitter（TAA 有効時のみ非0）とは別物で、
            //   これが止まっているとレイ方向が毎フレーム同じになり、デノイザが収束しない。
            //   決定論キャプチャ中は 0 に固定してビット再現させる。
            rd.denoiseFrame = noiseSeq;
            // GeometryInfo テーブル（Build() が毎フレーム詰め直す）。0 なら
            // ヒット点のバインドレス情報は使えない＝アルベド可視化は黒になる。
            rd.geometryInfo = m_rtScene->GetGeometryInfoAddress();
            // 影デノイザ: 速度バッファ（TAA と同じ）と通し番号。G-Buffer が書かれたフレームだけ有効。
            if (velocityPrepass && m_taaPass)
                rd.velocitySrv = m_srvHeap->GetGpuHandle(m_taaPass->GetVelocitySrvIndex());
            rd.frameSerial = m_perfTotalFrames;

            // W2-C9: 太陽に SunDisk（linkPenumbra）が付いていれば、RT 影の太陽の大きさ（gSunTan）も同じ θs（角直径）から作る。
            //   RtSettings::shadowSunAngle は書き換えず、このパスへ渡す写しだけ差し替える（付いていない太陽は従来のまま）。V2 のシーンだけ。
            RtSettings rtLinked;
            const RtSettings* rtUse = &m_scene->GetRtSettings();
            if (m_scene->GetShadingSettings().shadingRevision == 2)
                if (const SunDisk* sd = FindSunDisk(m_scene->GetRegistry()); sd && sd->linkPenumbra)
                {
                    rtLinked = *rtUse;
                    rtLinked.shadowSunAngle = sd->HalfAngleRad() * 2.0f * 57.29577951308232f;
                    rtUse = &rtLinked;
                }
            RtScreenGeneratePass::Inputs ri{};
            ri.rt          = m_rtScreenPass.get();
            ri.desc        = &rd;
            ri.settings    = rtUse;
            ri.shadow      = useRtShadow;
            ri.ao          = useRtAo;
            ri.debug       = useRtDebug;
            ri.debugAlbedo = (m_renderDebugMode == static_cast<u32>(RenderDebugMode::RtAlbedo));
            RtScreenGeneratePass rtPass(ri);
            rtPass.Execute(passCtx);
            if (rtPass.ShadowSrv() != DescriptorHeap::kInvalidIndex) csSrv = rtPass.ShadowSrv();
            if (rtPass.AoSrv()     != DescriptorHeap::kInvalidIndex) aoSrv = rtPass.AoSrv();
            if (useRtDebug) rtDebugSrv = rtPass.DebugSrv();
        }
        if (useContactShadow && csCfg.mode == 1)   // W2-RQ-C17: 波面方式の画面空間影（C4。本体は CF。RT の画面パスの直後）
            AppAccess::ScreenSpaceShadowRun(*this, nativeCmdList, frameIndex);

        // --- 雲の影: 影マスク(t11)に、雲層を太陽方向に通した透過率を掛ける ---
        //   RT 影 / コンタクトシャドウの結果(あれば)を読んで掛けた R8 を新しい t11 にする。どちらも無いフレームは白に掛ける。
        //   t11 の読み出しは contactShadowEnabled(csSrv != 白ダミー)で決まるので、ここで csSrv が差し替わればシェーダは自動で読む。
        if (useCloudShadow)
            csSrv = AtmosphereCloudShadow(view, passCtx, depthSrvIndex, csSrv);

        // --- SSR / SSGI 生成（深度 + G-Buffer + 速度 + 前フレームカラーをレイマーチ）---
        // ★前フレームカラーが無いフレーム（初回 / シーン切替直後 / リサイズ直後）は
        //   ScreenSpaceGiPass::Generate が何もせず kInvalidIndex を返す＝黒ダミーへフォールバック。
        if (useSsilvb && velocityPrepass)
        {
            // SSILVB: 深度・G-Buffer・速度を compute から読む。終わったら他のパスの約束（PIXEL_SHADER_RESOURCE）へ戻す。
            gpuBegin(GpuTimer::SsLighting);
            RenderTarget* const velRt = m_taaPass->GetVelocityRT();
            depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_gbufferRT->Transition(*m_commandList, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            velRt->Transition(*m_commandList, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            lvbDesc.settings    = &ssgiCfg;
            lvbDesc.view        = view.view;
            lvbDesc.proj        = view.proj;   // ジッタなし
            lvbDesc.depthSrv    = depthSrvIndex;
            lvbDesc.gbufferSrv  = m_gbufferRT->GetSrvIndex();
            lvbDesc.velocitySrv = velRt->GetSrvIndex();
            lvbDesc.frameIndex  = frameIndex;
            lvbDesc.frameSerial = m_perfTotalFrames;
            lvbDesc.clampScale  = (m_lightingUnitsApplied == 1) ? 1.0f / atmosphere::kClassicUnitScale : 1.0f;
            if (m_screenSpaceGi->Lighting().Generate(nativeCmdList, lvbDesc))
            {
                aoSrv   = m_screenSpaceGi->Lighting().AoSrv();
                ssgiSrv = m_screenSpaceGi->Lighting().GiSrv();
                lvbRan  = true;
            }
            m_gbufferRT->Transition(*m_commandList, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            velRt->Transition(*m_commandList, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            gpuEnd(GpuTimer::SsLighting);
        }
        if (!lvbRan || useSsr)   // SSILVB だけのフレームは SSR / SSGI のパスを通らない（計測の区間も出ない）
        {
            const bool runGi = (useSsr || useSsgi) && velocityPrepass && m_screenSpaceGi->HasHistory();
            ScreenSpaceGiPass::GenerateDesc gd;
            if (runGi)
            {
                gd.ssr        = useSsr  ? &ssrCfg  : nullptr;
                gd.ssgi       = useSsgi ? &ssgiCfg : nullptr;
                gd.view       = camView;
                gd.proj       = camProj;   // ジッタなし（深度線形化は無誤差）
                gd.zNear      = viewNear;
                gd.zFar       = viewFar;
                gd.vpLeft = 0; gd.vpTop = 0; gd.vpW = rW; gd.vpH = rH;
                gd.frameIndex = frameIndex;
                gd.hasIbl     = (m_iblReady && m_iblBaker != nullptr);
                gd.depthSrv     = depthSrvGpuPre;
                gd.gbufferSrv   = m_srvHeap->GetGpuHandle(m_gbufferRT->GetSrvIndex());
                gd.velocitySrv  = m_srvHeap->GetGpuHandle(m_taaPass->GetVelocitySrvIndex());
                // irradiance キューブ(t5)。IBLBaker が居れば SRV ブロックは常に有効なので
                // 未ベイクでも型の合った TextureCube を張れる（中身は hasIbl=0 で読まれない）。
                // ★ここに Texture2D の黒ダミーを張ってはいけない（TextureCube 宣言と型不一致）。
                gd.irradianceSrv = m_srvHeap->GetGpuHandle(m_iblBaker->GetIrradianceSrv());
                // 輝度クランプは従来単位の値 → 物理ライティング単位ではシーンの単位（nit）へ広げる
                gd.clampScale = (m_lightingUnitsApplied == 1) ? 1.0f / atmosphere::kClassicUnitScale : 1.0f;
                // GI モード New: ミスしたレイは IBL ではなくその画素の DDGI irradiance。条件はフォワード
                // （FillSceneFrameConstants の giNewActive）と同じ。ディスクリプタはクラスタテーブルの DDGI 3 本
                // （t22/t23/t30。DDGI が使えないフレームは黒ダミー）をそのまま指す。
                if (Sub<LightingState>().clusteredLighting && Sub<LightingState>().clusteredLighting->IsReady() && m_ddgi)
                {
                    const DdgiSettings& dgc = m_scene->GetDdgiSettings();
                    const u32 block = Sub<LightingState>().clusteredLighting->GetSrvTableIndex(frameIndex);
                    if (block != DescriptorHeap::kInvalidIndex)
                    {
                        gd.ddgiSrv = m_srvHeap->GetGpuHandle(block + ClusteredLightCulling::kDdgiSrvOffset);
                        gd.ddgiNew = dgc.enabled && dgc.intensity > 0.0f
                                  && m_scene->GetGiSettings().mode == GiMode::New
                                  && m_ddgi->SupportsGiNew()
                                  && m_ddgi->GetIrradianceSrvIndex() != DescriptorHeap::kInvalidIndex
                                  && m_ddgi->MatchesGrid(dgc);
                        // GI モード New: 窓はカメラに追従する（PlanFrame の結果）。カスケード 1・scroll 0 なら固定ボリュームと同じ。
                        const DdgiVolume::SampleParams sp = m_ddgi->GetSampleParams(dgc);
                        gd.ddgiOrigin  = {sp.origin0.x, sp.origin0.y, sp.origin0.z};
                        gd.ddgiSpacing = {sp.spacing0.x, sp.spacing0.y, sp.spacing0.z};
                        gd.ddgiCounts  = {sp.counts.x, sp.counts.y, sp.counts.z};
                        gd.ddgiC1Origin = {sp.c1.x, sp.c1.y, sp.c1.z};
                        gd.ddgiC1Spacing = sp.c1.w;
                        gd.ddgiScroll0 = {sp.scroll0.x, sp.scroll0.y, sp.scroll0.z};
                        gd.ddgiScroll1 = {sp.scroll1.x, sp.scroll1.y, sp.scroll1.z};
                        gd.ddgiC2Origin = {sp.c2.x, sp.c2.y, sp.c2.z}; gd.ddgiC2Spacing = sp.c2.w;
                        gd.ddgiC3Origin = {sp.c3.x, sp.c3.y, sp.c3.z}; gd.ddgiC3Spacing = sp.c3.w;
                        gd.ddgiScroll2 = {sp.scroll2.x, sp.scroll2.y, sp.scroll2.z};
                        gd.ddgiScroll3 = {sp.scroll3.x, sp.scroll3.y, sp.scroll3.z};
                        gd.ddgiCascades = sp.counts.w;
                        gd.ddgiViewBias   = DdgiVolume::kViewBiasRatio   * sp.spacing0.x;
                        gd.ddgiNormalBias = DdgiVolume::kNormalBiasRatio * sp.spacing0.x;
                        gd.ddgiInvUnitScale = (m_lightingUnitsApplied == 1) ? 1.0f / atmosphere::kClassicUnitScale : 1.0f;
                    }
                }
            }
            ScreenSpaceGiGeneratePass::Inputs gi{};
            gi.gi   = m_screenSpaceGi.get();
            gi.desc = &gd;
            gi.run  = runGi;
            ScreenSpaceGiGeneratePass giPass(gi);
            giPass.Execute(passCtx);
            ssrSrv  = giPass.SsrSrv();
            if (!lvbRan) ssgiSrv = giPass.SsgiSrv();
        }

        // 深度プリパス群の出口: 追跡の外（Forward 以降の生のコード）は DEPTH_WRITE 前提。
        // ★Forward 用の RootSig / ヒープの張り直しは要らない（ForwardScenePass が入口で張る）。
        depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    }
    gpuEnd(GpuTimer::PrepassSSAO);
    if (primary)
        m_cpuMs[CpuPrepass] += std::chrono::duration<f32, std::milli>(
            std::chrono::high_resolution_clock::now() - _prepassT0).count();
    // ---- W05-25: AfterDepthPrepass の ctx。深度はプリパスが走ったフレームだけ有効（無いフレームはこの後 Clear される）----
    wiring.depthValid    = useDepthPrepass;
    wiring.prepassActive = useDepthPrepass;
    if (useDepthPrepass && useHiZ && m_hiZPass) wiring.hiZSrv = m_hiZPass->GetSrvIndex();
    if (useDepthPrepass && velocityPrepass && m_taaPass)
    {
        const u32 vi = m_taaPass->GetVelocitySrvIndex();
        if (vi != DescriptorHeap::kInvalidIndex) wiring.velocitySrv = vi;
    }
    runStage(Stage::AfterDepthPrepass);
    // コンタクトシャドウの差し込み（機能が Provide したら、以後のフォワード系はその SRV を読む）
    if (wiring.contactShadow.Provided() != ContactShadowWriter::kNone)
        csSrv = wiring.contactShadow.Provided();

    // ===== エフェクトの光の影（ClusterLight::shadow）=====
    // エフェクトの時刻は AfterDepthPrepass で進むので、シーンの灯の影パスの後のここで描く（同じフレームの位置で落とす）。
    // シーンの灯が使っていない枠だけを後ろから借りる。1 つも頼まれなければ、何も記録しない。
    std::vector<i32> fxShadowSlot;   // wiring.lights と同じ並び。-1 = 影なし
    if (primary && view.Has(kViewShadows) && m_scene && m_scene->GetShadowsEnabled() &&
        std::any_of(wiring.lights.begin(), wiring.lights.end(), [](const ClusterLight& l) { return l.shadow > 0.0f; }))
    {
        fxShadowSlot.assign(wiring.lights.size(), -1);
        std::array<bool, std::size(m_fxShadow)> used{};
        std::array<ShadowMapPass::Slice, std::size(m_fxShadow) * 6> slices{};
        u32 sliceCount = 0;
        for (int pass = 0; pass < 2; ++pass)   // 0 = 前のフレームから続く光, 1 = 新しい光
            for (size_t i = 0; i < wiring.lights.size(); ++i)
            {
                const ClusterLight& l = wiring.lights[i];
                if (l.shadow <= 0.0f || fxShadowSlot[i] >= 0) continue;
                size_t k = 0;
                while (k < std::size(m_fxShadow) && (used[k] || (pass == 0 && m_fxShadow[k].id != l.shadowId))) ++k;
                if (k == std::size(m_fxShadow)) continue;
                FxShadowSlot& fs = m_fxShadow[k];
                const bool keep = pass == 0 && fs.slot >= 0 && m_pointShadowCache[fs.slot].e == entt::null;
                if (!keep)
                {
                    fs = {l.shadowId, -1, 0};
                    for (i32 s = static_cast<i32>(kMaxShadowPoint) - 1; s >= 0 && fs.slot < 0; --s)
                        if (m_pointShadowCache[s].e == entt::null &&
                            std::none_of(std::begin(m_fxShadow), std::end(m_fxShadow), [&](const FxShadowSlot& o) { return &o != &fs && o.slot == s; }))
                            fs.slot = s;
                }
                used[k] = true;
                if (fs.slot < 0) continue;   // 空きが無い: 影なしで光る
                fxShadowSlot[i] = fs.slot;
                const f32 range = (std::max)(l.range, 0.2f);
                bool dynamic = false;
                const u64 key = pointShadowKey(l.position, range, dynamic);
                if (keep && key == fs.key && !dynamic) continue;
                fs.key = key;
                pointShadowSlices(XMLoadFloat3(&l.position), range, static_cast<u32>(fs.slot), &slices[sliceCount]);
                sliceCount += 6;
            }
        for (size_t k = 0; k < std::size(m_fxShadow); ++k)
            if (!used[k]) m_fxShadow[k] = {};
        if (sliceCount > 0)
        {
            ShadowMapPass::Inputs pi{};
            pi.name       = "FxPointShadows";
            pi.map        = m_pointShadowMap.Get();
            pi.size       = kPointShadowMapSize;
            pi.rootSig    = m_rootSignature.get();
            pi.slices     = slices.data();
            pi.sliceCount = sliceCount;
            pi.drawDepth  = [&](const ShadowMapPass::Slice& s)
            {
                RenderDepthOnlyScene(XMLoadFloat4x4(&s.viewProj), *m_shadowPipelineState, *m_shadowSkinnedPipelineState, /*updateSkinning*/ false, frameIndex,
                                     /*lodBias*/ 1, m_shadowPipelineStateInst.get(), /*prepass*/ nullptr, /*skipRtCovered*/ false, /*cascadeTexelWorld*/ s.texelWorld,
                                     &shadowMaskPsos);
            };
            gpuBegin(GpuTimer::VfxShadow);
            ShadowMapPass(std::move(pi)).Execute(passCtx);
            gpuEnd(GpuTimer::VfxShadow);
            m_pointShadowRenderedFaces += sliceCount;
        }
    }
    else if (primary) for (FxShadowSlot& fs : m_fxShadow) fs = {};

    sceneRT->Transition(*m_commandList, D3D12_RESOURCE_STATE_RENDER_TARGET);

    // ★背景は黒。skybox を描かないシーン(屋内)では、ここがそのまま「空の色」になる。
    //   以前はコーンフラワーブルーで、壁の穴やステージの外へ出た瞬間に青が見えていた。
    //   skybox を描くシーンでは全面塗り潰されるので、この値は見えない。
    constexpr float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    m_commandList->ClearRenderTarget(sceneRT->GetRtv(), clearColor);
    // プリパス有効時は深度が完成済みなので forward では clear しない（再利用）。
    if (!useDepthPrepass)
        m_commandList->ClearDepthStencil(depthDsv);
    wiring.sceneValid = true;   // W05-25: ここから sceneColor / 深度が有効（BeforeForwardOpaque 以降）
    wiring.depthValid = true;
    // クリアした直後にこのビューの描画先（シーン RT + 深度）とビューポートを張っておく。
    // ★この先の段（IRenderPass）は使うものを入口で自分で張り直すので、状態の契約のためではない。
    //   これを抜くと、GPU 律速のシーンでクリアの後始末が次の計測区間（clusterCull）へ数えられ、
    //   perf_stats の内訳が狂う（実測 stress_5000: clusterCull 0.01 → 0.3ms。GPU 合計は同等）。
    //   PSO は張らない（旧コードはここでメインの PSO も張っていたが、計測にも絵にも効かない）。
    m_commandList->SetRenderTarget(sceneRT->GetRtv(), depthDsv);
    m_commandList->SetViewportAndScissor(rW, rH);

    // PerFrame CB（ライト本体はクラスタードライティングの StructuredBuffer(t13) 側）
    // レイアウトは shaders/forward/Lighting.hlsli の PerFrameConstants と完全一致させること
    // （型は Application::FrameConstants。このファイルの先頭で定義）。
    // ★副ビューは主ビューが作った b1 のシーン側（ライト / 影行列 / IBL / DDGI / 法線フィルタ /
    //   灯数）をそのまま流用し、視点に依る値（view / proj / cameraPos / PCSS / AO・影の読み分け /
    //   クラスタ）だけを差し替える。シーン側は下の if (primary) の中でしか書かない。
    static_assert(sizeof(FrameConstants) == 1600, "FrameConstants must be 1600 bytes");
    static_assert(kNumCascades == kFrameConstantsCascades && kMaxShadowSpot == kFrameConstantsSpotShadow,
                  "Application の定数と renderer/FrameConstants.h の配列長を揃えること");
    FrameConstants fc = primary ? FrameConstants{} : frame.mainConstants;
    // 反射プローブの撮影ビューは、プローブ自身を読まない（予約 16B のうち数を 0 にする。Multi-bounce の印は残す）
    if (view.noReflectionProbes) { fc._clusterReserved[34].x = 0.0f; }
    // シーン側（太陽 / CSM / DDGI / スポット影行列 / IBL / 法線フィルタ）はフレームで 1 回＝主ビューだけ。
    if (primary) FillSceneFrameConstants(fc, frame);

    // ---- ここから下は視点に依る値（副ビューも自分の視点で書き直す）----
    XMStoreFloat4x4(&fc.view, XMMatrixTranspose(camView));
    XMStoreFloat4x4(&fc.proj, XMMatrixTranspose(camProj));
    fc.cameraPos = viewPos;
    fc.spotShadowTexel = 1.0f / static_cast<f32>(kSpotShadowMapSize);
    fc.pointShadowNear = 0.1f;

    // ---- PCSS（ソフトシャドウ）----
    // .x = 0 なら HLSL 側は従来の 3x3 PCF 経路を通る＝絵はビット一致。
    // 時間ディザはフレーム連番 × 黄金比。★TAA が無効なときに回すとチラつくだけなので 0 にする
    //  （時間蓄積を持つパスはディザをフレーム連番×黄金比で回さないと収束しない、の裏返し）。
    {
        const ShadowPcssSettings& pcss = m_scene->GetShadowPcssSettings();
        const bool pcssOn = pcss.enabled && !viewOrtho
                         && m_scene->GetShadowsEnabled();
        f32 phase = 0.0f;
        // ★太陽の PCSS が OFF でも位相は回す: ローカルライトの柔らかい影（Lighting.hlsli の
        //   SamplePoint/SpotShadowSoft）が同じ .z で円盤を回して TAA に均させる（2026-11-06）。
        //   太陽側は .x = 0 なら .z を読まないので、ここを緩めても太陽の絵は変わらない。
        if (pcss.temporalDither && !viewOrtho)
            phase = noisePhase;
        // W2-C9: 太陽に SunDisk（linkPenumbra）が付いていれば、半影の角度も同じ θs から作る（付いていない既存シーンの誇張した 0.05 は変えない）。
        f32 sunTan = pcss.lightTanAngle;
        if (const SunDisk* sd = FindSunDisk(m_scene->GetRegistry()); sd && sd->linkPenumbra)
            sunTan = std::tan(sd->HalfAngleRad());
        fc.pcssParams = {
            pcssOn ? (std::max)(sunTan, 1e-4f) : 0.0f,
            (std::max)(pcss.maxPenumbraTexels,   1.0f),
            phase,
            (std::max)(pcss.blockerSearchTexels, 1.0f)};
    }

    // AO: 実 AO テクスチャがバインドされている時だけシェーダで読む。SSAO 無効/正射/フォールバック時は
    // 白ダミー(1x1)で、Load は範囲外 0 を返して環境光を潰すため、シェーダ側で読まず ao=1 にする。
    fc.aoEnabled = (aoSrv != m_ssaoWhiteSrvIndex) ? 1.0f : 0.0f;
    // SSILVB: t8 がベント法線つきの RGBA8、t17 が「足す照り返し」になったことを V2 のシェーダへ伝える。
    //   ★副ビューは主ビューの fc を写しているので、SSILVB を持たないビューでは必ず落とす。
    {
        XMFLOAT4& v2slot = Pf(fc, PfSlot::ShadingV2);
        v2slot.x = std::bit_cast<f32>(shadingv2::WithBentNormalAo(std::bit_cast<u32>(v2slot.x), lvbRan));
    }

    // コンタクトシャドウも同じ規約（白ダミーが張られている時はシェーダ側で読まない）。
    fc.contactShadowEnabled = (csSrv != m_ssaoWhiteSrvIndex) ? 1.0f : 0.0f;
    // ローカル光のコンタクトシャドウ: t11 が ContactShadowPass の RGBA8 のままのときだけ G/B/A を読む
    // （雲の影など別パスが t11 を差し替えると 1 チャンネルしか無いので読ませない）。
    // .y = テクスチャのミップバイアス（アップスケーラが内部解像度 < 出力のときだけ負。Lighting.hlsli の UNO_TEX_MIP_BIAS）。
    //      主ビューだけ（副ビュー / プレビューはアップスケールしないので 0）。
    fc._clusterReserved[8] = {(m_contactLocalCount > 0 && csSrv == m_contactLocalSrv && fc.contactShadowEnabled > 0.5f) ? 1.0f : 0.0f,
                              primary ? m_texMipBias : 0.0f, 0.0f, 0.0f};

    // ===== ライト収集（point / spot を 1 本の配列へ統合してクラスタード用 SB へ送る）=====
    // 旧 8 灯固定配列は撤廃。上限は ClusteredLightCulling::kMaxSceneLights（1024）。
    // Sub<LightingState>().clusterLights はフレーム間で使い回すメンバ（毎フレーム malloc しない）。
    // ★ここは ECS を全走査して灯ごとに ComputeWorldMatrix を回す。灯が増えるほど効く。
    //   prepass と同じ理由で RAII を使わない（区間の外まで生きて二重計上になる）。
    const auto _lightsT0 = std::chrono::high_resolution_clock::now();
    // シーン側: ライト / デカールの収集（副ビューは主ビューの結果を読むだけ）
    if (primary) CollectLightsAndDecals(fc);
    // W05-25: 機能が AppendClusterLights で足した灯（ライト収集の後・灯数の確定の前に点光源として足す。上限を超えた分は捨てる）。
    if (primary && !wiring.lights.empty())
    {
        for (size_t li = 0; li < wiring.lights.size(); ++li)
        {
            const ClusterLight& l = wiring.lights[li];
            if (!lightbudget::IsLightEffective(l.color.x, l.color.y, l.color.z, l.intensity, l.range)) continue;
            if (Sub<LightingState>().clusterLights.size() >= ClusteredLightCulling::kMaxSceneLights) { ++m_lightsDroppedPoint; continue; }
            ClusteredLightCulling::LightGPU g{};
            g.position = l.position;
            g.range    = l.range;
            g.color    = {l.color.x * l.intensity, l.color.y * l.intensity, l.color.z * l.intensity};
            g.type     = 0.0f;
            g.direction = {0.0f, 0.0f, 1.0f};
            g.cosOuter = -1.0f;  g.cosInner = 1.0f;  g.sinOuter = 0.0f;
            g.shadowIndex = -1.0f;
            g.sourceRadius = l.sourceRadius;
            g.sinOuter = 1.0f - std::clamp(l.specular, 0.0f, 1.0f);   // 点光源では使わない枠。Lighting.hlsli の V2 が「鏡面を弱める量」として読む（0 = 普通の灯）
            g.cookieIndex = -1.0f; g.iesIndex = -1.0f; g.cookieStrength = 0.0f; g.contactChannel = -1.0f;
            g.cookieTanOuter = 0.0f; g.axisRight = {1.0f, 0.0f, 0.0f};
            // 影つき。濃さが 1 未満（影の持ち主が入れ替わる途中）は、影のある光と無い光の 2 つに分ける
            if (li < fxShadowSlot.size() && fxShadowSlot[li] >= 0)
            {
                const f32 s = std::clamp(l.shadow, 0.0f, 1.0f);
                ClusteredLightCulling::LightGPU sh = g;
                sh.shadowIndex = static_cast<f32>(fxShadowSlot[li]);
                if (s < 0.999f && Sub<LightingState>().clusterLights.size() + 1 < ClusteredLightCulling::kMaxSceneLights)
                {
                    sh.color = {g.color.x * s, g.color.y * s, g.color.z * s};
                    g.color  = {g.color.x * (1.0f - s), g.color.y * (1.0f - s), g.color.z * (1.0f - s)};
                    Sub<LightingState>().clusterLights.push_back(sh);
                    fc.numPointLights++;
                }
                else g = sh;
            }
            Sub<LightingState>().clusterLights.push_back(g);
            fc.numPointLights++;
        }
    }

    // 上限（合計 kMaxSceneLights）を超えて捨てたライトの警告（超過が出たとき 1 回だけ。毎フレームは出さない）。
    if (primary)
    {
        const u32 dropped = m_lightsDroppedPoint + m_lightsDroppedSpot;
        if (m_warnSceneLights.Update(dropped))
            Logger::Warn("ライトが上限を超えた: 効くライト {} 灯のうち {} 灯を捨てた（上限は点光源とスポットの合計 {} 灯。"
                         "捨てたのは点光源 {} 灯 / スポット {} 灯。配列の後ろから落ちるので、灯を減らすか range を広げてまとめること）",
                         static_cast<u32>(Sub<LightingState>().clusterLights.size()) + dropped, dropped, ClusteredLightCulling::kMaxSceneLights,
                         m_lightsDroppedPoint, m_lightsDroppedSpot);
    }

    // ===== クラスタードライティングのパラメータ =====
    // クラスタ AABB の構築が透視前提なので、正射カメラ（俯瞰ゲーム / 2D ビュー）と
    // 設定 OFF のときは「先頭 64 灯の総当たり」フォールバックへ倒す（旧 8 灯より緩い）。
    // ★クラスタのリスト（t14/t15）とデカールのビニングはフレームに 1 組しか無く、主ビューの視点で
    //   作る。副ビューは総当たりへ倒す（別視点でメインのクラスタを引くと完全に間違ったライトになる）。
    const u32 numClusterLights = static_cast<u32>(Sub<LightingState>().clusterLights.size());
    const bool clusterOn = primary && view.Has(kViewClustered)
                        && m_clusteredEnabled && Sub<LightingState>().clusteredLighting
                        && Sub<LightingState>().clusteredLighting->IsReady() && !viewOrtho;
    // ★クラスタードを使わないビューは、ライト配列の先頭 64 灯ではなく「このビューに効く最大 64 灯」をここで選ぶ
    //   （視錐台と交わるライトを、カメラからの球の表面までの距離の昇順 → 明るさの降順で。renderer/FallbackLightSelect.h）。
    //   添字は ClusteredLightCulling のフレームごとのリング（t50）へ書き、シェーダは g_fallbackLightIndex[base + k] を引く。
    //   base / count は PfSlot::FallbackLight（x=base y=count z=有効 1/0）。リングが足りないときは z=0 ＝従来の先頭 64 灯。
    {
        XMFLOAT4& fb = Pf(fc, PfSlot::FallbackLight);
        fb = {0.0f, 0.0f, 0.0f, 0.0f};
        if (!clusterOn && numClusterLights > 0 && Sub<LightingState>().clusteredLighting && Sub<LightingState>().clusteredLighting->IsReady())
        {
            static thread_local std::vector<fallbacklight::LightSphere> spheres;
            spheres.resize(numClusterLights);
            for (u32 i = 0; i < numClusterLights; ++i)
            {
                const auto& l = Sub<LightingState>().clusterLights[i];
                spheres[i] = {l.position.x, l.position.y, l.position.z, l.range,
                              (std::max)({l.color.x, l.color.y, l.color.z})};
            }
            const fallbacklight::Frustum fr = fallbacklight::ExtractFrustum(&view.viewProj._11);
            const float camPos[3] = {viewPos.x, viewPos.y, viewPos.z};
            u32 picked[cluster::kFallbackMaxLights];
            u32 candidates = 0;
            const u32 pn = fallbacklight::SelectFallbackLights(spheres.data(), numClusterLights, fr, camPos,
                                                               cluster::kFallbackMaxLights, picked, &candidates);
            // このビューに効く灯が 64 を超えて、選ばれなかった灯がある（ビュー名ごとに 1 回だけ警告）。
            if (candidates > pn && m_warnedFallbackViews.insert(view.name ? view.name : "view").second)
                Logger::Warn("ビュー「{}」（クラスタード無効）: 視錐台に入るライト {} 灯のうち {} 灯を評価できない（"
                             "カメラに近い順で最大 {} 灯まで）", view.name ? view.name : "view", candidates, candidates - pn,
                             cluster::kFallbackMaxLights);
            const u32 base = Sub<LightingState>().clusteredLighting->AllocFallbackIndices(frameIndex, m_perfTotalFrames, picked, pn);
            if (base != 0xFFFFFFFFu)
                fb = {static_cast<f32>(base), static_cast<f32>(pn), 1.0f, 0.0f};
        }
    }
    {
        const float zN    = (std::max)(viewNear, 0.001f);
        const float zFcam = (std::max)(viewFar, zN + 1.0f);
        const float zFcl  = (std::max)((std::min)(zFcam, cluster::kClusterFarLimit), zN + 1.0f);

        fc.clusterParams = {zN, zFcl,
                            cluster::SliceScale(zN, zFcl), cluster::SliceBias(zN, zFcl)};
        fc.clusterGrid   = {static_cast<f32>(cluster::kGridX),
                            static_cast<f32>(cluster::kGridY),
                            static_cast<f32>(cluster::kGridZ),
                            clusterOn ? 1.0f : 0.0f};
        // SV_Position.xy は RT 座標。#16 でシーンは RT 全面に描くようになったので原点は常に 0
        // （かつては m_sceneRT のサブ矩形に描いていたので vpLeft/vpTop を引いていた）。
        fc.clusterViewport = {0.0f, 0.0f,
                              static_cast<f32>(cluster::kGridX) / static_cast<f32>(rW),
                              static_cast<f32>(cluster::kGridY) / static_cast<f32>(rH)};
        // デバッグ表示はエディタのライティング窓から（ゲームモードは常に 0）
        if (primary) m_clusterDebugMode = m_editorCtx ? m_editorCtx->clusterDebugMode : 0u;
        // ★clusterExtra.w は計画02 が「予約」として空けておいた枠。
        //   計画06 のデカール数がここに入る（PerFrameConstants のレイアウトは 1 バイトも動かない）。
        //   0 ならフォワード PS のデカールブロックが [branch] で丸ごと飛ぶ。
        fc.clusterExtra    = {static_cast<f32>(numClusterLights),
                              static_cast<f32>(cluster::kMaxLightsPerCluster),
                              view.Has(kViewDebugDraw) ? static_cast<f32>(m_clusterDebugMode) : 0.0f,
                              clusterOn ? static_cast<f32>(Sub<LightingState>().decalGpu.size()) : 0.0f};
    }

    // b1 はビューごとに別バッファ（同じフレーム内で別視点を描くので主ビューの分を上書きできない）。
    ConstantBuffer* const frameCB = view.perFrameCB;
    frameCB->Update(&fc, sizeof(fc), frameIndex);
    stagePfCpu = &fc;
    stagePfVa  = frameCB->GetGpuAddress(frameIndex);

    // ===== ここから下の compute（クラスタ / DDGI / デカール / フォグ）はフレームで 1 回だけ ====
    // ＝主ビューの仕事。副ビューは主ビューが作ったライトリスト / プローブ / フォグを読むだけ。
    if (primary)   // フレームで 1 回: クラスタ / DDGI / デカール
    {

        // ===== クラスタライトカリング（compute 2 パス）=====
        // ライトを UPLOAD リングへ書いてから AABB 構築 → カリング。呼び出し後は
        // インデックス/カウントが PIXEL_SHADER_RESOURCE 状態になる。
        // ★compute が PSO を上書きしても、後段は入口で自分の状態を張るので張り直さない（RenderPass.h）。
        // 投影の _11/_22 はクラスタとデカールのカリングで共用する。
        XMFLOAT4X4 cullProjF;
        XMStoreFloat4x4(&cullProjF, camProj);
        u32 ddgiLightSrvIndex = DescriptorHeap::kInvalidIndex;   // DDGI が読む t13 の SRV index
        u32 ddgiLightCount    = 0;
        if (Sub<LightingState>().clusteredLighting && Sub<LightingState>().clusteredLighting->IsReady())
        {
            const u32 uploaded = Sub<LightingState>().clusteredLighting->UploadLights(
                Sub<LightingState>().clusterLights.data(), numClusterLights, frameIndex);
            ClusterCullPass::Inputs ci{};
            ci.culling     = Sub<LightingState>().clusteredLighting.get();
            ci.cull        = clusterOn;
            ci.view        = view.view;
            ci.proj11      = cullProjF._11;
            ci.proj22      = cullProjF._22;
            ci.zNear       = fc.clusterParams.x;
            ci.zFarCluster = fc.clusterParams.y;
            ci.zFarCamera  = viewFar;
            ci.lightCount  = uploaded;
            ClusterCullPass(ci).Execute(passCtx);
            ddgiLightSrvIndex = Sub<LightingState>().clusteredLighting->GetSrvTableIndex(frameIndex);  // = t13
            ddgiLightCount    = uploaded;
        }
        // ライト収集〜クラスタ転送まで（灯数に比例する CPU コスト）。
        m_cpuMs[CpuLights] += std::chrono::duration<f32, std::milli>(
            std::chrono::high_resolution_clock::now() - _lightsT0).count();

        // ===== DDGI: プローブ更新（計画09 Step 6）=====
        // ★必ず UploadLights の【後】に置くこと。プローブは点光源/スポットを t13 から
        //   総当たりで拾うので、ここより前で回すと前フレームの灯りを見てしまう
        //   （影スロットの割当も上のシャドウパスで初めて確定する）。
        // ★t14/t15（クラスタのインデックス/カウント）は使わない。あれは画面空間のクラスタで、
        //   視錐台の外にあるプローブには対応するクラスタが存在しないため。
        // プローブは画面空間ではないので compute。ヒット点は Step 5 のバインドレスを流用。
        // ★RT 反射（R2）もヒット点の shading に同じ記述（太陽・灯・空）を使うので、DDGI が使えないシーンでも作る。
        DdgiVolume::UpdateDesc dd{};
        const bool ddgiRuns = ddgiTlasOk && m_ddgi && m_ddgi->IsReady();
        if (ddgiRuns || (useRtRefl && velocityPrepass))
        {
            dd.tlas         = ddgiTlas;
            dd.geometryInfo = ddgiGeoInfo;
            dd.sunDir       = lightDirF3;
            // ★lightColorF3 には既に intensity が掛かっている（color * intensity）。
            //   ここで再度掛けると二重になるので 1.0 にする。
            dd.sunColor     = lightColorF3;
            dd.sunIntensity = 1.0f;
            // ミス時の放射輝度。envMap があるならフォワードの拡散 IBL と
            // 【同じ irradiance キューブ】を bindless で引かせる（段階1）。
            // ★これが無いと空の見えている面まで真っ暗になり、DDGI を ON にした
            //   瞬間にシーン全体が暗くなる（実機で踏んだ）。
            // envMap が無い屋内は従来どおり環境光の下限をスカラーで使う。
            //   ここを明るくしすぎると壁の外から光が漏れてくるので控えめに。
            dd.skyColor     = {lightAmbient, lightAmbient, lightAmbient};
            dd.skyCubeSrvIndex =
                (m_iblReady && m_iblBaker && m_iblBaker->HasEnvironment())
                    ? m_iblBaker->GetIrradianceSrv() : 0xFFFFFFFFu;
            // 点光源/スポット（t13 のライト配列を bindless で引く）。屋内はこれが本体。
            dd.lightSrvIndex = ddgiLightSrvIndex;
            dd.lightCount    = ddgiLightCount;
            // GI モード New（シーン単位）。Legacy では下の 3 つは使われない。
            dd.giNew = m_scene->GetGiSettings().mode == GiMode::New;
            // ミスしたレイが引く空の【放射輝度】キューブ（パストレーサーと同じ envCube）と、その強さ（iblIntensity）。
            dd.envCubeSrvIndex =
                (m_iblReady && m_iblBaker && m_iblBaker->HasEnvironment()
                 && m_envCubeSrvIndex != DescriptorHeap::kInvalidIndex)
                    ? m_envCubeSrvIndex : 0xFFFFFFFFu;
            // ★物理大気が環境の元（driveIBL）のときは m_envCubeSrvIndex が無い（大気は自前の空キューブから IBL を焼く）。
            //   放っておくと DdgiMissRadiance が irradiance キューブへ落ち、ミスしたレイの放射輝度として
            //   「コサインで畳み込み済みの空」を使う＝プローブの中でもう一度畳むので二重にぼける。
            //   天頂の青・地平の白・地平線より下の地面の向きの差が消え、上向きの面（床・葉・屋根）が灰色に濁って
            //   赤みが増す（検証シーンの日陰の床: R が PT の 1.7 倍）。パストレーサーと同じ AtEnvRadiance の空キューブを引かせる。
            if (dd.envCubeSrvIndex == 0xFFFFFFFFu && m_iblReady && m_loadedSkyboxPath == kAtmosphereSkyPath
                && m_atmo && m_atmo->renderer.SkyCubeResource())
                dd.envCubeSrvIndex = m_atmo->renderer.SkyCubeSrvIndex();
            dd.skyScale = m_iblReady ? m_iblIntensity : 0.0f;
            dd.giStage  = m_giDebugStage;
            dd.physicalUnits = (m_lightingUnitsApplied == 1);
            dd.unitScale     = dd.physicalUnits ? atmosphere::kClassicUnitScale : 1.0f;
            dd.ringIndex    = frameIndex;
            dd.frameIndex   = Sub<PlayState>().deterministicCapture
                            ? 0u : static_cast<u32>(m_perfTotalFrames & 0xFFFFull);
        }
        if (ddgiRuns)
        {
            DdgiUpdatePass::Inputs di{};
            di.ddgi     = m_ddgi.get();
            di.device   = m_graphicsDevice.get();
            di.settings = &m_scene->GetDdgiSettings();
            di.desc     = dd;
            // 大気の空キューブは PIXEL_SHADER_RESOURCE に置く約束（AtmosphereRenderer / IBLBaker::RebakeStage が前提にしている）。
            //   compute の DDGI が引く間だけ NON_PIXEL を足して、終わったら戻す（IBLBaker と同じ流儀）。
            ID3D12Resource* atmoCube = (m_atmo && dd.envCubeSrvIndex != 0xFFFFFFFFu
                                        && dd.envCubeSrvIndex == m_atmo->renderer.SkyCubeSrvIndex())
                                       ? m_atmo->renderer.SkyCubeResource() : nullptr;
            const auto cubeBarrier = [&](D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
            {
                D3D12_RESOURCE_BARRIER b{};
                b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition.pResource   = atmoCube;
                b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                b.Transition.StateBefore = from;
                b.Transition.StateAfter  = to;
                nativeCmdList->ResourceBarrier(1, &b);
            };
            constexpr D3D12_RESOURCE_STATES kCubeRead =
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            if (atmoCube) cubeBarrier(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, kCubeRead);
            DdgiUpdatePass(di).Execute(passCtx);
            if (atmoCube) cubeBarrier(kCubeRead, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }

        // ===== RT 反射（R2）: SSR の後段で、SSR が外れた画素だけ RayQuery。結果は t16 と同じ形式 =====
        // ★DDGI 更新の【後】に置く（今フレームのライト・アトラス・更新計画を引く）。フォワードの前ならどこでもよい。
        //   出力は SSR と合成済みの RGBA16F。ssrSrv をこれに差し替えるだけで、フォワード PS は無改造。
        if (useRtRefl && velocityPrepass)
        {
            alignas(16) u8 hitCb[DdgiVolume::kHitCbBytes]{};
            bool giNew = false;
            u32 gridUav = 0xFFFFFFFFu, probeDataSrv = 0xFFFFFFFFu;
            m_ddgi->FillHitShadeConstants(m_scene->GetDdgiSettings(), dd, m_scene->GetGiSettings().mode == GiMode::New,
                                          hitCb, giNew, gridUav, probeDataSrv);
            RtReflectionPass::Desc rf{};
            rf.depthSrv    = depthSrvIndex;
            rf.gbufferSrv  = m_gbufferRT->GetSrvIndex();
            rf.velocitySrv = m_taaPass->GetVelocitySrvIndex();
            rf.ssrSrv      = (ssrSrv != DescriptorHeap::kInvalidIndex) ? ssrSrv : m_ssBlackSrvIndex;
            rf.tlas        = ddgiTlas;
            rf.geometryInfo = ddgiGeoInfo;
            rf.hitCb       = hitCb;
            rf.giNew       = giNew;
            rf.gridUav     = gridUav;
            rf.probeDataSrv = probeDataSrv;
            rf.bounceScale = giNew ? (dd.unitScale > 0.0f ? 1.0f / dd.unitScale : 1.0f) : 1.0f;
            rf.skyScale    = (dd.skyCubeSrvIndex != 0xFFFFFFFFu) ? m_iblIntensity : 1.0f;
            if (m_iblReady && m_iblBaker && m_iblBaker->HasEnvironment())
            {
                rf.skyPrefilteredSrv = m_iblBaker->GetIrradianceSrv() + 1;   // t5 の次 = prefiltered（ブロック: irradiance / prefiltered / BRDF LUT）
                rf.skyMaxMip = static_cast<u32>(m_iblBaker->GetMaxPrefilterMip());
            }
            rf.view        = camView;
            rf.proj        = camProj;   // ★ジッタなし
            rf.viewProjJittered = camVPJ;   // 深度プリパスと同じ行列（デノイザ V2）
            rf.jitterNdc   = jitterNdc;
            rf.cameraPos   = viewPos;
            rf.zNear       = viewNear;
            rf.vpLeft = 0; rf.vpTop = 0; rf.vpW = rW; rf.vpH = rH;
            rf.frameIndex  = frameIndex;
            rf.seq         = noiseSeq;
            rf.gbufferValid = true;
            if (rf.ssrSrv != DescriptorHeap::kInvalidIndex)
            {
                depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                gpuBegin(GpuTimer::RtReflection);
                const u32 out = m_rtReflection->Run(nativeCmdList, rf, qualitytuning::Rt(m_scene->GetRtSettings()));
                gpuEnd(GpuTimer::RtReflection);
                depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                if (out != DescriptorHeap::kInvalidIndex) ssrSrv = out;
            }
        }
        else if (m_rtReflection && primary)
        {
            m_rtReflection->InvalidateHistory();   // 走らないフレームを挟んだら、古い履歴で再投影しない
        }

        // ===== デカール: アトラス解決 → アップロード → クラスタへビニング =====
        // ★クラスタカリングの直後（同じ compute のかたまり）に置く。
        //   フォワード PS は t18..t21 を kSlotClusterSRV のテーブル越しに読むので、
        //   バインドはクラスタライトと同じ 1 本のままで増えない。
        if (Sub<LightingState>().decalSystem && Sub<LightingState>().decalSystem->IsReady()
            && Sub<LightingState>().clusteredLighting && Sub<LightingState>().clusteredLighting->IsReady())
        {
            // アトラスの解決（パスが変わったときだけ。空なら 1x1 黒ダミー＝アルファ 0 で不可視）。
            const std::string& atlasPath = m_scene->GetDecalAtlasPath();
            if (atlasPath != Sub<LightingState>().decalAtlasLoaded)
            {
                Sub<LightingState>().decalAtlasLoaded   = atlasPath;
                Sub<LightingState>().decalAtlasSrvIndex = DescriptorHeap::kInvalidIndex;
                Sub<LightingState>().decalAtlasTex      = nullptr;
                if (!atlasPath.empty() && m_resourceManager)
                {
                    const std::wstring wpath =
                        PathResolver::Utf8ToWide(PathResolver::AssetsDir() + atlasPath);
                    if (Texture* tex = m_resourceManager->GetOrLoadTexture(
                            wpath, nativeCmdList, /*srgb*/ true, TextureUsage::BaseColor))
                    {
                        Sub<LightingState>().decalAtlasSrvIndex = tex->GetSrvIndex();
                        Sub<LightingState>().decalAtlasTex      = tex;
                    }
                    if (Sub<LightingState>().decalAtlasSrvIndex == DescriptorHeap::kInvalidIndex)
                        Logger::Warn("デカールアトラスを読めませんでした: {}", atlasPath);
                }
                Sub<LightingState>().decalSrvDirty = true;
            }
            if (Sub<LightingState>().decalSrvDirty)
            {
                Texture* atlasTex = Sub<LightingState>().decalAtlasTex ? Sub<LightingState>().decalAtlasTex : m_ssBlackTex.get();
                if (atlasTex)
                {
                    for (u32 f = 0; f < DecalSystem::kFrameCount; ++f)
                    {
                        const u32 block = Sub<LightingState>().clusteredLighting->GetSrvTableIndex(f);
                        Sub<LightingState>().decalSystem->WriteSrvsInto(*m_graphicsDevice, *m_srvHeap, block, f, atlasTex);
                    }
                    Sub<LightingState>().decalSrvDirty = false;
                }
            }

            const u32 uploadedDecals =
                Sub<LightingState>().decalSystem->Upload(Sub<LightingState>().decalGpu.data(), static_cast<u32>(Sub<LightingState>().decalGpu.size()), frameIndex);
            DecalCullPass::Inputs dci{};
            dci.decals      = Sub<LightingState>().decalSystem.get();
            dci.cull        = clusterOn && uploadedDecals > 0;   // 0 個 / 総当たりなら読取状態にするだけ
            dci.view        = view.view;
            dci.proj11      = cullProjF._11;
            dci.proj22      = cullProjF._22;
            dci.zNear       = fc.clusterParams.x;
            dci.zFarCluster = fc.clusterParams.y;
            dci.zFarCamera  = viewFar;
            dci.decalCount  = uploadedDecals;
            gpuBegin(GpuTimer::Decals);   // W05-26 T-00: デカールの GPU 時間（Total 直下の葉）
            DecalCullPass(dci).Execute(passCtx);
            gpuEnd(GpuTimer::Decals);
        }
    }   // primary: クラスタ / DDGI / デカール

    // ===== ボリュメトリックフォグ: froxel ボリュームの構築（compute 3 パス）=====
    // クラスタカリングの直後に置く理由: 散乱パスがクラスタライトリストを読むため。
    // ここは (1) CSM が完成済み・(2) カスケード行列/分割が確定済み・(3) 深度は DEPTH_WRITE のまま
    // ＝ フォグの compute が誰の状態も壊さない位置。合成はパーティクル直前で行う（下）。
    // ★compute が PSO を上書きしても張り直さない（後段は入口で自分の状態を張る。RenderPass.h）。
    const VolumetricFogSettings& fogCfg = m_scene->GetVolumetricFogSettings();
    // 透視限定（froxel の Z 分布と深度線形化が透視前提）。正射 / 2D ビューでは丸ごと素通し。
    // ★クラスタライトリスト（t3..t5）は散乱シェーダが必ず参照する＝テーブルを必ずバインドする
    //   必要があるので、クラスタードライティングが生きていることをフォグの前提条件にしている。
    //   （生きていないのは初期化に失敗したときだけ。その場合フォグを諦める方が安全。）
    // ★froxel ボリュームと履歴は主ビューの解像度で 1 組だけ＝主ビューだけが作る。
    const bool volFogActive = primary && view.Has(kViewVolumetricFog)
                            && fogCfg.enabled && fogCfg.density > 0.0f
                            && m_volumetricFogPass && m_volumetricFogPass->IsReady()
                            && Sub<LightingState>().clusteredLighting && Sub<LightingState>().clusteredLighting->IsReady()
                            && viewSupportsScreenSpace;
    bool volFogBuilt = false;
    bool fogV2Built  = false;   // W2-C7: V2 が今フレーム動いた（合成順 / ゴッドレイの自動停止の判定）
    // ViewParams は XMMATRIX を持つのでパスに値で持たせず、ここのローカルを Execute の間だけ貸す。
    VolumetricFogPass::ViewParams fv{};
    if (volFogActive)
    {
        fv.view         = camView;          // ジッタなし
        fv.prevViewProj = m_prevViewProjNJValid ? XMLoadFloat4x4(&m_prevViewProjNoJitter) : camVP;
        {
            XMFLOAT4X4 projF;
            XMStoreFloat4x4(&projF, camProj);
            fv.proj11 = projF._11;
            fv.proj22 = projF._22;
        }
        fv.cameraPos        = fc.cameraPos;
        fv.sunDir           = lightDirF3;
        fv.sunColor         = lightColorF3;
        fv.cascadeViewProj  = m_cascadeViewProj;              // 非転置（パス内で転置する）
        fv.cascadeSplits    = fc.cascadeSplitsView;
        fv.shadowParams     = fc.shadowParams;
        fv.clusterParams    = fc.clusterParams;
        fv.clusterGrid      = fc.clusterGrid;
        fv.vpLeft = 0; fv.vpTop = 0; fv.vpW = rW; fv.vpH = rH;
        fv.nearZ = viewNear;
        fv.farZ  = viewFar;
        fv.numLights     = numClusterLights;
        fv.maxPerCluster = cluster::kMaxLightsPerCluster;
        fv.physicalUnits = (m_lightingUnitsApplied == 1);
        fv.spotShadowMatrixTransposed = fc.spotShadowMatrix;   // ★転置済み（未使用枠は単位行列）
        fv.spotShadowTexel = fc.spotShadowTexel;
        fv.pointShadowNear = fc.pointShadowNear;
        fv.csmSrv          = m_srvHeap->GetGpuHandle(m_shadowSrvIndex);
        fv.clusterSrv      = Sub<LightingState>().clusteredLighting->GetSrvTable(frameIndex);
        // t9,t10 と同じ「スポット影配列 → ポイント影キューブ配列」の 2 本連番。
        fv.punctualShadowSrv = m_srvHeap->GetGpuHandle(m_spotShadowSrvIndex);

        // ---- W2-C7 LS-05a: version=2 の入力（V1 は下を 1 つも読まない。version=1 のときはここを通らない）----
        if (fogCfg.version == 2)
        {
            fv.sliceCount        = static_cast<u32>(std::clamp(qualitytuning::FogSlices(fogCfg.sliceCount), 8, 128));
            fv.csmSrvIndex       = m_shadowSrvIndex;
            fv.clusterSrvIndex   = Sub<LightingState>().clusteredLighting->GetSrvTableIndex(frameIndex);
            fv.punctualSrvIndex  = m_spotShadowSrvIndex;
            fv.deterministic     = Sub<PlayState>().deterministicCapture;
            fv.skyIblIntensity   = fc.iblIntensity;   // DDGI の有無に関わらず空の SH（ambientMode 1 / 2）へ掛ける
            // 静的 CSM 層（C5。Epic の RT ON では RT が担当する静的な影はここにしか無い = AUD-03）
            if (m_backendExt && m_backendExt->csmCache)
            {
                const CsmStaticCache* cache = m_backendExt->csmCache.get();
                const CsmStaticView*  sv = cache->View();
                if (sv && sv->viewProj && cache->SrvIndex() != 0xFFFFFFFFu)
                {
                    const u32 mask = cache->ValidMask();
                    fv.csmStaticSrvIndex = cache->SrvIndex();
                    for (u32 c = 0; c < 3; ++c)
                    {
                        fv.staticViewProj[c] = sv->viewProj[c];
                        const XMFLOAT4 w = cache->WrapOffsets()[c];
                        fv.staticWrap[c] = {w.x, w.y, ((mask >> c) & 1u) ? 1.0f : 0.0f, 0.0f};
                    }
                    fv.staticCsmValid = mask != 0;
                    fv.AddExtra(cache->Resource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                }
            }
            // 大気（太陽の色づけ / 雲の影 / 空の SH）
            if (m_atmo && AtmosphereSkyUsable(view))
            {
                const AtmosphereSettings& as = m_scene->GetAtmosphereSettings();
                fv.atmosphereOn      = true;
                fv.atmosphereSrvBase = m_atmo->renderer.SrvBlockBase();
                if (fogCfg.cloudShadow && AtmosphereCloudShadowWanted(view) && m_atmo->clouds.ShadowMapReady())
                {
                    fv.cloudShadowSrvIndex  = m_atmo->clouds.ShadowMapSrvIndex();
                    fv.cloudBaseKm          = as.clouds.baseAltitudeKm;
                    fv.cloudThickKm         = as.clouds.thicknessKm;
                    fv.cloudShadowStrength  = as.clouds.shadowStrength;
                    // 雲の影マップは PIXEL | NON_PIXEL の読み取り状態（RecordShadow の出口）なのでバリアは要らない
                }
                if (as.driveIBL && m_atmo->iblValid && m_atmo->renderer.SkyCubeResource())
                {
                    fv.skyCubeSrvIndex = m_atmo->renderer.SkyCubeSrvIndex();
                    fv.skyCubeMip      = 2.0f;
                    fv.AddExtra(m_atmo->renderer.SkyCubeResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                }
            }
            // DDGI（GI モード「新」だけ。プローブデータが無い従来の固定ボリュームは読まない）
            if (m_ddgi && m_ddgiActiveThisFrame && fc.ddgiOrigin.w > 0.0f && fc.giParams.x > 0.5f)
            {
                const u32 blk = Sub<LightingState>().clusteredLighting->GetSrvTableIndex(frameIndex);
                fv.ddgiActive          = true;
                fv.ddgiIrradianceIndex = blk + ClusteredLightCulling::kDdgiSrvOffset;
                fv.ddgiDistanceIndex   = blk + ClusteredLightCulling::kDdgiDistSrvOffset;
                fv.ddgiProbeDataIndex  = blk + ClusteredLightCulling::kDdgiProbeSrvOffset;
                fv.ddgi[0] = fc.ddgiOrigin;  fv.ddgi[1] = fc.ddgiSpacing; fv.ddgi[2] = fc.ddgiCounts;
                fv.ddgi[3] = fc.ddgiC1;      fv.ddgi[4] = fc.ddgiScroll0; fv.ddgi[5] = fc.ddgiScroll1;
                fv.ddgi[6] = fc.ddgiC2;      fv.ddgi[7] = fc.ddgiC3;      fv.ddgi[8] = fc.ddgiScroll2; fv.ddgi[9] = fc.ddgiScroll3;
                fv.ddgiViewBias   = fc.giParams.y;
                fv.ddgiNormalBias = fc.giParams.z;
                fv.ddgiUnitScale  = (fc.giParams2.w > 0.0f) ? fc.giParams2.w : 1.0f;
                fv.AddExtra(m_ddgi->IrradianceResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                fv.AddExtra(m_ddgi->DistanceResource(),   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                fv.AddExtra(m_ddgi->ProbeDataResource(),  D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
        }

        // 影マップ 3 種の NON_PIXEL 往復はパスの中（出口で PIXEL_SHADER_RESOURCE へ戻す）。
        VolumetricFogBuildPass::Inputs fi{};
        fi.fog          = m_volumetricFogPass.get();
        fi.device       = m_graphicsDevice.get();
        fi.settings     = &fogCfg;
        fi.params       = &fv;
        fi.csm          = m_shadowMap.Get();
        fi.spotShadows  = m_spotShadowMap.Get();
        fi.pointShadows = m_pointShadowMap.Get();
        VolumetricFogBuildPass(fi).Execute(passCtx);
        volFogBuilt = m_volumetricFogPass->VolumesAllocated();
        fogV2Built  = volFogBuilt && m_volumetricFogPass->V2Active();
        if (fogV2Built)
        {
            // StageCtx::fog（VFX-05 と BD の VFX が読む積分の SRV）。V2 が動いたフレームだけ。
            wiring.fog.integratedSrv = m_volumetricFogPass->IntegratedSrvGpu();
            wiring.fog.dims[0] = VolumetricFogPass::kFroxelX;
            wiring.fog.dims[1] = VolumetricFogPass::kFroxelY;
            wiring.fog.dims[2] = m_volumetricFogPass->SliceCount();
            wiring.fog.farDist   = (std::max)(fogCfg.distance, 1.0f);
            wiring.fog.depthDist = std::clamp(fogCfg.depthDistribution, 1.0f, 4.0f);
            wiring.fogValid = true;
        }
    }

    // ===== Skybox（不透明描画の前に全画面塗り。深度テスト OFF なので後続不透明が上書き）=====
    // RT / ビューポート / ヒープはパスが自分で張る。後始末（メインの RootSig/PSO の張り直し）は要らない。
    // 物理大気（atmosphere.enabled）のときは、従来のスカイボックスの代わりに大気の空を描く（空パス = Sky-View LUT + 太陽円盤 + 星）。
    const bool atmoSky = AtmosphereSkyUsable(view);
    if (atmoSky)
    {
        gpuBegin(GpuTimer::Atmosphere);   // W05-26 T-00: 空パスだけ（AP / 雲は Particles 区間の中）
        AtmosphereDrawSky(view, passCtx);
        gpuEnd(GpuTimer::Atmosphere);
    }
    if (!atmoSky && view.Has(kViewSkybox) &&
        m_iblReady && m_drawSkybox && m_skyboxIntensity > 0.0f && m_skyboxRenderer &&
        m_iblBaker && m_iblBaker->HasEnvironment() &&
        m_envCubeSrvIndex != DescriptorHeap::kInvalidIndex)
    {
        SkyboxPass::Inputs si{};
        si.sky        = m_skyboxRenderer.get();
        si.envCube    = m_srvHeap->GetGpuHandle(m_envCubeSrvIndex);
        // スカイボックスもジッタさせる（させないと TAA で空だけ滲む）。
        XMStoreFloat4x4(&si.invViewProjT, XMMatrixTranspose(XMMatrixInverse(nullptr, camVPJ)));
        si.intensity  = m_skyboxIntensity;
        si.sceneRtv   = sceneRT->GetRtv();
        si.depthDsv   = depthDsv;
        si.sceneColor = sceneRT->GetResource();
        si.width  = rW;
        si.height = rH;
        SkyboxPass(si).Execute(passCtx);
    }

    // ===== 仮想ジオメトリ P4（H3）: 材質 resolve（スカイの上・非 VG のフォワードの下）=====
    // 可視性バッファの VG 画素を、フォワードと同じライティング（ForwardShade.hlsli）で塗る。VG 画素だけ塗り（空は discard）、
    // 深度テスト無し: 非 VG のフォワードは LESS_EQUAL で VG より奥の画素を落とす。
    // resolve が使えない / resolve:false のときは P3 の暫定シェーディング（面法線ランバート）。
    if (useVgRaster && primary)
    {
        VgResolveIn rv;
        rv.frameIndex = frameIndex;
        rv.rtv = sceneRT->GetRtv();
        rv.width = rW; rv.height = rH;
        rv.perFrameCB = frameCB->GetGpuAddress(frameIndex);
        XMStoreFloat4x4(&rv.viewProjJ, camVPJ);
        rv.aoSrv = aoSrv; rv.csSrv = csSrv; rv.ssrSrv = ssrSrv; rv.ssgiSrv = ssgiSrv;
        gpuBegin(GpuTimer::VgResolve);
        if (!DrawVirtualGeometryResolve(nativeCmdList, rv))
            DrawVirtualGeometryDebug(nativeCmdList, frameIndex, /*VG_DBG_SHADE*/ 0u, sceneRT->GetRtv(), rW, rH, viewFar);
        gpuEnd(GpuTimer::VgResolve);
    }

    runStage(Stage::BeforeForwardOpaque);

    // ===== Forward+（全Entity。メインパスなら編集カメラ視点）=====
    // AO / コンタクトシャドウは有効時のみ実テクスチャ、無効時は白（＝素通し）。深度プリパスが
    // 走ったときだけ深度が完成済み → LESS_EQUAL forward PSO で再利用する。
    // ★Forward の PS が読むもの（ヒープ / RootSig / RT / b1 / 影 / IBL / クラスタ）はパスが張る。
    //   メッシュごとのもの（AO / 影の読み分け / SSR / SSGI / マテリアル / ボーン）は RenderSceneMeshes。
    {
        ForwardScenePass::Inputs fwd{};
        fwd.rootSig             = m_rootSignature.get();
        fwd.perFrameCB          = frameCB->GetGpuAddress(frameIndex);
        fwd.csmTable            = m_srvHeap->GetGpuHandle(m_shadowSrvIndex);
        fwd.punctualShadowTable = m_srvHeap->GetGpuHandle(m_spotShadowSrvIndex);
        fwd.hasIblTable         = (m_iblReady && m_iblBaker);
        if (fwd.hasIblTable)
        {
            // W2-C9: V2 のビュー（shadingRevision=2 かつ brdfV2）だけが LUT v2 入りのブロックを張る（PfSlot::ShadingV2b のフラグと同じ判定。RS の DWORD も t7 の宣言も同じ）。
            const bool lutV2 = AppAccess::LutV2Usable(*this);   // V1 の PSO が 1 本でも混ざるときは V1 のブロック
            fwd.iblTable        = m_srvHeap->GetGpuHandle(lutV2 ? m_iblBaker->GetIrradianceSrvV2() : m_iblBaker->GetIrradianceSrv());
        }
        fwd.hasClusterTable     = (Sub<LightingState>().clusteredLighting && Sub<LightingState>().clusteredLighting->IsReady());
        if (fwd.hasClusterTable)
            fwd.clusterTable    = Sub<LightingState>().clusteredLighting->GetSrvTable(frameIndex);
        fwd.sceneRtv   = sceneRT->GetRtv();
        fwd.depthDsv   = depthDsv;
        fwd.sceneColor = sceneRT->GetResource();
        fwd.width  = rW;
        fwd.height = rH;
        fwd.drawMeshes = [&]()
        {
            // フォワード本体はジッタあり（深度プリパスとビット一致させる）。
            const XMMATRIX viewProj = camVPJ;
            m_passBucket = primary ? &m_passMain : &m_passOther;
            {
                CpuScopeTimer _tMain(cpuSlot(CpuMainRec)); DX12_PROFILE_ZONE_N("Rec/Main");
                // ★applyOcclusion はここ（メインカメラ視点）でだけ true。Hi-Z はこの視点の
                //   深度プリパスから作られているので、別視点の呼び出しで適用してはいけない。
                RenderSceneMeshes(nativeCmdList, frameIndex, viewProj,
                                  view.isGameView, aoSrv,
                                  useDepthPrepass, csSrv, ssrSrv, ssgiSrv, /*applyOcclusion*/ useHiZ);
            }
            m_passBucket = &m_passOther;
        };
        auto captureLvb = [&]()
        {
            if (!lvbRan) return;
            m_screenSpaceGi->Lighting().Capture(*m_commandList, *sceneRT, lvbDesc);
            sceneRT->Transition(*m_commandList, D3D12_RESOURCE_STATE_RENDER_TARGET);
        };
        // ===== 水面 W1: 不透明 → 水（専用パス）→ 半透明 =====
        // ★WaterBody が 1 つも無いシーンは waterPass=false ＝ 従来と同じ 1 回の Execute（コマンドは 1 命令も変わらない）。
        //   水があるときだけ Forward+ を 2 回に割り、間に水を挟む（水の専用ルートシグネチャは Record が張り、2 回目の Execute が全部張り直す）。
        const bool waterPass = primary && !viewOrtho && WaterActive() && WaterBeginFrame(nativeCmdList, view, frameIndex, totalTime);
        if (!waterPass)
        {
            if (lvbRan)
            {
                // SSILVB の次フレームの光源は「不透明まで」の色。半透明・VFX を入れると、粒子や窓の色が壁を照らし続ける。
                m_meshPhase = 1;
                ForwardScenePass(fwd).Execute(passCtx);
                captureLvb();
                m_meshPhase = 2;
                RenderPassContext ctxNoTimer = passCtx;   // GPU タイマーは 1 回目で計測済み（水のときと同じ）
                ctxNoTimer.timer = nullptr;
                ForwardScenePass(std::move(fwd)).Execute(ctxNoTimer);
                m_meshPhase = 0;
            }
            else
                ForwardScenePass(std::move(fwd)).Execute(passCtx);
            // 水が無いときは不透明と半透明が 1 つのパスなので、境の 2 つのステージは続けて呼ぶ。
            runStage(Stage::AfterForwardOpaque);
            runStage(Stage::BeforeTranslucent);
        }
        else
        {
            m_meshPhase = 1;   // 不透明（+ 植生）
            ForwardScenePass(fwd).Execute(passCtx);
            m_meshPhase = 0;
            captureLvb();
            runStage(Stage::AfterForwardOpaque);
            water::PassIn wp{};
            wp.cmd = nativeCmdList;
            wp.wrap = m_commandList.get();
            wp.sceneRT = sceneRT;
            wp.dsv = depthDsv;
            wp.depthRes = depthRes;
            wp.depthState = &depthState;
            wp.heap = m_srvHeap->GetHeap();
            wp.perFrameCB = fwd.perFrameCB;
            wp.csm = fwd.csmTable;
            wp.punctual = fwd.punctualShadowTable;
            wp.hasIbl = fwd.hasIblTable;
            wp.ibl = fwd.iblTable;
            wp.hasCluster = fwd.hasClusterTable;
            wp.cluster = fwd.clusterTable;
            wp.width = rW;
            wp.height = rH;
            m_water->Record(wp);
            runStage(Stage::BeforeTranslucent);
            m_meshPhase = 2;   // 半透明 + グリッド + 発光弾（GPU タイマーは 1 回目で計測済み）
            RenderPassContext ctxNoTimer = passCtx;
            ctxNoTimer.timer = nullptr;
            ForwardScenePass(std::move(fwd)).Execute(ctxNoTimer);
            m_meshPhase = 0;
        }
    }

    // ---- Physics / NavMesh Debug Draw（オフスクリーン RT へ・同じ線パイプラインを共有）----
    // ナビメッシュのワイヤは物理デバッグとは独立にトグルできる（別々に見たいので）。
    {
        const bool physDraw = m_physicsDebugDraw && m_physicsDebugRenderer->IsEnabled();
        const bool navDraw  = m_scene && m_scene->GetNavDebugDraw() && m_scene->HasNavMesh();
        // D5: Lua debug.* の線（キューが空・無効なら従来どおり何もしない＝ゴールデン不変）
        const bool luaDraw  = m_debugDraw.Enabled() && !m_debugDraw.lines().empty();
        if (view.Has(kViewDebugDraw) && (physDraw || navDraw || luaDraw)
            && !McpHidingGizmos())   // gizmos:false のスクショ中は止める
        {
            m_physicsDebugRenderer->BeginFrame();
            if (luaDraw) m_physicsDebugRenderer->AppendQueue(m_debugDraw);
            // 選択中のエンティティとカメラ位置を渡す＝「選択中のみ」「カメラの近くだけ」で絞れる。
            // ★全部出すと壁と床の線で画面が埋まって読めないので、実シーンではほぼ必須。
            if (physDraw)
                m_physicsDebugRenderer->CollectFromRegistry(
                    m_scene->GetRegistry(),
                    m_editorCtx ? m_editorCtx->selectedEntity : entt::null,
                    viewPos);
            if (navDraw)
            {
                // 壁の辺（隣が無い＝そこから先へ行けない）は明るく、
                // ポリゴン同士のポータルは暗く描く＝「どこが通れるか」が一目で分かる。
                const nav::NavMesh& nm = m_scene->GetNavMesh();
                const XMFLOAT3 kWallCol   { 0.20f, 0.95f, 1.00f };
                const XMFLOAT3 kPortalCol { 0.10f, 0.35f, 0.45f };
                const f32 lift = 0.03f;   // 床とのZファイト防止に少し浮かせる
                for (const nav::NavPoly& p : nm.Polys())
                {
                    for (u32 e = 0; e < p.vertCount; ++e)
                    {
                        f32 a[3], b[3];
                        nm.GetPolyVert(p, e, a);
                        nm.GetPolyVert(p, (e + 1) % p.vertCount, b);
                        const bool wall = nm.Neis()[p.firstNei + e] == 0xffffffffu;
                        m_physicsDebugRenderer->AddLine(
                            XMFLOAT3{ a[0], a[1] + lift, a[2] },
                            XMFLOAT3{ b[0], b[1] + lift, b[2] },
                            wall ? kWallCol : kPortalCol);
                    }
                }
            }

            // 線は Forward と同じ RT + 深度へ（PSO は kSceneColorFormat + D32。RootSig/PSO は自前）。
            m_commandList->SetRenderTarget(sceneRT->GetRtv(), depthDsv);
            m_commandList->SetViewportAndScissor(rW, rH);
            XMFLOAT4X4 vp;
            XMStoreFloat4x4(&vp, XMMatrixTranspose(camVPJ));
            m_physicsDebugRenderer->Render(nativeCmdList, vp);
        }
    }

    // ---- フォグ合成 + パーティクル（プロシージャル質感ビルボード）: HDR scene RT へ ----
    // エディタ編集中も描画する（配置エミッタ/トレイルの常時プレビュー。従来は Play/ゲームのみ）
    // ★どちらも深度を SRV で読む（DSV は張らない）。深度の遷移は depthState に対する Require で、
    //   フォグ合成 → パーティクルと続くときは往復のバリアを出さない（旧コードと同じ 1 往復）。
    // ★合成の GPU 時間は GpuTimer::Particles の内数になる（GpuTimer は 1 スコープにつき
    //   フレーム 1 回の Begin/End しか記録できないので、volFog スコープは compute 3 パス専用）。
    gpuBegin(GpuTimer::Particles);
    bool particleDistortDrawn = false;
    // パーティクルより「前」なので、加算合成のパーティクルにはフォグがかからない（意図どおり）。
    const auto composeFog = [&]()
    {
        FogCompositePass::Inputs ci{};
        ci.fog        = m_volumetricFogPass.get();
        ci.depthSrv   = m_srvHeap->GetGpuHandle(depthSrvIndex);
        ci.sceneRtv   = sceneRT->GetRtv();
        ci.sceneColor = sceneRT->GetResource();
        ci.width  = rW;
        ci.height = rH;
        FogCompositePass(ci).Execute(passCtx);
    };
    // W2-C7（MOD-SKY-02、composeOrderV2）: V2 のフォグが動いたフレームだけ 雲 → AP → froxel の順にする（手前のフォグが雲に掛かる）。
    //   それ以外（version=1 / composeOrderV2=false / フォグ無し）は従来の froxel → AP → 雲のまま（コマンドは 1 つも変わらない）。
    const bool composeOrderV2 = fogV2Built && fogCfg.composeOrderV2;
    if (volFogBuilt && !composeOrderV2) composeFog();
    // 物理大気のエアリアルパースペクティブ（遠景の霞）。フォグ合成の直後・同じ合成の作法（Forward は触らない）。
    // 二重に霞まない規則: 物理大気の AP は froxel フォグ / 距離フォグとは独立に掛かる（AP は大気の光、froxel フォグはユーザーが置く局所のフォグ）。
    // 遠景まで froxel フォグを伸ばす（extendBeyondRange）と両方が掛かるので、大気モードでは volumetricFog.extendBeyondRange を切るか density を下げること。
    //   （V2 は大気が ON なら extendBeyondRange を自動で切る。VolumetricFogPass::BuildVolumesV2）
    if (composeOrderV2)
    {
        if (atmoSky) AtmosphereDrawClouds(view, passCtx, depthSrvIndex);
        if (atmoSky) AtmosphereDrawAerialPerspective(view, passCtx, depthSrvIndex);
        composeFog();
    }
    else
    {
        if (atmoSky) AtmosphereDrawAerialPerspective(view, passCtx, depthSrvIndex);
        if (atmoSky) AtmosphereDrawClouds(view, passCtx, depthSrvIndex);   // ボリュメトリッククラウド（clouds.enabled のときだけ。OFF なら即 return）
    }
    // W2-C1 / RQ-C6: フォグ・AP・雲の合成の全部の後、粒子の前（BD-B2 の TAA v2 のリアクティブの前のコピーがここで取られる）。
    //   フォグ合成の順を変える項目（C7）も、この呼び出しは合成の全部の後に置いたままにすること。登録 0 件なら何も記録しない。
    runStage(Stage::BeforeParticles);
    if (view.Has(kViewParticles) && m_particleSystem)
    {
        ParticlesPass::Inputs pi{};
        pi.particles    = m_particleSystem.get();
        pi.gpuParticles = m_gpuParticles.get();
        pi.distortRT    = m_distortRT.get();
        pi.sceneRtv     = sceneRT->GetRtv();
        pi.sceneColor   = sceneRT->GetResource();
        pi.width  = rW;
        pi.height = rH;

        XMMATRIX invView = XMMatrixInverse(nullptr, camView);
        XMStoreFloat3(&pi.camRight, invView.r[0]);
        XMStoreFloat3(&pi.camUp,    invView.r[1]);
        XMStoreFloat3(&pi.camPos,   invView.r[3]);

        XMFLOAT4X4 proj; XMStoreFloat4x4(&proj, camProj);
        pi.hasDepthSrv = (depthSrvIndex != DescriptorHeap::kInvalidIndex);
        if (pi.hasDepthSrv) pi.depthSrv = m_srvHeap->GetGpuHandle(depthSrvIndex);
        pi.projA    = proj._33;
        pi.projB    = proj._43;
        pi.rtWidth  = static_cast<float>(sceneRT->GetWidth());
        pi.rtHeight = static_cast<float>(sceneRT->GetHeight());
        XMStoreFloat4x4(&pi.viewProjJittered, camVPJ);
        pi.time  = totalTime;
        // 決定論キャプチャ中は dt=0（#31。GPU 粒子が前進すると 2 枚が一致しない）。
        pi.gpuDt = Sub<PlayState>().deterministicCapture ? 0.0f : m_gameClock.GetDeltaTime();

        ParticlesPass pp(pi);
        pp.Execute(passCtx);
        particleDistortDrawn = pp.DistortionDrawn();
    }
    // 追跡の外（ワールドスプライト / render_debug / ポスト）は深度が DEPTH_WRITE で置かれている前提。
    depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    gpuEnd(GpuTimer::Particles);

    // ---- ワールド空間 2D スプライト（Sprite2D, worldSpace=true）: HDR scene RT へ ----
    // 各スプライトをエンティティのワールド行列で配置（3D 空間の任意位置/向き/スケール、billboard 可）。
    // layer 昇順ソート・アルファブレンド・深度テスト(書込みOFF)。PostProcess 前なのでブルーム等の対象。
    // ゲームビュー/Play に加え、エディタのシーンビュー(編集中)でも描画して配置を可視化する。
    // ★頂点リングの巻き戻しはフレームで 1 回だけ（副ビューは主ビューの後ろへ追記する）。
    if (primary && m_spriteRenderer) m_spriteRenderer->BeginWorldVertexFrame();  // 本フレームの頂点書込みを先頭へ
    if (view.Has(kViewWorldSprites))
    {
        XMMATRIX invView = XMMatrixInverse(nullptr, camView);
        XMFLOAT3 camRight, camUp;
        XMStoreFloat3(&camRight, invView.r[0]);
        XMStoreFloat3(&camUp,    invView.r[1]);
        DrawWorldSprites(nativeCmdList, camVPJ, camRight, camUp,
                         sceneRT->GetRtv(), depthDsv, 0u, 0u, rW, rH, totalTime);
    }

    // 半透明・パーティクル・ワールドスプライトまで終わった位置（VFX の合成などの帯）。
    runStage(Stage::AfterTranslucent);

    // ===== 中間バッファ可視化（dx12_render_debug）=====
    // ★ここに挿す理由: シーン RT がまだ RENDER_TARGET で、ポストチェーンより前。
    //   readback（CaptureSceneScreenshot）は m_sceneRT を読むので必ず絵に写る（B5 の罠を回避）。
    //   フォワード PS には 1 行も足していない（N24: [branch] でも occupancy が落ちる）。
    // ★エディタのビューモード（帯 > ビューモード）: MCP の render_debug が出していない間だけ、エディタ中の主ビューへ被せる
    //   （既定 = ライティングあり = 0 で何も変わらない。Play / ゲームでは使わない）。
    static_assert(static_cast<u32>(RenderDebugMode::Normal) == vp::ViewModeToDebugPass(vp::kViewModeNormal)
               && static_cast<u32>(RenderDebugMode::Roughness) == vp::ViewModeToDebugPass(vp::kViewModeRoughness)
               && static_cast<u32>(RenderDebugMode::Metallic) == vp::ViewModeToDebugPass(vp::kViewModeMetallic)
               && static_cast<u32>(RenderDebugMode::Depth) == vp::ViewModeToDebugPass(vp::kViewModeDepth)
               && static_cast<u32>(RenderDebugMode::Ao) == vp::ViewModeToDebugPass(vp::kViewModeAo),
                  "ViewportLogic.h の ViewModeToDebugPass が RenderDebugMode と食い違っている");
    u32 dbgModeNow = m_renderDebugMode;
    if (dbgModeNow == 0 && m_editorCtx && m_engineMode == EngineMode::Editor && !m_isGameMode)
        dbgModeNow = vp::ViewModeToDebugPass(m_editorCtx->vpPrefs.viewMode);
    // 仮想ジオメトリ P3: 可視性バッファの可視化（クラスタ / LOD / 三角形 / 深度 / オーバードロー / 被覆）。VG のラスタが動いているフレームだけ。
    if (primary && view.Has(kViewDebugDraw) && useVgRaster
        && dbgModeNow >= static_cast<u32>(RenderDebugMode::VgCluster) && dbgModeNow <= static_cast<u32>(RenderDebugMode::VgNormal)
        && depthSrvIndex != DescriptorHeap::kInvalidIndex)
    {
        depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);   // 深度 / 被覆モードが読む
        DrawVirtualGeometryDebug(nativeCmdList, frameIndex, dbgModeNow - 20u, sceneRT->GetRtv(), rW, rH, viewFar);
    }
    if (primary && view.Has(kViewDebugDraw)
        && dbgModeNow != 0 && m_renderDebugPass && m_renderDebugPass->IsReady()
        && depthSrvIndex != DescriptorHeap::kInvalidIndex)
    {
        const auto dbgMode = static_cast<RenderDebugMode>(dbgModeNow);
        u32 srcIdx = DescriptorHeap::kInvalidIndex;
        switch (dbgMode)
        {
        case RenderDebugMode::Normal:
        case RenderDebugMode::Roughness:
        case RenderDebugMode::Metallic:
            if (velocityPrepass && m_gbufferRT) srcIdx = m_gbufferRT->GetSrvIndex();
            break;
        case RenderDebugMode::Depth:          srcIdx = depthSrvIndex; break;   // t0 は使わないが有効な物を渡す
        case RenderDebugMode::Ao:             srcIdx = aoSrv; break;
        case RenderDebugMode::ContactShadow:  srcIdx = csSrv; break;
        case RenderDebugMode::Velocity:
            if (velocityPrepass && m_taaPass) srcIdx = m_taaPass->GetVelocitySrvIndex();
            break;
        case RenderDebugMode::Ssr:            srcIdx = ssrSrv;  break;
        case RenderDebugMode::Ssgi:           srcIdx = ssgiSrv; break;
        case RenderDebugMode::RtHit:
        case RenderDebugMode::RtDiff:
        case RenderDebugMode::RtAlbedo:       srcIdx = rtDebugSrv; break;
        default: break;
        }

        if (srcIdx != DescriptorHeap::kInvalidIndex)
        {
            // 深度を PS から読める状態へ（戻すのはビューの出口。続くポストも深度を読むことが多い）。
            depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

            auto drtv = sceneRT->GetRtv();
            nativeCmdList->OMSetRenderTargets(1, &drtv, FALSE, nullptr);   // DSV は張らない
            m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());

            XMFLOAT4X4 dbgProj; XMStoreFloat4x4(&dbgProj, camProj);

            RenderDebugPass::DrawDesc dd{};
            dd.mode       = dbgMode;
            dd.sourceSrv  = m_srvHeap->GetGpuHandle(srcIdx);
            dd.depthSrv   = m_srvHeap->GetGpuHandle(depthSrvIndex);
            dd.vpLeft = 0; dd.vpTop = 0; dd.vpW = rW; dd.vpH = rH;
            dd.gain       = m_renderDebugGain;
            dd.projA      = dbgProj._33;
            dd.projB      = dbgProj._43;
            dd.depthRange = m_renderDebugDepthRange;
            dd.exposure   = m_renderDebugExposure;
            m_renderDebugPass->Draw(*m_commandList, dd);
        }
    }

    // ===== 次フレームの SSR/SSGI 用に、このフレームの HDR シーンカラーを退避 =====
    // ★ポストチェーン（DoF/モーションブラー/ブルーム/トーンマップ）より前でなければならない。
    //   トーンマップ後の絵を GI ソースにすると露出変動でフィードバックが暴れる。
    //   m_sceneRT はリニア HDR で露出が焼き込まれていないので、その事故が構造的に起きない。
    //   この位置ならパーティクル / ワールドスプライト / 歪みまで含んだ「見えている絵」が入る。
    // ★m_sceneRT の ping-pong 化は禁止（33 参照あり）。CopyResource 1 発が唯一安全な手段。
    // ===== ポストプロセス: オフスクリーン RT → バックバッファ =====
    gpuBegin(GpuTimer::PostFX);
    if (m_screenSpaceGi && (useSsr || useSsgi))
        m_screenSpaceGi->CaptureSceneColor(*m_commandList, *sceneRT);
    ID3D12Resource*             backBuffer = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    // ポスト一式は主ビューだけ（TAA / DoF / ブルーム等の中間 RT と履歴は主ビューの解像度で 1 組）。
    if (!(primary && view.Has(kViewPostChain) && view.outputToBackBuffer))
    {
        // ---- トーンマップだけ（副ビュー: カメラプレビュー等）→ view.output ----
        // ImGui へ FP16 の SRV を直接渡すとトーンマップ / ガンマ無しで暗く表示されるため LDR へ解決する。
        // enabled=false → mask=0 = PostProcess はトーンマップ + ガンマのみ適用。
        // 露出は主ビューの自動露出を読む（プレビューと本画面の明るさを揃える）。
        sceneRT->Transition(*m_commandList, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        // 画面分割の区画 2..N（outputToBackBuffer=true の副ビュー）は LDR RT を経由せず、主ビューの
        // ポストが済んだバックバッファ（RENDER_TARGET のまま SubmitFrame まで続く）の区画へ直接書く。
        const bool toBackBuffer = !primary && view.outputToBackBuffer && frame.rtv.ptr != 0;
        if ((toBackBuffer || view.output) && m_postProcess && m_postProcess->IsReady())
        {
            D3D12_CPU_DESCRIPTOR_HANDLE outRtv{};
            if (toBackBuffer)
            {
                outRtv = frame.rtv;
                nativeCmdList->OMSetRenderTargets(1, &outRtv, FALSE, nullptr);  // 深度なし
                m_commandList->SetViewportAndScissor(vpLeft, vpTop, vpW, vpH);
            }
            else
            {
                view.output->Transition(*m_commandList, D3D12_RESOURCE_STATE_RENDER_TARGET);
                outRtv = view.output->GetRtv();
                nativeCmdList->OMSetRenderTargets(1, &outRtv, FALSE, nullptr);  // 深度なし
                m_commandList->SetViewportAndScissor(vpW, vpH);
            }

            PostProcessSettings pvPost{};
            pvPost.enabled = false;
            // トーンマッパはシーン設定と揃える（プレビューと本画面の見た目一致）
            pvPost.tonemapper = m_scene->GetPostSettings().tonemapper;
            {   // Q2: UE Filmic のパラメータと物理露出（EV100）も揃える（プレビューと本画面の明るさを一致させる）
                const PostProcessSettings& sp = m_scene->GetPostSettings();
                pvPost.filmSlope = sp.filmSlope; pvPost.filmToe = sp.filmToe; pvPost.filmShoulder = sp.filmShoulder;
                pvPost.filmBlackClip = sp.filmBlackClip; pvPost.filmWhiteClip = sp.filmWhiteClip;
                pvPost.exposureMode = sp.exposureMode; pvPost.ev100 = sp.ev100; pvPost.evComp = sp.evComp;
            }
            // 画面分割の区画 2..N は、色の調整（露出・コントラスト・彩度・色温度・色合い・周辺減光など uber の
            // 画素ごとの処理）も区画 1 と揃える（揃えないと人によって色味が違って見える）。
            // 別パスの結果が要るもの（ブルーム・ゴッドレイ・レンズフレア・LUT）は区画 2..N には無いので切る。
            if (toBackBuffer)
            {
                pvPost = m_scene->GetPostSettings();
                pvPost.bloomOn = false; pvPost.godraysOn = false; pvPost.lensflareOn = false; pvPost.lutOn = false;
            }
            const auto pvDummy = m_srvHeap->GetGpuHandle(m_ssaoWhiteSrvIndex);
            PostProcess::Inputs pvIn{};
            pvIn.sceneSrv   = m_srvHeap->GetGpuHandle(sceneRT->GetSrvIndex());
            pvIn.bloomSrv   = pvDummy;
            pvIn.lutSrv     = pvDummy;
            pvIn.godraysSrv = pvDummy;
            pvIn.flareSrv   = pvDummy;
            pvIn.distortSrv = pvDummy;
            pvIn.exposureVA = m_autoExposure ? m_autoExposure->GetExposureBufferVA() : 0;
            m_postProcess->Apply(nativeCmdList, pvIn, pvPost,
                1.0f / static_cast<f32>(rW), 1.0f / static_cast<f32>(rH), totalTime, frameIndex);

            if (!toBackBuffer)
                view.output->Transition(*m_commandList, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
    }
    else   // ポスト一式（主ビュー → バックバッファ）
    {
        PostChainInputs pci{};
        pci.cmd        = nativeCmdList;
        pci.view       = &view;
        pci.frameIndex = frameIndex;
        pci.totalTime  = totalTime;
        pci.vpLeft = vpLeft;  pci.vpTop = vpTop;  pci.vpW = vpW;  pci.vpH = vpH;
        pci.rW = rW;  pci.rH = rH;
        pci.camVP      = view.viewProj;
        pci.camView    = view.view;
        pci.camProj    = view.proj;
        pci.viewPos    = viewPos;
        pci.viewOrtho  = viewOrtho;
        pci.isGameView = view.isGameView;
        pci.sceneRT       = sceneRT;
        pci.depthRes      = depthRes;
        pci.depthSrvIndex = depthSrvIndex;
        pci.depthState    = &depthState;
        pci.taaActive            = taaActive;
        pci.taaResolveActive     = taaResolveActive;
        pci.dlssResolveActive    = dlssResolveActive;
        pci.suppressGodRays      = fogV2Built && fogCfg.godRaysAuto;   // W2-C7
        pci.velocityPrepass      = velocityPrepass;
        pci.particleDistortDrawn = particleDistortDrawn;
        if (useDepthPrepass && useHiZ && m_hiZPass) pci.hiZSrvIndex = m_hiZPass->GetSrvIndex();
        RenderPostChain(pci, backBuffer, rtv);
    }
    // ビューの出口の契約: 深度は DEPTH_WRITE（次フレームのプリパス / Forward と、ビューの外の
    // コードはこの置き場を前提にする）。render_debug / ポストが PIXEL にしていればここで戻す。
    depthState.Require(*m_commandList, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    gpuEnd(GpuTimer::PostFX);

    // ---- 後段（オーバーレイ / ImGui / 送信 / 副ビュー）へ渡す ----
    if (primary)
    {
        frame.backBuffer    = backBuffer;
        frame.rtv           = rtv;
        frame.mainConstants = fc;
        frame.mainView          = view;          // W2-C1（RQ-C1）: EditorOverlay の ctx 用
        frame.mainViewValid     = true;
        frame.mainDepth         = depthRes;
        frame.mainDepthSrvIndex = depthSrvIndex;
    }
}

// ---------------------------------------------------------------------------
// ポスト後のバックバッファへ重ねるもの（ImGui より前）: エディタアイコン / 2D スプライト・
// ゲーム内 UI 画像 / カメラプレビュー / 各エディタのオフスクリーンプレビュー /
// 最終画の撮影（screenshot_final）/ 知覚層の ID パス（dx12_perceive）。
// ---------------------------------------------------------------------------
void Application::RenderViewportOverlays(RenderFrameContext& frame)
{
    using namespace DirectX;
    ID3D12GraphicsCommandList* const nativeCmdList = frame.cmd;
    const u32 frameIndex = frame.frameIndex;
    const f32 totalTime  = frame.totalTime;
    const u32 vpLeft = frame.vpLeft, vpTop = frame.vpTop, vpW = frame.vpW, vpH = frame.vpH;
    const XMMATRIX camVP = XMLoadFloat4x4(&frame.camVP);
    ID3D12Resource* const             backBuffer = frame.backBuffer;
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv        = frame.rtv;

    GpuMarker::Begin(nativeCmdList, m_gpuTimer.get(), GpuTimer::UI);

    // W05-25: エディタのオーバーレイのフック（ポスト後のバックバッファ。アイコンや ImGui より前）。
    if (m_features && !m_features->Empty(Stage::EditorOverlay))
    {
        StageCtx sc{};
        sc.cmd = nativeCmdList; sc.frameIndex = frameIndex; sc.primary = true;
        sc.outW = m_window->GetWidth(); sc.outH = m_window->GetHeight();
        sc.sceneColor = backBuffer; sc.sceneRtv = rtv;
        sc.descriptors = m_srvHeap.get(); sc.timer = m_gpuTimer.get();
        sc.vpLeft = vpLeft; sc.vpTop = vpTop; sc.vpW = vpW; sc.vpH = vpH;
        // W2-C1 / RQ-C1: 主ビューの view（ジッタなし）・深度・レンダー解像度。主ビューを描かなかったフレームは null / 0 のまま。
        //   深度の入口の状態は DEPTH_WRITE（RenderView の出口の契約）。機能が RequireDepth で遷移したら、出口でここが DEPTH_WRITE へ戻す。
        struct OverlayDepthOps { CommandList* cl; TrackedState* depth; };
        TrackedState overlayDepth{frame.mainDepth, D3D12_RESOURCE_STATE_DEPTH_WRITE};
        OverlayDepthOps overlayOps{m_commandList.get(), &overlayDepth};
        if (frame.mainViewValid)
        {
            sc.view      = &frame.mainView;
            sc.internalW = frame.rW; sc.internalH = frame.rH;
            if (frame.mainDepth)
            {
                sc.depth         = frame.mainDepth;
                sc.depthResState = D3D12_RESOURCE_STATE_DEPTH_WRITE;
                if (frame.mainDepthSrvIndex != 0xFFFFFFFFu && m_srvHeap) sc.depthSrv = m_srvHeap->GetGpuHandle(frame.mainDepthSrvIndex);
                sc.TransitionDepthFn = [](void* u, D3D12_RESOURCE_STATES to)
                { auto* o = static_cast<OverlayDepthOps*>(u); o->depth->Require(*o->cl, to); };
                sc.stateUser = &overlayOps;
            }
        }
        GpuMarker::Begin(nativeCmdList, m_gpuTimer.get(), GpuTimer::EditorOverlay);   // UI の内数（W05-26 で予約済みのスコープ）
        m_features->Run(Stage::EditorOverlay, sc);
        GpuMarker::End(nativeCmdList, m_gpuTimer.get(), GpuTimer::EditorOverlay);
        if (frame.mainViewValid && frame.mainDepth) overlayDepth.Require(*m_commandList, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
        m_commandList->SetRenderTarget(rtv);
        m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
    }

    // ---- Editor Icon Draw（ポスト後のバックバッファへ, エディタモード + 一時停止中）----
    // ★一時停止(F1)中も描く。シーンビューを飛び回って「ゲームカメラが今どこを向いているか」を
    //   見るための機能なので、ここで切ると一時停止の意味が半分無くなる。
    const bool iconsWhilePaused = (m_engineMode == EngineMode::Playing
                                   && m_editorCtx && m_editorCtx->paused);
    // ★gizmos:false のスクショ中だけ丸ごと止める（カメラ視錐台の水色の線 / 選択枠 /
    //   ライトのハンドルがここ。選択を外しても「アクティブなカメラ」は描かれ続けるので、
    //   選択解除では消せなかったのが元の痛み）。撮り終われば自動で戻る。
    if ((m_engineMode == EngineMode::Editor || iconsWhilePaused) && !m_isGameMode
        && !McpHidingGizmos()
        && !s_editorIconsFeature   // W2-RQ-C4: EditorIconsFeature（AV A6）が登録されていれば旧アイコン描画は呼ばない
        && (!m_editorCtx || m_editorCtx->vpPrefs.showIcons))   // 帯 > 表示 > ライト・カメラのアイコン
    {
        // ★DSV は張らない。アイコンは DepthEnable=FALSE で深度テストをしないうえ、
        //   #16 でメイン深度はレンダー解像度に縮んだので、表示解像度のバックバッファへ
        //   束ねると RTV より小さい DSV になる（PSO 側も DSVFormat=UNKNOWN にしてある）。
        m_commandList->SetRenderTarget(rtv);
        m_commandList->SetViewportAndScissor(vpLeft, vpTop, vpW, vpH);

        m_editorIconRenderer->BeginFrame();
        // いまビューがそのカメラの視点のままなら（一時停止した直後など）、そのカメラ自身の視錐台は描かない。
        // 飛び回って視点が離れたら、従来どおり枠を描く（ゲームカメラの向きを外から確かめる機能）。
        entt::entity viewThroughCam = entt::null;
        if (m_engineMode == EngineMode::Playing && m_viewLockCamEntity != entt::null && m_scene->GetRegistry().valid(m_viewLockCamEntity))
        {
            const XMFLOAT3 cp = m_camera->GetPosition();
            const f32 dp = std::fabs(cp.x - m_viewLockPos.x) + std::fabs(cp.y - m_viewLockPos.y) + std::fabs(cp.z - m_viewLockPos.z);
            const f32 da = std::fabs(m_camera->GetYaw() - m_viewLockYaw) + std::fabs(m_camera->GetPitch() - m_viewLockPitch);
            if (dp < 1e-3f && da < 1e-3f) viewThroughCam = m_viewLockCamEntity;
        }
        m_editorIconRenderer->CollectFromRegistry(m_scene->GetRegistry(), *m_editorCtx, viewThroughCam);

        XMFLOAT4X4 vpIcon;
        // エディタアイコンはポスト後のバックバッファ＝TAA の対象外なのでジッタなし
        // （ジッタさせると選択アイコンだけが 1px 揺れる）。
        XMStoreFloat4x4(&vpIcon, XMMatrixTranspose(camVP));
        m_editorIconRenderer->Render(nativeCmdList, vpIcon, vpW, vpH);
    }

    // ---- 2D スプライト / ゲーム内 UI 画像（バックバッファ全面へ）----
    if (m_spriteRenderer && (m_isGameMode || m_engineMode == EngineMode::Playing))
    {
        m_spriteRenderer->BeginFrame();
        // Lua の ui:image() コマンドをテクスチャ読み込み＋サブミット
        for (const auto& c : m_uiCommands)
        {
            if (c.type != UICommand::Type::Image || c.text.empty()) continue;
            std::wstring wpath = PathResolver::Utf8ToWide(c.text);
            Texture* tex = m_resourceManager->GetOrLoadTexture(wpath, nativeCmdList);
            if (!tex) continue;
            SpriteDesc s;
            s.pos      = {c.x, c.y};
            s.size     = {c.w, c.h};
            s.color    = {c.r, c.g, c.b, c.a};
            s.srvIndex = tex->GetSrvIndex();
            m_spriteRenderer->Submit(s);
        }

        // Sprite2D(worldSpace=false): HUD として画面ピクセル座標で描く。
        // 位置は Transform の並進 x/y を「画面ピクセル中心」とみなす（ワールド側と同じく中心基準で
        // size を展開）。Transform が無ければ画面左上(0,0)中心。layer 昇順は Render 内でソート。
        if (m_scene)
        {
            auto& sreg = m_scene->GetRegistry();
            // 非表示 / 無効は描画リスト（BuildDrawList）・DrawWorldSprites と同じ条件（親の印も効く）
            const bool hideActive     = m_engineMode == EngineMode::Editor && !m_isGameMode && eflags::AnyOf<EditorHidden>(sreg);
            const bool disabledActive = eflags::AnyOf<EntityDisabled>(sreg);
            for (auto [e, sp] : sreg.view<const Sprite2D>().each())
            {
                if (sp.worldSpace || sp.texturePath.empty()) continue;
                if (hideActive && eflags::IsHidden(sreg, e)) continue;
                if (disabledActive && eflags::IsDisabled(sreg, e)) continue;
                const std::string absPath = PathResolver::AssetsDir() + sp.texturePath;
                std::wstring wpath = PathResolver::Utf8ToWide(absPath);
                Texture* tex = m_resourceManager->GetOrLoadTexture(wpath, nativeCmdList);
                if (!tex) continue;
                float cx = 0.0f, cy = 0.0f;
                if (sreg.all_of<Transform>(e))
                {
                    XMFLOAT3 wp; XMStoreFloat3(&wp, ComputeWorldMatrix(sreg, e).r[3]);
                    cx = wp.x; cy = wp.y;
                }
                SpriteDesc s;
                s.pos      = {cx - sp.size.x * 0.5f, cy - sp.size.y * 0.5f};
                s.size     = sp.size;
                s.uvMin    = sp.uvMin;
                s.uvMax    = sp.uvMax;
                // フリップブック/UVスクロール（ワールド側 DrawWorldSprites と同じ純関数を適用）
                if (sp.animFrames > 0)
                {
                    const SpriteUvRect r = ComputeFlipbookUvEx(sp.animFrames, sp.animFps, sp.animCols,
                                                               sp.animRow, sp.animRows, sp.animMode,
                                                               sp._animT);
                    s.uvMin = {r.u0, r.v0}; s.uvMax = {r.u1, r.v1};
                }
                else if (sp.scrollU != 0.0f || sp.scrollV != 0.0f)
                {
                    const SpriteUvRect r = ComputeScrollUv(sp.uvMin.x, sp.uvMin.y, sp.uvMax.x, sp.uvMax.y,
                                                           sp.scrollU, sp.scrollV, totalTime);
                    s.uvMin = {r.u0, r.v0}; s.uvMax = {r.u1, r.v1};
                }
                s.color    = sp.color;
                s.srvIndex = tex->GetSrvIndex();
                s.layer    = static_cast<float>(sp.layer);
                m_spriteRenderer->Submit(s);
            }
        }

        if (m_spriteRenderer->HasAny())
        {
            nativeCmdList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            // ゲームビューポート矩形に合わせる（エディタ Play の 16:9 中央矩形でも UI 画像が
            // テキスト/矩形と同じ座標系になり、ずれない）。
            m_commandList->SetViewportAndScissor(vpLeft, vpTop, vpW, vpH);
            m_spriteRenderer->Render(nativeCmdList, vpW, vpH);
        }
    }

    // ===== カメラプレビュー（選択カメラ視点を小窓へ）=====
    // 選択中エンティティにカメラがあれば、その視点でシーンを専用 RT に再描画。
    // EditorLayer がシーンビュー隅に小窓表示する（Play を押さずに見える）。
    m_editorCtx->cameraPreviewTexHandle = 0;
    if (m_engineMode == EngineMode::Editor && !m_isGameMode && m_cameraPreviewRT)
    {
        auto& reg = m_scene->GetRegistry();
        entt::entity camEnt = entt::null;
        for (auto e : m_editorCtx->selectedEntities)
            if (reg.valid(e) && reg.all_of<CameraComponent, Transform>(e)) { camEnt = e; break; }

        if (camEnt != entt::null)
        {
            const auto& tf  = reg.get<Transform>(camEnt);
            const auto& cam = reg.get<CameraComponent>(camEnt);

            // 回転（quat）からビュー行列を構築（カメラアイコン/フラスタムと同じ向き）
            XMFLOAT4 q;
            if (tf.useQuaternion)
                q = tf.quaternion;
            else
                XMStoreFloat4(&q, XMQuaternionRotationRollPitchYaw(
                    XMConvertToRadians(tf.rotation.x),
                    XMConvertToRadians(tf.rotation.y),
                    XMConvertToRadians(tf.rotation.z)));
            XMMATRIX rot  = XMMatrixRotationQuaternion(XMLoadFloat4(&q));
            XMVECTOR eye  = XMLoadFloat3(&tf.position);
            XMMATRIX view = XMMatrixLookToLH(eye, rot.r[2], rot.r[1]);

            const u32 pw = m_cameraPreviewRT->GetWidth();
            const u32 ph = m_cameraPreviewRT->GetHeight();
            const f32 paspect = static_cast<f32>(pw) / static_cast<f32>(ph);
            // 正射カメラはプレビューも正射投影に（ゲームの SetOrthographic と同じ: 縦=2*orthoSize）。
            XMMATRIX proj = (cam.projection == CameraProjection::Orthographic)
                ? XMMatrixOrthographicLH(2.0f * cam.orthoSize * paspect, 2.0f * cam.orthoSize,
                                         cam.nearClip, cam.farClip)
                : XMMatrixPerspectiveFovLH(XMConvertToRadians(cam.fovDegrees), paspect,
                                           cam.nearClip, cam.farClip);
            XMMATRIX camViewProj = view * proj;

            // ★以前はここに「機能を削ったメインパスの複製」（b1 の流用・バインド・RenderSceneMeshes・
            //   ワールドスプライト・トーンマップ）が 120 行あった。今は ViewDesc を詰めて
            //   RenderView を呼ぶだけ。削っていた機能は features のビットで表す:
            //     影マップは描かない（主ビューが作った影を読む）/ 画面空間（SSAO 等）なし /
            //     クラスタなし（総当たり。デカールも出ない）/ フォグ・パーティクル・デバッグ線なし /
            //     ポストはトーンマップだけ（LDR へ解決して ImGui に渡す）。
            //   スカイボックスは描く（Play のゲーム画面には空が出るのに、複製コードが描き忘れていて
            //   プレビューだけ空が黒かった。「Play を押さずにゲームカメラの見え方を確かめる窓」なので
            //   空が出る方が正しい）。
            ViewDesc pv{};
            pv.name = "cameraPreview";
            XMStoreFloat4x4(&pv.view, view);
            XMStoreFloat4x4(&pv.proj, proj);
            XMStoreFloat4x4(&pv.viewProj, camViewProj);
            pv.viewProjJittered = pv.viewProj;   // ジッタなし（TAA は主ビューだけ）
            pv.position     = tf.position;
            pv.nearZ        = cam.nearClip;
            pv.farZ         = cam.farClip;
            pv.orthographic = (cam.projection == CameraProjection::Orthographic);
            pv.width  = pw;
            pv.height = ph;
            pv.sceneColor    = m_cameraPreviewRT.get();
            pv.depth         = m_previewDepthBuffer.Get();
            pv.depthDsv      = m_previewDsvHandle;
            pv.depthSrvIndex = DescriptorHeap::kInvalidIndex;   // 深度を読む機能は無い
            pv.perFrameCB    = m_previewFrameCB.get();           // 主ビューの b1 を上書きしない
            pv.outputToBackBuffer = false;
            pv.output = m_cameraPreviewLdrRT.get();
            pv.outX = 0;  pv.outY = 0;  pv.outW = pw;  pv.outH = ph;
            pv.features   = kViewSkybox | kViewWorldSprites;
            pv.primary    = false;
            pv.isGameView = true;   // グリッドは出さない
            RenderView(pv, frame);

            // LDR へ解決できたらそれを、できなければ HDR をそのまま小窓へ（従来どおり）。
            m_editorCtx->cameraPreviewTexHandle =
                (m_cameraPreviewLdrRT && m_postProcess && m_postProcess->IsReady())
                    ? m_srvHeap->GetGpuHandle(m_cameraPreviewLdrRT->GetSrvIndex()).ptr
                    : m_srvHeap->GetGpuHandle(m_cameraPreviewRT->GetSrvIndex()).ptr;

            // プレビュー描画でRT/ビューポートを切り替えたので、バックバッファへ戻す。
            // これをしないと直後の ImGui がプレビューRTへ描かれ、画面に出なくなる。
            m_commandList->SetRenderTarget(rtv);   // 深度は張らない（#16: メイン深度はレンダー解像度）
            m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
        }
    }

    // W05-25: エディタのプレビュー系（パーティクル / トランジション / マテリアル）の前のフック。
    //   機能は自前のオフスクリーン RT へ描く。出口でバックバッファへ戻す。
    if (m_features && !m_features->Empty(Stage::EditorPreview))
    {
        StageCtx sc{};
        sc.cmd = nativeCmdList; sc.frameIndex = frameIndex; sc.primary = true;
        sc.outW = m_window->GetWidth(); sc.outH = m_window->GetHeight();
        sc.sceneColor = backBuffer; sc.sceneRtv = rtv;
        sc.descriptors = m_srvHeap.get(); sc.timer = m_gpuTimer.get();
        sc.vpLeft = vpLeft; sc.vpTop = vpTop; sc.vpW = vpW; sc.vpH = vpH;
        m_features->Run(Stage::EditorPreview, sc);
        m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
        m_commandList->SetRenderTarget(rtv);
        m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
    }

    // ===== パーティクルエディタのプレビュー（専用オフスクリーンRT。UI本体は後段のImGuiパスで描く）=====
    if (m_vfxEditorPanel && m_editorCtx->showVfxEditor)
    {
        m_vfxEditorPanel->RenderPreview3D(*m_editorCtx, *m_commandList, m_gameClock.GetDeltaTime());
        // プレビュー描画でRT/ビューポートを切り替えたので、バックバッファへ戻す。
        m_commandList->SetRenderTarget(rtv);   // 深度は張らない（#16: メイン深度はレンダー解像度）
        m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
    }

    // ===== トランジションのプレビュー（専用オフスクリーンRT。UI本体は後段のImGuiパスで描く）=====
    // 「トランジション」窓の大プレビューと、プリセット全件のサムネイルアトラスを焼く。
    // Scene Flow 窓は選択中プリセットのサムネイルをアトラスから切り出すので、
    // どちらかが開いていれば焼く必要がある。
    if (m_transitionPreviewPanel
        && (m_editorCtx->showTransitionPreview || m_editorCtx->showSceneFlow))
    {
        m_transitionPreviewPanel->RenderOffscreen(*m_commandList, m_gameClock.GetDeltaTime());
        // プレビュー描画でRT/ビューポートを切り替えたので、バックバッファへ戻す。
        m_commandList->SetRenderTarget(rtv);   // 深度は張らない（#16: メイン深度はレンダー解像度）
        m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
    }

    // ===== マテリアルエディタの3Dプレビュー（専用オフスクリーンRT。UI本体は後段のImGuiパスで描く）=====
    if (m_materialEditorPanel && m_editorCtx->showMaterialEditor)
    {
        m_materialEditorPanel->RenderPreview3D(*m_editorCtx, *m_commandList);
        // プレビュー描画でRT/ビューポートを切り替えたので、バックバッファへ戻す。
        m_commandList->SetRenderTarget(rtv);   // 深度は張らない（#16: メイン深度はレンダー解像度）
        m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
    }

    // ---- MCP screenshot_final: ImGui を描く前のバックバッファ（＝ポスト適用後の絵だけ）を撮る ----
    //   ここより後は ImGui のパネル / ギズモ / オーバーレイが乗るので、必ずこの位置で撮ること（§6 B5）。
    if (OffscreenCaptureFrame())   // Q2: 任意解像度のオフスクリーン RT（uber の出力）を読む
        CaptureFinalBackBufferRegion(nativeCmdList, m_offscreenOutRT->GetResource(), 0, 0,
                                     Sub<McpIoState>().finalShot.offW, Sub<McpIoState>().finalShot.offH);
    else
        CaptureFinalBackBufferRegion(nativeCmdList, backBuffer, vpLeft, vpTop, vpW, vpH);
    // ---- MCP dx12_perceive: 同じ位置の最終画 + エンティティ ID パス（要求があるフレームだけ）----
    RecordPerceptionIds(nativeCmdList, backBuffer, rtv, vpLeft, vpTop, vpW, vpH, frameIndex);

    // ---- エディタ専用: 選択 / ホバーの輪郭 + ワイヤ表示モード（★最終画の撮影・知覚層より後）----
    //   screenshot_final / dx12_perceive はこの前に撮り終えているので、ゲームの絵は 1 ビットも変わらない。
    //   選択もワイヤも無ければ 1 命令も記録しない。ImGui のスクショ（dx12_imgui_screenshot）には写る。
    if (m_engineMode == EngineMode::Editor && !m_isGameMode && m_editorCtx && m_camera && m_scene && !McpHidingGizmos())
    {
        EditorViewFrame ev;
        ev.device = m_graphicsDevice.get();
        ev.srvHeap = m_srvHeap.get();
        ev.backBufferFormat = m_swapChain->GetFormat();
        ev.shaderDir = PathResolver::ShaderDirW();
        ev.cmd = nativeCmdList;
        ev.backBuffer = backBuffer;
        ev.backBufferRtv = rtv;
        ev.vpX = vpLeft; ev.vpY = vpTop; ev.vpW = vpW; ev.vpH = vpH;
        ev.viewProj = m_camera->GetViewProjMatrix();   // ジッタなし
        ev.frameIndex = frameIndex;
        ev.whiteSrv = m_srvHeap->GetGpuHandle(m_resourceManager->GetDefaultWhiteTexture()->GetSrvIndex());
        ev.reg = &m_scene->GetRegistry();
        ev.items = GpuInstOverlayItems();   // GPU 駆動のインスタンス群（4-3）: 選択 / ホバー中の群は輪郭用に展開（普通は m_drawItems のまま）
        ev.uiScale = theme::Scale();
        if (RecordEditorViewOverlays(*m_editorCtx, ev))
        {
            // 後段（ImGui）のためにメインの状態へ戻す（RecordPerceptionIds と同じ）
            m_commandList->SetDescriptorHeap(m_srvHeap->GetHeap());
            m_commandList->SetRootSignature(*m_rootSignature);
            m_commandList->SetRenderTarget(rtv);
            m_commandList->SetViewportAndScissor(m_window->GetWidth(), m_window->GetHeight());
        }
    }
}

// ---------------------------------------------------------------------------
// GPU 計測の締め → バックバッファを PRESENT へ → 送信 → Present → 遅延解放 → 性能記録。
// ---------------------------------------------------------------------------
void Application::SubmitFrame(RenderFrameContext& frame)
{
    ID3D12GraphicsCommandList* const nativeCmdList = frame.cmd;
    ID3D12Resource* const            backBuffer    = frame.backBuffer;

    GpuMarker::End(nativeCmdList, m_gpuTimer.get(), GpuTimer::UI);
    GpuMarker::End(nativeCmdList, m_gpuTimer.get(), GpuTimer::Total);
    m_gpuTimer->Resolve(nativeCmdList);

    // ---- MCP dx12_imgui_screenshot: ImGui（パネル / ギズモ / 仮想カーソル）まで描き終えた後の
    //   バックバッファ全面を撮る。Present の直前なので、窓が背面 / 画面外 / 最小化でも撮れる
    //   （PrintWindow を使わない）。pending が立っているフレームだけ 1 命令も増やさない範囲で動く。
    if (Sub<McpIoState>().finalShot.pending && Sub<McpIoState>().finalShot.withImGui && !SceneBuilding())   // 覆いのフレームは撮らない（pending は残して、読み込み後の最初の絵で撮る）
    {
        const D3D12_RESOURCE_DESC bbd = backBuffer->GetDesc();
        CaptureFinalBackBufferRegion(nativeCmdList, backBuffer, 0, 0,
                                     static_cast<u32>(bbd.Width), bbd.Height, /*afterImGui=*/true);
    }

    m_commandList->TransitionResource(backBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    m_commandList->Close();

    m_commandQueue->ExecuteCommandList(nativeCmdList);
    // multi-viewport: 引き出したフローティング窓(セカンダリスワップチェイン)の描画+Present。
    // メインリストのExecute後に呼ぶことで、メインリスト内で遷移したテクスチャの状態が正しく見える。
    m_imguiManager->RenderPlatformWindows();
    const auto perfPresentT0 = std::chrono::high_resolution_clock::now();
    sceneswitch::OnPresent();   // 段 0 の計測: Present の間隔と、窓を閉じる判定（計測していなければ atomic の読み取りだけ）
    { DX12_PROFILE_ZONE_N("Present");
      m_swapChain->Present(m_useVsync && !m_bgOptions.Active()); }
    m_frameResources->EndFrame(*m_commandQueue);
    m_perfPresentMs = std::chrono::duration<f32, std::milli>(
        std::chrono::high_resolution_clock::now() - perfPresentT0).count();

    // UI 自動テスト: Present 後にテストのコルーチンを進める(--ui-tests-run-all なら完走で終了要求)
    if (m_uiTests)
    {
        m_uiTests->PostRender();
        if (m_uiTests->WantsExit())
        {
            m_uiTestExitCode = m_uiTests->ExitCode();
            PostQuitMessage(0);
        }
    }

    // フェンス連動の遅延解放（DeferredRelease）。リモート側の「アップロードを積んだ
    // フレームだけ WaitIdle」方式より強い保証:
    //   - アップロードのあるフレームでも GPU 全停止しない（スポーン時のヒッチ無し）
    //   - メッシュ再生成/シーンClear/RT再作成など GpuResource 系の解放も
    //     フェンス完了までキューで保護される
    //   1. 今フレームでロードされたテクスチャのアップロードステージングを解放キューへ
    //   2. キュー内の未確定分に今フレームの Signal 値を刻む
    //   3. GPU が完了したフェンス値以下の分を実際に解放
    m_resourceManager->DeferPendingUploads();

    // 参照されなくなったシーン所有メッシュの回収。**Stamp より前**に走らせること:
    // ~Mesh が DeferredRelease へ積んだ分に今フレームの Signal 値が刻まれ、
    // GPU が今フレームを描き終えるまで実解放が待たれる。
    // ponytail: 60 フレームに 1 回。毎フレーム走らせても MeshRenderer の view を
    //           1 周するだけだが、これは「長時間の積み上がり」対策なので頻度は要らない。
    if (m_scene && (m_framesSinceStart % 60u) == 0u)
    {
        std::vector<const Mesh*> freed;
        m_scene->CollectUnusedMeshes(freed);
        // ★BLAS キャッシュのキーは Mesh*。外さないと、同じアドレスへ再確保された別メッシュが
        //   古い BLAS を掴んで「ラスタは正しいのにレイトレの影/反射だけ前の形」になる。
        if (m_rtScene)
            for (const Mesh* m : freed) m_rtScene->RemoveBlas(m);
        // パストレーサーの専用スナップショットは解放されたメッシュの VB / IB を指せない＝ジョブを中止する。
        if (m_ptHost && !freed.empty()) m_ptHost->Invalidate("シーンのメッシュが解放された");
    }

    DeferredRelease::Stamp(m_commandQueue->GetLastSignaledValue());
    DeferredRelease::Collect(m_commandQueue->GetCompletedValue());

    RecordPerfFrame();
}


} // namespace dx12e
