#include "editor/ScriptEditorOpen.h"
#include "editor/EditorPrefs.h"
#include "core/Logger.h"
#include "core/VirtualGuard.h"

#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <vector>

namespace dx12e::scripteditor
{

namespace fs = std::filesystem;

namespace
{
std::string Env(const char* name)
{
    char* v = nullptr; std::size_t n = 0;
    std::string r;
    if (_dupenv_s(&v, &n, name) == 0 && v) r = v;
    std::free(v);
    return r;
}

bool FileExists(const fs::path& p)
{
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

// PATH から names のどれかを探す
std::string FindOnPath(const std::vector<std::string>& names)
{
    const std::string path = Env("PATH");
    std::size_t b = 0;
    while (b <= path.size())
    {
        std::size_t e = path.find(';', b);
        if (e == std::string::npos) e = path.size();
        const std::string dir = path.substr(b, e - b);
        b = e + 1;
        if (dir.empty()) continue;
        for (const std::string& n : names)
        {
            const fs::path p = fs::path(dir) / n;
            if (FileExists(p)) return p.string();
        }
    }
    return {};
}

std::string FindVsCode()
{
    // code.cmd は <インストール先>\bin\code.cmd。実体の Code.exe を直接起動する（cmd の窓が出ない）
    const std::string cmd = FindOnPath({"code.cmd", "code.exe"});
    if (!cmd.empty())
    {
        const fs::path p(cmd);
        if (p.extension() == ".exe") return p.string();
        const fs::path exe = p.parent_path().parent_path() / "Code.exe";
        if (FileExists(exe)) return exe.string();
        return cmd;
    }
    for (const std::string& base : { Env("LOCALAPPDATA") + "\\Programs\\Microsoft VS Code\\Code.exe",
                                     Env("ProgramFiles") + "\\Microsoft VS Code\\Code.exe" })
        if (base.size() > 12 && FileExists(base)) return base;
    return {};
}

std::string FindRider()
{
    const std::string onPath = FindOnPath({"rider64.exe", "rider.cmd", "rider.exe"});
    if (!onPath.empty()) return onPath;
    const std::string toolbox = Env("LOCALAPPDATA") + "\\JetBrains\\Toolbox\\scripts\\rider.cmd";
    if (toolbox.size() > 30 && FileExists(toolbox)) return toolbox;
    // Program Files\JetBrains\JetBrains Rider <版>\bin\rider64.exe
    std::error_code ec;
    const fs::path jb = fs::path(Env("ProgramFiles")) / "JetBrains";
    if (fs::is_directory(jb, ec))
        for (const auto& d : fs::directory_iterator(jb, ec))
        {
            const fs::path exe = d.path() / "bin" / "rider64.exe";
            if (FileExists(exe)) return exe.string();
        }
    return {};
}

std::string FindNotepadPP()
{
    for (const std::string& p : { Env("ProgramFiles") + "\\Notepad++\\notepad++.exe",
                                  Env("ProgramFiles(x86)") + "\\Notepad++\\notepad++.exe" })
        if (p.size() > 20 && FileExists(p)) return p;
    return FindOnPath({"notepad++.exe"});
}

std::wstring Widen(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? static_cast<std::size_t>(n) : 0, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    if (!w.empty()) w.pop_back();
    return w;
}

// dir が root の内側か（どちらも実在するパスとして正規化して前方一致）
bool IsInside(const fs::path& file, const std::string& rootStr)
{
    if (rootStr.empty()) return false;
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(fs::path(rootStr), ec);
    const fs::path f    = fs::weakly_canonical(file, ec);
    if (ec) return false;
    auto ri = root.begin(), fi = f.begin();
    for (; ri != root.end(); ++ri, ++fi)
    {
        if (fi == f.end()) return false;
        if (ri->empty()) continue;   // 末尾の区切り
        if (_wcsicmp(ri->c_str(), fi->c_str()) != 0) return false;   // Windows のパスは大文字小文字を区別しない
    }
    return true;
}
} // namespace

const Found& DetectEditors()
{
    static const Found found = [] {
        Found f;
        f.vscode    = FindVsCode();
        f.rider     = FindRider();
        f.notepadpp = FindNotepadPP();
        return f;
    }();
    return found;
}

Kind GetKind() { return KindFromId(prefs::GetString("script.editor", "auto")); }
void SetKind(Kind k) { prefs::SetString("script.editor", KindId(k)); }
std::string GetCustomCommand() { return prefs::GetString("script.editorCmd", ""); }
void SetCustomCommand(const std::string& cmd) { prefs::SetString("script.editorCmd", cmd); }

Launch BuildFromPrefs(const std::string& absFile, int line)
{
    return Build(GetKind(), GetCustomCommand(), absFile, line, DetectEditors());
}

OpenResult OpenAt(const std::string& file, int line, const std::string& assetsDir, const std::string& projectRoot)
{
    OpenResult r;
    if (file.empty()) { r.reason = "ファイル名がありません"; return r; }

    // 絶対パスはプロジェクト内のものだけ。相対パスは assets → プロジェクトルートの順に探す
    fs::path abs;
    const bool isAbs = fs::path(file).is_absolute();
    if (isAbs)
    {
        const fs::path p(file);
        if (!IsInside(p, assetsDir) && !IsInside(p, projectRoot))
        {
            r.reason = "プロジェクトの外のファイルは開きません: " + file;
            return r;
        }
        if (FileExists(p)) abs = p;
    }
    else
    {
        if (!IsSafeRelativePath(file)) { r.reason = "開けない場所の指定です: " + file; return r; }
        for (const std::string& base : { assetsDir, projectRoot })
        {
            if (base.empty()) continue;
            const fs::path p = fs::path(base) / file;
            if (FileExists(p) && IsInside(p, base)) { abs = p; break; }
        }
    }
    if (abs.empty()) { r.reason = "ファイルが見つかりません: " + file; return r; }
    r.path = abs.make_preferred().string();

    const Launch l = BuildFromPrefs(r.path, line);
    if (!l.ok) { r.reason = "起動コマンドを組み立てられませんでした"; return r; }
    r.built   = true;
    r.command = l.describe;
    Logger::Info("[外部エディタ] {}", l.describe);

    if (guard::Blocked(r.path.c_str()))
    {
        r.reason = "仮想入力モード中（またはテスト中）のため起動しませんでした";
        return r;
    }
    // .cmd / .bat は cmd.exe が引数の % を展開する。パスに % があれば起動せず理由を返す
    if (UnsafeForCmdShell(l))
    {
        r.reason = "パスに % が含まれ、エディタの起動が .cmd / .bat 経由のため安全に開けません（フォルダ名の % を避けるか、エンジン設定でエディタを変えてください）";
        return r;
    }
    const std::wstring exe  = Widen(l.exe);
    const std::wstring args = Widen(l.args);
    const std::wstring dir  = Widen(fs::path(r.path).parent_path().string());
    if (l.viaShell)
    {
        // 既定のアプリ: ファイルに対して "open" は使わない（.lua に関連づいた実行ファイルが直接動いてしまう）。
        // 編集用の動詞 "edit" を先に試し、だめなら notepad.exe で開く。
        HINSTANCE h = ShellExecuteW(nullptr, L"edit", exe.c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL);
        r.launched = reinterpret_cast<INT_PTR>(h) > 32;
        if (!r.launched)
        {
            const std::wstring quoted = L"\"" + exe + L"\"";
            h = ShellExecuteW(nullptr, L"open", L"notepad.exe", quoted.c_str(), dir.c_str(), SW_SHOWNORMAL);
            r.launched = reinterpret_cast<INT_PTR>(h) > 32;
        }
        if (!r.launched) r.reason = "エディタを起動できませんでした（既定のアプリも notepad も開けませんでした）";
        return r;
    }
    const HINSTANCE h = ShellExecuteW(nullptr, L"open", exe.c_str(), args.empty() ? nullptr : args.c_str(),
                                      dir.c_str(), SW_SHOWNORMAL);
    r.launched = reinterpret_cast<INT_PTR>(h) > 32;
    if (!r.launched) r.reason = "エディタを起動できませんでした（ShellExecute が失敗）";
    return r;
}

} // namespace dx12e::scripteditor
