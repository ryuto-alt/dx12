// VramBudgetTests（gpu）: W2-CF3。
//   ・純ロジック: 圧力（85% / 95%、ヒステリシス）、差のパーセント、計測の合否（PP §3.3 の 6.5GiB）、設定の読み取り。
//   ・実デバイス: Active() の設定、DXGI の直接の値との一致（±1%）、Tick の CPU 時間（0.05ms 未満）、
//     SetResidencyHigh、GPU Upload Heap の合計、Tight Alignment の切り替え（環境変数）、破棄後の Active() == null。
#include <Windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "core/Window.h"
#include "graphics/GraphicsDevice.h"
#include "graphics/VramBudget.h"

using namespace dx12e;

static int g_fail = 0;
#define CHECK(cond, ...)                                  \
    do {                                                  \
        if (!(cond)) {                                    \
            std::printf("FAIL: " __VA_ARGS__);            \
            std::printf("\n");                            \
            ++g_fail;                                     \
        }                                                 \
    } while (0)

static void PureLogic()
{
    constexpr u64 GB = 1024ull * 1024 * 1024;
    CHECK(VramPressureNext(VramPressure::Ok, 80, 100) == VramPressure::Ok, "80%% は ok");
    CHECK(VramPressureNext(VramPressure::Ok, 86, 100) == VramPressure::High, "86%% は high");
    CHECK(VramPressureNext(VramPressure::Ok, 85, 100) == VramPressure::Ok, "ちょうど 85%% は ok（超えたら）");
    CHECK(VramPressureNext(VramPressure::Ok, 96, 100) == VramPressure::Critical, "96%% は critical");
    CHECK(VramPressureNext(VramPressure::High, 84, 100) == VramPressure::High, "high は 83%% を下回るまで戻らない");
    CHECK(VramPressureNext(VramPressure::High, 82, 100) == VramPressure::Ok, "82%% で ok へ");
    CHECK(VramPressureNext(VramPressure::Critical, 94, 100) == VramPressure::Critical, "critical は 93%% を下回るまで戻らない");
    CHECK(VramPressureNext(VramPressure::Critical, 90, 100) == VramPressure::High, "90%% で high へ");
    CHECK(VramPressureNext(VramPressure::Critical, 10, 100) == VramPressure::Ok, "10%% で ok へ（一気に戻る）");
    CHECK(VramPressureNext(VramPressure::High, 99, 0) == VramPressure::Ok, "budget 0 は ok");
    CHECK(std::string(VramPressureName(VramPressure::Critical)) == "critical", "名前");

    CHECK(VramDiffPercent(101, 100) > 0.99 && VramDiffPercent(101, 100) < 1.01, "差 1%%");
    CHECK(VramDiffPercent(100, 100) == 0.0, "差 0");
    CHECK(VramDiffPercent(5, 0) == 500.0, "b=0 でも割らない");

    const VramMeasureGate a = VramMeasureGateFor(7ull * GB + GB / 4, 0);
    CHECK(a.ok && a.availableBytes == static_cast<i64>(7 * GB + GB / 4), "他に誰もいなければ測る");
    const VramMeasureGate b = VramMeasureGateFor(7ull * GB + GB / 4, GB);
    CHECK(!b.ok && b.availableBytes == static_cast<i64>(6 * GB + GB / 4), "7.25 - 1 = 6.25GiB < 6.5GiB は中止");
    const VramMeasureGate c = VramMeasureGateFor(7ull * GB, 7ull * GB + 1);
    CHECK(!c.ok && c.availableBytes < 0, "負になっても落ちない");
    const VramMeasureGate d = VramMeasureGateFor(kVramMeasureGateBytes, 0);
    CHECK(d.ok, "ちょうど閾値は測る");

    bool v = false;
    CHECK(VramParseBoolText("1", v) && v, "1");
    CHECK(VramParseBoolText("Off", v) && !v, "Off");
    CHECK(VramParseBoolText("TRUE", v) && v, "TRUE");
    v = true;
    CHECK(!VramParseBoolText("maybe", v) && v, "解釈できない値は触らない");
    CHECK(!VramParseBoolText(nullptr, v), "null");

    CHECK(VramReadTightAlignmentPref(R"({"prefs":{"gpu.tightAlignment":true}})", false), "prefs の true");
    CHECK(!VramReadTightAlignmentPref(R"({"prefs":{"gpu.tightAlignment":false}})", true), "prefs の false");
    CHECK(VramReadTightAlignmentPref(R"({"prefs":{"gpu.tightAlignment":1}})", false), "数値は真偽へ読み替え");
    CHECK(!VramReadTightAlignmentPref(R"({"prefs":{}})", false), "キー無しは fallback（false）");
    CHECK(VramReadTightAlignmentPref(R"({"prefs":{"gpu.tightAlignment":"x"}})", true), "型違いは fallback");
    CHECK(!VramReadTightAlignmentPref("{壊れた", false), "壊れた JSON は fallback");
    CHECK(!VramReadTightAlignmentPref("[]", false), "オブジェクトでない");
}

