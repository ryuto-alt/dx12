// SceneLoadPipeline（core/loading/SceneLoadPipeline.h）の状態機械のテスト（GPU 不要・スタンドアロン）。設計書 §3 / §4.7。
//   段は前へだけ進む / 読み込み中の要求は最後の 1 件だけ残る / 窓を閉じたら（Cancel）ジョブと保留を捨てて End(false) /
//   S1〜S5 だけが「構築中」（Lua・物理・描画を止める区間）/ ロード中のリサイズは遅らせる / リスナーへの通知の順序と回数。
#include "core/loading/SceneLoadPipeline.h"
#include "core/loading/ScenePrepare.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace dx12e::loading;

static int g_failed = 0, g_checks = 0;
#define CHECK(cond)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) { std::printf("FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__); ++g_failed; } \
    } while (0)

namespace
{
// 呼ばれた通知を順に文字列で記録する
struct Recorder : ILoadListener
{
    std::vector<std::string> log;
    void OnBeginLoading(const LoadRequest& r) override { log.push_back("begin:" + r.scene); }
    void OnStageChanged(LoadState from, LoadState to) override
    {
        log.push_back(std::string("stage:") + StateName(from) + ">" + StateName(to));
    }
    void OnFirstFramePresented(const LoadRequest& r) override { log.push_back("first:" + r.scene); }
    void OnEndLoading(const LoadRequest& r, bool ok) override { log.push_back(std::string("end:") + r.scene + (ok ? ":ok" : ":fail")); }
    int Count(const std::string& prefix) const
    {
        int n = 0;
        for (const auto& s : log) if (s.rfind(prefix, 0) == 0) ++n;
        return n;
    }
};

LoadRequest Req(const char* scene, bool runtime = true)
{
    LoadRequest r;
    r.scene = scene;
    r.runtime = runtime;
    r.fullPath = std::string("C:/assets/") + scene;
    return r;
}

// ロード中のリサイズの遅延（Application.cpp の `WasResized() && !BlocksResize()` と同じ判定）を再現する小さな窓
struct FakeWindow
{
    bool resized = false;
    int applied = 0;
    void Frame(const SceneLoadPipeline& p)
    {
        if (resized && !p.BlocksResize()) { resized = false; ++applied; }
    }
};

void TestForwardOnly()
{
    SceneLoadPipeline p;
    CHECK(!p.IsLoading());
    CHECK(p.State() == LoadState::Idle);
    CHECK(p.Current() == nullptr);
    CHECK(!p.AdvanceTo(LoadState::S1_Cover));   // Idle では進めない

    CHECK(p.Request(Req("scenes/a.json")));
    CHECK(p.State() == LoadState::S0_Accept);
    CHECK(p.Current() != nullptr && p.Current()->scene == "scenes/a.json");
    CHECK(p.AdvanceTo(LoadState::S1_Cover));
    CHECK(p.AdvanceTo(LoadState::S4_Build));      // 飛ばしてよい（S2 / S3 は通らない軽いシーン）
    CHECK(!p.AdvanceTo(LoadState::S4_Build));     // 同じ段は何も起きない
    CHECK(!p.AdvanceTo(LoadState::S2_Prepare));   // 後ろへは戻さない
    CHECK(p.State() == LoadState::S4_Build);
    CHECK(!p.AdvanceTo(LoadState::Idle));         // Idle へは End でしか行けない
    CHECK(p.AdvanceTo(LoadState::S5_Finish));
    CHECK(p.AdvanceTo(LoadState::S6_Reveal));
    p.End(true);
    CHECK(!p.IsLoading());
    CHECK(p.StageEnterMs(LoadState::S2_Prepare) < 0.0);   // 通らなかった段は -1
    CHECK(p.StageEnterMs(LoadState::S4_Build) >= 0.0);
}

void TestLastRequestWins()
{
    SceneLoadPipeline p;
    CHECK(p.Request(Req("scenes/a.json")));
    p.AdvanceTo(LoadState::S1_Cover);
    CHECK(p.Generation() == 1);

    // 読み込み中に 3 件来ても、残るのは最後の 1 件だけ（§4.7）
    CHECK(!p.Request(Req("scenes/b.json")));
    CHECK(!p.Request(Req("scenes/c.json", false)));
    CHECK(!p.Request(Req("scenes/d.json")));
    CHECK(p.HasPending());
    CHECK(p.CoalescedCount() == 2);                 // b と c が上書きされた
    CHECK(p.Current()->scene == "scenes/a.json");   // 今の読み込みは邪魔されない
    CHECK(p.Generation() == 1);

    p.End(true);
    CHECK(!p.IsLoading());
    CHECK(p.HasPending());                          // End しても保留は消えない（続けて行うため）
    auto next = p.TakePending();
    CHECK(next.has_value() && next->scene == "scenes/d.json" && next->runtime);
    CHECK(next->fullPath == "C:/assets/scenes/d.json");
    CHECK(!p.HasPending());
    CHECK(!p.TakePending().has_value());

    // 取り出した要求は普通に受理される
    CHECK(p.Request(*next));
    CHECK(p.Generation() == 2);
    CHECK(p.Current()->scene == "scenes/d.json");
}

void TestCancelOnClose()
{
    SceneLoadPipeline p;
    Recorder rec;
    p.AddListener(&rec);

    CHECK(!p.Cancel());   // 読み込み中でなければ何も起きない
    CHECK(rec.log.empty());

    p.Request(Req("scenes/a.json"));
    p.AdvanceTo(LoadState::S1_Cover);
    p.AdvanceTo(LoadState::S2_Prepare);
    p.Request(Req("scenes/b.json"));   // 保留
    CHECK(p.HasPending());

    CHECK(p.Cancel());                 // 窓を閉じた
    CHECK(!p.IsLoading());
    CHECK(!p.HasPending());            // 保留も捨てる
    CHECK(rec.Count("first:") == 0);   // 取り消しでは「最初のフレーム」は来ない
    CHECK(rec.Count("end:") == 1);
    CHECK(rec.log.back() == "end:scenes/a.json:fail");
    CHECK(!p.Cancel());                // 二重に呼んでも End は 1 回だけ
    CHECK(rec.Count("end:") == 1);
    CHECK(p.Progress().Overall() < 1.0f);   // 失敗の End は進捗を 1.0 にしない

    // 取り消しの後は新しい要求を受け付ける
    CHECK(p.Request(Req("scenes/c.json")));
    p.RemoveListener(&rec);
}

void TestCancelOnStageS6()
{
    SceneLoadPipeline p;
    Recorder rec;
    p.AddListener(&rec);
    p.Request(Req("scenes/a.json"));
    p.AdvanceTo(LoadState::S6_Reveal);
    CHECK(p.Cancel());
    CHECK(!p.NotifyFirstFramePresented());   // もう S6 ではない
    CHECK(rec.Count("first:") == 0);
}

void TestBuildingAndResizeGate()
{
    SceneLoadPipeline p;
    FakeWindow w;
    CHECK(!p.IsBuilding());
    CHECK(!p.BlocksResize());

    p.Request(Req("scenes/a.json"));
    CHECK(!p.IsBuilding());   // S0 はまだ旧シーンが生きている
    const LoadState order[] = {LoadState::S1_Cover, LoadState::S2_Prepare, LoadState::S3_Register,
                               LoadState::S4_Build, LoadState::S5_Finish};
    w.resized = true;   // ロード中に窓の大きさが変わった
    for (LoadState s : order)
    {
        p.AdvanceTo(s);
        CHECK(p.IsBuilding());       // S1〜S5 は Lua・物理・描画を止める区間
        CHECK(p.BlocksResize());
        w.Frame(p);
        CHECK(w.applied == 0 && w.resized);   // 遅らされている（フラグは立ったまま）
    }
    p.AdvanceTo(LoadState::S6_Reveal);
    CHECK(!p.IsBuilding());          // S6 の最初のフレームは新シーンを描く
    CHECK(p.BlocksResize());         // リサイズは S6 の Present が済むまで待つ
    w.Frame(p);
    CHECK(w.applied == 0);

    p.End(true);
    CHECK(!p.BlocksResize());
    w.Frame(p);                      // 終わった次のフレームで 1 回だけ反映される
    CHECK(w.applied == 1 && !w.resized);
    w.Frame(p);
    CHECK(w.applied == 1);
}

void TestListenerEvents()
{
    SceneLoadPipeline p;
    Recorder rec;
    p.AddListener(&rec);
    p.AddListener(&rec);   // 二重登録は 1 回
    p.Request(Req("scenes/a.json"));
    p.AdvanceTo(LoadState::S1_Cover);
    p.AdvanceTo(LoadState::S4_Build);
    p.AdvanceTo(LoadState::S5_Finish);
    CHECK(!p.NotifyFirstFramePresented());   // S6 より前は通知しない
    p.AdvanceTo(LoadState::S6_Reveal);
    CHECK(p.NotifyFirstFramePresented());
    CHECK(!p.NotifyFirstFramePresented());   // 1 回だけ
    p.End(true);

    const std::vector<std::string> expect = {
        "begin:scenes/a.json",
        "stage:accept>cover",
        "stage:cover>build",
        "stage:build>finish",
        "stage:finish>reveal",
        "first:scenes/a.json",
        "end:scenes/a.json:ok",
    };
    CHECK(rec.log == expect);
    if (rec.log != expect) for (const auto& s : rec.log) std::printf("  got: %s\n", s.c_str());

    // リスナーを外せば以後は来ない
    p.RemoveListener(&rec);
    rec.log.clear();
    p.Request(Req("scenes/b.json"));
    p.End(false);
    CHECK(rec.log.empty());

    // 次の読み込みでは「最初のフレーム」の通知がまた 1 回来る
    p.AddListener(&rec);
    p.Request(Req("scenes/c.json"));
    p.AdvanceTo(LoadState::S6_Reveal);
    CHECK(p.NotifyFirstFramePresented());
    p.End(true);
    CHECK(rec.Count("first:") == 1);
}

void TestProgress()
{
    SceneLoadPipeline p;
    p.Request(Req("scenes/a.json"));
    auto& prog = p.Progress();
    float last = prog.Overall();
    auto monotone = [&] { const float v = prog.Overall(); const bool ok = v >= last; last = v; return ok; };

    p.AdvanceTo(LoadState::S1_Cover);       CHECK(monotone());
    p.AdvanceTo(LoadState::S2_Prepare);     CHECK(monotone());
    prog.OnItem(LoadStage::S2_Prepare, "tex", 5, 10);
    CHECK(monotone());
    CHECK(prog.StageFraction(LoadStage::S2_Prepare) > 0.49f && prog.StageFraction(LoadStage::S2_Prepare) < 0.51f);
    prog.OnItem(LoadStage::S2_Prepare, "tex", 2, 10);   // 戻しても無視（単調）
    CHECK(prog.StageFraction(LoadStage::S2_Prepare) > 0.49f);
    CHECK(monotone());
    p.AdvanceTo(LoadState::S4_Build);       // S2 / S3 は終わった扱い（重みが取りこぼされない）
    CHECK(prog.StageFraction(LoadStage::S2_Prepare) == 1.0f);
    CHECK(prog.StageFraction(LoadStage::S3_Register) == 1.0f);
    CHECK(monotone());
    p.AdvanceTo(LoadState::S6_Reveal);
    CHECK(monotone());
    p.End(true);
    CHECK(prog.Overall() > 0.999f);

    // 次の読み込みは 0 から
    p.Request(Req("scenes/b.json"));
    CHECK(prog.Overall() < 0.05f);
}
// 壊れたシーンは S1（旧シーンの破棄）の前に弾く: 準備の門（ScenePrepare.h）が壊れた入力を全部断り、解釈できたものは中身を返す
void TestCorruptSceneRejectedBeforeDestroy()
{
    nlohmann::json j;
    std::string err;
    CHECK(!ValidateSceneText("", SceneTextFormat::Json, j, err) && !err.empty());              // 空
    err.clear();
    CHECK(!ValidateSceneText("{\"entities\":[{\"name\":\"a\"", SceneTextFormat::Json, j, err));   // 途中で切れている
    CHECK(!err.empty());
    err.clear();
    CHECK(!ValidateSceneText("not json at all", SceneTextFormat::Json, j, err));
    CHECK(!ValidateSceneText("[1,2,3]", SceneTextFormat::Json, j, err));                          // 配列はシーンではない
    CHECK(!ValidateSceneText("null", SceneTextFormat::Json, j, err));
    err.clear();
    CHECK(ValidateSceneText("{\"entities\":[{\"name\":\"a\"}]}", SceneTextFormat::Json, j, err) && err.empty());
    CHECK(j.is_object() && j.contains("entities"));

    // クック済み（UNOS）も同じ門で断る。形式は先頭の magic で決まり、復号は呼ぶ側の関数（ここでは偽物）に任せる。
    const std::string fakeUnos = std::string("UNOS") + std::string(40, '\0');
    CHECK(DetectSceneFormat(fakeUnos) == SceneTextFormat::Unoscene);
    CHECK(DetectSceneFormat("{\"entities\":[]}") == SceneTextFormat::Json);
    CHECK(DetectSceneFormat("UNOS") == SceneTextFormat::Json);   // 32 バイト未満は UNOS ではない（JSON としても壊れている）
    const UnosDecodeFn bad = [](const std::string&, nlohmann::json&, std::string& e) { e = "壊れています"; return false; };
    const UnosDecodeFn good = [](const std::string&, nlohmann::json& r, std::string&) {
        r = nlohmann::json::parse("{\"entities\":[]}");
        return true;
    };
    err.clear();
    CHECK(!ValidateSceneText(fakeUnos, SceneTextFormat::Unoscene, j, err, bad) && err == "壊れています");
    err.clear();
    CHECK(!ValidateSceneText(fakeUnos, SceneTextFormat::Unoscene, j, err, nullptr) && !err.empty());   // 復号が無い
    err.clear();
    CHECK(ValidateSceneText(fakeUnos, SceneTextFormat::Unoscene, j, err, good) && j.contains("entities"));

    // 門を通らなかった要求は状態機械へ入れない（＝S1 に到達しない・旧シーンは触られない）。Application の StartSceneLoad と同じ手順を再現する。
    SceneLoadPipeline p;
    Recorder rec;
    p.AddListener(&rec);
    const auto start = [&](const char* text, const char* scene) {
        nlohmann::json doc;
        std::string e;
        if (!ValidateSceneText(text, SceneTextFormat::Json, doc, e)) return false;   // 弾く: Request しない
        return p.Request(Req(scene));
    };
    CHECK(!start("{\"entities\":[", "scenes/broken.json"));
    CHECK(!p.IsLoading() && p.Generation() == 0 && rec.log.empty());   // 何も始まっていない（Begin も Stage も来ない）
    CHECK(start("{\"entities\":[]}", "scenes/ok.json"));
    CHECK(p.IsLoading() && p.Generation() == 1);
}

// S6 の最初のフレームで Render が例外を投げても、読み込みは必ず終わる（Run の catch が行う回復と同じ手順）
void TestRecoverAfterException()
{
    // Application::RecoverSceneLoadAfterException と同じ分岐: S6 → 表示して End(true) / S5（構築済み）→ S6 へ進めて End(true) / それ以前 → Cancel
    const auto recover = [](SceneLoadPipeline& p, bool buildOk) {
        if (!p.IsLoading()) return;
        if (p.State() == LoadState::S6_Reveal) { p.NotifyFirstFramePresented(); p.End(true); return; }
        if (p.State() == LoadState::S5_Finish && buildOk)
        {
            p.AdvanceTo(LoadState::S6_Reveal);
            p.NotifyFirstFramePresented();
            p.End(true);
            return;
        }
        p.Cancel();
    };

    {   // S6 で例外
        SceneLoadPipeline p;
        Recorder rec;
        p.AddListener(&rec);
        p.Request(Req("scenes/a.json"));
        p.AdvanceTo(LoadState::S1_Cover);
        p.AdvanceTo(LoadState::S5_Finish);
        p.AdvanceTo(LoadState::S6_Reveal);
        recover(p, true);
        CHECK(!p.IsLoading() && !p.BlocksResize());    // ジョブ（= トランジションの SetHold の元）もリサイズ保留も解放される
        CHECK(rec.Count("end:") == 1 && rec.log.back() == "end:scenes/a.json:ok");
        CHECK(p.Request(Req("scenes/b.json")));        // 次の読み込みを受け付ける
    }
    {   // リサイズ待ちの S5（構築済み）で例外
        SceneLoadPipeline p;
        p.Request(Req("scenes/a.json"));
        p.AdvanceTo(LoadState::S5_Finish);
        recover(p, true);
        CHECK(!p.IsLoading());
    }
    {   // 構築の途中（S4）で例外 → 取り消し（End(false)）。保留の要求も捨てる
        SceneLoadPipeline p;
        Recorder rec;
        p.AddListener(&rec);
        p.Request(Req("scenes/a.json"));
        p.AdvanceTo(LoadState::S4_Build);
        p.Request(Req("scenes/b.json"));
        recover(p, false);
        CHECK(!p.IsLoading() && !p.HasPending());
        CHECK(rec.log.back() == "end:scenes/a.json:fail" && rec.Count("first:") == 0);
    }
}
}   // namespace

int main()
{
    TestCorruptSceneRejectedBeforeDestroy();
    TestRecoverAfterException();
    TestForwardOnly();
    TestLastRequestWins();
    TestCancelOnClose();
    TestCancelOnStageS6();
    TestBuildingAndResizeGate();
    TestListenerEvents();
    TestProgress();
    std::printf("scene_load_pipeline_test: %d checks, %d failures\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
