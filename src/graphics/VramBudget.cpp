#include "graphics/VramBudget.h"

#include "core/Logger.h"

#include <nlohmann/json.hpp>

#include <pdh.h>
#include <pdhmsg.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cwchar>
#include <fstream>
#include <iterator>
#include <memory>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace dx12e
{

// ---- 純ロジック -------------------------------------------------------------------------------------------

const char* VramPressureName(VramPressure p)
{
    switch (p) { case VramPressure::High: return "high"; case VramPressure::Critical: return "critical"; default: return "ok"; }
}

VramPressure VramPressureNext(VramPressure prev, u64 usage, u64 budget)
{
    if (budget == 0) return VramPressure::Ok;
    const double r = static_cast<double>(usage) / static_cast<double>(budget);
    // 上がるのは閾値を超えた瞬間。下がるのは閾値 − ヒステリシスを下回ってから。
    auto level = [&](double hi, double crit) {
        if (r > crit) return VramPressure::Critical;
        if (r > hi)   return VramPressure::High;
        return VramPressure::Ok;
    };
    const VramPressure up = level(kVramPressureHigh, kVramPressureCritical);
    if (static_cast<u8>(up) >= static_cast<u8>(prev)) return up;
    const VramPressure down = level(kVramPressureHigh - kVramPressureHysteresis, kVramPressureCritical - kVramPressureHysteresis);
    return static_cast<u8>(down) < static_cast<u8>(prev) ? down : prev;
}

double VramDiffPercent(u64 a, u64 b)
{
    const double d = a > b ? static_cast<double>(a - b) : static_cast<double>(b - a);
    return d * 100.0 / static_cast<double>(std::max<u64>(b, 1));
}

VramMeasureGate VramMeasureGateFor(u64 budgetBytes, u64 otherProcessesBytes, u64 thresholdBytes)
{
    VramMeasureGate g;
    g.availableBytes = static_cast<i64>(budgetBytes) - static_cast<i64>(otherProcessesBytes);
    g.ok = g.availableBytes >= static_cast<i64>(thresholdBytes);
    return g;
}

bool VramParseBoolText(const char* text, bool& out)
{
    if (!text) return false;
    std::string s(text);
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (s == "1" || s == "true" || s == "on" || s == "yes")  { out = true;  return true; }
    if (s == "0" || s == "false" || s == "off" || s == "no") { out = false; return true; }
    return false;
}

bool VramReadTightAlignmentPref(const std::string& editorStateJson, bool fallback)
{
    const nlohmann::json j = nlohmann::json::parse(editorStateJson, nullptr, /*allow_exceptions=*/false);
    if (!j.is_object()) return fallback;
    const auto p = j.find("prefs");
    if (p == j.end() || !p->is_object()) return fallback;
    const auto v = p->find("gpu.tightAlignment");
    if (v == p->end()) return fallback;
    if (v->is_boolean()) return v->get<bool>();
    if (v->is_number()) return v->get<double>() != 0.0;
    return fallback;
}

// ---- 実体 -------------------------------------------------------------------------------------------------

namespace
{
VramBudget* g_active = nullptr;
bool        g_noteTight = false;

std::string GetEnv(const char* name)
{
    // ★GetEnvironmentVariableA で読む（_dupenv_s は起動時にコピーした CRT の環境で、SetEnvironmentVariable の差し替えに従わない）
    std::string r;
    const DWORD need = GetEnvironmentVariableA(name, nullptr, 0);
    if (need > 1)
    {
        r.assign(need, '\0');
        r.resize(GetEnvironmentVariableA(name, r.data(), need));
    }
    return r;
}

double NowUs()
{
    LARGE_INTEGER f{}, c{};
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * 1e6 / static_cast<double>(f.QuadPart);
}
} // namespace

struct VramBudget::Pdh
{
    PDH_HQUERY   query = nullptr;
    PDH_HCOUNTER counter = nullptr;
    bool         ok = false;
    ~Pdh() { if (query) PdhCloseQuery(query); }
};

VramBudget* VramBudget::Create(IDXGIAdapter1* adapter, ID3D12Device* device, D3D12MA::Allocator* allocator)
{
    std::unique_ptr<VramBudget> vb(new VramBudget());
    vb->m_allocator = allocator;
    vb->m_tightSupported = allocator && allocator->IsTightAlignmentSupported();
    vb->m_tightActive = g_noteTight && vb->m_tightSupported;
    Logger::Info("Tight Alignment: requested={} supported={} active={}", g_noteTight, vb->m_tightSupported, vb->m_tightActive);
    if (adapter)
    {
        adapter->QueryInterface(IID_PPV_ARGS(&vb->m_adapter3));
        DXGI_ADAPTER_DESC1 d{};
        if (SUCCEEDED(adapter->GetDesc1(&d)))
        {
            vb->m_luid = d.AdapterLuid;
            vb->m_dedicatedTotal = d.DedicatedVideoMemory;
        }
    }
    if (device) device->QueryInterface(IID_PPV_ARGS(&vb->m_device1));
    if (vb->m_adapter3)
    {
        vb->m_budgetEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (vb->m_budgetEvent
            && FAILED(vb->m_adapter3->RegisterVideoMemoryBudgetChangeNotificationEvent(vb->m_budgetEvent, &vb->m_budgetCookie)))
        {
            ::CloseHandle(vb->m_budgetEvent);
            vb->m_budgetEvent = nullptr;
        }
    }
    vb->m_snap.dedicatedTotalBytes = vb->m_dedicatedTotal;
    // 起動時の 1 回（最初の get_vram_budget が空にならないように）
    vb->Tick();
    delete g_active;   // 別のデバイスの古いものが残っていれば捨てる
    g_active = vb.release();
    return g_active;
}

void VramBudget::Destroy(D3D12MA::Allocator* allocator)
{
    if (g_active && g_active->m_allocator == allocator)
    {
        delete g_active;
        g_active = nullptr;
    }
}

VramBudget* VramBudget::Active() { return g_active; }

void VramBudget::CloseNotification()
{
    if (m_budgetEvent)
    {
        if (m_adapter3) m_adapter3->UnregisterVideoMemoryBudgetChangeNotification(m_budgetCookie);
        ::CloseHandle(m_budgetEvent);
        m_budgetEvent = nullptr;
    }
}

VramBudget::~VramBudget()
{
    CloseNotification();
    delete m_pdh;
}

void VramBudget::NoteTightAlignment(bool active) { g_noteTight = active; }

bool VramBudget::QuerySegment(DXGI_MEMORY_SEGMENT_GROUP group, VramSegment& out) const
{
    if (!m_adapter3) return false;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (FAILED(m_adapter3->QueryVideoMemoryInfo(0, group, &info))) return false;
    out.budget = info.Budget;
    out.usage = info.CurrentUsage;
    out.availableForReservation = info.AvailableForReservation;
    out.currentReservation = info.CurrentReservation;
    return true;
}

bool VramBudget::QueryDxgiNow(VramSegment& local, VramSegment& nonLocal) const
{
    const bool a = QuerySegment(DXGI_MEMORY_SEGMENT_GROUP_LOCAL, local);
    const bool b = QuerySegment(DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, nonLocal);
    return a && b;
}

void VramBudget::Tick()
{
    const double t0 = NowUs();
    VramSegment local, nonLocal;
    const bool dxgiOk = QueryDxgiNow(local, nonLocal);

    if (m_allocator)
    {
        // D3D12MA は DXGI の予算と使用量を内部へキャッシュし、フレーム番号が変わったときだけ更新する。毎フレーム進める。
        m_allocator->SetCurrentFrameIndex(++m_frameIndex);
        D3D12MA::Budget l{}, n{};
        m_allocator->GetBudget(&l, &n);
        local.maBudget = l.BudgetBytes;       local.maUsage = l.UsageBytes;
        local.maBlockBytes = l.Stats.BlockBytes;  local.maAllocationBytes = l.Stats.AllocationBytes;
        local.maBlockCount = l.Stats.BlockCount;  local.maAllocationCount = l.Stats.AllocationCount;
        nonLocal.maBudget = n.BudgetBytes;    nonLocal.maUsage = n.UsageBytes;
        nonLocal.maBlockBytes = n.Stats.BlockBytes;  nonLocal.maAllocationBytes = n.Stats.AllocationBytes;
        nonLocal.maBlockCount = n.Stats.BlockCount;  nonLocal.maAllocationCount = n.Stats.AllocationCount;
    }

    u64 changed = 0;
    if (m_budgetEvent)
        while (::WaitForSingleObject(m_budgetEvent, 0) == WAIT_OBJECT_0) ++changed;

    const double us = NowUs() - t0;

    std::lock_guard<std::mutex> lk(m_mutex);
    VramSnapshot& s = m_snap;
    if (dxgiOk || m_allocator) s.valid = true;
    s.local = local;
    s.nonLocal = nonLocal;
    s.dedicatedTotalBytes = m_dedicatedTotal;
    s.gpuUploadHeapBytes = m_gpuUploadHeapBytes.load(std::memory_order_relaxed);
    s.budgetChangeEvents += changed;
    ++s.frames;

    const VramPressure prev = s.pressure;
    s.pressure = VramPressureNext(prev, local.usage, local.budget);
    if (s.pressure != prev)
    {
        const double pct = local.budget ? 100.0 * static_cast<double>(local.usage) / static_cast<double>(local.budget) : 0.0;
        if (static_cast<u8>(s.pressure) > static_cast<u8>(prev))
        {
            ++s.pressureEvents;
            if (s.pressure == VramPressure::Critical)
                Logger::Error("VRAM 圧迫（critical）: 使用量 {:.0f} MB / 予算 {:.0f} MB（{:.1f}%、95% 超）",
                              local.usage / 1048576.0, local.budget / 1048576.0, pct);
            else
                Logger::Warn("VRAM 圧迫（high）: 使用量 {:.0f} MB / 予算 {:.0f} MB（{:.1f}%、85% 超）",
                             local.usage / 1048576.0, local.budget / 1048576.0, pct);
        }
        else
            Logger::Info("VRAM の圧迫が下がった（{}）: {:.1f}%", VramPressureName(s.pressure), pct);
    }
    if (changed > 0)
        Logger::Info("VRAM の予算が変化: {:.0f} MB（使用量 {:.0f} MB）", local.budget / 1048576.0, local.usage / 1048576.0);

    s.tickUsLast = us;
    m_tickUsSum += us;
    s.tickUsAvg = m_tickUsSum / static_cast<double>(s.frames);
    // 起動直後の 1 回目（ウォームアップ）は最大へ入れない
    if (s.frames > 1) s.tickUsMax = std::max(s.tickUsMax, us);
}

VramSnapshot VramBudget::Snapshot() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    VramSnapshot s = m_snap;
    s.gpuUploadHeapBytes = m_gpuUploadHeapBytes.load(std::memory_order_relaxed);
    return s;
}