int main()
{
    PureLogic();

    // 環境の影響を外す（既定は OFF のはず）
    _putenv_s("DX12E_GPU_TIGHT_ALIGNMENT", "0");
    {
        CHECK(VramBudget::Active() == nullptr, "デバイス作成前は Active() が null");
        Window window;
        GraphicsDevice dev;
        try { dev.Initialize(window); }
        catch (...) { std::printf("FAIL: GraphicsDevice::Initialize\n"); return 1; }

        VramBudget* vb = VramBudget::Active();
        CHECK(vb != nullptr, "Initialize 後に Active() が設定される");
        if (!vb) return 1;
        CHECK(!vb->TightAlignmentActive(), "OFF 指定では Tight Alignment は無効");
        std::printf("INFO: tightAlignment supported=%d\n", vb->TightAlignmentSupported() ? 1 : 0);

        vb->Tick();
        VramSnapshot s = vb->Snapshot();
        CHECK(s.valid, "スナップショットが有効");
        CHECK(s.local.budget > 0 && s.local.maBudget > 0, "ローカルの予算が取れる");
        CHECK(s.dedicatedTotalBytes > 0, "専用 VRAM の合計");

        // DXGI の直接の値との差が ±1%（予算）
        VramSegment dl, dn;
        CHECK(vb->QueryDxgiNow(dl, dn), "DXGI の直接の問い合わせ");
        CHECK(VramDiffPercent(s.local.budget, dl.budget) <= 1.0, "予算の差 %.3f%% > 1%%", VramDiffPercent(s.local.budget, dl.budget));
        CHECK(VramDiffPercent(s.local.maBudget, dl.budget) <= 1.0, "D3D12MA の予算の差 %.3f%% > 1%%", VramDiffPercent(s.local.maBudget, dl.budget));
        CHECK(VramDiffPercent(s.local.usage, dl.usage) <= 1.0, "使用量の差 %.3f%% > 1%%", VramDiffPercent(s.local.usage, dl.usage));
        CHECK(VramDiffPercent(s.local.maUsage, dl.usage) <= 1.0, "D3D12MA の使用量の差 %.3f%% > 1%%", VramDiffPercent(s.local.maUsage, dl.usage));

        // 確保した直後でも D3D12MA の使用量が DXGI と ±1% で追従する（SetCurrentFrameIndex が毎 Tick で効いている）
        {
            D3D12MA::ALLOCATION_DESC ad{}; ad.HeapType = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = 256ull * 1024 * 1024; rd.Height = 1; rd.DepthOrArraySize = 1;
            rd.MipLevels = 1; rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            D3D12MA::Allocation* alloc = nullptr;
            Microsoft::WRL::ComPtr<ID3D12Resource> big;
            const HRESULT hr = dev.GetAllocator()->CreateResource(&ad, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, &alloc, IID_PPV_ARGS(&big));
            CHECK(SUCCEEDED(hr), "256MB の確保");
            if (SUCCEEDED(hr))
            {
                const u64 before = s.local.maUsage;
                vb->Tick();
                VramSnapshot s2 = vb->Snapshot();
                VramSegment dl2, dn2;
                vb->QueryDxgiNow(dl2, dn2);
                std::printf("INFO: 確保後 maUsage %.1f -> %.1f MB / dxgi %.1f MB\n", before / 1048576.0, s2.local.maUsage / 1048576.0, dl2.usage / 1048576.0);
                CHECK(s2.local.maUsage > before + 128ull * 1024 * 1024, "確保後に D3D12MA の使用量が増える");
                CHECK(VramDiffPercent(s2.local.maUsage, dl2.usage) <= 1.0, "確保後の D3D12MA の使用量の差 %.3f%% > 1%%", VramDiffPercent(s2.local.maUsage, dl2.usage));
                CHECK(VramDiffPercent(s2.local.usage, dl2.usage) <= 1.0, "確保後の DXGI の使用量の差");
            }
            big.Reset();
            if (alloc) alloc->Release();
        }
        std::printf("INFO: budget(local)=%.1f MB usage=%.1f MB dedicated=%.1f MB nonLocalBudget=%.1f MB pressure=%s\n",
                    s.local.budget / 1048576.0, s.local.usage / 1048576.0, s.dedicatedTotalBytes / 1048576.0,
                    s.nonLocal.budget / 1048576.0, VramPressureName(s.pressure));

        // Tick の CPU 時間（受け入れ: 0.05ms 未満）
        {
            for (int i = 0; i < 200; ++i) vb->Tick();   // ウォームアップ
            LARGE_INTEGER f{}, t0{}, t1{};
            QueryPerformanceFrequency(&f);
            constexpr int N = 5000;
            QueryPerformanceCounter(&t0);
            for (int i = 0; i < N; ++i) vb->Tick();
            QueryPerformanceCounter(&t1);
            const double us = static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e6 / static_cast<double>(f.QuadPart) / N;
            std::printf("INFO: Tick CPU = %.3f us / call (N=%d)\n", us, N);
            CHECK(us < 50.0, "Tick が 0.05ms 以上 (%.3f us)", us);
        }

        // SetResidencyHigh（実リソース）
        {
            D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = 65536; rd.Height = 1; rd.DepthOrArraySize = 1;
            rd.MipLevels = 1; rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            Microsoft::WRL::ComPtr<ID3D12Resource> res;
            CHECK(SUCCEEDED(dev.GetDevice()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                  D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&res))), "テスト用バッファ");
            const u64 before = vb->Snapshot().residencyHighCount;
            CHECK(!vb->SetResidencyHigh(nullptr), "null は無視");
            CHECK(vb->SetResidencyHigh(res.Get()), "SetResidencyHigh が成功");
            CHECK(vb->Snapshot().residencyHighCount == before + 1, "回数が増える");
        }

        // GPU Upload Heap の合計（0 を下回らない）
        vb->AddGpuUploadHeapBytes(1000);
        CHECK(vb->Snapshot().gpuUploadHeapBytes == 1000, "加算");
        vb->AddGpuUploadHeapBytes(-400);
        CHECK(vb->Snapshot().gpuUploadHeapBytes == 600, "減算");
        vb->AddGpuUploadHeapBytes(-5000);
        CHECK(vb->Snapshot().gpuUploadHeapBytes == 0, "0 を下回らない");

        // 他のプロセス（PDH）: 取れた場合は adapter の合計 >= 他のプロセス
        {
            const VramOtherProcesses o = vb->QueryOtherProcesses();
            std::printf("INFO: otherProcesses known=%d bytes=%.1f MB adapterUsage=%.1f MB\n", o.known ? 1 : 0,
                        o.bytes / 1048576.0, o.adapterUsageBytes / 1048576.0);
            if (o.known) CHECK(o.adapterUsageBytes >= o.bytes, "アダプタ全体 >= 他のプロセス");
        }
    }
    CHECK(VramBudget::Active() == nullptr, "デバイス破棄後は Active() が null");

    // Tight Alignment ON（環境変数）
    _putenv_s("DX12E_GPU_TIGHT_ALIGNMENT", "1");
    {
        Window window;
        GraphicsDevice dev;
        try { dev.Initialize(window); }
        catch (...) { std::printf("FAIL: GraphicsDevice::Initialize（tight）\n"); return 1; }
        CHECK(VramBudget::TightAlignmentRequested(), "環境変数 1 で要求される");
        {
            VramBudget* tvb = VramBudget::Active();
            CHECK(tvb != nullptr, "Active()");
            if (tvb)
            {
                std::printf("INFO: tightAlignment requested=1 supported=%d active=%d\n", tvb->TightAlignmentSupported() ? 1 : 0, tvb->TightAlignmentActive() ? 1 : 0);
                CHECK(tvb->TightAlignmentActive() == tvb->TightAlignmentSupported(), "active = 要求 && 対応");
            }
        }
    }
    _putenv_s("DX12E_GPU_TIGHT_ALIGNMENT", "");

    if (g_fail == 0) std::printf("VramBudgetTests: OK\n");
    return g_fail == 0 ? 0 : 1;
}
