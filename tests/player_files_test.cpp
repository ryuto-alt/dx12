// プレイヤーのファイル（SCENE_LOAD_UNOPAK_DESIGN §7 / 合格基準 A9）のテスト。GPU 非依存。
//   - セーブ（.sav）: UNSV + 型付きバイナリ + HMAC。Lua の全部の値の型（入れ子・vec3・map・NaN・不正 UTF-8）が往復で変わらない
//   - 改ざん（1 バイト反転・切り詰め・追記・別の鍵）は読み込み拒否（Tampered）
//   - 旧 JSON セーブ / settings.json / input_bindings.json は新形式へ移行して元を *.migrated へ改名
//   - 原子的な書き込み（途中で失敗しても元は無傷・一時ファイルが残らない）
//   - 既定値の層（プレイヤーのファイルへ既定値を焼き込まない）

#include "core/save/PlayerFiles.h"
#include "core/save/SaveCodec.h"
#include "core/save/SaveFile.h"
#include "scripting/LuaJson.h"

#include <DirectXMath.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;
using namespace dx12e;
using nlohmann::json;

static int g_failed = 0;
static int g_checks = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            std::printf("FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);      \
            ++g_failed;                                                        \
        }                                                                      \
    } while (0)

static const char* kDeepEq = R"(
function deepEq(a, b, path)
  path = path or "root"
  if type(a) ~= type(b) then return false, path .. ": type " .. type(a) .. " vs " .. type(b) end
  if type(a) == "number" then
    if math.type(a) ~= math.type(b) then return false, path .. ": " .. math.type(a) .. " vs " .. math.type(b) end
    if a ~= a and b ~= b then return true end
    if a ~= b then return false, path .. ": " .. tostring(a) .. " vs " .. tostring(b) end
    return true
  end
  if type(a) == "userdata" then
    if a.x ~= b.x or a.y ~= b.y or a.z ~= b.z then return false, path .. ": vec3" end
    return true
  end
  if type(a) ~= "table" then
    if a ~= b then return false, path .. ": " .. tostring(a) .. " vs " .. tostring(b) end
    return true
  end
  for k, v in pairs(a) do
    local ok, why = deepEq(v, b[k], path .. "." .. tostring(k))
    if not ok then return false, why end
  end
  for k, _ in pairs(b) do
    if a[k] == nil then return false, path .. "." .. tostring(k) .. ": 余計なキー" end
  end
  return true
end
)";

static std::string ReadFile(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
static void WriteFile(const fs::path& p, const std::string& s)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(s.data(), static_cast<std::streamsize>(s.size()));
}

// Lua の値 → ToJson → セーブ本体 → ファイルのバイト列 → 読み戻し → FromJson → Lua の deepEq
static void RoundTrip(sol::state& lua, const char* label, const char* src)
{
    sol::object orig = lua.safe_script(std::string("return ") + src);
    auto enc = luajson::ToJson(orig);
    CHECK(enc.ok, label);
    json body = {{"engineFormat", 1}, {"slot", "t"}, {"data", enc.value}};
    const std::string bytes = save::EncodeSaveFile(body);
    CHECK(bytes.compare(0, 4, "UNSV") == 0, "UNSV で始まる（JSON ではない）");
    const save::DecodeResult dr = save::DecodeSaveFile(bytes);
    CHECK(dr.ok(), label);
    if (!dr.ok()) { std::printf("  detail=%s\n", dr.detail.c_str()); return; }
    CHECK(dr.body == body, "本体の JSON 木が往復で一致する");
    sol::object restored = luajson::FromJson(lua, dr.body["data"]);
    sol::protected_function eq = lua["deepEq"];
    auto r = eq(orig, restored);
    const bool same = r.valid() && r.get<bool>(0);
    if (!same && r.valid()) std::printf("  %s: %s\n", label, r.get<std::string>(1).c_str());
    CHECK(same, label);
}