bool VramBudget::SetResidencyHigh(ID3D12Pageable* resource)
{
    if (!resource || !m_device1) return false;
    ID3D12Pageable* objs[1] = { resource };
    D3D12_RESIDENCY_PRIORITY prio[1] = { D3D12_RESIDENCY_PRIORITY_HIGH };
    const HRESULT hr = m_device1->SetResidencyPriority(1, objs, prio);
    std::lock_guard<std::mutex> lk(m_mutex);
    if (SUCCEEDED(hr)) { ++m_snap.residencyHighCount; return true; }
    if (!m_residencyWarned)
    {
        m_residencyWarned = true;
        Logger::Warn("SetResidencyPriority(HIGH) が失敗（0x{:08X}）。以後の失敗は黙る", static_cast<unsigned>(hr));
    }
    return false;
}

void VramBudget::AddGpuUploadHeapBytes(i64 delta)
{
    u64 cur = m_gpuUploadHeapBytes.load(std::memory_order_relaxed);
    for (;;)
    {
        u64 next;
        if (delta >= 0) next = cur + static_cast<u64>(delta);
        else            next = (static_cast<u64>(-delta) >= cur) ? 0 : cur - static_cast<u64>(-delta);
        if (m_gpuUploadHeapBytes.compare_exchange_weak(cur, next, std::memory_order_relaxed)) return;
    }
}

