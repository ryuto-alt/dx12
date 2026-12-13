#include "scripting/ScriptSandbox.h"

#include "core/AssetRelPath.h"
#include "core/AtomicFile.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4244 4267 4996)
#ifndef SOL_ALL_SAFETIES_ON
#define SOL_ALL_SAFETIES_ON 1
#endif
#include <sol/sol.hpp>
#pragma warning(pop)

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <string>
#include <system_error>

namespace dx12e::luasandbox
{

namespace fs = std::filesystem;

std::filesystem::path PathFromUtf8(const std::string& s)
{
    std::u8string u(s.size(), u8'\0');
    for (std::size_t i = 0; i < s.size(); ++i) u[i] = static_cast<char8_t>(s[i]);
    return fs::path(u);
}

static std::string PathToUtf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    std::string s(u.size(), '\0');
    for (std::size_t i = 0; i < u.size(); ++i) s[i] = static_cast<char>(u[i]);
    return s;
}

// ---------------------------------------------------------------------------
// 危険な関数を消す
// ---------------------------------------------------------------------------
void ApplySandbox(sol::state& lua)
{
    sol::table g = lua.globals();
    // 開いていないライブラリ（io / os / package / debug）も、将来 open_libraries に足されたときに
    // 効くよう明示的に消しておく
    for (const char* n : { "dofile", "loadfile", "loadstring", "io", "os", "package", "require", "debug" })
        g[n] = sol::lua_nil;

    sol::object str = g["string"];
    if (str.is<sol::table>())
        str.as<sol::table>()["dump"] = sol::lua_nil;

    // load はテキストのチャンクだけ（mode "t" 固定）。バイトコードは検証されず VM を壊せるため。
    // 元の load は無名関数の upvalue に閉じ込め、debug も無いのでスクリプトから取り出せない。
    lua.safe_script(
        "do\n"
        "  local rawload = load\n"
        "  load = function(chunk, chunkname, mode, ...)\n"
        "    return rawload(chunk, chunkname, \"t\", ...)\n"
        "  end\n"
        "end\n");

    // C の関数の中は命令数フック（実行時間の上限）が効かない。巨大な string.rep と、
    // 長い入力へのパターン照合（壊滅的なバックトラック）は入口の長さで断る。
    const std::string guards =
        "do\n"
        "  local rep, find, match, gmatch, gsub = string.rep, string.find, string.match, string.gmatch, string.gsub\n"
        "  local type, error, tostring = type, error, tostring\n"
        "  local MAXREP, MAXS, MAXP = " + std::to_string(kMaxRepBytes) + ", "
                                        + std::to_string(kMaxPatternSubject) + ", "
                                        + std::to_string(kMaxPatternLength) + "\n"
        "  local function chk(fname, s, p)\n"
        "    if type(p) ~= 'string' then return end\n"
        "    if #p > MAXP then error(fname .. ': パターンが長すぎます（' .. #p .. ' バイト。上限 ' .. MAXP .. '）', 3) end\n"
        "    if type(s) == 'string' and #s > MAXS and find(p, '[%^%$%*%+%?%.%(%)%[%]%%%-]') then\n"
        "      error(fname .. ': 対象の文字列が長すぎます（' .. #s .. ' バイト。上限 ' .. MAXS .. '）。'\n"
        "            .. '記号を含むパターンは短い文字列に分けて照合するか、find(s, 文字列, 1, true) を使ってください', 3)\n"
        "    end\n"
        "  end\n"
        "  string.rep = function(s, n, sep)\n"
        "    if type(n) == 'number' and n > 1 then\n"
        "      local total = #tostring(s) * n + (sep ~= nil and #tostring(sep) * (n - 1) or 0)\n"
        "      if total > MAXREP then error('string.rep: 結果が大きすぎます（上限 ' .. MAXREP .. ' バイト）', 2) end\n"
        "    end\n"
        "    return rep(s, n, sep)\n"
        "  end\n"
        "  string.find = function(s, p, init, plain)\n"
        "    if not plain then chk('string.find', s, p) end\n"
        "    return find(s, p, init, plain)\n"
        "  end\n"
        "  string.match = function(s, p, init) chk('string.match', s, p) return match(s, p, init) end\n"
        "  string.gmatch = function(s, p, init) chk('string.gmatch', s, p) return gmatch(s, p, init) end\n"
        "  string.gsub = function(s, p, r, n) chk('string.gsub', s, p) return gsub(s, p, r, n) end\n"
        "end\n";
    lua.safe_script(guards);
}

