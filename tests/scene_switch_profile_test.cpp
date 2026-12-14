// シーン切替の計測（core/SceneSwitchProfile.h / SceneSwitchStats.h）の純ロジックの検査。窓も GPU も使わない。
//   - 分位点 / 中央値 / WaitIdle の呼び出し元の集約 / 重いアセットの合算
//   - 窓の状態機械: 要求 → 覆い → 構築 → 最初の Present → 次のフレームの Present で閉じる / 入れ子の構築 / 二重の開始の拒否
//   - loadprof の差分（ScopedTrackedTimer は Tracking 中だけ数える）
// 実行: ctest --output-on-failure -R SceneSwitchProfile
#include "core/SceneSwitchProfile.h"
#include "core/SceneSwitchStats.h"

#include <cmath>
#include <cstdio>

using namespace dx12e;
namespace ss = dx12e::sceneswitch;

namespace
{
int g_fail = 0;
void Check(bool c, const char* what)
{
    if (!c) { ++g_fail; std::printf("  NG  %s\n", what); }
    else std::printf("  OK  %s\n", what);
}
bool Near(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }

double g_now = 0.0;
double FakeNow() { return g_now; }
double g_proc = 0.0;
double FakeProc() { return g_proc; }
int g_finishedCalls = 0;
void FakeFinished(ss::Record& r) { ++g_finishedCalls; r.waitIdleCount = 7; }
int g_beginCalls = 0;
void FakeBegin() { ++g_beginCalls; }

void Frame(double dt, bool present = true)
{
    g_now += dt;
    ss::OnFrameBegin();
    if (present) ss::OnPresent();
}

void TestStats()
{
    std::printf("[stats]\n");
    std::vector<double> v{10, 20, 30, 40, 100};
    const ss::IntervalStats s = ss::SummarizeMs(v);
    Check(s.count == 5, "count");
    Check(Near(s.p50Ms, 30), "p50 = 30");
    Check(Near(s.maxMs, 100), "max = 100");
    Check(Near(s.meanMs, 40), "mean = 40");
    Check(s.p99Ms > 90 && s.p99Ms <= 100, "p99 は最大の近く");
    Check(ss::SummarizeMs({}).count == 0 && ss::SummarizeMs({}).maxMs == 0, "空は 0");
    Check(Near(ss::Median({3, 1, 2}), 2), "中央値（奇数）");
    Check(Near(ss::Median({4, 1, 2, 3}), 2.5), "中央値（偶数）");
    Check(Near(ss::Median({}), 0), "中央値（空）");

    std::vector<ss::WaitIdleSiteRec> sites;
    ss::WaitIdleSiteRec a; a.file = "a.cpp"; a.line = 10; a.count = 1; a.totalMs = 5; a.maxMs = 5; sites.push_back(a);
    ss::WaitIdleSiteRec b = a; b.file = "b.cpp"; b.count = 3; b.totalMs = 1; b.maxMs = 0.5; sites.push_back(b);
    ss::WaitIdleSiteRec a2 = a; a2.count = 2; a2.totalMs = 7; a2.maxMs = 6; sites.push_back(a2);
    const auto merged = ss::MergeWaitIdle(sites);
    Check(merged.size() == 2, "同じ呼び出し元をまとめる");
    Check(merged[0].file == "a.cpp" && merged[0].count == 3 && Near(merged[0].totalMs, 12) && Near(merged[0].maxMs, 6), "件数の多い順・合算・最大");
    Check(merged[1].file == "b.cpp" && merged[1].count == 3, "同数ならもう一方");

    std::vector<ss::AssetLoad> as{{"model", "m.fbx", 100}, {"texture", "t.png", 30}, {"model", "m.fbx", 20}, {"texture", "u.png", 200}};
    const auto top = ss::TopAssets(as, 2);
    Check(top.size() == 2 && top[0].path == "u.png" && top[1].path == "m.fbx" && Near(top[1].ms, 120), "同じパスは合算して重い順・上位 n 件");
}

void TestWindow()
{
    std::printf("[window]\n");
    ss::ResetForTest();
    ss::S().hooks.nowMs = &FakeNow;
    ss::S().hooks.processCpuMs = &FakeProc;
    ss::S().hooks.onFinished = &FakeFinished;
    ss::S().hooks.onBegin = &FakeBegin;
    g_now = 1000; g_proc = 500; g_finishedCalls = 0; g_beginCalls = 0;

    Frame(16, true);   // Arm 前は何も記録しない
    Check(!ss::Recording(), "Arm 前は窓が開かない");
    ss::Arm(true);
    Frame(16);
    Frame(16);
    Check(ss::BeginSwitch("scenes/a.json", "runtime"), "開始できる");
    Check(!ss::BeginSwitch("scenes/b.json", "runtime"), "窓が開いている間の二重の開始は断る");
    Check(ss::Recording() && g_beginCalls == 1 && loadprof::Tracking().load(), "Tracking が立つ・onBegin が 1 回");

    // 覆い切るまで 30 ms。構築はフレームの途中で起きる（OnFrameBegin の後・Present の前）
    Frame(16);
    g_now += 14;
    ss::OnFrameBegin();
    ss::MarkCover();
    g_now += 5;
    // 構築 40 ms（入れ子）
    {
        ss::ScopedBuild outer;
        g_now += 10;
        {
            ss::ScopedBuild inner;
            g_now += 20;
            loadprof::ScopedTrackedTimer t(loadprof::Slot::LuaCompile);   // 時計は steady_clock（偽の時計ではない）
        }
        g_now += 10;
    }
    ss::OnPresent();   // 構築を終えたフレーム自身の Present（まだ閉じない）
    Check(ss::Recording(), "構築を終えたフレームの Present ではまだ開いている");
    g_proc = 900;
    Frame(18);   // 次のフレームの Present で閉じる
    Check(!ss::Recording() && g_finishedCalls == 1 && !loadprof::Tracking().load(), "次のフレームの Present で閉じる");

    const auto fin = ss::Finished();
    Check(fin.size() == 1, "finished に 1 件");
    const ss::Record& r = fin[0];
    Check(r.scene == "scenes/a.json" && r.mode == "runtime" && r.firstVisit && r.index == 1, "scene/mode/firstVisit/index");
    Check(Near(r.RequestToCoverMs(), 30), "要求→覆い = 30 ms（MarkCover 時点）");
    Check(Near(r.StagedMs(), 5), "覆い→構築開始 = 5 ms");
    Check(Near(r.BuildMs(), 40), "構築 = 40 ms（入れ子は外側だけ）");
    Check(r.waitIdleCount == 7, "onFinished が Record を書き換えられる");
    Check(Near(r.processCpuMs, 400), "プロセス CPU の差");
    Check(r.frameIntervalMs.size() == 3 && Near(r.frameIntervalMs[0], 16) && Near(r.frameIntervalMs[1], 14) && Near(r.frameIntervalMs[2], 63), "フレーム間隔を窓の中だけ集める（構築を含むフレームは長い）");
    Check(r.presentIntervalMs.size() == 3, "Present 間隔");
    Check(r.tFirstPresentMs >= r.tBuildEndMs && r.tSettledMs > r.tFirstPresentMs, "構築 <= 最初の Present < 落ち着き");
    Check(r.TotalMs() > 0 && Near(r.TotalMs(), r.tSettledMs - r.tRequestMs), "total = 要求 → 落ち着き");

    // 2 回目: 同じシーンは warm
    Check(ss::BeginSwitch("scenes/a.json", "runtime"), "2 回目を開始");
    Check(!ss::Finished().back().aborted && !ss::S().cur.firstVisit, "訪問済みは firstVisit=false（warm）");
    ss::CloseWindow(true, "test");
    Check(ss::Finished().back().aborted && ss::Finished().back().abortReason == "test", "中断の理由が残る");
    Check(!ss::Recording(), "中断で窓が閉じる");
}

void TestLoadprofDelta()
{
    std::printf("[loadprof delta]\n");
    ss::ResetForTest();
    ss::S().hooks.nowMs = &FakeNow;
    ss::Arm(true);
    {   // Tracking 外では数えない
        loadprof::ScopedTrackedTimer t(loadprof::Slot::IblBake);
    }
    const int64_t before = loadprof::PeekCalls(loadprof::Slot::IblBake);
    ss::BeginSwitch("scenes/x.json", "editor");
    { loadprof::ScopedTrackedTimer t(loadprof::Slot::IblBake); }
    { loadprof::ScopedTrackedTimer t(loadprof::Slot::IblBake); }
    ss::BuildBegin(); ss::BuildEnd();
    Frame(1); Frame(1);
    const auto fin = ss::Finished();
    Check(fin.size() == 1, "閉じた");
    if (!fin.empty())
        Check(fin[0].calls[static_cast<size_t>(loadprof::Slot::IblBake)] == 2, "窓の中の 2 回だけ数える");
    Check(loadprof::PeekCalls(loadprof::Slot::IblBake) == before + 2, "窓の外の分は数えない");
}
} // namespace

int main()
{
    TestStats();
    TestWindow();
    TestLoadprofDelta();
    ss::ResetForTest();
    std::printf(g_fail ? "FAILED: %d\n" : "ALL PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
