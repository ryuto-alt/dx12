// core/AssetRelPath.h（assets 相対パスの検査）の単体テスト。
// ネットワークから来るパス・MCP のパス・Lua の fs が同じ検査を使うので、ここで境界を固定する。
#include "core/AssetRelPath.h"

#include <cstdio>
#include <string>

using namespace dx12e;

static int g_failures = 0;
#define CHECK(cond) \
    do { if (!(cond)) { std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); ++g_failures; } } while (0)

static bool Ok(const std::string& in, bool strict, std::string* out = nullptr)
{
    return ValidateAssetRelPath(in, out, strict) == AssetRelPathError::None;
}

int main()
{
    // 通るもの
    CHECK(Ok("prefabs/enemy.prefab", true));
    CHECK(Ok("scenes/level 1.json", true));
    CHECK(Ok("日本語/シーン.json", true));
    CHECK(Ok("a.b/c.txt", true));
    CHECK(Ok("textures/", true));

    // 拒否するもの（strict / ネットワーク用の両方）
    for (bool strict : { true, false })
    {
        CHECK(!Ok("", strict));
        CHECK(!Ok("../secret.txt", strict));
        CHECK(!Ok("a/../../b", strict));
        CHECK(!Ok("..", strict));
        CHECK(!Ok("/etc/passwd", strict));
        CHECK(!Ok("\\\\server\\share\\x", strict));
        CHECK(!Ok("\\windows\\system32", strict));
        CHECK(!Ok("C:/Windows/win.ini", strict));
        CHECK(!Ok("C:\\Windows\\win.ini", strict));
        CHECK(!Ok("a.txt:stream", strict));
        CHECK(!Ok(std::string("a\0b", 3), strict));
        CHECK(!Ok("a\nb", strict));
        CHECK(!Ok("a\tb", strict));
        CHECK(!Ok("con", strict));
        CHECK(!Ok("dir/NUL.txt", strict));
        CHECK(!Ok("com1", strict));
        CHECK(!Ok(std::string(300, 'a'), strict));
        CHECK(!Ok("./", strict));          // 正規化すると空
    }

    // strict は '\' を 1 文字でも拒否（MCP と同じ）。ネットワーク用は '/' に読み替える
    CHECK(!Ok("a\\b.json", true));
    {
        std::string out;
        CHECK(Ok("a\\b\\c.json", false, &out));
        CHECK(out == "a/b/c.json");
    }

    // 正規化
    {
        std::string out;
        CHECK(Ok("a//b/./c.txt", false, &out));
        CHECK(out == "a/b/c.txt");
        CHECK(Ok("./scenes/x.json", false, &out));
        CHECK(out == "scenes/x.json");
        CHECK(Ok("dir/", false, &out));
        CHECK(out == "dir/");
        CHECK(Ok("scenes/x.json", true, &out));
        CHECK(out == "scenes/x.json");
    }

    // 末尾の '.' / 空白（Windows が黙って削る）・コンソールのデバイス名
    for (bool strict : { true, false })
    {
        CHECK(!Ok("saves./x.txt", strict));
        CHECK(!Ok("saves /x.txt", strict));
        CHECK(!Ok("a/b.", strict));
        CHECK(!Ok("a/b ", strict));
        CHECK(!Ok("CONIN$", strict));
        CHECK(!Ok("dir/conout$.txt", strict));
        CHECK(Ok(".hidden/x", strict));
        CHECK(Ok("a/b.c", strict));
    }

    // strict でも正規化後のパスを返す
    {
        std::string out;
        CHECK(Ok("./saves/x.txt", true, &out));
        CHECK(out == "saves/x.txt");
        CHECK(Ok("saves//a///b.txt", true, &out));
        CHECK(out == "saves/a/b.txt");
    }
    CHECK(ValidateAssetRelPath("a.", nullptr) == AssetRelPathError::TrailingDotOrSpace);

    // エラー理由
    CHECK(ValidateAssetRelPath("", nullptr) == AssetRelPathError::Empty);
    CHECK(ValidateAssetRelPath("/a", nullptr) == AssetRelPathError::Absolute);
    CHECK(ValidateAssetRelPath("c:x", nullptr) == AssetRelPathError::DriveOrStream);
    CHECK(ValidateAssetRelPath("a/..", nullptr) == AssetRelPathError::ParentDir);
    CHECK(ValidateAssetRelPath("a\x01", nullptr) == AssetRelPathError::ControlChar);

    if (g_failures == 0) { std::printf("AssetRelPathTests: all passed\n"); return 0; }
    std::printf("AssetRelPathTests: %d failure(s)\n", g_failures);
    return 1;
}
