#include "core/PathResolver.h"

#include "core/vfs/Vfs.h"

#include <Windows.h>
#include <filesystem>

namespace fs = std::filesystem;

namespace dx12e
{
namespace
{
// fs::path -> UTF-8 の std::string('/' 区切り)。VFS は UTF-8 前提(WideToUtf8/Utf8ToWide)なので
// パスのプレフィックス文字列も UTF-8 に揃える。generic_string() は ACP を返し、非 ASCII
// フォルダ("新しいフォルダー"等)で pak キーのプレフィックス剥がしが一致しなくなる。
std::string Utf8Generic(const fs::path& p)
{
    const std::u8string u8 = p.generic_u8string();
    return std::string(u8.begin(), u8.end());
}
} // namespace

bool         PathResolver::s_initialized = false;
std::string  PathResolver::s_assets;
std::string  PathResolver::s_engineAssets;
std::wstring PathResolver::s_shaderW;
std::wstring PathResolver::s_shaderSrcW;
std::string  PathResolver::s_scripts;
std::string  PathResolver::s_base;

void PathResolver::Initialize(bool gameMode)
{
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    fs::path exeDir = fs::path(buf).parent_path();

    // exe 隣に assets があれば配布レイアウトとみなす（--game でも配布扱い）
    const bool dist = gameMode || fs::exists(exeDir / "assets");

    if (dist)
    {
        s_base       = Utf8Generic(exeDir) + "/";
        s_assets     = Utf8Generic(exeDir / "assets")  + "/";
        s_scripts    = Utf8Generic(exeDir / "scripts") + "/";
        s_shaderW    = (exeDir / "shaders").generic_wstring() + L"/";
        // shaders-src/ は任意同梱（エンジンシェーダーのホットリロード用ソース）。無くても動く。
        s_shaderSrcW = (exeDir / "shaders-src").generic_wstring() + L"/";
    }
    else
    {
        // 開発時: コンパイル時マクロ（ソース/ビルドツリーの絶対パス）にフォールバック
        s_assets     = ASSETS_DIR;
        s_scripts    = SCRIPTS_DIR;
        s_shaderW    = SHADER_DIR;
        s_shaderSrcW = SHADER_SRC_DIR;
        // ASSETS_DIR = "<root>/assets/" なので 2 つ親を辿るとプロジェクトルート
        s_base    = Utf8Generic(fs::path(ASSETS_DIR).parent_path().parent_path()) + "/";
    }

    s_engineAssets = s_assets;   // プロジェクトを開く前の assets = エンジン同梱の assets（SetProjectRoot は s_assets だけを動かす）
    // 開発ツリーでは exe 隣の assets/ が editor/ だけ（engine/ が無い）ことがある。そのときはソースの assets（ASSETS_DIR）を使う。
    // 配布（インストール先）は assets/ 全体を同梱するので exe 隣に engine/ があり、ここには入らない。
    if (!gameMode)
    {
        std::error_code ecEng;
        if (!fs::exists(fs::path(s_assets) / "engine", ecEng) && fs::exists(fs::path(ASSETS_DIR) / "engine", ecEng))
            s_engineAssets = ASSETS_DIR;
    }
    s_initialized = true;
}

std::wstring PathResolver::Utf8ToWide(const std::string& utf8)
{
    if (utf8.empty())
        return {};
    const int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(),
                                        static_cast<int>(utf8.size()), nullptr, 0);
    if (len <= 0)
        return {};
    std::wstring result(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(),
                        static_cast<int>(utf8.size()), result.data(), len);
    return result;
}

std::string PathResolver::WideToUtf8(const std::wstring& w)
{
    if (w.empty())
        return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                                        nullptr, 0, nullptr, nullptr);
    if (len <= 0)
        return {};
    std::string result(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                        result.data(), len, nullptr, nullptr);
    return result;
}

void PathResolver::SetProjectRoot(const std::string& rootDir)
{
    if (rootDir.empty())
        return;  // 空 = 組み込みパスを維持（ランチャーの「スキップ」用）

    fs::path root(rootDir);
    s_base    = Utf8Generic(root) + "/";
    s_assets  = Utf8Generic(root / "assets")  + "/";
    s_scripts = Utf8Generic(root / "scripts") + "/";
    // shaders はエンジン側の .cso をそのまま使う（s_shaderW は変更しない）
}

const std::string&  PathResolver::AssetsDir()        { return s_assets;     }
const std::string&  PathResolver::EngineAssetsDir()  { return s_engineAssets; }
const std::wstring& PathResolver::ShaderDirW()       { return s_shaderW;    }
const std::string&  PathResolver::ScriptsDir()       { return s_scripts;    }
const std::string&  PathResolver::BaseDir()          { return s_base;       }
const std::wstring& PathResolver::ShaderSourceDirW() { return s_shaderSrcW; }

std::string PathResolver::ProjectShaderDir()
{
    return s_assets + "shaders/";
}

std::string PathResolver::GameLuaPath()
{
    // s_* は UTF-8。fs::exists(std::string) は ACP 解釈なので、非 ASCII / 壊れた
    // フォルダ名だと例外を投げ得る -> error_code 版で握りつぶす。
    //
    // ★ゲームモードでは assets/ も scripts/ もディスクに無い（全部 pak）ので
    //   fs::exists は必ず false になり、この 2 段フォールバックが機能しなかった。
    //   その結果 `assets/game.lua` 構成のプロジェクトは、配布すると
    //   pak キー "scripts/game.lua" を引きに行って空振りし、**OnStart/OnUpdate が
    //   一度も呼ばれない**（シーンは出るのでゲームが動かない理由が分からない）。
    //   pak/ディスク両対応の vfs::Exists で見る。
    std::error_code ec;
    const std::string s = s_scripts + "game.lua";
    if (vfs::ExistsAbs(s) || fs::exists(s, ec)) return s;
    const std::string a = s_assets + "game.lua";
    if (vfs::ExistsAbs(a) || fs::exists(a, ec)) return a;
    return s;  // 既定（存在チェックは呼び出し側）
}
}
