#pragma once
// エラーの file:line から外部エディタを開くコマンドの組み立て（docs/LUA_POWERUP_PLAN.md E-10 / D-9）。純関数のヘッダオンリー
// （tests/script_editor_launch_test.cpp）。実際の起動は ScriptEditorOpen.cpp（ShellExecuteGuarded 経由）。
//
// 設定（editor_state.json の prefs。エンジン設定窓 > スクリプトエディタ）:
//   script.editor     … auto（既定）/ vscode / rider / notepadpp / system / custom
//   script.editorCmd  … custom のコマンド行（{file} {line} を置き換える）。例: "C:\Tools\ed.exe" --goto "{file}:{line}"
//
// 選び方:
//   auto    … VS Code が見つかれば `code -g file:line`、無ければ既定のアプリで開く（行は指定できない）
//   vscode  … `code -g file:line`（見つからなければ既定のアプリ）
//   rider   … `rider64.exe --line N file`（見つからなければ既定のアプリ）
//   notepadpp … `notepad++.exe file -nN`（見つからなければ既定のアプリ）
//   system  … ファイルに関連づいた既定のアプリ
//   custom  … editorCmd の最初のトークンを実行ファイル、残りを引数にして {file} {line} を置き換える

#include <cctype>
#include <string>

namespace dx12e::scripteditor
{

enum class Kind { Auto, VSCode, Rider, NotepadPP, System, Custom };

inline const char* KindId(Kind k)
{
    switch (k)
    {
    case Kind::VSCode:    return "vscode";
    case Kind::Rider:     return "rider";
    case Kind::NotepadPP: return "notepadpp";
    case Kind::System:    return "system";
    case Kind::Custom:    return "custom";
    default:              return "auto";
    }
}

inline Kind KindFromId(const std::string& s)
{
    if (s == "vscode")    return Kind::VSCode;
    if (s == "rider")     return Kind::Rider;
    if (s == "notepadpp") return Kind::NotepadPP;
    if (s == "system")    return Kind::System;
    if (s == "custom")    return Kind::Custom;
    return Kind::Auto;
}

// 見つかったエディタの実行ファイル（見つからなければ空）。呼び出し側が PATH / 既定の場所から探す。
struct Found
{
    std::string vscode;
    std::string rider;
    std::string notepadpp;
};

struct Launch
{
    bool        ok = false;       // false = 開けない（ファイル名が空など）
    bool        viaShell = false; // true = exe はファイル自体（ShellExecute の "open" に任せる）。args は空
    std::string exe;
    std::string args;
    std::string describe;         // ログ・テスト用の 1 行（"exe args"）
    Kind        used = Kind::System;   // 実際に使った方式（見つからず縮退したら System）
};

namespace detail
{
inline std::string Quote(const std::string& s) { return "\"" + s + "\""; }

inline std::string Replace(std::string s, const std::string& from, const std::string& to)
{
    std::size_t p = 0;
    while ((p = s.find(from, p)) != std::string::npos) { s.replace(p, from.size(), to); p += to.size(); }
    return s;
}

// コマンド行の最初のトークン（"..." で囲めば空白を含められる）と、残り
inline bool SplitCommand(const std::string& cmd, std::string& exe, std::string& rest)
{
    std::size_t i = 0;
    while (i < cmd.size() && std::isspace(static_cast<unsigned char>(cmd[i]))) ++i;
    if (i >= cmd.size()) return false;
    if (cmd[i] == '"')
    {
        const std::size_t e = cmd.find('"', i + 1);
        if (e == std::string::npos) return false;
        exe = cmd.substr(i + 1, e - i - 1);
        rest = cmd.substr(e + 1);
    }
    else
    {
        std::size_t e = i;
        while (e < cmd.size() && !std::isspace(static_cast<unsigned char>(cmd[e]))) ++e;
        exe = cmd.substr(i, e - i);
        rest = cmd.substr(e);
    }
    while (!rest.empty() && std::isspace(static_cast<unsigned char>(rest.front()))) rest.erase(rest.begin());
    return !exe.empty();
}
} // namespace detail

// file = 開くファイルの絶対パス。line = 1 始まり（0 以下は行指定なし）。
inline Launch Build(Kind kind, const std::string& customCmd, const std::string& file, int line, const Found& found)
{
    Launch r;
    if (file.empty()) return r;
    const std::string lineStr = std::to_string(line > 0 ? line : 1);

    auto shell = [&]() {
        r.ok = true; r.viaShell = true; r.exe = file; r.args.clear(); r.used = Kind::System;
        r.describe = "open " + detail::Quote(file);
    };
    auto tool = [&](Kind k, const std::string& exe, const std::string& args) {
        r.ok = true; r.viaShell = false; r.exe = exe; r.args = args; r.used = k;
        r.describe = detail::Quote(exe) + " " + args;
    };

    if (kind == Kind::Auto) kind = !found.vscode.empty() ? Kind::VSCode : Kind::System;

    switch (kind)
    {
    case Kind::VSCode:
        if (found.vscode.empty()) { shell(); break; }
        tool(Kind::VSCode, found.vscode, "-g " + detail::Quote(file + ":" + lineStr));
        break;
    case Kind::Rider:
        if (found.rider.empty()) { shell(); break; }
        tool(Kind::Rider, found.rider, "--line " + lineStr + " " + detail::Quote(file));
        break;
    case Kind::NotepadPP:
        if (found.notepadpp.empty()) { shell(); break; }
        tool(Kind::NotepadPP, found.notepadpp, detail::Quote(file) + " -n" + lineStr);
        break;
    case Kind::Custom:
    {
        std::string exe, rest;
        if (!detail::SplitCommand(customCmd, exe, rest)) { shell(); break; }
        rest = detail::Replace(rest, "{file}", file);
        rest = detail::Replace(rest, "{line}", lineStr);
        exe  = detail::Replace(exe, "{file}", file);
        tool(Kind::Custom, exe, rest);
        break;
    }
    case Kind::System:
    default:
        shell();
        break;
    }
    return r;
}

// 実行ファイルが .cmd / .bat か（cmd.exe 経由で起動される）。
inline bool IsBatchFile(const std::string& exe)
{
    if (exe.size() < 4) return false;
    std::string ext = exe.substr(exe.size() - 4);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".cmd" || ext == ".bat";
}

// .cmd / .bat は cmd.exe が引数を解釈する。'%' はそこで環境変数として展開されてしまう（引用符の中でも）ので、
// パス（引数）に '%' が入るときは起動しない。戻り値 true = 起動してはいけない。
inline bool UnsafeForCmdShell(const Launch& l)
{
    if (!l.ok || l.viaShell || !IsBatchFile(l.exe)) return false;
    return l.exe.find('%') != std::string::npos || l.args.find('%') != std::string::npos;
}

// エラー文の位置（"components/Door.lua" 等）を、プロジェクト内の絶対パスへ。
// candidates は探す順（assets のフォルダ → プロジェクトのルート）。'..' や絶対パスで外へ出る指定は拒否する（呼び出し側が
// 実在確認と正規化済みの親を渡す前提で、ここは文字列の検査だけ）。
inline bool IsSafeRelativePath(const std::string& rel)
{
    if (rel.empty()) return false;
    if (rel.size() >= 2 && rel[1] == ':') return false;      // ドライブ指定
    if (rel.front() == '/' || rel.front() == '\\') return false;
    std::string seg;
    for (std::size_t i = 0; i <= rel.size(); ++i)
    {
        if (i == rel.size() || rel[i] == '/' || rel[i] == '\\')
        {
            if (seg == "..") return false;
            seg.clear();
        }
        else seg += rel[i];
    }
    return true;
}

} // namespace dx12e::scripteditor
