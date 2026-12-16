#include "core/UpdateApply.h"

#include "core/SafeRemove.h"
#include "core/UpdateIntegrity.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <set>

namespace fs = std::filesystem;
namespace ui = dx12e::updateintegrity;

namespace dx12e::updateapply
{
namespace
{
std::string ReadAll(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// fs::path の相対パス → "a/b/c"（UTF-8）
std::string RelUtf8(const fs::path& rel)
{
    return ui::NormalizeRelPath(PathToUtf8(rel));
}

fs::path FromUtf8(const std::string& s)
{
    return fs::path(std::u8string(s.begin(), s.end()));
}

uint64_t Size(const fs::path& p)
{
    std::error_code ec;
    const auto s = fs::file_size(p, ec);
    return ec ? 0 : static_cast<uint64_t>(s);
}

// cmd.exe のバッチへ埋める文字列: % を %% にする（パスは必ず "..." で囲んで使う。" は Windows のパスに使えない）。
std::string Cmd(const std::string& s)
{
    std::string o;
    for (char c : s) { if (c == '%') o += "%%"; else o += c; }
    return o;
}

std::string Win(const fs::path& p)
{
    fs::path q = p;
    q.make_preferred();
    return Cmd(PathToUtf8(q));
}

std::string WinRel(const fs::path& base, const std::string& rel)
{
    fs::path q = base / FromUtf8(rel);
    return Win(q);
}
} // namespace

std::string PathToUtf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

Plan MakePlan(const fs::path& srcDir, const fs::path& installDir, const std::vector<std::string>& unchanged)
{
    Plan plan;
    std::error_code ec;
    std::set<std::string> seen, seenDirs;
    uint64_t newTotal = 0, oldTotal = 0;
    for (fs::recursive_directory_iterator it(srcDir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
    {
        if (!it->is_regular_file(ec)) continue;
        const std::string rel = RelUtf8(fs::relative(it->path(), srcDir, ec));
        if (!ui::IsSafeRelPath(rel) || ui::IsUpdaterPrivatePath(rel)) continue;
        if (!seen.insert(ui::LowerAscii(rel)).second) continue;
        plan.newFiles.push_back(rel);
        newTotal += Size(it->path());
        const fs::path dst = installDir / FromUtf8(rel);
        if (fs::is_regular_file(dst, ec))
        {
            // 大きさ・更新日時が同じでも省かない（戻すときに「旧版がある」ことを前提にできるように）
            plan.replaced.push_back(rel);
            const uint64_t os = Size(dst);
            plan.backupBytes += os;
            oldTotal += os;
        }
        else
        {
            plan.added.push_back(rel);
            // 新しく作られるフォルダ（失敗したら消す）
            for (std::string d = rel; d.find_last_of('/') != std::string::npos;)
            {
                d.erase(d.find_last_of('/'));
                if (fs::exists(installDir / FromUtf8(d), ec)) break;   // ここから上は元からある
                seenDirs.insert(d);
            }
        }
    }
    // 内容が同じで触らないファイル: 新版の一覧（manifest）には入れるが、置き換え・退避の対象にはしない。
    for (const std::string& u : unchanged)
    {
        const std::string rel = ui::NormalizeRelPath(u);
        if (!ui::IsSafeRelPath(rel) || ui::IsUpdaterPrivatePath(rel)) continue;
        if (!seen.insert(ui::LowerAscii(rel)).second) continue;
        plan.newFiles.push_back(rel);
        newTotal += Size(installDir / FromUtf8(rel));
        oldTotal += Size(installDir / FromUtf8(rel));
    }
    std::sort(plan.newFiles.begin(), plan.newFiles.end());
    plan.addedDirs.assign(seenDirs.begin(), seenDirs.end());
    std::sort(plan.addedDirs.begin(), plan.addedDirs.end(), [](const std::string& a, const std::string& b) {
        const auto da = std::count(a.begin(), a.end(), '/'), db = std::count(b.begin(), b.end(), '/');
        return da != db ? da > db : a > b;   // 深い順
    });
    plan.growBytes = newTotal > oldTotal ? newTotal - oldTotal : 0;

    const fs::path oldManifest = installDir / kManifestName;
    if (fs::is_regular_file(oldManifest, ec))
    {
        plan.hadOldManifest = true;
        plan.obsolete = ui::ComputeObsolete(ui::ParseManifest(ReadAll(oldManifest)), plan.newFiles);
    }
    return plan;
}

std::vector<std::string> FindForbiddenPaths(const fs::path& srcDir)
{
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(srcDir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
    {
        const std::string rel = RelUtf8(fs::relative(it->path(), srcDir, ec));
        if (ui::IsUpdaterPrivatePath(rel)) out.push_back(rel);
    }
    return out;
}

bool CheckDiskSpace(const Plan& plan, const fs::path& installDir, std::string& err)
{
    std::error_code ec;
    const fs::space_info si = fs::space(installDir, ec);
    if (ec) return true;   // 調べられないときは止めない（コピー失敗は後段が扱う）
    const uint64_t need = ui::RequiredFreeBytes(plan.backupBytes, plan.growBytes);
    if (static_cast<uint64_t>(si.available) >= need) return true;
    err = "インストール先の空き容量が足りません（必要 約 " + std::to_string(need / (1024 * 1024)) + " MB / 空き " +
          std::to_string(static_cast<uint64_t>(si.available) / (1024 * 1024)) + " MB）。空きを作ってからもう一度お試しください。";
    return false;
}

bool CreateBackup(const Plan& plan, const fs::path& installDir, const fs::path& backupDir, std::string& err)
{
    std::error_code ec;
    const fs::path backupRoot = installDir / kBackupDirName;
    fs::path staging = backupDir;
    staging += L".tmp";

    // 前回の途中の残りだけ消す。★前回の退避（ほかの版のフォルダ）は、今回の退避が全部できてから消す。
    if (fs::exists(staging, ec)) { saferm::RemoveAll(staging, ec, installDir); ec.clear(); }
    fs::create_directories(staging, ec);
    if (ec) { err = "退避先を作れません: " + ec.message(); return false; }

    auto fail = [&](const std::string& msg) {
        std::error_code e2;
        saferm::RemoveAll(staging, e2, installDir);   // 今回の作りかけだけ消す（前回の退避は残す）
        err = msg;
        return false;
    };
    for (const std::string& rel : plan.replaced)
    {
        const fs::path from = installDir / FromUtf8(rel);
        const fs::path to = staging / FromUtf8(rel);
        fs::create_directories(to.parent_path(), ec);
        if (ec) return fail("退避先を作れません: " + rel + ": " + ec.message());
        fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
        if (ec) return fail("旧版を退避できません: " + rel + ": " + ec.message());
    }

    // 今回の退避がそろった。古い退避（今回の作業フォルダ以外）を消し、名前を付け替える。
    if (fs::exists(backupRoot, ec))
    {
        std::vector<fs::path> olds;
        for (fs::directory_iterator it(backupRoot, ec), end; !ec && it != end; it.increment(ec))
            if (it->path() != staging) olds.push_back(it->path());
        ec.clear();
        for (const fs::path& o : olds)
        {
            std::error_code e3;
            saferm::RemoveAll(o, e3, installDir);
        }
    }
    fs::rename(staging, backupDir, ec);
    if (ec) return fail("退避の名前を付けられません: " + ec.message());
    return true;
}

std::string BuildManifestText(const Plan& plan)
{
    return ui::SerializeManifest(plan.newFiles);
}

bool WriteTextFile(const fs::path& path, const std::string& utf8, std::string& err)
{
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) { err = "書き込めません: " + PathToUtf8(path); return false; }
    f.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
    f.close();
    if (!f) { err = "書き込みに失敗しました: " + PathToUtf8(path); return false; }
    return true;
}

std::string BuildWaitLine(unsigned long pid)
{
    // ★cmd.exe は \" をエスケープとして扱わず、" の数だけで引用の開閉を数える。findstr /C:"^\"...\"" のように書くと
    //   引用の状態が反転し、後ろの ">nul || goto apply" が findstr の引数になって goto apply に進めない（実測）。
    //   find は "" を 1 個の " として検索文字列に埋められ、引用符の数が偶数になるので、後ろの演算子が引用の外に出る。
    //   CSV の ,"PID", に完全一致させる（メモリ使用量の数字に誤一致しないように）。
    const std::string n = std::to_string(pid);
    return "tasklist /FI \"PID eq " + n + "\" /NH /FO CSV 2>nul | find \",\"\"" + n + "\"\",\" >nul || goto apply";
}

std::string BuildApplyingMarkerText(const std::string& tag, long long unixSeconds)
{
    return "tag=" + tag + "\ntime=" + std::to_string(unixSeconds) + "\n";
}

bool IsApplyingMarkerFresh(const std::string& text, long long nowUnixSeconds, int maxAgeSec)
{
    const size_t pos = text.find("time=");
    if (pos == std::string::npos) return false;
    char* end = nullptr;
    const long long t = std::strtoll(text.c_str() + pos + 5, &end, 10);
    if (end == text.c_str() + pos + 5) return false;
    const long long age = nowUnixSeconds - t;
    return age >= -60 && age <= maxAgeSec;   // 時計が少し戻っていても新しい扱い。5 分より古ければ無視
}

std::string BuildBatch(const BatchParams& p)
{
    std::string b;
    auto line = [&](const std::string& s) { b += s; b += "\r\n"; };
    const std::string dst = Win(p.installDir);
    const std::string res = Win(p.resultFile);

    line("@echo off");
    line("chcp 65001 >nul");   // 以降の行（日本語・韓国語のパス）を UTF-8 として読む
    line("setlocal DisableDelayedExpansion");   // ! を含むパス（"Game!"）が展開されないように（既定でも OFF だが、レジストリ設定で ON にされていても守る）
    line("set \"RESULT=" + res + "\"");
    line("set tries=0");
    line(":wait");
    // 本体プロセスの終了を待つ（CSV 出力の ,"PID", に完全一致させる。メモリ使用量の数字に誤一致しないように）。
    line(BuildWaitLine(p.pid));
    line("set /a tries+=1");
    line("if %tries% geq " + std::to_string(p.waitPidTries) + " goto apply");
    line("ping -n 2 127.0.0.1 >nul");
    line("goto wait");

    line(":apply");
    line("set attempt=0");
    line(":copy");
    // /E=サブフォルダ込み /IS,/IT=同じ・変更済みも上書き（ミラーはしない＝ユーザーのファイルは消さない）
    // /XD /XF: 更新が自分で管理する場所（退避と manifest）は、新版の側に同名があっても上書きしない（展開の時点でも拒否している）
    line("robocopy \"" + Win(p.srcDir) + "\" \"" + dst + "\" /E /IS /IT /XD " + kBackupDirName + " /XF " + kManifestName +
         " /R:" + std::to_string(p.copyRetries) +
         " /W:" + std::to_string(p.copyWaitSec) + " /NFL /NDL /NJH /NJS /NP >nul");
    line("set CE=%errorlevel%");
    // robocopy の終了コードは 8 以上が失敗（updateintegrity::InterpretRobocopyExit と同じ）
    // ★ set は ERRORLEVEL を 0 に戻すので "if errorlevel 8" は使えない（実測）。保存した値で比べる。
    line("if %CE% geq 8 goto copyfail");
    line("goto copyok");
    line(":copyfail");
    line("set /a attempt+=1");
    line("if %attempt% geq " + std::to_string(p.copyAttempts) + " goto rollback");
    line("ping -n 3 127.0.0.1 >nul");
    line("goto copy");

    // ---- 成功: 新版で消えたファイルを消し、manifest を更新する ----
    line(":copyok");
    if (p.plan)
    {
        std::set<std::string> dirs;   // 空になったかもしれないフォルダ（深い順に rd。空でなければ rd は何もしない）
        for (const std::string& rel : p.plan->obsolete)
        {
            line("del /f /q \"" + WinRel(p.installDir, rel) + "\" >nul 2>&1");
            std::string d = rel;
            for (size_t s = d.find_last_of('/'); s != std::string::npos; s = d.find_last_of('/'))
            {
                d.erase(s);
                dirs.insert(d);
            }
        }
        std::vector<std::string> ordered(dirs.begin(), dirs.end());
        std::sort(ordered.begin(), ordered.end(), [](const std::string& a, const std::string& c) {
            const auto da = std::count(a.begin(), a.end(), '/'), dc = std::count(c.begin(), c.end(), '/');
            return da != dc ? da > dc : a > c;
        });
        for (const std::string& d : ordered)
            line("rd \"" + WinRel(p.installDir, d) + "\" >nul 2>&1");
    }
    line("copy /y \"" + Win(p.newManifestFile) + "\" \"" + dst + "\\" + kManifestName + "\" >nul 2>&1");
    line(">\"%RESULT%\" echo status=ok");
    line(">>\"%RESULT%\" echo tag=" + Cmd(p.tag));
    line(">>\"%RESULT%\" echo copy_exit=%CE%");
    line(">>\"%RESULT%\" echo from_version=" + Cmd(p.fromVersion));
    line("goto restart");

    // ---- 失敗: 退避から戻し、追加されたファイルを消す ----
    line(":rollback");
    // 戻すときは /IS /IT を付けない: 上書きされずロックされたままのファイルを、同じ内容で上書きし直そうとして失敗しないように
    // （大きさか更新日時が変わったファイルだけが、退避の旧版で戻る。退避は更新日時を保ったコピー）。
    // 退避は置き換わるファイルのすべて（大きさ・日時が同じものも含む）なので、上書きされたものは必ず旧版がある。
    line("robocopy \"" + Win(p.backupDir) + "\" \"" + dst + "\" /E /R:" + std::to_string(p.copyRetries) +
         " /W:" + std::to_string(p.copyWaitSec) + " /NFL /NDL /NJH /NJS /NP >nul");
    line("set RB=%errorlevel%");
    if (p.plan)
    {
        for (const std::string& rel : p.plan->added)
            line("del /f /q \"" + WinRel(p.installDir, rel) + "\" >nul 2>&1");
        // 新しく作られたフォルダを深い順に消す（rd は空のときだけ消す。ユーザーのファイルが入っていれば残る）
        for (const std::string& d : p.plan->addedDirs)
            line("rd \"" + WinRel(p.installDir, d) + "\" >nul 2>&1");
    }
    line("if %RB% geq 8 goto rollbackfail");
    line(">\"%RESULT%\" echo status=rolled_back");
    line("goto rollbackdone");
    line(":rollbackfail");
    line(">\"%RESULT%\" echo status=rollback_failed");
    line(":rollbackdone");
    line(">>\"%RESULT%\" echo tag=" + Cmd(p.tag));
    line(">>\"%RESULT%\" echo copy_exit=%CE%");
    line(">>\"%RESULT%\" echo from_version=" + Cmd(p.fromVersion));

    line(":restart");
    if (!p.applyingFile.empty())
        line("del /f /q \"" + Win(p.applyingFile) + "\" >nul 2>&1");   // 成功・ロールバックのどちらでも、再起動の前に消す
    if (!p.restartExe.empty())
        line("start \"\" \"" + Win(p.restartExe) + "\"");
    line("rmdir /S /Q \"" + Win(p.tmpRoot) + "\" >nul 2>&1");
    line("del \"%~f0\" >nul 2>&1");
    return b;
}

} // namespace dx12e::updateapply