static void Test_LuaRoundTrip()
{
    sol::state lua;
    lua.open_libraries(sol::lib::base, sol::lib::math, sol::lib::string, sol::lib::table);
    lua.new_usertype<DirectX::XMFLOAT3>("Vec3",
        sol::constructors<DirectX::XMFLOAT3(), DirectX::XMFLOAT3(float, float, float)>(),
        "x", &DirectX::XMFLOAT3::x, "y", &DirectX::XMFLOAT3::y, "z", &DirectX::XMFLOAT3::z);
    lua.safe_script(kDeepEq);

    RoundTrip(lua, "入れ子のテーブルと配列", R"({ hp = 3, name = "勇者", alive = true,
        inventory = { "sword", "potion", "key" },
        stats = { str = 10, dex = 7.5, tags = { "a", "b" } },
        grid = { {1,2,3}, {4,5,6} } })");
    RoundTrip(lua, "整数と小数の区別", R"({ i = 3, f = 3.0, neg = -2, big = 9007199254740993, tiny = 1e-300, maxi = math.maxinteger, mini = math.mininteger })");
    RoundTrip(lua, "空テーブル", "{ empty = {}, list = { {} } }");
    RoundTrip(lua, "Vec3（入れ子・配列）", "{ pos = Vec3.new(1.5, -2, 3.25), path = { Vec3.new(0,0,0), Vec3.new(1,1,1) } }");
    RoundTrip(lua, "数値キーと文字列キーの混在（$map）", R"({ 1, 2, 3, mode = "x" })");
    RoundTrip(lua, "疎な配列（$map）", "{ [1] = 'a', [3] = 'c', [10] = 'j' }");
    RoundTrip(lua, "小数キーと真偽キーの map", "{ [1.5] = 'half', [true] = 'yes', [0] = 'z', [-1] = 'n' }");
    RoundTrip(lua, "map の値に vec3 と入れ子", "{ [5] = Vec3.new(1,2,3), [7] = { a = { [9] = 'deep' } } }");
    RoundTrip(lua, "$ で始まるキー", R"({ ["$map"] = 1, ["$vec3"] = "not a vec", ["$num"] = 2, ["$bin"] = "zz" })");
    RoundTrip(lua, "NaN と無限大", "{ nan = 0/0, inf = math.huge, ninf = -math.huge }");
    RoundTrip(lua, "UTF-8 として不正な文字列（$bin）", R"({ bin = "\xff\xfe\x00abc", key = { ["\xc3\x28"] = 1 } })");
    RoundTrip(lua, "長い文字列と空文字列", R"({ s = string.rep("あ", 5000), e = "" })");
    {
        // 関数は飛ばされ、残りは往復する
        sol::object o = lua.safe_script("return { hp = 3, onHit = function() end, list = { 1, function() end, 3 } }");
        auto enc = luajson::ToJson(o);
        CHECK(enc.ok && enc.skipped.size() == 2, "関数は除外され、報告される");
        const save::DecodeResult dr = save::DecodeSaveFile(save::EncodeSaveFile({{"data", enc.value}}));
        CHECK(dr.ok() && dr.body["data"]["hp"] == 3 && dr.body["data"]["list"][1].is_null(), "除外後の本体が往復する");
    }
    {
        sol::object cyc = lua.safe_script("local t = { a = 1 }; t.self = t; return t");
        CHECK(!luajson::ToJson(cyc).ok, "循環参照は符号化の前に失敗する（ToJson のフックをそのまま使う）");
    }
}