VramOtherProcesses VramBudget::QueryOtherProcesses()
{
    const u64 nowMs = static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    if (m_otherAtTickMs != 0 && nowMs - m_otherAtTickMs < 1500) return m_other;
    m_otherAtTickMs = nowMs;
    m_other = {};

    if (!m_pdh)
    {
        m_pdh = new Pdh();
        if (PdhOpenQueryW(nullptr, 0, &m_pdh->query) == ERROR_SUCCESS
            && PdhAddEnglishCounterW(m_pdh->query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &m_pdh->counter) == ERROR_SUCCESS)
            m_pdh->ok = true;
    }
    if (!m_pdh->ok) return m_other;
    if (PdhCollectQueryData(m_pdh->query) != ERROR_SUCCESS) return m_other;

    DWORD size = 0, count = 0;
    if (PdhGetFormattedCounterArrayW(m_pdh->counter, PDH_FMT_LARGE, &size, &count, nullptr) != PDH_MORE_DATA || size == 0)
        return m_other;
    std::vector<BYTE> buf(size);
    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
    if (PdhGetFormattedCounterArrayW(m_pdh->counter, PDH_FMT_LARGE, &size, &count, items) != ERROR_SUCCESS) return m_other;

    wchar_t prefix[64];
    swprintf_s(prefix, L"luid_0x%08X_0x%08X_phys_", static_cast<unsigned>(m_luid.HighPart), static_cast<unsigned>(m_luid.LowPart));
    const size_t plen = wcslen(prefix);
    u64 total = 0;
    bool found = false;
    for (DWORD i = 0; i < count; ++i)
    {
        if (!items[i].szName || _wcsnicmp(items[i].szName, prefix, plen) != 0) continue;
        if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
        total += static_cast<u64>(std::max<LONGLONG>(items[i].FmtValue.largeValue, 0));
        found = true;
    }
    if (!found) return m_other;

    u64 mine = 0;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        mine = m_snap.local.usage;
    }
    m_other.known = true;
    m_other.adapterUsageBytes = total;
    m_other.bytes = total > mine ? total - mine : 0;
    return m_other;
}