// ---------------------------------------------------------------------------
// メモリの上限
// ---------------------------------------------------------------------------
void* LimitedAlloc(void* ud, void* ptr, std::size_t osize, std::size_t nsize)
{
    auto* m = static_cast<MemoryLimit*>(ud);
    // ptr が NULL のとき osize は「確保するものの種類」で、サイズではない
    const std::size_t old = ptr ? osize : 0;
    if (nsize == 0)
    {
        if (ptr) { std::free(ptr); m->used -= old; }
        if (m->reported && m->used < m->limit / 5 * 4) m->reported = false;
        return nullptr;
    }
    if (nsize > old && m->used - old + nsize > m->limit)
    {
        ++m->failures;
        if (!m->reported)
        {
            m->reported = true;
            if (m->onExceeded) m->onExceeded(*m);
        }
        return nullptr;   // Lua が「not enough memory」のエラーにする（GC は動き続けるので回復できる）
    }
    void* p = std::realloc(ptr, nsize);
    if (!p)
    {
        // 縮小は失敗させない（Lua の約束）。元のブロックをそのまま使い続ける
        return (ptr && nsize <= old) ? ptr : nullptr;
    }
    m->used = m->used - old + nsize;
    if (m->used > m->peak) m->peak = m->used;
    if (m->reported && m->used < m->limit / 5 * 4) m->reported = false;
    return p;
}

std::string DescribeError(const std::string& luaError)
{
    if (luaError.find("not enough memory") != std::string::npos)
        return "スクリプトのメモリが上限を超えました（" + luaError + "）";
    return luaError;
}

// ---------------------------------------------------------------------------
// パスの解決
// ---------------------------------------------------------------------------
namespace
{
bool IsLinkLike(const fs::file_status& st)
{
    if (st.type() == fs::file_type::symlink) return true;
#ifdef _MSC_VER
    if (st.type() == fs::file_type::junction) return true;   // NTFS のジャンクション
#endif
    return false;
}

bool StartsWith(const std::string& s, const char* prefix)
{
    return s.rfind(prefix, 0) == 0;
}
} // namespace

bool ResolveInsideRoot(const fs::path& root, const std::string& rel, fs::path& out, std::string& why)
{
    std::string norm;
    if (const auto e = ValidateAssetRelPath(rel, &norm, /*strict*/ true); e != AssetRelPathError::None)
    {
        why = AssetRelPathErrorText(e);
        return false;
    }
    if (root.empty()) { why = "置き場が決まっていない"; return false; }

    std::error_code ec;
    fs::path cur = root;
    std::size_t i = 0;
    while (i < norm.size())
    {
        std::size_t j = norm.find('/', i);
        if (j == std::string::npos) j = norm.size();
        const std::string seg = norm.substr(i, j - i);
        i = j + 1;
        if (seg.empty()) continue;
        cur /= PathFromUtf8(seg);
        const fs::file_status st = fs::symlink_status(cur, ec);
        if (!ec && fs::exists(st) && IsLinkLike(st))
        {
            why = "シンボリックリンク / ジャンクションは使えない";
            return false;
        }
    }

    // 最後の砦: 実体の正規化パスがルートの中か（root 自体がリンクでもよい）
    const fs::path canonRoot = fs::weakly_canonical(root, ec);
    if (ec) { why = "置き場を解決できない"; return false; }
    const fs::path canonCur = fs::weakly_canonical(cur, ec);
    if (ec) { why = "パスを解決できない"; return false; }
    auto r = canonRoot.begin();
    auto c = canonCur.begin();
    for (; r != canonRoot.end(); ++r, ++c)
    {
        if (c == canonCur.end() || *r != *c) { why = "置き場の外を指している"; return false; }
    }
    out = cur;
    return true;
}