// ---- 改ざん ----
static void Test_Tamper()
{
    json body = {{"slot", "1"}, {"playTime", 12.5}, {"data", {{"hp", 10}, {"name", "x"}, {"v", json{{"$vec3", {1.0, 2.0, 3.0}}}}}}};
    const std::string good = save::EncodeSaveFile(body);
    CHECK(save::DecodeSaveFile(good).ok(), "正しいセーブは読める");

    // 全バイトを 1 つずつ反転して、全部が拒否される（ヘッダ・本体・署名のどこでも）
    int accepted = 0;
    for (size_t i = 0; i < good.size(); ++i)
    {
        std::string b = good;
        b[i] = static_cast<char>(b[i] ^ 0x01);
        if (save::DecodeSaveFile(b).ok()) ++accepted;
    }
    CHECK(accepted == 0, "1 バイトの書き換えは（どの位置でも）読み込み拒否");
    {
        const auto r = save::DecodeSaveFile(std::string(good.begin(), good.end() - 1));
        CHECK(r.status == save::DecodeStatus::Tampered, "切り詰めは Tampered");
        const auto r2 = save::DecodeSaveFile(good + "x");
        CHECK(r2.status == save::DecodeStatus::Tampered, "末尾への追記は Tampered");
        const auto r3 = save::DecodeSaveFile(good.substr(0, 20));
        CHECK(!r3.ok(), "短すぎるものは拒否");
    }
    {
        std::string b = good;
        b[good.size() - 40] ^= 0x10;
        CHECK(save::DecodeSaveFile(b).status == save::DecodeStatus::Tampered, "本体の書き換えは Tampered");
    }
    // 別のゲーム（別の鍵）のセーブは読めない
    {
        save::SaveKey other{};
        for (size_t i = 0; i < other.size(); ++i) other[i] = static_cast<uint8_t>(i * 7 + 1);
        save::SetSaveKeyOverrideForTest(&other);
        const std::string foreign = save::EncodeSaveFile(body);
        CHECK(save::DecodeSaveFile(foreign).ok(), "同じ鍵なら読める");
        save::SetSaveKeyOverrideForTest(nullptr);
        CHECK(save::DecodeSaveFile(foreign).status == save::DecodeStatus::Tampered, "別のゲームの鍵で署名されたセーブは Tampered");
        CHECK(save::DecodeSaveFile(good).ok(), "鍵を戻せば元のセーブは読める");
    }
    // 署名が合っていても本体が壊れていれば BadFormat（深すぎる入れ子など）
    {
        std::string deep;
        for (int i = 0; i < 200; ++i) { deep.push_back(7); deep.append("\x01\x00\x00\x00", 4); }
        deep.push_back(0);
        nlohmann::json out;
        size_t pos = 0;
        CHECK(!save::DecodeValue(deep, pos, out), "深すぎる入れ子は拒否（再帰で落ちない）");
        std::string huge("\x07\xff\xff\xff\xff", 5);
        pos = 0;
        CHECK(!save::DecodeValue(huge, pos, out), "巨大な件数の宣言は確保せずに拒否");
    }
    // Lua へはエラーで返る（ReadSlot は !ok の status を返す）
    CHECK(std::string(save::DecodeStatusName(save::DecodeStatus::Tampered)) == "tampered", "状態名");
}

// ---- 旧形式の移行 ----
static void Test_Migration()
{
    const fs::path root = fs::temp_directory_path() / L"dx12_playerfiles_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "saves", ec);

    // 旧 JSON セーブ
    {
        const json legacy = {{"engineFormat", 1}, {"slot", "old"}, {"savedAtUnix", 100},
                             {"data", {{"hp", 5}, {"pos", json{{"$vec3", {1.0, 2.0, 3.0}}}}}}};
        WriteFile(root / "saves" / "old.sav", legacy.dump(1, '\t'));
        save::IFileOps& ops = save::RealFileOps();
        const save::ReadResult r1 = save::ReadSlot(ops, root / "saves", "old");
        CHECK(r1.ok() && r1.decoded.body == legacy, "旧 JSON セーブが読める");
        const std::string now = ReadFile(root / "saves" / "old.sav");
        CHECK(now.compare(0, 4, "UNSV") == 0, "新形式へ書き直された");
        CHECK(fs::exists(root / "saves" / "old.sav.migrated"), "元が .migrated へ退避された");
        CHECK(ReadFile(root / "saves" / "old.sav.migrated") == legacy.dump(1, '\t'), "退避されたのは元の内容");
        const save::ReadResult r2 = save::ReadSlot(ops, root / "saves", "old");
        CHECK(r2.ok() && r2.decoded.body == legacy && !r2.decoded.legacyJson, "2 回目は新形式から読める");
        const auto list = save::ListSlots(ops, root / "saves");
        CHECK(list.size() == 1 && list[0].slot == "old", "一覧に .migrated は出ない");
        // 壊れた旧 JSON は移行せず BadJson
        WriteFile(root / "saves" / "bad.sav", "{ not json");
        const save::ReadResult r3 = save::ReadSlot(ops, root / "saves", "bad");
        CHECK(r3.decoded.status == save::DecodeStatus::BadJson && fs::exists(root / "saves" / "bad.sav"), "壊れた旧 JSON は触らない");
    }

    // 旧 settings.json
    {
        WriteFile(root / "settings.json", R"({"video_vsync": 1, "render_scale": 0.75, "my_key": 42, "str": "x"})");
        std::map<std::string, double> got;
        const auto r = save::MigrateLegacySettings(root / "settings.json", root / "settings.bin", got);
        CHECK(r == save::MigrateResult::Migrated, "settings.json を移行");
        CHECK(got.size() == 3 && got["render_scale"] == 0.75 && got["my_key"] == 42, "数値だけが移る");
        CHECK(!fs::exists(root / "settings.json") && fs::exists(root / "settings.json.migrated"), "元は .migrated");
        std::map<std::string, double> back;
        CHECK(save::ReadSettingsFile(root / "settings.bin", back) && back == got, "settings.bin から読める");
        // bin があれば旧ファイルは触らない
        WriteFile(root / "settings.json", R"({"a": 1})");
        std::map<std::string, double> g2;
        CHECK(save::MigrateLegacySettings(root / "settings.json", root / "settings.bin", g2) == save::MigrateResult::NoLegacy
              && fs::exists(root / "settings.json"), "新形式があるときは移行しない");
        fs::remove(root / "settings.json", ec);
        CHECK(save::MigrateLegacySettings(root / "none.json", root / "none.bin", g2) == save::MigrateResult::NoLegacy, "旧ファイル無し");
        WriteFile(root / "broken.json", "{ nope");
        CHECK(save::MigrateLegacySettings(root / "broken.json", root / "broken.bin", g2) == save::MigrateResult::Failed
              && fs::exists(root / "broken.json") && !fs::exists(root / "broken.bin"), "壊れた旧ファイルは触らず Failed");
    }

    // 旧 input_bindings.json
    {
        const json legacy = {{"jump", json::array({{{"key", 32}, {"c", {1.0, 0.0, 0.0}}}, {{"key", 90}, {"c", {0.5, 0.25, 1.0}}}})},
                             {"fire", json::array({{{"key", 70}, {"c", {1.0, 1.0, 0.0}}}})},
                             {"none", json::array()}};
        WriteFile(root / "input_bindings.json", legacy.dump(2));
        json got;
        const auto r = save::MigrateLegacyInput(root / "input_bindings.json", root / "input.bin", got);
        CHECK(r == save::MigrateResult::Migrated, "input_bindings.json を移行");
        CHECK(got == legacy, "キー・色・空の割り当てが戻る");
        CHECK(!fs::exists(root / "input_bindings.json") && fs::exists(root / "input_bindings.json.migrated"), "元は .migrated");
        json back;
        CHECK(save::ReadInputFile(root / "input.bin", back) && back == legacy, "input.bin から読める");
    }
    fs::remove_all(root, ec);
}