bool VramBudget::TightAlignmentRequested()
{
    bool v = false;
    if (VramParseBoolText(GetEnv("DX12E_GPU_TIGHT_ALIGNMENT").c_str(), v)) return v;
    // エンジン設定 gpu.tightAlignment（エディタ設定ストアと同じ editor_state.json の "prefs"）
    std::string dir = GetEnv("DX12E_DATA_DIR");
    if (dir.empty())
    {
        const std::string appdata = GetEnv("APPDATA");
        if (appdata.empty()) return false;
        dir = appdata + "\\DX12Engine";
    }
    std::ifstream f(dir + "\\editor_state.json", std::ios::binary);
    if (!f) return false;
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return VramReadTightAlignmentPref(text, false);
}

// ---- lane-C:cf から使う窓口 ----------------------------------------------------------------------------------

void VramBudgetFrameTick()
{
    if (VramBudget* vb = VramBudget::Active()) vb->Tick();
}

namespace
{
nlohmann::json VramSegmentJson(const VramSegment& s)
{
    return { {"dxgi", {{"budgetBytes", s.budget}, {"usageBytes", s.usage},
                       {"availableForReservationBytes", s.availableForReservation}, {"currentReservationBytes", s.currentReservation}}},
             {"d3d12ma", {{"budgetBytes", s.maBudget}, {"usageBytes", s.maUsage}, {"blockBytes", s.maBlockBytes},
                          {"allocationBytes", s.maAllocationBytes}, {"blockCount", s.maBlockCount},
                          {"allocationCount", s.maAllocationCount}}} };
}
} // namespace