// ---------------------------------------------------------------------------
// fs.*
// ---------------------------------------------------------------------------
namespace
{
constexpr const char* kSavesPrefix = "saves/";

// 検査して正規化。"saves/..." なら inSaves=true で rest に "saves/" を除いた残りを返す。
bool Classify(const std::string& rel, bool allowEmpty, std::string& norm, bool& inSaves, std::string& rest,
              std::string& why)
{
    inSaves = false;
    rest.clear();
    if (allowEmpty && (rel.empty() || rel == "."))
    {
        norm.clear();
        return true;
    }
    if (const auto e = ValidateAssetRelPath(rel, &norm, /*strict*/ true); e != AssetRelPathError::None)
    {
        why = AssetRelPathErrorText(e);
        return false;
    }
    // 大文字小文字だけ違う "Saves/x" は Windows では同じフォルダなので、assets 側として読まれないよう saves 扱いにする
    std::string lower = norm;
    for (char& c : lower) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (lower == "saves" || lower == "saves/")
    {
        inSaves = true;
        rest.clear();
        return true;
    }
    if (StartsWith(lower, kSavesPrefix))
    {
        inSaves = true;
        rest = norm.substr(6);
    }
    return true;
}

bool ReadFileLimited(const fs::path& p, std::size_t maxBytes, std::vector<std::uint8_t>& out, std::string& why)
{
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) { why = "ファイルが無い"; return false; }
    const auto sz = fs::file_size(p, ec);
    if (ec) { why = "サイズを取れない"; return false; }
    if (sz > maxBytes) { why = "ファイルが大きすぎる"; return false; }
    std::ifstream f(p, std::ios::binary);
    if (!f) { why = "開けない"; return false; }
    out.resize(static_cast<std::size_t>(sz));
    if (sz > 0 && !f.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(sz)))
    {
        why = "読めない";
        return false;
    }
    return true;
}
} // namespace