// ---- 形式の堅牢性 ----
static void Test_Formats()
{
    const std::map<std::string, double> s = {{"a", 1}, {"日本語", -2.5}, {"z", 1e300}};
    const std::string bytes = save::EncodeSettings(s);
    std::map<std::string, double> out;
    CHECK(save::DecodeSettings(bytes, out) && out == s, "settings の往復");
    int accepted = 0;
    for (size_t i = 0; i < bytes.size(); ++i)
    {
        std::string b = bytes;
        b[i] ^= 0x01;
        std::map<std::string, double> o;
        if (save::DecodeSettings(b, o)) ++accepted;
    }
    CHECK(accepted == 0, "settings の 1 バイト破損は検出される（既定へ戻る）");
    CHECK(!save::DecodeSettings(bytes.substr(0, bytes.size() - 1), out), "settings の切り詰め");
    CHECK(!save::DecodeSettings("", out) && !save::DecodeSettings("UNST", out), "短い入力で落ちない");

    json in = {{"a", json::array({{{"key", 65}, {"c", {1.0, 0.5, 0.25}}}})}};
    const std::string ib = save::EncodeInputBindings(in);
    json back;
    CHECK(save::DecodeInputBindings(ib, back) && back == in, "input の往復");
    CHECK(!save::DecodeInputBindings(ib.substr(0, ib.size() - 2), back), "input の切り詰め");
}

// ---- 原子的な書き込み ----
class FailingOps final : public save::IFileOps
{
public:
    std::map<std::wstring, std::string> files;
    bool failWrite = false;
    bool ReadAll(const fs::path& p, std::string& out) override { auto it = files.find(p.wstring()); if (it == files.end()) return false; out = it->second; return true; }
    bool WriteAll(const fs::path& p, std::string_view b) override
    {
        if (failWrite) { files[p.wstring()] = std::string(b.substr(0, b.size() / 2)); return false; }
        files[p.wstring()] = std::string(b); return true;
    }
    bool Exists(const fs::path& p) override { return files.count(p.wstring()) != 0; }
    bool Remove(const fs::path& p) override { files.erase(p.wstring()); return true; }
    bool CreateDirs(const fs::path&) override { return true; }
    bool Rename(const fs::path& a, const fs::path& b) override
    {
        auto it = files.find(a.wstring());
        if (it == files.end()) return false;
        files[b.wstring()] = it->second;
        files.erase(a.wstring());
        return true;
    }
    std::vector<std::string> ListFiles(const fs::path&) override { return {}; }
};

