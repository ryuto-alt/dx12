#include "core/LuaDefsInstaller.h"

#include "core/AtomicFile.h"

#include <fstream>
#include <sstream>
#include <system_error>

namespace fs = std::filesystem;

namespace dx12e::luadefs
{
std::string LuarcJsonText()
{
    // runtime.version は LuaLS が Lua 5.5 に未対応なので 5.4（エンジン本体の Lua は 5.5。API の範囲では差なし）。
    // lowercase-global を切るのは、ゲームスクリプトの流儀が `player = actor(...)`（local なし代入）のため。
    // diagnostics.globals は、型定義が ---@meta で宣言するグローバルのうち「宣言を持たない書き方」をされやすいもの。
    return
        "{\n"
        "  \"runtime.version\": \"Lua 5.4\",\n"
        "  \"workspace.library\": [\".dx12/lua-defs\"],\n"
        "  \"workspace.checkThirdParty\": false,\n"
        "  \"diagnostics.disable\": [\"lowercase-global\"],\n"
        "  \"diagnostics.globals\": [\n"
        "    \"scene\", \"input\", \"camera\", \"audio\", \"physics\", \"events\", \"time\", \"fx\", \"ui\", \"net\",\n"
        "    \"display\", \"fs\", \"properties\", \"OnStart\", \"OnUpdate\", \"OnDestroy\"\n"
        "  ]\n"
        "}\n";
}

std::string VsCodeExtensionsText()
{
    return "{\n  \"recommendations\": [\"sumneko.lua\"]\n}\n";
}

std::string VsCodeSnippetsText()
{
    // VS Code のスニペット（.vscode/*.code-snippets はワークスペース内の .lua で使える）。prefix は dx12- で始める。
    // ${1:...} はタブで移る入力位置、$0 は最後のカーソル位置。型は docs/SCRIPTING.md / docs/SCRIPT_COMPONENTS.md と同じ。
    return R"JSON({
  "dx12 component": {
    "scope": "lua",
    "prefix": "dx12-component",
    "description": "プロパティ付きコンポーネントの雛形（OnStart / OnUpdate）",
    "body": [
      "properties = {",
      "  { name = \"${1:speed}\", type = \"float\", default = ${2:1.0}, min = 0.0, max = 100.0, label = \"${3:速さ}\" },",
      "}",
      "",
      "function OnStart(self)",
      "  $0",
      "end",
      "",
      "function OnUpdate(self, dt)",
      "  ",
      "end"
    ]
  },
  "dx12 property float": {
    "scope": "lua",
    "prefix": "dx12-prop-float",
    "description": "properties の float",
    "body": "{ name = \"${1:speed}\", type = \"float\", default = ${2:1.0}, min = ${3:0.0}, max = ${4:100.0}, label = \"${5:速さ}\" },"
  },
  "dx12 property int": {
    "scope": "lua",
    "prefix": "dx12-prop-int",
    "description": "properties の int",
    "body": "{ name = \"${1:count}\", type = \"int\", default = ${2:3}, min = ${3:0}, max = ${4:100}, label = \"${5:回数}\" },"
  },
  "dx12 property bool": {
    "scope": "lua",
    "prefix": "dx12-prop-bool",
    "description": "properties の bool",
    "body": "{ name = \"${1:enabled}\", type = \"bool\", default = ${2:true}, label = \"${3:有効}\" },"
  },
  "dx12 property string": {
    "scope": "lua",
    "prefix": "dx12-prop-string",
    "description": "properties の string",
    "body": "{ name = \"${1:eventName}\", type = \"string\", default = \"${2:my_event}\", label = \"${3:イベント名}\" },"
  },
  "dx12 property vec3": {
    "scope": "lua",
    "prefix": "dx12-prop-vec3",
    "description": "properties の vec3（self.<name>.x / .y / .z）",
    "body": "{ name = \"${1:axis}\", type = \"vec3\", default = {${2:0.0}, ${3:1.0}, ${4:0.0}}, label = \"${5:軸}\" },"
  },
  "dx12 property color": {
    "scope": "lua",
    "prefix": "dx12-prop-color",
    "description": "properties の color（RGB 0..1 の Vec3）",
    "body": "{ name = \"${1:tint}\", type = \"color\", default = {${2:1.0}, ${3:1.0}, ${4:1.0}}, label = \"${5:色}\" },"
  },
  "dx12 property entity": {
    "scope": "lua",
    "prefix": "dx12-prop-entity",
    "description": "properties の entity（他のエンティティへの参照。Play 時に Entity が入る）",
    "body": "{ name = \"${1:target}\", type = \"entity\", label = \"${2:相手}\" },"
  },
  "dx12 OnStart": {
    "scope": "lua",
    "prefix": "dx12-onstart",
    "description": "OnStart(self)",
    "body": ["function OnStart(self)", "  $0", "end"]
  },
  "dx12 OnUpdate": {
    "scope": "lua",
    "prefix": "dx12-onupdate",
    "description": "OnUpdate(self, dt)",
    "body": ["function OnUpdate(self, dt)", "  $0", "end"]
  },
  "dx12 OnDestroy": {
    "scope": "lua",
    "prefix": "dx12-ondestroy",
    "description": "OnDestroy(self)（削除・リロード・Play 停止の前）",
    "body": ["function OnDestroy(self)", "  $0", "end"]
  },
  "dx12 events on": {
    "scope": "lua",
    "prefix": "dx12-events-on",
    "description": "イベントを受ける（コンポーネントの中なら削除・リロードで自動解除）",
    "body": ["events:on(\"${1:event_name}\", function(e)", "  $0", "end)"]
  },
  "dx12 events emit": {
    "scope": "lua",
    "prefix": "dx12-events-emit",
    "description": "イベントを飛ばす",
    "body": "events:emit(\"${1:event_name}\", { ${2:who} = ${3:self.name} })"
  },
  "dx12 time after": {
    "scope": "lua",
    "prefix": "dx12-time-after",
    "description": "n 秒後に 1 回",
    "body": ["time.after(${1:1.0}, function()", "  $0", "end)"]
  },
  "dx12 time every": {
    "scope": "lua",
    "prefix": "dx12-time-every",
    "description": "n 秒ごとに繰り返す",
    "body": ["time.every(${1:1.0}, function()", "  $0", "end)"]
  },
  "dx12 task spawn": {
    "scope": "lua",
    "prefix": "dx12-task",
    "description": "wait() で時間を待てるタスク",
    "body": ["task.spawn(function()", "  wait(${1:1.0})", "  $0", "end)"]
  },
  "dx12 test file": {
    "scope": "lua",
    "prefix": "dx12-test",
    "description": "--lua-test のテスト（tests/*.test.lua）",
    "body": [
      "describe(\"${1:Component}\", function()",
      "  test(\"${2:期待する振る舞い}\", function()",
      "    local e = spawn(\"${3:E}\", \"components/${1:Component}.lua\", { ${4:speed} = ${5:1} })",
      "    step(1)",
      "    seconds(${6:1})",
      "    expect(e.transform.position.${7:x}):toBeNear(${8:0}, 0.01)$0",
      "  end)",
      "end)"
    ]
  },
  "dx12 test case": {
    "scope": "lua",
    "prefix": "dx12-test-case",
    "description": "テスト 1 件",
    "body": ["test(\"${1:名前}\", function()", "  $0", "end)"]
  },
  "dx12 expect": {
    "scope": "lua",
    "prefix": "dx12-expect",
    "description": "expect(値):toBe(期待)（toEqual / toBeNear / toBeTruthy / toContain / toThrow もある）",
    "body": "expect(${1:value}):${2:toBe}(${3:expected})"
  }
}
)JSON";
}

