#include "core/UpdateApply.h"

#include "core/SafeRemove.h"
#include "core/UpdateIntegrity.h"

#include <algorithm>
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

int64_t Mtime(const fs::path& p)
{
    std::error_code ec;
    const auto t = fs::last_write_time(p, ec);
    return ec ? 0 : static_cast<int64_t>(t.time_since_epoch().count());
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

Plan MakePlan(const fs::path& srcDir, const fs::path& installDir)
{
    Plan plan;
    std::error_code ec;
    std::set<std::string> seen;
    for (fs::recursive_directory_iterator it(srcDir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
    {
        if (!it->is_regular_file(ec)) continue;
        const std::string rel = RelUtf8(fs::relative(it->path(), srcDir, ec));
        if (!ui::IsSafeRelPath(rel) || ui::IsUpdaterPrivatePath(rel)) continue;
        if (!seen.insert(ui::LowerAscii(rel)).second) continue;
        plan.newFiles.push_back(rel);
        const fs::path dst = installDir / FromUtf8(rel);
        if (fs::is_regular_file(dst, ec))
        {
            if (ui::FileNeedsBackup(Size(it->path()), Mtime(it->path()), Size(dst), Mtime(dst)))
                plan.replaced.push_back(rel);
        }
        else
        {
            plan.added.push_back(rel);
        }
    }
    std::sort(plan.newFiles.begin(), plan.newFiles.end());

    const fs::path oldManifest = installDir / kManifestName;
    if (fs::is_regular_file(oldManifest, ec))
    {
        plan.hadOldManifest = true;
        plan.obsolete = ui::ComputeObsolete(ui::ParseManifest(ReadAll(oldManifest)), plan.newFiles);
    }
    return plan;
}

bool CreateBackup(const Plan& plan, const fs::path& installDir, const fs::path& backupDir, std::string& err)
{
    std::error_code ec;
    // 古い退避は消す（成功後には今回の 1 世代だけが残る）
    const fs::path backupRoot = installDir / kBackupDirName;
    if (fs::exists(backupRoot, ec))
    {
        saferm::RemoveAll(backupRoot, ec, installDir);
        ec.clear();
    }
    fs::create_directories(backupDir, ec);
    if (ec) { err = "退避先を作れません: " + ec.message(); return false; }

    for (const std::string& rel : plan.replaced)
    {
        const fs::path from = installDir / FromUtf8(rel);
        const fs::path to = backupDir / FromUtf8(rel);
        fs::create_directories(to.parent_path(), ec);
        if (ec) { err = "退避先を作れません: " + rel + ": " + ec.message(); return false; }
        fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
        if (ec) { err = "旧版を退避できません: " + rel + ": " + ec.message(); return false; }
    }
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

std::string BuildBatch(const BatchParams& p)
{
    std::string b;
    auto line = [&](const std::string& s) { b += s; b += "\r\n"; };
    const std::string dst = Win(p.installDir);
    const std::string res = Win(p.resultFile);
    const std::string pidStr = std::to_string(p.pid);

    line("@echo off");
    line("chcp 65001 >nul");   // 以降の行（日本語・韓国語のパス）を UTF-8 として読む
    line("setlocal");
    line("set \"RESULT=" + res + "\"");
    line("set tries=0");
    line(":wait");
    // 本体プロセスの終了を待つ（CSV 出力の ,"PID", に完全一致させる。メモリ使用量の数字に誤一致しないように）。
    line("tasklist /FI \"PID eq " + pidStr + "\" /NH /FO CSV 2>nul | findstr /R /C:\"^\\\"[^\\\"]*\\\",\\\"" + pidStr + "\\\",\" >nul || goto apply");
    line("set /a tries+=1");
    line("if %tries% geq " + std::to_string(p.waitPidTries) + " goto apply");
    line("ping -n 2 127.0.0.1 >nul");
    line("goto wait");

    line(":apply");
    line("set attempt=0");
    line(":copy");
    // /E=サブフォルダ込み /IS,/IT=同じ・変更済みも上書き（ミラーはしない＝ユーザーのファイルは消さない）
    line("robocopy \"" + Win(p.srcDir) + "\" \"" + dst + "\" /E /IS /IT /R:" + std::to_string(p.copyRetries) +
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
    line("goto restart");

    // ---- 失敗: 退避から戻し、追加されたファイルを消す ----
    line(":rollback");
    // 戻すときは /IS /IT を付けない: 上書きされずロックされたままのファイルを、同じ内容で上書きし直そうとして失敗しないように
    // （大きさか更新日時が変わったファイルだけが、退避の旧版で戻る。退避は更新日時を保ったコピー）。
    line("robocopy \"" + Win(p.backupDir) + "\" \"" + dst + "\" /E /R:" + std::to_string(p.copyRetries) +
         " /W:" + std::to_string(p.copyWaitSec) + " /NFL /NDL /NJH /NJS /NP >nul");
    line("set RB=%errorlevel%");
    if (p.plan)
        for (const std::string& rel : p.plan->added)
            line("del /f /q \"" + WinRel(p.installDir, rel) + "\" >nul 2>&1");
    line("if %RB% geq 8 goto rollbackfail");
    line(">\"%RESULT%\" echo status=rolled_back");
    line("goto rollbackdone");
    line(":rollbackfail");
    line(">\"%RESULT%\" echo status=rollback_failed");
    line(":rollbackdone");
    line(">>\"%RESULT%\" echo tag=" + Cmd(p.tag));
    line(">>\"%RESULT%\" echo copy_exit=%CE%");

    line(":restart");
    if (!p.restartExe.empty())
        line("start \"\" \"" + Win(p.restartExe) + "\"");
    line("rmdir /S /Q \"" + Win(p.tmpRoot) + "\" >nul 2>&1");
    line("del \"%~f0\" >nul 2>&1");
    return b;
}

} // namespace dx12e::updateapply