static void Test_Atomic()
{
    const fs::path root = fs::temp_directory_path() / L"dx12_playerfiles_atomic";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    // 実ファイル: 書いた後に .tmp が残らない。置き換えは元を壊さない
    std::map<std::string, double> a = {{"x", 1}};
    CHECK(save::WriteSettingsFile(root / "settings.bin", a), "書ける");
    std::map<std::string, double> b = {{"x", 2}, {"y", 3}};
    CHECK(save::WriteSettingsFile(root / "settings.bin", b), "上書きできる");
    std::map<std::string, double> got;
    CHECK(save::ReadSettingsFile(root / "settings.bin", got) && got == b, "新しい内容");
    int tmps = 0;
    for (auto& e : fs::directory_iterator(root, ec)) if (e.path().extension() == L".tmp") ++tmps;
    CHECK(tmps == 0, ".tmp が残らない");
    // 書き込み先がフォルダ（置き換えできない）→ 失敗し、元のファイルは無傷
    {
        const std::string before = ReadFile(root / "settings.bin");
        std::string err;
        // 別のハンドルで開いたままにして置き換えを失敗させる
        HANDLE h = CreateFileW((root / "settings.bin").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        const bool ok = save::WriteSettingsFile(root / "settings.bin", {{"z", 9}}, &err);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        CHECK(!ok, "使用中のファイルへは置き換えられない");
        CHECK(ReadFile(root / "settings.bin") == before, "失敗しても元は無傷");
        int tmps2 = 0;
        for (auto& e : fs::directory_iterator(root, ec)) if (e.path().extension() == L".tmp") ++tmps2;
        CHECK(tmps2 == 0, "失敗しても .tmp が残らない");
    }

    // セーブ: 書き込みが途中で失敗する偽物。旧 JSON の移行は、失敗したら元へ戻す
    {
        FailingOps ops;
        const fs::path dir = L"X:/saves";
        const json legacy = {{"slot", "s"}, {"data", {{"hp", 1}}}};
        ops.files[save::SlotPath(dir, "s").wstring()] = legacy.dump();
        ops.failWrite = true;
        const save::ReadResult r = save::ReadSlot(ops, dir, "s");
        CHECK(r.ok() && r.decoded.body == legacy, "移行の書き込みに失敗しても読み取りは成功する");
        CHECK(ops.files[save::SlotPath(dir, "s").wstring()] == legacy.dump(), "元の旧 JSON が元の場所に残る");
        ops.failWrite = false;
        const save::ReadResult r2 = save::ReadSlot(ops, dir, "s");
        CHECK(r2.ok() && ops.files.count(save::SlotPath(dir, "s").wstring() + L".migrated") == 1, "次の読み込みで移行できる");
    }
    fs::remove_all(root, ec);
}

// ---- 既定値の層 ----
static void Test_Defaults()
{
    const std::map<std::string, double> defaults = {{"video_vsync", 1}, {"shadow_quality", 2}};
    std::map<std::string, double> mine;
    CHECK(save::LayeredGet(mine, defaults, "video_vsync", 0) == 1, "プレイヤーの値が無ければ既定値");
    CHECK(save::LayeredGet(mine, defaults, "other", 7) == 7, "どちらにも無ければ呼び出し側の既定");
    save::LayeredSet(mine, defaults, "video_vsync", 1);
    CHECK(mine.empty(), "既定値と同じ値はプレイヤーのファイルへ入れない");
    save::LayeredSet(mine, defaults, "video_vsync", 0);
    CHECK(mine.size() == 1 && save::LayeredGet(mine, defaults, "video_vsync", 9) == 0, "違う値だけを持つ");
    save::LayeredSet(mine, defaults, "video_vsync", 1);
    CHECK(mine.empty(), "既定値へ戻したら消える");
    save::LayeredSet(mine, defaults, "custom", 5);
    CHECK(mine.size() == 1 && mine["custom"] == 5, "既定に無いキーは保存される");
    // 保存した内容に既定値が焼き込まれていない
    const std::string b = save::EncodeSettings(mine);
    std::map<std::string, double> back;
    CHECK(save::DecodeSettings(b, back) && back.count("shadow_quality") == 0 && back.count("video_vsync") == 0, "ファイルに既定値が入っていない");
}

int main()
{
    Test_LuaRoundTrip();
    Test_Tamper();
    Test_Migration();
    Test_Formats();
    Test_Atomic();
    Test_Defaults();
    std::printf("PlayerFiles: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
