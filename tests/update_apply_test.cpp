// 更新の適用（core/UpdateApply）の実機テスト。一時フォルダの中に「偽のインストール先」と「偽の新版」を作り、
// 本物の更新バッチ（BuildBatch が作る UTF-8 + chcp 65001 の .cmd）を実際に走らせて確かめる。
//   1. 成功         … 上書き・追加・新版で消えたファイルの削除（ユーザーのファイルは残す）・manifest 更新・結果 ok
//   2. コピー失敗   … 置き換わるファイルをロックして robocopy を 8 以上で失敗させ、退避から戻る・追加分が消える・結果 rolled_back
//   3. 日本語・韓国語のパス … 1 と同じ流れを非 ASCII のフォルダ名で
//   4. 終了待ち     … 生きているプロセスの PID を渡すと、そのプロセスが終わるまで上書きしない
// ★本物のインストール先やエンジンには一切触れない（一時フォルダの中だけ）。
#include "core/SafeRemove.h"
#include "core/UpdateApply.h"
#include "core/UpdateIntegrity.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace ua = dx12e::updateapply;
namespace ui = dx12e::updateintegrity;

static int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(cond)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

static void Put(const fs::path& p, const std::string& s)
{
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << s;
}

static std::string Get(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return "<missing>";
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

static bool Exists(const fs::path& p) { std::error_code ec; return fs::exists(p, ec); }

// バッチを実行して終了を待つ。経過ミリ秒を返す（失敗は -1）。
static long long RunBatch(const fs::path& bat, const fs::path& outFile = {})
{
    std::wstring cmd = L"cmd.exe /c \"\"" + bat.wstring() + L"\"";   // Updater.cpp と同じ起動の仕方
    if (!outFile.empty()) cmd += L" >\"" + outFile.wstring() + L"\" 2>&1";   // バッチの出力（エラー含む）を拾う
    cmd += L"\"";
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const ULONGLONG t0 = GetTickCount64();
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return -1;
    const DWORD w = WaitForSingleObject(pi.hProcess, 120000);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    if (w != WAIT_OBJECT_0) return -1;
    return static_cast<long long>(GetTickCount64() - t0);
}

struct Fixture
{
    fs::path root, install, src, tmp, result, backup;
    explicit Fixture(const fs::path& base, const std::wstring& dirName)
    {
        root = base / dirName;
        install = root / L"install";
        src = root / L"tmp" / L"extract";
        tmp = root / L"tmp";
        result = root / L"update_result.txt";
        backup = install / ua::kBackupDirName / L"3.0.1";
        fs::create_directories(install);
        fs::create_directories(src);
        // 旧版（インストール済み）
        Put(install / L"DX12Engine.exe", "old-exe");
        Put(install / L"a.txt", "old-a");
        Put(install / L"locked.dll", "old-locked");
        Put(install / L"assets" / L"gone.png", "old-gone");
        Put(install / L"assets" / L"sub" / L"gone2.png", "old-gone2");
        Put(install / L"user_file.txt", "user");                 // ユーザーが置いた物（manifest に無い）
        Put(install / ua::kManifestName,
            ui::SerializeManifest({ "DX12Engine.exe", "a.txt", "locked.dll", "assets/gone.png", "assets/sub/gone2.png" }));
        // 新版（展開済み）
        Put(src / L"DX12Engine.exe", "new-exe-longer");
        Put(src / L"a.txt", "new-a-longer");
        Put(src / L"locked.dll", "new-locked-longer");
        Put(src / L"added.txt", "new-added");
        Put(src / L"assets" / L"newdir" / L"n.png", "new-n");
        Put(src / L"assets" / L"newdir" / L"deep" / L"n2.png", "new-n2");   // 2 段深い新規フォルダ（失敗したら深い順に消える）
        Put(src / L"bang!.txt", "new-bang");                                // ! を含むファイル名（遅延展開 OFF で守る）
        // 更新が管理する場所を新版が持っていても、上書きしない（robocopy /XD /XF。展開の時点でも拒否される）
        Put(src / L".update_backup" / L"evil.txt", "evil");
        Put(src / L".update_manifest.txt", "EVIL-MANIFEST\n");
    }
};

static ua::BatchParams MakeParams(const Fixture& fx, const ua::Plan& plan, unsigned long pid)
{
    ua::BatchParams bp;
    bp.pid = pid;
    bp.srcDir = fx.src;
    bp.installDir = fx.install;
    bp.backupDir = fx.backup;
    bp.tmpRoot = fx.tmp;
    bp.resultFile = fx.result;
    bp.newManifestFile = fx.root / L"manifest.new";
    bp.tag = "v3.0.2";
    bp.fromVersion = "3.0.1";
    bp.plan = &plan;
    bp.copyRetries = 1;      // 失敗の再現を速くする（本番は 20 回 × 1 秒）
    bp.copyWaitSec = 1;
    bp.copyAttempts = 2;
    bp.waitPidTries = 20;
    return bp;
}

static void Cleanup(const fs::path& root, const fs::path& base)
{
    if (GetEnvironmentVariableW(L"DX12E_TEST_KEEP", nullptr, 0) > 0) return;   // 失敗の調査用: 一時フォルダを残す
    std::error_code ec;
    saferm::RemoveAll(root, ec, base);
}

static void TestPlan(const fs::path& base)
{
    Fixture fx(base, L"plan");
    const ua::Plan plan = ua::MakePlan(fx.src, fx.install);
    CHECK(plan.hadOldManifest);
    CHECK(plan.newFiles.size() == 7);   // 管理用の .update_backup/ と .update_manifest.txt は数えない
    CHECK(plan.replaced.size() == 3);   // exe / a.txt / locked.dll（あるものはすべて退避する）
    CHECK(plan.added.size() == 4);      // added.txt / bang!.txt / assets/newdir/n.png / assets/newdir/deep/n2.png
    CHECK(plan.addedDirs.size() == 2);  // assets/newdir/deep と assets/newdir（assets は元からある）
    CHECK(!plan.addedDirs.empty() && plan.addedDirs[0] == "assets/newdir/deep");   // 深い順
    CHECK(plan.backupBytes == std::string("old-exe").size() + std::string("old-a").size() + std::string("old-locked").size());
    CHECK(plan.growBytes > 0);
    CHECK(plan.obsolete.size() == 2);   // assets/gone.png / assets/sub/gone2.png（user_file.txt は含まれない）
    for (const auto& o : plan.obsolete) CHECK(o != "user_file.txt");
    // 管理場所を指すファイルは拒否の対象として見つかる
    {
        const auto forbidden = ua::FindForbiddenPaths(fx.src);
        CHECK(forbidden.size() >= 2);
        bool hasBackup = false, hasManifest = false;
        for (const auto& f : forbidden) { if (f == ".update_backup/evil.txt") hasBackup = true; if (f == ".update_manifest.txt") hasManifest = true; }
        CHECK(hasBackup && hasManifest);
    }
    // 大きさ・更新日時が同じでも退避の対象（省かない）
    {
        const fs::path same = fx.install / L"a.txt";
        Put(fx.src / L"a.txt", "old-a");
        fs::last_write_time(fx.src / L"a.txt", fs::last_write_time(same));
        const ua::Plan p3 = ua::MakePlan(fx.src, fx.install);
        bool hasA = false;
        for (const auto& r : p3.replaced) if (r == "a.txt") hasA = true;
        CHECK(hasA);
        Put(fx.src / L"a.txt", "new-a-longer");
    }
    // 内容が同じで触らないファイル（unchanged）: manifest（newFiles）には入るが、置き換え・退避・追加の対象にならない
    {
        fs::remove(fx.src / L"a.txt");   // srcDir から外した体（PruneUnchanged / 差分で最初から取らなかった）
        const ua::Plan p4 = ua::MakePlan(fx.src, fx.install, { "a.txt" });
        CHECK(p4.newFiles.size() == plan.newFiles.size());
        bool inNew = false, inRep = false, inAdd = false;
        for (const auto& f : p4.newFiles) if (f == "a.txt") inNew = true;
        for (const auto& f : p4.replaced) if (f == "a.txt") inRep = true;
        for (const auto& f : p4.added) if (f == "a.txt") inAdd = true;
        CHECK(inNew && !inRep && !inAdd);
        CHECK(p4.replaced.size() == plan.replaced.size() - 1);
        CHECK(p4.backupBytes == plan.backupBytes - std::string("old-a").size());
        const ua::Plan p5 = ua::MakePlan(fx.src, fx.install, { "../evil.txt", ".update_backup/x", "a.txt" });   // 危ないパスは無視
        CHECK(p5.newFiles.size() == plan.newFiles.size());
        Put(fx.src / L"a.txt", "new-a-longer");
    }
    // 空き容量: 現実的でない量は断り、小さければ通る
    {
        ua::Plan huge = plan;
        huge.growBytes = 1ull << 62;
        std::string e;
        CHECK(!ua::CheckDiskSpace(huge, fx.install, e));
        CHECK(e.find("空き容量") != std::string::npos);
        std::string e2;
        CHECK(ua::CheckDiskSpace(plan, fx.install, e2));
    }
    // manifest が無ければ obsolete は作らない（ユーザーのファイルを消さない）
    fs::remove(fx.install / ua::kManifestName);
    const ua::Plan plan2 = ua::MakePlan(fx.src, fx.install);
    CHECK(!plan2.hadOldManifest && plan2.obsolete.empty());
    Cleanup(fx.root, base);
}

static void TestSuccess(const fs::path& base, const std::wstring& dirName, bool unicode)
{
    Fixture fx(base, dirName);
    const ua::Plan plan = ua::MakePlan(fx.src, fx.install);
    std::string err;
    CHECK(ua::CreateBackup(plan, fx.install, fx.backup, err));
    CHECK(Get(fx.backup / L"a.txt") == "old-a");                     // 旧版を退避した
    CHECK(Get(fx.backup / L"locked.dll") == "old-locked");
    CHECK(ua::WriteTextFile(fx.root / L"manifest.new", ua::BuildManifestText(plan), err));
    const ua::BatchParams bp = MakeParams(fx, plan, 4000000000ul);   // 存在しない PID = 待たずに適用
    const fs::path bat = fx.root / L"apply.cmd";
    CHECK(ua::WriteTextFile(bat, ua::BuildBatch(bp), err));
    const std::string text = ua::BuildBatch(bp);
    CHECK(text.find("chcp 65001") != std::string::npos);
    if (unicode) CHECK(text.find("\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E") != std::string::npos);   // 「日本語」が UTF-8 で入っている
    CHECK(RunBatch(bat) >= 0);

    CHECK(Get(fx.install / L"a.txt") == "new-a-longer");
    CHECK(Get(fx.install / L"locked.dll") == "new-locked-longer");
    CHECK(Get(fx.install / L"added.txt") == "new-added");
    CHECK(Get(fx.install / L"assets" / L"newdir" / L"n.png") == "new-n");
    CHECK(Get(fx.install / L"assets" / L"newdir" / L"deep" / L"n2.png") == "new-n2");
    CHECK(Get(fx.install / L"bang!.txt") == "new-bang");             // ! を含む名前でもそのままコピーされる
    CHECK(!Exists(fx.install / L".update_backup" / L"evil.txt"));    // 管理場所は新版からは上書き・追加されない（/XD）
    CHECK(Get(fx.install / ua::kManifestName).find("EVIL") == std::string::npos);   // manifest も新版のものでは置き換わらない（/XF）
    CHECK(!Exists(fx.install / L"assets" / L"gone.png"));            // 新版で消えたファイルは消える
    CHECK(!Exists(fx.install / L"assets" / L"sub" / L"gone2.png"));
    CHECK(!Exists(fx.install / L"assets" / L"sub"));                 // 空になったフォルダも消える
    CHECK(Get(fx.install / L"user_file.txt") == "user");             // ユーザーのファイルは残る
    CHECK(Get(fx.install / L"a.txt") != "<missing>");
    const auto m = ui::ParseManifest(Get(fx.install / ua::kManifestName));
    CHECK(m.size() == 7);                                            // manifest が新版のものに更新された
    const auto res = ui::ParseUpdateResult(Get(fx.result));
    CHECK(res.status == ui::UpdateResult::Status::Ok && res.tag == "v3.0.2" && res.fromVersion == "3.0.1");
    CHECK(Get(fx.backup / L"a.txt") == "old-a");                     // 退避は 1 世代残る
    CHECK(!Exists(bat));                                             // バッチは自分を消す
    Cleanup(fx.root, base);
}

static void TestRollback(const fs::path& base)
{
    Fixture fx(base, L"rollback");
    const ua::Plan plan = ua::MakePlan(fx.src, fx.install);
    std::string err;
    CHECK(ua::CreateBackup(plan, fx.install, fx.backup, err));
    CHECK(ua::WriteTextFile(fx.root / L"manifest.new", ua::BuildManifestText(plan), err));

    // locked.dll を共有無しで開いて、robocopy の上書きを失敗させる
    HANDLE lock = CreateFileW((fx.install / L"locked.dll").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);

    const ua::BatchParams bp = MakeParams(fx, plan, 4000000000ul);
    const fs::path bat = fx.root / L"apply.cmd";
    CHECK(ua::WriteTextFile(bat, ua::BuildBatch(bp), err));
    CHECK(RunBatch(bat) >= 0);
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);

    const auto res = ui::ParseUpdateResult(Get(fx.result));
    CHECK(res.status == ui::UpdateResult::Status::RolledBack);
    CHECK(res.copyExit >= 8);
    CHECK(Get(fx.install / L"a.txt") == "old-a");                    // 先にコピーされた a.txt も元に戻る
    CHECK(Get(fx.install / L"DX12Engine.exe") == "old-exe");
    CHECK(Get(fx.install / L"locked.dll") == "old-locked");
    CHECK(!Exists(fx.install / L"added.txt"));                       // 追加されたファイルは消える
    CHECK(!Exists(fx.install / L"assets" / L"newdir" / L"n.png"));
    CHECK(!Exists(fx.install / L"assets" / L"newdir" / L"deep" / L"n2.png"));
    CHECK(!Exists(fx.install / L"assets" / L"newdir" / L"deep"));    // 追加されたフォルダも（深い順に）消える
    CHECK(!Exists(fx.install / L"assets" / L"newdir"));
    CHECK(Exists(fx.install / L"assets"));                           // 元からあるフォルダは残る
    CHECK(!Exists(fx.install / L"bang!.txt"));
    CHECK(res.fromVersion == "3.0.1");
    CHECK(Get(fx.install / L"assets" / L"gone.png") == "old-gone");  // 新版で消えるファイルも、失敗したときは消さない
    CHECK(Get(fx.install / L"user_file.txt") == "user");
    CHECK(ui::ParseManifest(Get(fx.install / ua::kManifestName)).size() == 5);
    CHECK(Get(fx.install / ua::kManifestName).find("gone.png") != std::string::npos);   // manifest は旧版のまま
    CHECK(!ui::UpdateResultMessage(res).empty());
    Cleanup(fx.root, base);
}

