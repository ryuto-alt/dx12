// Lua のエラー文から file / line / stack を取り出す純関数（scripting/ScriptErrorInfo.cpp）のテスト。
// docs/LUA_POWERUP_PLAN.md E-10。dx12_get_script_errors の file / line / stack と、コンソールの file:line クリックの元。

#include "scripting/ScriptErrorInfo.h"

#include <cstdio>
#include <string>

using namespace dx12e;

static int g_checks = 0, g_failed = 0;
#define CHECK(cond, msg) do { ++g_checks; if (!(cond)) { ++g_failed; std::printf("  NG: %s  (%s:%d)\n", msg, __FILE__, __LINE__); } } while (0)

int main()
{
    // ---- 典型: sol2 の traceback つき ----
    {
        const std::string t =
            "components/Door.lua:12: attempt to index a nil value (field 'x')\n"
            "stack traceback:\n"
            "\t[C]: in function 'error'\n"
            "\tcomponents/Door.lua:12: in function <components/Door.lua:10>\n"
            "\t[C]: in function <0x1234>";
        const auto i = scripterr::Parse(t);
        CHECK(i.file == "components/Door.lua", "file");
        CHECK(i.line == 12, "line");
        CHECK(i.message == "attempt to index a nil value (field 'x')", "message は位置の接頭辞を外す");
        CHECK(i.stack.size() == 3, "stack は 3 行（[C] も含む）");
        CHECK(i.stack.size() == 3 && i.stack[0].file.empty(), "[C] の行は file が空");
        CHECK(i.stack.size() == 3 && i.stack[1].file == "components/Door.lua" && i.stack[1].line == 12, "Lua の行は file:line が取れる");
        CHECK(scripterr::Location(i) == "components/Door.lua:12", "Location");
    }

    // ---- 位置なし（C 関数のエラー）。スタックの最初の Lua フレームを位置にする ----
    {
        const std::string t =
            "bad argument #1 to 'setPosition' (number expected, got nil)\n"
            "stack traceback:\n"
            "\t[C]: in function 'scene.spawnBox'\n"
            "\tscripts/game.lua:7: in function 'OnUpdate'";
        const auto i = scripterr::Parse(t);
        CHECK(i.file == "scripts/game.lua" && i.line == 7, "本文に位置が無いときはスタックの最初の Lua フレーム");
        CHECK(i.message.find("bad argument #1") == 0, "本文はそのまま");
    }

    // ---- チャンク名が [string "..."] や =eval_lua のとき: ファイルではない ----
    {
        const auto a = scripterr::Parse("[string \"local x = 1...\"]:3: boom");
        CHECK(a.file.empty() && a.line == 0, "[string ...] はファイルにしない");
        const auto b = scripterr::Parse("eval_lua:2: boom");
        CHECK(b.file.empty(), ".lua でないチャンク名はファイルにしない");
    }

    // ---- Windows の絶対パス ----
    {
        const auto i = scripterr::Parse("C:/Users/x/proj/assets/components/A.lua:5: oops");
        CHECK(i.file == "C:/Users/x/proj/assets/components/A.lua" && i.line == 5, "ドライブ文字つきのパス");
        CHECK(i.message == "oops", "message");
    }

    // ---- 予算超過の文言（行番号なし）----
    {
        const auto i = scripterr::Parse("スクリプトが長時間戻らないため止めました: components/Slow.lua");
        CHECK(i.file.empty(), "行が無いものは位置にしない");
        CHECK(i.message.find("長時間") != std::string::npos, "message");
    }

    // ---- 複数行のメッセージ + traceback ----
    {
        const auto i = scripterr::Parse("components/B.lua:3: line1\nline2\nstack traceback:\n\tcomponents/B.lua:3: in function <components/B.lua:1>");
        CHECK(i.file == "components/B.lua" && i.line == 3, "複数行本文でも位置が取れる");
        CHECK(i.message == "line1\nline2", "本文は traceback の手前まで");
        CHECK(i.stack.size() == 1, "stack 1 行");
    }

    // ---- 空 ----
    {
        const auto i = scripterr::Parse("");
        CHECK(i.file.empty() && i.line == 0 && i.stack.empty() && i.message.empty(), "空文字は全部空");
        CHECK(scripterr::Location(i).empty(), "Location も空");
    }

    // ---- FindLocation ----
    {
        std::string f; int l = 0;
        CHECK(scripterr::FindLocation("イベントハンドラでエラー（hit）: components/C.lua:9: x", f, l) && f == "components/C.lua" && l == 9,
              "日本語の接頭辞の後ろからも見つかる");
        CHECK(!scripterr::FindLocation("no location here", f, l), "無ければ false");
        CHECK(!scripterr::FindLocation("foo.lua: no number", f, l), ".lua: の後ろが数字でなければ位置ではない");
    }

    if (g_failed == 0)
    {
        std::printf("ScriptErrorInfoTests: %d チェックすべて通過\n", g_checks);
        return 0;
    }
    std::printf("ScriptErrorInfoTests: %d 件 NG（%d チェック中）\n", g_failed, g_checks);
    return 1;
}