namespace
{
bool ReadAll(const fs::path& p, std::string& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

// 無ければ書く。あれば何もしない（true を返さない）。
bool WriteIfAbsent(const fs::path& p, const std::string& text, std::string& err)
{
    std::error_code ec;
    if (fs::exists(p, ec)) return false;
    fs::create_directories(p.parent_path(), ec);
    const auto wr = atomicfile::WriteFile(p, text);
    if (!wr)
    {
        err += p.filename().string() + " を書けませんでした: " + wr.error + "\n";
        return false;
    }
    return true;
}
} // namespace

namespace
{
// 型定義 2 ファイルだけを dstDir へ揃える（.luarc.json 等は扱わない）。
void CopyDefs(const fs::path& engineDefsDir, const fs::path& dstDir, InstallResult& r)
{
    for (const char* name : kDefsFiles)
    {
        std::string body;
        if (!ReadAll(engineDefsDir / name, body))
        {
            r.error += std::string(name) + " を読めませんでした（エンジン側: " + engineDefsDir.string() + "）\n";
            continue;
        }
        // 型定義はエンジンの更新に追従させたいので毎回上書きする（中身が同じなら書かない）。
        std::string cur;
        if (ReadAll(dstDir / name, cur) && cur == body) { ++r.defsCopied; continue; }
        const auto wr = atomicfile::WriteFile(dstDir / name, body);
        if (!wr) { r.error += std::string(name) + " を書けませんでした: " + wr.error + "\n"; continue; }
        ++r.defsCopied;
    }
    r.ok = (r.defsCopied == static_cast<int>(sizeof(kDefsFiles) / sizeof(kDefsFiles[0])));
}
} // namespace

InstallResult RefreshLuaDefsIfPresent(const fs::path& projectRoot, const fs::path& engineDefsDir)
{
    InstallResult r;
    std::error_code ec;
    const fs::path dstDir = projectRoot / ".dx12" / "lua-defs";
    if (!fs::is_directory(dstDir, ec)) { r.ok = true; return r; }   // 置いていないプロジェクトは対象外
    if (engineDefsDir.empty())
    {
        r.error = "エンジン側の Lua 型定義（tools/lua-defs）が見つかりません。";
        return r;
    }
    CopyDefs(engineDefsDir, dstDir, r);
    return r;
}

InstallResult InstallLuaDefs(const fs::path& projectRoot, const fs::path& engineDefsDir)
{
    InstallResult r;
    if (engineDefsDir.empty())
    {
        r.error = "エンジン側の Lua 型定義（tools/lua-defs）が見つかりません。";
        return r;
    }

    std::error_code ec;
    const fs::path dstDir = projectRoot / ".dx12" / "lua-defs";
    fs::create_directories(dstDir, ec);

    for (const char* name : kDefsFiles)
    {
        std::string body;
        if (!ReadAll(engineDefsDir / name, body))
        {
            r.error += std::string(name) + " を読めませんでした（エンジン側: " + engineDefsDir.string() + "）\n";
            continue;
        }
        // 型定義はエンジンの更新に追従させたいので毎回上書きする（中身が同じなら書かない）。
        std::string cur;
        if (ReadAll(dstDir / name, cur) && cur == body) { ++r.defsCopied; continue; }
        const auto wr = atomicfile::WriteFile(dstDir / name, body);
        if (!wr) { r.error += std::string(name) + " を書けませんでした: " + wr.error + "\n"; continue; }
        ++r.defsCopied;
    }

    r.ok = (r.defsCopied == static_cast<int>(sizeof(kDefsFiles) / sizeof(kDefsFiles[0])));
    if (!r.ok) return r;

    r.wroteLuarc = WriteIfAbsent(projectRoot / ".luarc.json", LuarcJsonText(), r.error);
    r.wroteVsExt = WriteIfAbsent(projectRoot / ".vscode" / "extensions.json", VsCodeExtensionsText(), r.error);
    // スニペット（E-16）。利用者が編集していても上書きしない（ファイルがあれば何もしない）
    r.wroteSnippets = WriteIfAbsent(projectRoot / ".vscode" / "dx12-lua.code-snippets", VsCodeSnippetsText(), r.error);
    return r;
}
} // namespace dx12e::luadefs
