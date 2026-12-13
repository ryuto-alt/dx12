// 外部エディタを開くコマンドの組み立て（editor/ScriptEditorLaunch.h。ヘッダオンリー）のテスト。
// docs/LUA_POWERUP_PLAN.md E-10 / D-9。実際には起動せず、組み立てたコマンドの文字列を確かめる。

#include "editor/ScriptEditorLaunch.h"

#include <cstdio>
#include <string>

using namespace dx12e::scripteditor;

static int g_checks = 0, g_failed = 0;
#define CHECK(cond, msg) do { ++g_checks; if (!(cond)) { ++g_failed; std::printf("  NG: %s  (%s:%d)\n", msg, __FILE__, __LINE__); } } while (0)

int main()
{
    const std::string file = "C:\\proj\\assets\\components\\Door.lua";
    Found all;
    all.vscode    = "C:\\Code\\Code.exe";
    all.rider     = "C:\\Rider\\rider64.exe";
    all.notepadpp = "C:\\npp\\notepad++.exe";
    const Found none;

    // 自動: VS Code があれば code -g file:line
    {
        const Launch l = Build(Kind::Auto, "", file, 12, all);
        CHECK(l.ok && !l.viaShell && l.used == Kind::VSCode, "auto は VS Code を優先");
        CHECK(l.exe == all.vscode, "exe");
        CHECK(l.args == "-g \"C:\\proj\\assets\\components\\Door.lua:12\"", "args は -g \"file:line\"");
        CHECK(l.describe == "\"C:\\Code\\Code.exe\" -g \"C:\\proj\\assets\\components\\Door.lua:12\"", "describe");
    }
    // 自動: 無ければ既定のアプリ
    {
        const Launch l = Build(Kind::Auto, "", file, 12, none);
        CHECK(l.ok && l.viaShell && l.used == Kind::System && l.exe == file && l.args.empty(), "VS Code が無ければ既定のアプリ（ファイルをそのまま開く）");
    }
    // Rider / Notepad++
    {
        const Launch r = Build(Kind::Rider, "", file, 7, all);
        CHECK(r.args == "--line 7 \"C:\\proj\\assets\\components\\Door.lua\"", "Rider は --line N file");
        const Launch n = Build(Kind::NotepadPP, "", file, 7, all);
        CHECK(n.args == "\"C:\\proj\\assets\\components\\Door.lua\" -n7", "Notepad++ は file -nN");
        CHECK(Build(Kind::Rider, "", file, 7, none).viaShell, "Rider が無ければ既定のアプリへ縮退");
        CHECK(Build(Kind::NotepadPP, "", file, 7, none).viaShell, "Notepad++ が無ければ既定のアプリへ縮退");
        CHECK(Build(Kind::VSCode, "", file, 7, none).viaShell, "VS Code 指定でも見つからなければ既定のアプリへ縮退");
    }
    // 既定のアプリ指定は、VS Code があっても使わない
    {
        const Launch l = Build(Kind::System, "", file, 3, all);
        CHECK(l.viaShell && l.used == Kind::System, "system は常に既定のアプリ");
    }
    // 任意のコマンド
    {
        const Launch l = Build(Kind::Custom, "\"C:\\Tools\\My Editor\\ed.exe\" --goto \"{file}:{line}\" --new", file, 42, all);
        CHECK(l.ok && l.used == Kind::Custom, "custom");
        CHECK(l.exe == "C:\\Tools\\My Editor\\ed.exe", "空白を含む実行ファイル（引用符で囲む）");
        CHECK(l.args == "--goto \"C:\\proj\\assets\\components\\Door.lua:42\" --new", "{file} {line} が置き換わる");
        const Launch l2 = Build(Kind::Custom, "ed.exe +{line} {file}", file, 5, all);
        CHECK(l2.exe == "ed.exe" && l2.args == "+5 C:\\proj\\assets\\components\\Door.lua", "引用符なしの実行ファイル");
        CHECK(Build(Kind::Custom, "", file, 5, all).viaShell, "custom が空なら既定のアプリへ縮退");
        CHECK(Build(Kind::Custom, "\"unterminated", file, 5, all).viaShell, "壊れたコマンドは既定のアプリへ縮退");
    }
    // 行が 0 以下 / ファイル空
    {
        CHECK(Build(Kind::Auto, "", file, 0, all).args.find(":1\"") != std::string::npos, "行が 0 以下なら 1 行目");
        CHECK(!Build(Kind::Auto, "", "", 5, all).ok, "ファイルが空なら組み立てない");
    }
    // 設定 id の往復
    {
        for (Kind k : { Kind::Auto, Kind::VSCode, Kind::Rider, Kind::NotepadPP, Kind::System, Kind::Custom })
            CHECK(KindFromId(KindId(k)) == k, "id の往復");
        CHECK(KindFromId("unknown") == Kind::Auto, "未知の id は auto");
    }
    // .cmd / .bat は cmd.exe が '%' を展開する → パスに '%' があれば起動しない
    {
        Found cmdFound = all;
        cmdFound.vscode = "C:\\Code\\bin\\code.cmd";
        const Launch ok = Build(Kind::VSCode, "", file, 3, cmdFound);
        CHECK(IsBatchFile(ok.exe) && !UnsafeForCmdShell(ok), ".cmd でもパスに % が無ければ起動してよい");
        const Launch bad = Build(Kind::VSCode, "", "C:\\proj\\100%\\Door.lua", 3, cmdFound);
        CHECK(UnsafeForCmdShell(bad), ".cmd でパスに % があれば起動しない");
        const Launch exeOk = Build(Kind::VSCode, "", "C:\\proj\\100%\\Door.lua", 3, all);
        CHECK(!UnsafeForCmdShell(exeOk), ".exe は cmd.exe を通らないので % があっても構わない");
        const Launch cust = Build(Kind::Custom, "\"C:\\t\\ed.BAT\" {file}", "C:\\p\\%PATH%\\a.lua", 1, all);
        CHECK(UnsafeForCmdShell(cust), "custom の .BAT も同じ（大文字小文字を問わない）");
    }
    // 相対パスの安全検査
    {
        CHECK(IsSafeRelativePath("components/Door.lua"), "通常の相対パス");
        CHECK(!IsSafeRelativePath("../x.lua"), "..");
        CHECK(!IsSafeRelativePath("a/../../x.lua"), "途中の ..");
        CHECK(!IsSafeRelativePath("C:/x.lua"), "ドライブ指定");
        CHECK(!IsSafeRelativePath("/etc/x.lua"), "先頭スラッシュ");
        CHECK(!IsSafeRelativePath(""), "空");
    }

    if (g_failed == 0) { std::printf("ScriptEditorLaunchTests: %d チェックすべて通過\n", g_checks); return 0; }
    std::printf("ScriptEditorLaunchTests: %d 件 NG（%d チェック中）\n", g_failed, g_checks);
    return 1;
}