// 前回の退避は、今回の退避が全部できてから消える（途中で失敗したら前回の退避が残る）
static void TestBackupKeepsPrevious(const fs::path& base)
{
    Fixture fx(base, L"backupkeep");
    const ua::Plan plan = ua::MakePlan(fx.src, fx.install);
    const fs::path oldBackup = fx.install / ua::kBackupDirName / L"3.0.0" / L"old.txt";
    Put(oldBackup, "prev-generation");

    // a.txt を共有無しで開いて、退避のコピーを失敗させる
    HANDLE lock = CreateFileW((fx.install / L"a.txt").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    std::string err;
    CHECK(!ua::CreateBackup(plan, fx.install, fx.backup, err));      // 退避に失敗 → 上書きを始めない
    CHECK(!err.empty());
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
    CHECK(Get(oldBackup) == "prev-generation");                      // 前回の退避は残る
    CHECK(!Exists(fx.backup));
    fs::path staging = fx.backup; staging += L".tmp";
    CHECK(!Exists(staging));                                         // 作りかけは片づく

    // 成功すると、前回の世代が消えて今回の 1 世代だけが残る
    CHECK(ua::CreateBackup(plan, fx.install, fx.backup, err));
    CHECK(!Exists(oldBackup) && !Exists(oldBackup.parent_path()));
    CHECK(Get(fx.backup / L"a.txt") == "old-a" && Get(fx.backup / L"DX12Engine.exe") == "old-exe");
    CHECK(!Exists(staging));
    Cleanup(fx.root, base);
}

static void TestWaitForPid(const fs::path& base)
{
    Fixture fx(base, L"waitpid");
    const ua::Plan plan = ua::MakePlan(fx.src, fx.install);
    std::string err;
    CHECK(ua::CreateBackup(plan, fx.install, fx.backup, err));
    CHECK(ua::WriteTextFile(fx.root / L"manifest.new", ua::BuildManifestText(plan), err));

    // 約 4 秒生きる子プロセス（ping）。このプロセスが終わるまで、バッチは上書きを始めてはいけない。
    std::wstring child = L"cmd.exe /c ping -n 5 127.0.0.1 >nul";
    std::vector<wchar_t> cb(child.begin(), child.end()); cb.push_back(L'\0');
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    CHECK(CreateProcessW(nullptr, cb.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi) != FALSE);
    const ULONGLONG t0 = GetTickCount64();
    const ua::BatchParams bp = MakeParams(fx, plan, pi.dwProcessId);
    const fs::path bat = fx.root / L"apply.cmd";
    CHECK(ua::WriteTextFile(bat, ua::BuildBatch(bp), err));
    const long long ms = RunBatch(bat);
    const ULONGLONG childAlive = GetTickCount64() - t0;
    (void)childAlive;
    WaitForSingleObject(pi.hProcess, 10000);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    CHECK(ms >= 2500);   // 待たずに適用していたら 1 秒未満で終わる
    CHECK(ui::ParseUpdateResult(Get(fx.result)).status == ui::UpdateResult::Status::Ok);
    CHECK(Get(fx.install / L"a.txt") == "new-a-longer");
    Cleanup(fx.root, base);
}

// 存在しない PID なら待ちを即抜ける（以前は findstr の引用が壊れ、毎回 waitPidTries 回 = 約 1 分待っていた）。
// 生きている PID なら waitPidTries 回だけ待ってから進む。出力に "Cannot open" が出ない。
static void TestWaitLine(const fs::path& base)
{
    // 日本語・全角括弧・空白・! & ( ) を含むインストール先でも動く
    Fixture fx(base, L"待ち 行（全角） &co! (x)");
    const ua::Plan plan = ua::MakePlan(fx.src, fx.install);
    std::string err;
    CHECK(ua::CreateBackup(plan, fx.install, fx.backup, err));
    CHECK(ua::WriteTextFile(fx.root / L"manifest.new", ua::BuildManifestText(plan), err));

    // 待ちの行の形: 引用符が偶数個（cmd は " の数で引用の開閉を数える）。findstr は使わない。
    const std::string wl = ua::BuildWaitLine(1234);
    CHECK(std::count(wl.begin(), wl.end(), '"') % 2 == 0);
    CHECK(wl.find("findstr") == std::string::npos);
    CHECK(wl.find("find \",\"\"1234\"\",\"") != std::string::npos);

    // 存在しない PID: 10 秒未満で終わる（直す前は約 60 秒）
    {
        ua::BatchParams bp = MakeParams(fx, plan, 4000000000ul);
        bp.waitPidTries = 50;
        bp.applyingFile = fx.root / L"update_applying.txt";
        Put(bp.applyingFile, "tag=v3.0.2\ntime=0\n");
        const fs::path bat = fx.root / L"apply.cmd";
        const fs::path out = fx.root / L"out.txt";
        CHECK(ua::WriteTextFile(bat, ua::BuildBatch(bp), err));
        const long long ms = RunBatch(bat, out);
        std::printf("  dead PID: %lld ms\n", ms);
        CHECK(ms >= 0 && ms < 10000);
        CHECK(Get(out).find("Cannot open") == std::string::npos);
        CHECK(Get(out).find("FINDSTR") == std::string::npos);
        CHECK(ui::ParseUpdateResult(Get(fx.result)).status == ui::UpdateResult::Status::Ok);
        CHECK(!Exists(bp.applyingFile));   // 再起動の前に目印を消す
    }

    // 生きている PID（このテスト自身）: waitPidTries = 3 で、その回数ぶん待ってから進む
    {
        Fixture fx2(base, L"待ち 行 live");
        const ua::Plan plan2 = ua::MakePlan(fx2.src, fx2.install);
        CHECK(ua::CreateBackup(plan2, fx2.install, fx2.backup, err));
        CHECK(ua::WriteTextFile(fx2.root / L"manifest.new", ua::BuildManifestText(plan2), err));
        ua::BatchParams bp = MakeParams(fx2, plan2, GetCurrentProcessId());
        bp.waitPidTries = 3;
        const fs::path bat = fx2.root / L"apply.cmd";
        const fs::path out = fx2.root / L"out.txt";
        CHECK(ua::WriteTextFile(bat, ua::BuildBatch(bp), err));
        const long long ms = RunBatch(bat, out);
        std::printf("  live PID x3: %lld ms\n", ms);
        CHECK(ms >= 1800 && ms < 20000);   // 3 回目で打ち切り = ping 2 回ぶん（約 2 秒）。待たなければ 1 秒未満
        CHECK(Get(out).find("Cannot open") == std::string::npos);
        CHECK(ui::ParseUpdateResult(Get(fx2.result)).status == ui::UpdateResult::Status::Ok);
        Cleanup(fx2.root, base);
    }
    Cleanup(fx.root, base);
}

// 適用中の目印の新しさ判定（5 分以内なら起動を見送る・古ければ無視）
static void TestApplyingMarker()
{
    const std::string m = ua::BuildApplyingMarkerText("v3.4.1", 1000000);
    CHECK(m.find("tag=v3.4.1") != std::string::npos);
    CHECK(ua::IsApplyingMarkerFresh(m, 1000000, 300));
    CHECK(ua::IsApplyingMarkerFresh(m, 1000299, 300));
    CHECK(!ua::IsApplyingMarkerFresh(m, 1000301, 300));    // 5 分より古い
    CHECK(ua::IsApplyingMarkerFresh(m, 999990, 300));      // 時計が少し戻っていても新しい扱い
    CHECK(!ua::IsApplyingMarkerFresh(m, 900000, 300));     // 大きく戻っているものは信用しない
    CHECK(!ua::IsApplyingMarkerFresh("", 1000000, 300));
    CHECK(!ua::IsApplyingMarkerFresh("tag=v1\n", 1000000, 300));
}

int main()
{
    wchar_t tmp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp);
    const fs::path base = fs::path(tmp) / (L"dx12_update_apply_test_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    fs::create_directories(base, ec);

    TestPlan(base);
    TestSuccess(base, L"success", false);
    TestSuccess(base, L"日本語 한국어 (%x) &co!", true);   // 日本語・韓国語・空白・% ・& ・! を含むパス
    TestRollback(base);
    TestBackupKeepsPrevious(base);
    TestWaitForPid(base);
    TestWaitLine(base);
    TestApplyingMarker();

    if (GetEnvironmentVariableW(L"DX12E_TEST_KEEP", nullptr, 0) == 0)
        saferm::RemoveAll(base, ec, base.parent_path());
    else
        std::printf("kept: %ls\n", base.c_str());
    std::printf("UpdateApplyTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
