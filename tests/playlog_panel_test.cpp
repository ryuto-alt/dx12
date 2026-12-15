// プレイ記録パネルの純ロジック（src/editor/panels/PlayLogModel.h）の単体テスト。
//   fixture（tests/data/playlog/panel_fixture/playlogs）を読む: 壊れた行・書きかけの末尾・大きいセッションの打ち切り・
//   エラーの重複まとめ・台帳の状態・解決してよいかの判定・フィルタ・レーン・一時停止の区間・fps のビン・スクショの引き当て。
// 実行: ctest -R PlaylogPanel --output-on-failure
#include "editor/panels/PlayLogModel.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>

using namespace dx12e::playlogui;
namespace fs = std::filesystem;

namespace
{
int g_failures = 0, g_checks = 0;
void Check(bool c, const std::string& label)
{
    ++g_checks;
    if (c) return;
    ++g_failures;
    std::printf("  NG  %s\n", label.c_str());
}
json ReadJson(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return json::parse(f, nullptr, false);
}
}

int main()
{
    const fs::path root = fs::path(DX12E_SOURCE_ROOT) / "tests" / "data" / "playlog" / "panel_fixture" / "playlogs";
    const Ledger ledger = ParseLedger(ReadJson(root / "ledger.json"));
    Check(ledger.size() == 3, "台帳 3 件");

    // ---- 1 行の解析 ----
    {
        Ev e;
        Check(!ParseEventLine("", e), "空行は読まない");
        Check(!ParseEventLine("{\"t\":5.9,\"f\":900,\"k\":\"lua_err", e), "書きかけは読まない");
        Check(!ParseEventLine("{\"k\":\"x\"}", e), "t が無い行は読まない");
        Check(!ParseEventLine("[1,2]", e), "配列は読まない");
        Check(ParseEventLine("{\"t\":1.5,\"f\":3,\"k\":\"input\",\"sev\":\"info\",\"d\":{\"key\":\"W\",\"down\":true}}", e) && e.msg == "W 押す" && e.d.is_null(), "input は d を持たず msg に畳む");
        Check(ParseEventLine("{\"t\":2,\"k\":\"lua_error\",\"sev\":\"error\",\"sig\":\"aa\",\"d\":{\"script\":\"a.lua\",\"line\":3,\"entity\":\"E\",\"repeat\":4}}", e)
              && e.script == "a.lua" && e.line == 3 && e.entity == "E" && e.repeat == 4 && e.sig == "aa", "lua_error の位置・repeat");
        Check(ParseEventLine("{\"t\":2,\"k\":\"pause\",\"d\":{\"reason\":\"lua_break\"}}", e) && e.reason == "lua_break" && e.sev == "info", "pause の reason");
    }

    // ---- fixture の読み込み（壊れた行 1 つ・書きかけの末尾 1 つ）----
    const std::string id1 = "20261215-143012-main";
    SessionData s;
    s.Open(id1, root / id1);
    for (int i = 0; i < 50 && s.Loading(); ++i) s.Pump(8.0, /*active=*/false);
    Check(!s.Loading(), "読み終える");
    Check(s.badLines == 2, "壊れた行 1 + 終わったセッションの書きかけの末尾 1 を数える: " + std::to_string(s.badLines));
    Check(s.events.size() == 16, "イベント数（壊れた行と書きかけを除く）: " + std::to_string(s.events.size()));
    Check(s.samples.size() >= 450, "サンプル");
    Check(s.duration >= 45.9 && s.duration < 47.0, "長さ");

    // ---- 追いかけ読み: 記録中は書きかけを確定させない／終わったら確定 ----
    {
        const fs::path tmp = fs::temp_directory_path() / "uno_playlog_panel_test";
        std::error_code ec; fs::remove_all(tmp, ec); fs::create_directories(tmp);
        { std::ofstream f(tmp / "events.ndjson", std::ios::binary); f << "{\"t\":1,\"f\":1,\"k\":\"log\",\"sev\":\"info\"}\n{\"t\":2,\"f\":2,\"k\":\"log\",\"sev\":\"warn\",\"msg\":\"a\"}"; }
        { std::ofstream f(tmp / "samples.ndjson", std::ios::binary); }
        SessionData a; a.Open("x", tmp);
        a.Pump(8.0, true);
        Check(a.events.size() == 1, "記録中: 改行のある行だけ");
        { std::ofstream f(tmp / "events.ndjson", std::ios::binary | std::ios::app); f << "\n{\"t\":3,\"f\":3,\"k\":\"log\",\"sev\":\"info\"}\n"; }
        a.Pump(8.0, true);
        Check(a.events.size() == 3, "追記を読み足す（書きかけだった行は完成して数えられる）: " + std::to_string(a.events.size()));
        SessionData b; b.Open("y", tmp);
        { std::ofstream f(tmp / "events.ndjson", std::ios::binary | std::ios::trunc); f << "{\"t\":1,\"k\":\"log\"}\n{\"t\":2,\"k\":\"log\"}"; }
        b.Pump(8.0, false);
        Check(b.events.size() == 2, "終わったセッションは最後の改行無しの行も確定: " + std::to_string(b.events.size()));
        fs::remove_all(tmp, ec);
    }

    // ---- 大きいセッションでも 1 回の Pump が予算で切れる ----
    {
        const fs::path tmp = fs::temp_directory_path() / "uno_playlog_panel_big";
        std::error_code ec; fs::remove_all(tmp, ec); fs::create_directories(tmp);
        {
            std::ofstream f(tmp / "events.ndjson", std::ios::binary);
            for (int i = 0; i < 300000; ++i) f << "{\"t\":" << i * 0.01 << ",\"f\":" << i << ",\"k\":\"log\",\"sev\":\"info\",\"msg\":\"line " << i << "\",\"d\":{\"level\":\"info\"}}\n";
        }
        { std::ofstream f(tmp / "samples.ndjson", std::ios::binary); }
        SessionData big; big.Open("big", tmp);
        const auto t0 = std::chrono::steady_clock::now();
        big.Pump(4.0, false);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        Check(big.Loading(), "1 回では読み切らない");
        Check(ms < 80.0, "1 回の Pump は予算付近で戻る: " + std::to_string(ms) + " ms");
        for (int i = 0; i < 2000 && big.Loading(); ++i) big.Pump(4.0, false);
        Check(!big.Loading(), "続きを読めば読み終える");
        Check(big.events.size() == SessionData::kMaxEvents && big.droppedEvents == 300000 - SessionData::kMaxEvents, "件数の上限で打ち切り、捨てた数を数える");
        fs::remove_all(tmp, ec);
    }

    // ---- レーン・一時停止の区間 ----
    {
        int lane[static_cast<int>(Lane::kCount)] = {};
        for (const Ev& e : s.events) { Lane l; if (LaneOf(e, l)) ++lane[static_cast<int>(l)]; }
        Check(lane[static_cast<int>(Lane::Error)] == 3, "エラー 3");
        Check(lane[static_cast<int>(Lane::Hitch)] == 2, "ヒッチ 2");
        Check(lane[static_cast<int>(Lane::Bookmark)] == 2, "しおり 2");
        Check(lane[static_cast<int>(Lane::Anomaly)] == 1, "異常 1");
        Check(lane[static_cast<int>(Lane::Scene)] == 2, "シーン 2");
        Check(lane[static_cast<int>(Lane::Pause)] == 4, "一時停止の印 4");
        const auto spans = PauseSpans(s.events, s.duration);
        Check(spans.size() == 2 && spans[0].reason == "lua_break" && spans[0].t0 == 15.0 && spans[0].t1 == 21.0 && spans[1].reason == "f1", "一時停止の区間と reason");
        Check(std::string(PauseReasonLabel("note")) == "しおりのメモ入力" && std::string(PauseReasonLabel("f1")) == "F1" && std::string(PauseReasonLabel("lua_break")) == "Lua デバッガ", "停止の理由の表示名（note を含む）");
        std::vector<Ev> open(1); open[0].k = "pause"; open[0].t = 5;
        const auto sp2 = PauseSpans(open, 30);
        Check(sp2.size() == 1 && sp2[0].t1 == 30, "resume が無ければ最後まで");
    }

    // ---- エラーの重複まとめ（台帳の状態つき）----
    const auto groups = MakeGroups(s.events, ledger);
    Check(groups.size() == 3, "署名 3 つ: " + std::to_string(groups.size()));
    if (groups.size() == 3)
    {
        Check(groups[0].status == "regressed", "再発が先頭");
        Check(groups[1].status == "open" && groups[1].count == 1 + 1 + 58 && groups[1].script == "components/Door.lua" && groups[1].line == 42, "同じ署名をまとめる（件数に間引いた分 repeat を足す）: " + std::to_string(groups[1].count));
        Check(groups[2].status == "resolved", "解決済みは後ろ");
        Check(groups[1].firstT == 4.5 && groups[1].lastT == 5.5, "初出・最後の時刻");
    }

    // ---- 解決してよいか ----
    Check(!ResolveBlockReason(true, false, false, "new", 2, groups).empty(), "未解決が残る → 解決しない");
    Check(!ResolveBlockReason(false, false, false, "reviewing", 0, {}).empty(), "読み込み中 → 解決しない");
    Check(!ResolveBlockReason(true, true, false, "reviewing", 0, {}).empty(), "ピン → 解決しない");
    Check(!ResolveBlockReason(true, false, true, "reviewing", 0, {}).empty(), "記録中 → 解決しない");
    {
        std::vector<Group> done(2); done[0].status = "resolved"; done[1].status = "ignored";
        Check(ResolveBlockReason(true, false, false, "reviewing", 3, done).empty(), "全部 resolved / ignored で確認中 → 解決してよい");
        Check(!ResolveBlockReason(true, false, false, "new", 3, done).empty(), "しおりのある new → 解決しない");
        Check(ResolveBlockReason(true, false, false, "new", 0, done).empty(), "しおりの無い new で署名が全部済み → 解決してよい");
        Check(ResolveBlockReason(true, false, false, "new", 0, {}).empty(), "署名が無ければ解決してよい");
    }
    {
        SessionData s2; s2.Open("20261215-150000-arena", root / "20261215-150000-arena");
        for (int i = 0; i < 20 && s2.Loading(); ++i) s2.Pump(8.0, false);
        const auto g2 = MakeGroups(s2.events, ledger);
        Check(g2.size() == 1 && g2[0].status == "resolved", "2 本目: 署名は resolved");
        Check(ResolveBlockReason(true, false, false, "reviewing", 0, g2).empty(), "2 本目は解決してよい");
    }

    // ---- フィルタ・検索 ----
    {
        Filter f; f.mask = kFError;
        Check(FilterEvents(s.events, f).size() == 3, "エラーだけ");
        f.mask = kFDefault; f.text = "DOOR";
        Check(FilterEvents(s.events, f).size() == 2, "検索は大文字小文字を区別しない（entity / script）: " + std::to_string(FilterEvents(s.events, f).size()));
        f.text = "床";
        Check(FilterEvents(s.events, f).size() == 1, "日本語の検索");
        f.mask = kFInput; f.text.clear();
        Check(FilterEvents(s.events, f).size() == 1, "入力だけ");
        f.mask = kFDefault;
        Check(FilterEvents(s.events, f).size() == 15, "既定は入力を除く: " + std::to_string(FilterEvents(s.events, f).size()));
    }

    // ---- fps のビン ----
    {
        const auto bins = BinFps(s.samples, 0, s.duration, 46);
        Check(bins.size() == 46 && bins[0].has && bins[0].avgFps > 50, "ビン");
        float mn = 999; for (const auto& b : bins) if (b.has) mn = (std::min)(mn, b.minFps);
        Check(mn < 20, "ヒッチの谷が最小に出る");
        Check(BinFps({}, 0, 0, 10).size() == 10, "空でも落ちない");
    }

    // ---- スクショの引き当て ----
    {
        std::vector<std::string> files = {"000004.5_error.jpg", "000008.0_hitch.jpg", "000012.0_bookmark.jpg", "junk.txt"};
        Check(ShotTimeOf(files[2]) == 12.0 && ShotTimeOf("junk.txt") < 0, "ファイル名の時刻");
        Check(NearestShot(files, 12.3, 2.0) == 2, "近いものを選ぶ");
        Check(NearestShot(files, 30.0, 2.0) == -1, "遠ければ無し");
    }

    // ---- しおりのスクショ: d.shot を先に、無い / 実在しないなら 3 秒以内で一番近い bookmark の画像 ----
    {
        std::vector<std::string> files;
        for (const auto& e : fs::directory_iterator(root / id1 / "shots")) files.push_back(e.path().filename().string());
        const auto exists = [&](const std::string& rel) { return fs::exists(root / id1 / rel); };
        const Ev* b1 = nullptr; const Ev* b2 = nullptr;
        for (const Ev& e : s.events) if (e.k == "bookmark") { if (e.bmId == "b1") b1 = &e; else b2 = &e; }
        Check(b1 && b2, "しおり 2 つ");
        if (b1 && b2)
        {
            Check(!b1->shot.empty() && b2->shot.empty(), "fixture: b1 は d.shot あり、b2 は無し");
            Check(BookmarkShotPath(*b1, files, exists) == "shots/000012.0_bookmark.jpg", "d.shot を使う");
            Check(BookmarkShotPath(*b2, files, exists) == "shots/000044.9_bookmark.jpg", "d.shot が無ければ 3 秒以内の bookmark 画像（数コマずれ）");
            Ev gone = *b1; gone.shot = "shots/none.jpg";
            Check(BookmarkShotPath(gone, files, exists) == "shots/000012.0_bookmark.jpg", "d.shot が実在しなければ近い画像へ");
            Ev far = *b2; far.t = 60.0;
            Check(BookmarkShotPath(far, files, exists).empty(), "3 秒より遠ければ無し");
            Ev err = *b2; err.t = 4.5;
            Check(BookmarkShotPath(err, files, exists).empty(), "bookmark 以外の画像は使わない");
        }
    }

    // ---- スナップショット ----
    {
        const SnapshotView v = ReadSnapshot(ReadJson(root / id1 / "snapshots" / "b1.json"));
        Check(v.ok && v.hasPlayer && v.player[0] > 3.5f && v.hasCamera && v.scene == "main" && v.entityCount == 2 && v.note == "床が抜ける", "snapshot の読み取り");
        Check(!ReadSnapshot(json::parse("[1]", nullptr, false)).ok, "壊れた snapshot");
    }

    // ---- 表示 ----
    Check(FormatClock(75.34) == "1:15.3", "時刻表記: " + FormatClock(75.34));
    Check(TimeToX(5, 0, 10, 100, 300) == 200 && XToTime(200, 0, 10, 100, 300) == 5, "座標変換");
    Check(NearestMarker(s.events, Lane::Error, 4.6, 10.0, 12.0) >= 0, "マーカーの引き当て");
    Check(NearestMarker(s.events, Lane::Error, 20.0, 10.0, 12.0) == -1, "遠いマーカーは無し");

    std::printf("PlaylogPanelTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
