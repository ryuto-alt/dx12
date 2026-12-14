// プレイ記録（src/core/playlog）の単体テスト。
//   署名（tests/data/playlog/sig_vectors.json。D2 の TypeScript も同じファイルで検証する）・間引き・ndjson の書式・
//   保持と破棄の選び方・台帳の合流（regressed）・Lua エラーのログ解析、
//   と PlayRecorder の実ファイル（Begin → 大量のエラー → End。キューが詰まらずファイルが上限で止まる）。
// 実行: ctest -R Playlog --output-on-failure
#include "core/Logger.h"
#include "core/SafeRemove.h"
#include "core/playlog/PlayRecorder.h"
#include "core/playlog/PlaylogLogic.h"
#include "core/playlog/PlaylogSig.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using namespace dx12e;
using namespace dx12e::playlog;
namespace fs = std::filesystem;
using json = nlohmann::json;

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
std::string ReadAll(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
size_t CountLines(const std::string& s)
{
    size_t n = 0;
    for (char c : s) if (c == '\n') ++n;
    return n;
}

void TestSigVectors()
{
    std::printf("[1] 署名のテストベクタ\n");
    const json j = json::parse(ReadAll(fs::path(DX12E_SOURCE_ROOT) / "tests" / "data" / "playlog" / "sig_vectors.json"), nullptr, false);
    Check(j.is_object() && j.contains("cases"), "sig_vectors.json を読める");
    if (!j.is_object() || !j.contains("cases")) return;
    for (const auto& v : j["cases"])
    {
        const std::string k = v["k"], script = v["script"], msg = v["msg"];
        const int line = v["line"];
        const std::string tag = "msg=" + msg.substr(0, 30);
        Check(NormalizeMessage(msg) == v["normalized"].get<std::string>(), "normalized: " + tag);
        Check(SigInput(k, script, line, msg) == v["input"].get<std::string>(), "input: " + tag);
        Check(MakeSig(k, script, line, msg) == v["sig"].get<std::string>(), "sig: " + tag);
    }
    Check(Hex16(0x1) == "0000000000000001", "Hex16 は 16 桁ゼロ詰め");
    Check(Fnv1a64("") == 0xcbf29ce484222325ull, "FNV-1a の空文字は初期値");
    Check(Fnv1a64("a") == 0xaf63dc4c8601ec8cull, "FNV-1a 64 の既知値（a）");
}

void TestNames()
{
    std::printf("[2] セッション ID・名前\n");
    std::tm t{};
    t.tm_year = 2026 - 1900; t.tm_mon = 11; t.tm_mday = 15; t.tm_hour = 14; t.tm_min = 30; t.tm_sec = 12;
    Check(MakeSessionId(t, "scenes/main.json") == "20261215-143012-main", "ID = 時刻 + シーン名");
    Check(SafeSceneName("assets/scenes/ステージ 1.json") == "_1", "日本語・空白の連なりは _ 1 つになる");
    Check(SafeSceneName("") == "scene", "空は scene");
    Check(IsSafeSessionId("20261215-143012-main") && !IsSafeSessionId("..") && !IsSafeSessionId("a/b") && !IsSafeSessionId(""), "ID の検査");
}

void TestThrottle()
{
    std::printf("[3] 間引き\n");
    SigThrottle th(1.0);
    uint32_t sup = 0;
    Check(th.Allow("a", 0.0, &sup) && sup == 0, "最初は通る");
    Check(!th.Allow("a", 0.2) && !th.Allow("a", 0.9), "1 秒以内は止まる");
    Check(th.Suppressed("a") == 2, "止めた件数を数える");
    Check(th.Allow("a", 1.0, &sup) && sup == 2, "1 秒たつと通り、止めた件数を返す");
    Check(th.Allow("b", 0.1), "別の署名は別枠");
    RateWindow rw(20, 1.0);
    int pass = 0;
    for (int i = 0; i < 100; ++i) if (rw.Allow(0.5)) ++pass;
    Check(pass == 20 && rw.Dropped() == 80, "events バスは 1 秒 20 件");
    Check(rw.Allow(1.6), "窓が過ぎればまた通る");
    RateWindow shots(12, 60.0);
    pass = 0;
    for (int i = 0; i < 30; ++i) if (shots.Allow(i * 1.0)) ++pass;
    Check(pass == 12, "スクショは 1 分 12 枚");
    FrameMedian fm(120);
    for (int i = 0; i < 100; ++i) fm.Push(16.6);
    Check(std::abs(fm.Median() - 16.6) < 1e-9, "中央値");
    Check(!IsHitch(30.0, 16.6) && IsHitch(34.0, 16.6) && !IsHitch(40.0, 25.0) && IsHitch(51.0, 25.0), "ヒッチ = max(2x 中央値, 33ms) 超え");
}

void TestFormat()
{
    std::printf("[4] ndjson の書式\n");
    const std::string l = FormatEventLine(12.3456, 740, "lua_error", "error", "abcdef0123456789", "壊れた", {{"line", 42}});
    Check(l == "{\"t\":12.35,\"f\":740,\"k\":\"lua_error\",\"sev\":\"error\",\"sig\":\"abcdef0123456789\",\"msg\":\"壊れた\",\"d\":{\"line\":42}}", "キー順・日本語はそのまま・t は小数 2 桁");
    Check(FormatEventLine(0, 1, "input", "info", "", "", json()) == "{\"t\":0.0,\"f\":1,\"k\":\"input\",\"sev\":\"info\"}", "sig / msg / d は空なら省く");
    Check(l.find('\n') == std::string::npos, "1 行");
    const std::string bad = FormatEventLine(0, 1, "log", "warn", "", std::string("x\xff y"), json());
    Check(json::parse(bad, nullptr, false).is_object(), "不正な UTF-8 でも壊れない");
}

void TestLuaLog()
{
    std::printf("[5] Lua エラーのログ行の解析\n");
    LuaErrorLog le;
    Check(ParseLuaErrorLog("Luaエラー（OnUpdate, entity=12）: components/Door.lua:12: attempt to index a nil value (field 'x')\nstack traceback:\n\t[C]: in function 'error'\n\tcomponents/Door.lua:12: in function <components/Door.lua:10>", le), "OnUpdate");
    Check(le.func == "OnUpdate" && le.entity == 12 && le.hasEntity && le.script == "components/Door.lua" && le.line == 12, "func / entity / script / line");
    Check(le.message == "attempt to index a nil value (field 'x')", "先頭の位置は message から外す");
    Check(le.traceback.rfind("stack traceback:", 0) == 0, "traceback");
    Check(ParseLuaErrorLog("Luaエラー（スクリプト読み込み, entity=3 path=scripts/a.lua）: scripts/a.lua:5: unexpected symbol", le) && le.script == "scripts/a.lua" && le.line == 5 && le.entity == 3, "path=");
    Check(ParseLuaErrorLog("Luaエラー（timer, scripts/t.lua）: boom", le) && le.func == "timer" && le.script == "scripts/t.lua" && !le.hasEntity, "非同期（kind, script）");
    Check(ParseLuaErrorLog("Luaエラー（OnUpdate）: game.lua:3: x", le) && le.script == "game.lua" && le.line == 3, "game.lua");
    Check(!ParseLuaErrorLog("普通のログ", le), "対象外");
}

void TestRetention()
{
    std::printf("[6] 保持と破棄\n");
    auto S = [](const std::string& id, const std::string& st, bool pin, int bm, uint64_t bytes) {
        SessionInfo s; s.id = id; s.startedAt = id; s.status = st; s.pinned = pin; s.bookmarks = bm; s.bytes = bytes; return s;
    };
    std::vector<SessionInfo> v = {S("01", "new", false, 0, 10), S("02", "new", false, 2, 10), S("03", "reviewing", false, 0, 10),
                                  S("04", "new", true, 0, 10), S("05", "new", false, 0, 10), S("06", "new", false, 0, 10)};
    auto out = SelectRetentionVictims(v, 4, 0);
    Check(out.size() == 2 && out[0] == "01" && out[1] == "03", "件数超過: 古い順。しおり付き new と pinned は残す");
    out = SelectRetentionVictims(v, 3, 0);
    Check(out.size() == 3 && out[2] == "05", "さらに減らすと通常の新しい側へ");
    Check(std::find(out.begin(), out.end(), "02") == out.end() && std::find(out.begin(), out.end(), "04") == out.end(), "しおり付き new / pinned は後回し・不可侵");
    out = SelectRetentionVictims(v, 1, 0);
    Check(std::find(out.begin(), out.end(), "04") == out.end(), "pinned はどうしても消さない");
    Check(std::find(out.begin(), out.end(), "02") != out.end(), "最後の手段としてしおり付き new は消える");
    out = SelectRetentionVictims(v, 0, 35);
    Check(out.size() == 3, "容量超過（60 → 35 以下）");
    out = SelectRetentionVictims(v, 1, 0, "06");
    Check(std::find(out.begin(), out.end(), "06") == out.end(), "記録中は消さない");
    Check(SelectRetentionVictims(v, 30, 1024).empty(), "上限内なら何も消さない");
}

void TestLedger()
{
    std::printf("[7] 台帳の合流\n");
    json ledger = NewLedger();
    LedgerHit h; h.sig = "aaaaaaaaaaaaaaaa"; h.k = "lua_error"; h.msg = "boom"; h.script = "a.lua"; h.line = 3; h.count = 5;
    auto reg = MergeLedger(ledger, {h}, "S1", "2026-12-15T00:00:00Z");
    Check(reg.empty() && ledger["entries"].size() == 1 && ledger["entries"][0]["status"] == "open" && ledger["entries"][0]["count"] == 5, "新規は open");
    reg = MergeLedger(ledger, {h}, "S1", "2026-12-15T01:00:00Z");
    Check(ledger["entries"][0]["count"] == 5, "同じセッションを二度数えない");
    reg = MergeLedger(ledger, {h}, "S2", "2026-12-15T02:00:00Z");
    Check(ledger["entries"][0]["count"] == 10 && ledger["entries"][0]["sessions"].size() == 2 && ledger["entries"][0]["lastSeen"] == "2026-12-15T02:00:00Z", "別セッションで加算");
    ledger["entries"][0]["status"] = "resolved";
    ledger["entries"][0]["resolvedAt"] = "2026-12-15T03:00:00Z";
    reg = MergeLedger(ledger, {h}, "S3", "2026-12-15T04:00:00Z");
    Check(reg.size() == 1 && reg[0] == h.sig && ledger["entries"][0]["status"] == "regressed", "resolved の署名が出たら regressed");
    ledger["entries"][0]["status"] = "ignored";
    reg = MergeLedger(ledger, {h}, "S4", "2026-12-15T05:00:00Z");
    Check(reg.empty() && ledger["entries"][0]["status"] == "ignored", "ignored はそのまま");
    json broken = json::array();
    MergeLedger(broken, {h}, "S1", "x");
    Check(broken.is_object() && broken["entries"].size() == 1, "壊れた台帳は作り直す");
}

void TestRecorderFiles()
{
    std::printf("[8] PlayRecorder の実ファイル\n");
    Logger::Init();
    const fs::path base = fs::temp_directory_path() / "dx12_playlog_test";
    std::error_code ec;
    if (fs::exists(base, ec)) saferm::RemoveAll(base, base.parent_path());
    PlayRecorder rec;
    BeginInfo bi;
    bi.baseDir = base / ".uno" / "playlogs";
    bi.project = "T"; bi.engineVersion = "0"; bi.mode = "editor"; bi.scene = "scenes/main.json";
    Check(rec.Begin(bi) && rec.IsRecording(), "Begin");
    const std::string sid = rec.CurrentSessionId();
    Check(sid.size() > 15 && fs::is_directory(bi.baseDir / sid), "セッションのフォルダ");

    // 1 つ目のセッションは台帳に resolved を仕込んで regressed を確かめる土台にする。
    const std::string sig = MakeSig("lua_error", "components/Door.lua", 12, "boom");
    const auto t0 = std::chrono::steady_clock::now();
    const int kLines = 400000;
    for (int i = 0; i < kLines; ++i)
        rec.AddEvent("lua_error", "error", "Lua エラー components/Door.lua:12 boom " + std::to_string(i % 7), {{"script", "components/Door.lua"}, {"line", 12}, {"traceback", std::string(300, 'x')}}, sig);
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / kLines;
    std::printf("      AddEvent 1 回あたり %.2f us（メインスレッド）\n", us);
    Check(us < 100.0, "メインスレッドの負担が小さい（1 回 100us 未満）");
    const std::string id = rec.AddBookmark("ここがおかしい", "human");
    Check(id == "b1", "しおり ID");
    rec.End("stop");
    Check(!rec.IsRecording(), "End");

    const fs::path dir = bi.baseDir / sid;
    const std::string ev = ReadAll(dir / "events.ndjson");
    Check(ev.size() <= (16ull << 20) + (1ull << 20) + 4096, "events.ndjson は上限で止まる（" + std::to_string(ev.size()) + " bytes）");
    Check(CountLines(ev) > 100, "行がある");
    Check(ev.find("\"k\":\"bookmark\"") != std::string::npos, "しおりは上限後でも書かれる");
    const auto st = rec.GetStats();
    std::printf("      queued=%llu dropped=%llu written=%llu bytes, events.ndjson=%zu lines\n", static_cast<unsigned long long>(st.linesQueued),
                static_cast<unsigned long long>(st.linesDropped), static_cast<unsigned long long>(st.bytesWritten), CountLines(ev));
    Check(ev.find("\"k\":\"truncated\"") != std::string::npos || st.linesDropped > 0 || CountLines(ev) >= static_cast<size_t>(kLines),
          "あふれたら捨てて数える / 上限に達したら truncated を 1 行（どちらでも詰まらない）");
    bool allJson = true;
    {
        std::istringstream is(ev);
        for (std::string l; std::getline(is, l);) if (!json::parse(l, nullptr, false).is_object()) { allJson = false; break; }
    }
    Check(allJson, "全行が JSON");
    const json meta = json::parse(ReadAll(dir / "meta.json"), nullptr, false);
    Check(meta.is_object() && meta["version"] == 1 && meta["status"] == "new" && meta["endReason"] == "stop" && meta["counts"]["bookmarks"] == 1, "meta.json");
    Check(fs::exists(dir / "snapshots" / "b1.json"), "snapshots/b1.json");
    const json ledger = json::parse(ReadAll(bi.baseDir / "ledger.json"), nullptr, false);
    Check(ledger.is_object() && ledger["entries"].size() == 1 && ledger["entries"][0]["sig"] == sig && ledger["entries"][0]["count"] == kLines, "台帳に署名と件数");

    // 解決済みにして、もう一度出す → regressed
    json l2 = ledger;
    l2["entries"][0]["status"] = "resolved";
    std::ofstream(bi.baseDir / "ledger.json", std::ios::binary) << l2.dump(2);
    bi.scene = "other";
    // 放棄された古いロック（11 秒前）が残っていても取り直せる
    std::ofstream(bi.baseDir / "ledger.lock", std::ios::binary) << "x";
    fs::last_write_time(bi.baseDir / "ledger.lock", fs::file_time_type::clock::now() - std::chrono::seconds(11));
    Check(rec.Begin(bi), "2 回目の Begin");
    rec.AddEvent("lua_error", "error", "again", {}, sig);
    rec.AddBookmark("", "ai");
    rec.End("stop");
    const json led2 = json::parse(ReadAll(bi.baseDir / "ledger.json"), nullptr, false);
    Check(led2["entries"][0]["status"] == "regressed", "2 回目に resolved の署名が出ると regressed");
    Check(!fs::exists(bi.baseDir / "ledger.lock"), "ロックは終わったら消える");

    // 一覧・状態
    auto list = ListSessions(bi.baseDir);
    Check(list.size() == 2 && list[0].id > list[1].id, "一覧は新しい順");
    bool deleted = false;
    std::string err = SetSessionStatus(bi.baseDir, list[1].id, "reviewing", nullptr, nullptr, deleted, "");
    Check(err.empty() && !deleted && ListSessions(bi.baseDir)[1].status == "reviewing", "status を変える");
    bool pin = true;
    err = SetSessionStatus(bi.baseDir, list[1].id, "", nullptr, &pin, deleted, "");
    Check(err.empty(), "ピン留め");
    err = SetSessionStatus(bi.baseDir, list[1].id, "discarded", nullptr, nullptr, deleted, "");
    Check(!err.empty() && !deleted, "pinned は破棄を拒否");
    pin = false;
    SetSessionStatus(bi.baseDir, list[1].id, "", nullptr, &pin, deleted, "");
    err = SetSessionStatus(bi.baseDir, list[1].id, "discarded", nullptr, nullptr, deleted, "");
    Check(err.empty() && deleted && !fs::exists(bi.baseDir / list[1].id), "破棄はフォルダごと消す");
    err = SetSessionStatus(bi.baseDir, "../x", "discarded", nullptr, nullptr, deleted, "");
    Check(!err.empty(), "パスをたどる ID は拒否");

    // resolved: 台帳の署名を resolved にしてからフォルダを消す（discarded は台帳に触れない）
    {
        auto lst = ListSessions(bi.baseDir);
        Check(lst.size() == 1, "resolved の前提: 1 件残り");
        err = SetSessionStatus(bi.baseDir, lst[0].id, "resolved", nullptr, nullptr, deleted, "");
        const json l3 = json::parse(ReadAll(bi.baseDir / "ledger.json"), nullptr, false);
        Check(err.empty() && deleted && !fs::exists(bi.baseDir / lst[0].id), "resolved はフォルダを消す");
        Check(l3["entries"][0]["status"] == "resolved" && l3["entries"][0]["resolvedAt"].is_string(), "resolved で台帳が resolved + resolvedAt");
        Check(!fs::exists(bi.baseDir / "ledger.lock"), "resolved 後にロックが残らない");
    }

    // 空の記録（すぐ止めた）は残さない
    Check(rec.Begin(bi), "3 回目");
    rec.End("stop");
    Check(ListSessions(bi.baseDir).empty(), "すぐ止めた空の記録は残らない");

    saferm::RemoveAll(base, base.parent_path());
}
size_t CountKind(const std::string& ndjson, const std::string& kind)
{
    size_t n = 0;
    std::istringstream is(ndjson);
    for (std::string l; std::getline(is, l);)
    {
        const json j = json::parse(l, nullptr, false);
        if (j.is_object() && j.value("k", std::string()) == kind) ++n;
    }
    return n;
}

void TestPauseTracker()
{
    std::printf("[9] 停止の勘定（PauseTracker）\n");
    PauseTracker p;
    Check(!p.Paused() && !p.ConsumeFrameSkip() && std::fabs(p.PlayTime(5.0) - 5.0) < 1e-9, "初期は止まっていない");
    Check(p.Begin(10.0) && p.Paused(), "停止の開始");
    Check(std::fabs(p.PlayTime(14.0) - 10.0) < 1e-9, "止まっている間はプレイ時間が進まない");
    Check(p.ConsumeFrameSkip(), "止まっている間のフレームは判定から外す");
    Check(!p.Begin(11.0), "入れ子の停止は 2 つ目を数えるだけ");
    Check(p.End(12.0) == 0.0 && p.Paused(), "入れ子の再開では止まったまま");
    const double dur = p.End(16.0);
    Check(std::fabs(dur - 6.0) < 1e-9 && !p.Paused(), "最後の再開で停止時間を返す");
    Check(std::fabs(p.PlayTime(20.0) - 14.0) < 1e-9, "再開後のプレイ時間 = 壁時計 - 停止ぶん");
    Check(p.ConsumeFrameSkip() && !p.ConsumeFrameSkip(), "再開後の最初の 1 フレームだけ判定から外す");
    Check(p.End(30.0) == 0.0, "対のない再開は何もしない");
}

void TestPauseAndBookmarkShot()
{
    std::printf("[10] 停止中のヒッチ除外 / しおりのスクショのパス\n");   // Logger は [8] で初期化済み
    const fs::path base = fs::temp_directory_path() / "dx12_playlog_test2";
    std::error_code ec;
    if (fs::exists(base, ec)) saferm::RemoveAll(base, base.parent_path());
    PlayRecorder rec;
    BeginInfo bi;
    bi.baseDir = base / ".uno" / "playlogs";
    bi.project = "T"; bi.engineVersion = "0"; bi.mode = "editor"; bi.scene = "scenes/main.json";
    Check(rec.Begin(bi), "Begin");
    for (int i = 0; i < 60; ++i) rec.OnFrameEnd(16.6, nullptr);

    // デバッガの停止 → 再開の直後の長いフレームはヒッチにしない。その次の本当に長いフレームはヒッチ
    rec.NotePause("lua_break");
    rec.OnFrameEnd(8.0, nullptr);           // 止まっている間のフレーム
    rec.NoteResume("lua_break");
    rec.OnFrameEnd(4000.0, nullptr);        // 再開直後（停止ぶん）
    rec.NoteResume("lua_break");            // 対のない再開は書かない
    rec.OnFrameEnd(200.0, nullptr);         // 本物のヒッチ

    // しおり: d.shot は依頼した名前。そのまま保存される
    const std::string id = rec.AddBookmark("x", "human");
    Check(id == "b1", "しおり ID");
    ShotRequest req;   // b1 の依頼（先に ヒッチの依頼が積まれているので kind で選ぶ）
    {
        ShotRequest r;
        while (rec.PollShotRequest(r))
        {
            if (r.kind == "bookmark") req = r;
            std::vector<uint8_t> px(8 * 8 * 4, 128);
            rec.SubmitShot(r, std::move(px), 8, 8);
        }
    }
    Check(req.kind == "bookmark" && !req.relPath.empty(), "しおりのスクショの依頼が出る");
    // 4 件まで依頼が溜まる。溜まりきったあとのしおりは d.shot を持たない（古い依頼のパスを入れない）
    for (int i = 0; i < 6; ++i) rec.AddBookmark("y", "ai");
    rec.End("stop");

    fs::path sdir;
    for (fs::directory_iterator it(bi.baseDir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_directory(ec)) sdir = it->path();
    const std::string ev = ReadAll(sdir / "events.ndjson");
    Check(CountKind(ev, "pause") == 1 && CountKind(ev, "resume") == 1, "pause / resume が 1 組だけ書かれる");
    bool pauseReason = false, resumeReason = false;
    {
        std::istringstream is(ev);
        for (std::string l; std::getline(is, l);)
        {
            const json j = json::parse(l, nullptr, false);
            if (!j.is_object()) continue;
            if (j["k"] == "pause" && j["d"]["reason"] == "lua_break") pauseReason = true;
            if (j["k"] == "resume" && j["d"]["reason"] == "lua_break" && j["d"].contains("stoppedMs")) resumeReason = true;
        }
    }
    Check(pauseReason && resumeReason, "d.reason = lua_break");
    Check(CountKind(ev, "hitch") == 1, "再開直後の長いフレームはヒッチにならず、その次の本物だけがヒッチ");

    // b1 の d.shot = 依頼の名前 = 保存されたファイル
    std::string shotRel;
    int withShot = 0, bookmarks = 0;
    {
        std::istringstream is(ev);
        for (std::string l; std::getline(is, l);)
        {
            const json j = json::parse(l, nullptr, false);
            if (!j.is_object() || j["k"] != "bookmark") continue;
            ++bookmarks;
            if (j["d"].contains("shot")) { ++withShot; if (j["d"]["id"] == "b1") shotRel = j["d"]["shot"].get<std::string>(); }
        }
    }
    Check(shotRel == req.relPath && !shotRel.empty(), "bookmark の d.shot は依頼したパス");
    Check(fs::exists(sdir / shotRel), "d.shot のファイルが実際に保存される");
    Check(bookmarks == 7 && withShot == 5, "依頼が通らなかったしおりには d.shot を付けない（b1 + 溜まった 4 件だけ）");
    saferm::RemoveAll(base, base.parent_path());
}
} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // 途中で落ちても、どこまで進んだかが残るように
    TestSigVectors();
    TestNames();
    TestThrottle();
    TestFormat();
    TestLuaLog();
    TestRetention();
    TestLedger();
    TestRecorderFiles();
    TestPauseTracker();
    try { TestPauseAndBookmarkShot(); }
    catch (const std::exception& ex) { ++g_failures; std::printf("  NG  例外: %s\n", ex.what()); }
    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