void RegisterFs(sol::state& lua, FsConfig cfg)
{
    sol::table t = lua.create_named_table("fs");

    // 設定は 4 つの関数で共有する
    auto c = std::make_shared<FsConfig>(std::move(cfg));

    // fs.read(rel) -> string | nil, err
    t.set_function("read", [c](sol::this_state ts, const std::string& rel) -> sol::variadic_results {
        sol::variadic_results r;
        sol::state_view lv(ts);
        auto fail = [&](const std::string& why) {
            r.push_back(sol::make_object(lv, sol::lua_nil));
            r.push_back(sol::make_object(lv, "fs.read: " + rel + ": " + why));
            return r;
        };
        std::string norm, rest, why;
        bool inSaves = false;
        if (!Classify(rel, false, norm, inSaves, rest, why)) return fail(why);
        std::vector<std::uint8_t> bytes;
        if (inSaves)
        {
            fs::path p;
            if (!c->savesRoot || !ResolveInsideRoot(c->savesRoot(), rest.empty() ? std::string("_") : rest, p, why))
                return fail(why.empty() ? "セーブ置き場が無い" : why);
            if (rest.empty()) return fail("ファイルを指定する");
            if (!ReadFileLimited(p, c->maxReadBytes, bytes, why)) return fail(why);
        }
        else
        {
            if (!c->readAsset || !c->readAsset(norm, bytes)) return fail("ファイルが無い");
            if (bytes.size() > c->maxReadBytes) return fail("ファイルが大きすぎる");
        }
        r.push_back(sol::make_object(lv, std::string(bytes.begin(), bytes.end())));
        return r;
    });

    // fs.write(rel, text) -> true | false, err   （"saves/" の中だけ）
    t.set_function("write", [c](sol::this_state ts, const std::string& rel, const std::string& text) -> sol::variadic_results {
        sol::variadic_results r;
        sol::state_view lv(ts);
        auto fail = [&](const std::string& why) {
            r.push_back(sol::make_object(lv, false));
            r.push_back(sol::make_object(lv, "fs.write: " + rel + ": " + why));
            return r;
        };
        std::string norm, rest, why;
        bool inSaves = false;
        if (!Classify(rel, false, norm, inSaves, rest, why)) return fail(why);
        if (!inSaves || rest.empty() || rest.back() == '/')
            return fail("書き込みは \"saves/ファイル名\" の中だけ");
        if (text.size() > c->maxWriteBytes) return fail("書き込みが大きすぎる");
        fs::path p;
        if (!c->savesRoot || !ResolveInsideRoot(c->savesRoot(), rest, p, why))
            return fail(why.empty() ? "セーブ置き場が無い" : why);
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
        // 作った後にもう一度、リンク経由で外へ出ていないか確かめる
        const fs::path root = c->savesRoot();
        if (!ResolveInsideRoot(root, rest, p, why)) return fail(why);

        // saves/ 全体の上限（容量とファイル数）。上書きは、置き換わる分を差し引く
        std::uint64_t usedBytes = 0;
        std::size_t usedFiles = 0;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec))
        {
            const fs::file_status st = it->symlink_status(ec);
            if (ec) { ec.clear(); continue; }
            if (IsLinkLike(st)) { it.disable_recursion_pending(); continue; }
            if (fs::is_regular_file(st))
            {
                ++usedFiles;
                usedBytes += static_cast<std::uint64_t>(it->file_size(ec));
                ec.clear();
            }
        }
        ec.clear();
        std::uint64_t oldSize = 0;
        const bool existed = fs::is_regular_file(p, ec);
        if (existed) oldSize = static_cast<std::uint64_t>(fs::file_size(p, ec));
        ec.clear();
        if (!existed && usedFiles >= c->maxFiles)
            return fail("saves のファイル数が上限（" + std::to_string(c->maxFiles) + "）に達している");
        if (usedBytes - (std::min)(usedBytes, oldSize) + text.size() > c->maxTotalBytes)
            return fail("saves の容量が上限（" + std::to_string(c->maxTotalBytes / (1024 * 1024)) + "MB）を超える");

        // 一時ファイルへ書いて検証してから置き換える（途中で死んでも元のファイルは無傷）。
        // 既定の実装は、リンクを辿らず、一時ファイルの実体が root の中かも確かめる（TOCTOU 対策）。
        std::string werr;
        const bool ok = c->writeFile
            ? c->writeFile(root, p, text, werr)
            : [&] {
                  const atomicfile::Result wr = atomicfile::WriteFileConfined(root, p, text);
                  werr = wr.error;
                  return wr.ok;
              }();
        if (!ok) return fail(werr.empty() ? "書けない" : werr);
        r.push_back(sol::make_object(lv, true));
        return r;
    });

    // fs.exists(rel) -> bool
    t.set_function("exists", [c](const std::string& rel) -> bool {
        std::string norm, rest, why;
        bool inSaves = false;
        if (!Classify(rel, false, norm, inSaves, rest, why)) return false;
        if (inSaves)
        {
            fs::path p;
            if (!c->savesRoot || !ResolveInsideRoot(c->savesRoot(), rest.empty() ? std::string("_") : rest, p, why))
                return false;
            if (rest.empty()) { std::error_code ec; return fs::is_directory(c->savesRoot(), ec); }
            std::error_code ec;
            return fs::exists(p, ec);
        }
        return c->existsAsset && c->existsAsset(norm);
    });

    // fs.list(rel) -> { 名前, ... }  （フォルダは末尾 '/'。引けなければ空のテーブル）
    t.set_function("list", [c](sol::this_state ts, sol::optional<std::string> relOpt) -> sol::table {
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        const std::string rel = relOpt.value_or(std::string());
        std::string norm, rest, why;
        bool inSaves = false;
        if (!Classify(rel, true, norm, inSaves, rest, why)) return out;
        std::vector<std::string> names;
        if (inSaves)
        {
            fs::path dir;
            if (!c->savesRoot) return out;
            if (rest.empty())
                dir = c->savesRoot();
            else if (!ResolveInsideRoot(c->savesRoot(), rest, dir, why))
                return out;
            std::error_code ec;
            for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            {
                const fs::file_status st = it->symlink_status(ec);
                if (ec || IsLinkLike(st)) { ec.clear(); continue; }
                std::string n = PathToUtf8(it->path().filename());
                if (fs::is_directory(st)) n.push_back('/');
                names.push_back(std::move(n));
            }
        }
        else if (c->listAsset)
        {
            names = c->listAsset(norm);
        }
        std::sort(names.begin(), names.end());
        int i = 1;
        for (const std::string& n : names) out[i++] = n;
        return out;
    });
}

} // namespace dx12e::luasandbox