nlohmann::json VramBudgetReport()
{
    VramBudget* vb = VramBudget::Active();
    nlohmann::json j = nlohmann::json::object();
    if (!vb) { j["available"] = false; return j; }
    const VramSnapshot s = vb->Snapshot();
    VramSegment dxLocal, dxNon;
    vb->QueryDxgiNow(dxLocal, dxNon);
    const VramOtherProcesses other = vb->QueryOtherProcesses();
    const VramMeasureGate gate = VramMeasureGateFor(s.local.budget, other.known ? other.bytes : 0);

    j["available"] = true;
    j["local"]     = VramSegmentJson(s.local);
    j["nonLocal"]  = VramSegmentJson(s.nonLocal);
    j["pressure"]  = { {"level", VramPressureName(s.pressure)},
                       {"usedRatio", s.local.budget ? static_cast<double>(s.local.usage) / static_cast<double>(s.local.budget) : 0.0},
                       {"highAt", kVramPressureHigh}, {"criticalAt", kVramPressureCritical}, {"events", s.pressureEvents} };
    j["dedicatedTotalBytes"]  = s.dedicatedTotalBytes;
    j["gpuUploadHeapBytes"]   = s.gpuUploadHeapBytes;   // CF4。ローカルの VRAM の内数（PP §3.3 の「エンジンの基盤」の内数）
    j["residencyHighCount"]   = s.residencyHighCount;
    j["budgetChangeEvents"]   = s.budgetChangeEvents;
    // DXGI の直接の値（今この瞬間）と、毎フレームの Tick が取った値（DXGI / D3D12MA 経由）の差。どれも ±1% に収まる（受け入れ）。
    j["dxgiCrossCheck"] = { {"budgetDiffPercent", VramDiffPercent(s.local.budget, dxLocal.budget)},
                            {"usageDiffPercent",  VramDiffPercent(s.local.usage,  dxLocal.usage)},
                            {"d3d12maBudgetDiffPercent", VramDiffPercent(s.local.maBudget, dxLocal.budget)},
                            {"d3d12maUsageDiffPercent",  VramDiffPercent(s.local.maUsage,  dxLocal.usage)},
                            {"direct", {{"budgetBytes", dxLocal.budget}, {"usageBytes", dxLocal.usage}}},
                            {"note", "D3D12MA の値は Tick が SetCurrentFrameIndex で毎フレーム更新する。差は直近の Tick からの経過分だけ"} };
    j["tightAlignment"] = { {"requested", VramBudget::TightAlignmentRequested()},
                            {"supported", vb->TightAlignmentSupported()},
                            {"active", vb->TightAlignmentActive()},   // 要求された && 対応している（実際に効いているか）
                            {"setting", "gpu.tightAlignment"}, {"env", "DX12E_GPU_TIGHT_ALIGNMENT"},
                            {"note", "アロケータ作成時に決まる。変えたら再起動"} };
    // perf_gate（NB）が読む実行時の確認（PP §3.3）: Budget − 他のプロセスの使用量 < 6.5GiB なら計測を中止して記録する。
    j["measureGate"] = { {"thresholdBytes", kVramMeasureGateBytes}, {"budgetBytes", s.local.budget},
                         {"otherProcessesBytes", other.known ? nlohmann::json(other.bytes) : nlohmann::json(nullptr)},
                         {"otherProcessesSource", other.known ? "pdh" : "unavailable"},
                         {"adapterUsageBytes", other.known ? nlohmann::json(other.adapterUsageBytes) : nlohmann::json(nullptr)},
                         {"availableBytes", gate.availableBytes}, {"ok", gate.ok},
                         {"verdict", gate.ok ? "measure" : "abort"} };
    j["tickUs"] = { {"last", s.tickUsLast}, {"avg", s.tickUsAvg}, {"max", s.tickUsMax}, {"frames", s.frames}, {"budgetUs", 50.0} };
    return j;
}

} // namespace dx12e
