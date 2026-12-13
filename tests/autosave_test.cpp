// オートセーブ退避スロット（core/AutosaveSlot.h）のテスト。
//
// 守りたいこと（どちらも壊れると作業が消える or 永久に聞かれ続ける）:
//  1) 明示保存 / 破棄をしたシーンの退避は確実に消える
//     → 消していなかったせいで「Ctrl+S で保存して終えても、次に開くたびに
//        『保存されていない自動保存が見つかりました』が出る」不具合になっていた。
//  2) 別シーンの退避は絶対に消さない（そこにしか無い未保存作業だから）
//  3) 中身が同じなら復旧の必要は無い（更新時刻の逆転で誤って聞かないための最後の砦）

#include "core/AutosaveSlot.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using namespace dx12e;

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

static void WriteFile(const std::string& path, const std::string& body)
{
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << body;
}

// dir/ に originPath=origin の退避一式（scene.json / scene.nav / meta.json）を作る。
// meta は nlohmann で組む（Windows のパスは '\' を含むので手書きの JSON だと壊れる）。
static void MakeSlot(const std::string& dir, const std::string& origin,
                     const std::string& body = "{\"entities\":[]}")
{
    const nlohmann::json meta{
        {"originPath", origin}, {"engineVersion", "1.9.0"}, {"savedAtUnix", 1},
    };
    WriteFile(autosave::ScenePath(dir), body);
    WriteFile(autosave::NavPath(dir),   "NAVBINARY");
    WriteFile(autosave::MetaPath(dir),  meta.dump(2));
}

static bool SlotExists(const std::string& dir)
{
    std::error_code ec;
    return fs::exists(autosave::ScenePath(dir), ec) || fs::exists(autosave::MetaPath(dir), ec);
}

int main()
{
    std::error_code ec;
    const std::string root = (fs::temp_directory_path(ec) / "dx12_autosave_test").string() + "/";
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    const std::string dir     = root + ".autosave/";
    const std::string sceneA  = root + "levelA.json";
    const std::string sceneB  = root + "levelB.json";
    WriteFile(sceneA, "{\"entities\":[]}");
    WriteFile(sceneB, "{\"entities\":[1]}");

    // ---- OriginPath ----
    {
        MakeSlot(dir, sceneA);
        CHECK(autosave::OriginPath(dir) == sceneA, "originPath を読めること");
    }

    // ---- 同じシーンなら消える（保存 / 破棄の直後にここへ来る）----
    {
        MakeSlot(dir, sceneA);
        CHECK(autosave::DiscardIfFor(dir, sceneA), "同じシーンの退避は破棄される");
        CHECK(!SlotExists(dir), "scene.json / meta.json が消えている");
        std::error_code e2;
        CHECK(!fs::exists(autosave::NavPath(dir), e2), "サイドカー(.nav)も道連れに消える");
    }

    // ---- ★別シーンの退避は消さない（消すと未保存作業が失われる）----
    {
        MakeSlot(dir, sceneA);
        CHECK(!autosave::DiscardIfFor(dir, sceneB), "別シーンの退避は破棄しない");
        CHECK(SlotExists(dir), "別シーンの退避はディスクに残る");
        CHECK(autosave::OriginPath(dir) == sceneA, "残った退避は元のまま");
    }

    // ---- 区切り文字 / 相対の揺れを吸収する ----
    {
        std::string mixed = sceneA;
        for (auto& c : mixed) if (c == '/') c = '\\';
        MakeSlot(dir, mixed);
        CHECK(autosave::DiscardIfFor(dir, sceneA), "区切り文字が違っても同一シーンと判定する");
    }

    // ---- 退避が無ければ何もしない / 空パスは無視 ----
    {
        fs::remove_all(dir, ec);
        CHECK(!autosave::DiscardIfFor(dir, sceneA), "退避が無ければ false");
        CHECK(autosave::OriginPath(dir).empty(), "退避が無ければ originPath は空");
        MakeSlot(dir, sceneA);
        CHECK(!autosave::DiscardIfFor(dir, ""), "空パスでは何も消さない");
        CHECK(SlotExists(dir), "空パスの後も退避は残っている");
    }

    // ---- 壊れた meta.json は「無い」と同じ扱い（例外を投げない）----
    {
        MakeSlot(dir, sceneA);
        WriteFile(autosave::MetaPath(dir), "{ this is not json");
        CHECK(autosave::OriginPath(dir).empty(), "壊れた meta は空を返す");
        CHECK(!autosave::DiscardIfFor(dir, sceneA), "壊れた meta では消さない（判断できないため）");
    }

    // ---- SameBytes ----
    {
        const std::string p1 = root + "same1.bin";
        const std::string p2 = root + "same2.bin";
        const std::string p3 = root + "diff.bin";
        const std::string p4 = root + "shorter.bin";
        std::string big(200 * 1024, 'x');          // チャンク境界(64KB)をまたぐ長さ
        big[150 * 1024] = 'y';
        WriteFile(p1, big);
        WriteFile(p2, big);
        std::string other = big; other[199 * 1024] = 'z';   // 最終チャンクだけ違う
        WriteFile(p3, other);
        WriteFile(p4, big.substr(0, 100 * 1024));

        CHECK(autosave::SameBytes(p1, p2), "同じ中身なら true（64KB 境界をまたいでも）");
        CHECK(!autosave::SameBytes(p1, p3), "最後のチャンクだけ違っても false");
        CHECK(!autosave::SameBytes(p1, p4), "長さが違えば false");
        CHECK(!autosave::SameBytes(p1, root + "nope.bin"), "存在しないファイルは false");
        CHECK(autosave::SameBytes(p1, p1), "同一ファイル同士は true");
    }

    // ---- ★別シーンの未復旧の退避は、上書きせず世代へ退避してから書く（スロットが 1 つしか無いため）----
    {
        fs::remove_all(dir, ec);
        CHECK(!autosave::NeedsRotate(dir, sceneA), "退避が無ければ退避の必要は無い");

        MakeSlot(dir, sceneA, "{\"entities\":[\"A\"]}");
        CHECK(!autosave::NeedsRotate(dir, sceneA), "同じシーンの退避は上書きしてよい（最新の状態に更新するだけ）");
        std::string mixed = sceneA;
        for (auto& c : mixed) if (c == '/') c = '\\';
        CHECK(!autosave::NeedsRotate(dir, mixed), "区切り文字が違っても同じシーン");
        CHECK(autosave::NeedsRotate(dir, sceneB), "別シーンの未復旧の退避がある → 退避が必要");

        const std::string kept = autosave::RotateSlot(dir, "20261213-101530");
        CHECK(!kept.empty(), "世代へ退避できる");
        CHECK(kept.find("20261213-101530_levelA") != std::string::npos, "世代フォルダ名は <日時>_<シーン名>");
        CHECK(!SlotExists(dir), "退避後、スロットは空く（scene.json / meta.json が移動）");
        CHECK(fs::exists(fs::path(kept) / "scene.json", ec) && fs::exists(fs::path(kept) / "meta.json", ec),
              "世代フォルダに scene.json と meta.json が両方ある");
        CHECK(fs::exists(fs::path(kept) / "scene.nav", ec), "ナビのサイドカーも一緒に移る");
        {
            std::ifstream f(fs::path(kept) / "scene.json", std::ios::binary);
            std::string body((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            CHECK(body.find("\"A\"") != std::string::npos, "退避した中身は元のまま（A の未保存作業が残る）");
        }
        CHECK(autosave::OriginPath(dir).empty(), "スロットの originPath は空（次は B が書ける）");
        CHECK(!autosave::NeedsRotate(dir, sceneB), "退避後は B を書いてよい");

        // 同じ日時（同じ秒）にもう一度退避しても、世代を上書きしない
        MakeSlot(dir, sceneA, "{\"entities\":[\"A2\"]}");
        const std::string kept2 = autosave::RotateSlot(dir, "20261213-101530");
        CHECK(!kept2.empty() && kept2 != kept, "同名の世代があれば別名にする");
        CHECK(fs::exists(fs::path(kept) / "scene.json", ec), "最初の世代は無傷");

        // 世代の整理: 古い順に消して keep 個にする。スロット本体は残る
        MakeSlot(dir, sceneB);
        for (int i = 0; i < 5; ++i)
        {
            const std::string d = dir + "2026010" + std::to_string(i) + "-000000_old/";
            WriteFile(d + "scene.json", "{}");
        }
        autosave::PruneArchives(dir, 3);
        int left = 0;
        for (auto& e : fs::directory_iterator(dir, ec)) if (e.is_directory() && fs::exists(e.path() / "scene.json", ec)) ++left;
        CHECK(left == 3, "世代は keep 個まで減る");
        CHECK(SlotExists(dir), "整理してもスロット本体は消えない");

        // 出どころ不明（meta が壊れている）の scene.json は上書きしない
        WriteFile(autosave::MetaPath(dir), "{ broken");
        CHECK(autosave::NeedsRotate(dir, sceneA), "meta が壊れた退避は出どころ不明＝上書きせず退避する");
        const std::string kept3 = autosave::RotateSlot(dir, "20261213-111111");
        CHECK(!kept3.empty() && kept3.find("unknown") != std::string::npos, "出どころ不明の世代名は unknown");

        // ファイル名に使えない文字は '_' に
        CHECK(autosave::ArchiveName("20261213-000000", "C:/x/a*b.json") == "20261213-000000_a_b", "シーン名の禁止文字を置き換える");
    }

    // ---- 出どころが空どうしは同じものとして上書きする ----
    {
        fs::remove_all(dir, ec);
        MakeSlot(dir, "");
        CHECK(!autosave::NeedsRotate(dir, ""), "出どころが空の退避は、書く側の出どころも空なら上書きしてよい");
        CHECK(autosave::NeedsRotate(dir, sceneA), "出どころが空の退避は、書く側に出どころがあれば上書きしない");
        CHECK(!autosave::SamePath("", ""), "空と空は SamePath としては同じにしない（消す側の安全）");
    }

    // ---- 世代フォルダの退避を復旧候補として見つける・捨てる ----
    {
        fs::remove_all(dir, ec);
        MakeSlot(dir, sceneB, "{\"entities\":[\"B-top\"]}");   // スロット本体は B の退避
        MakeSlot(dir + "20261213-100000_levelA/", sceneA, "{\"entities\":[\"A-old\"]}");
        MakeSlot(dir + "20261213-110000_levelA/", sceneA, "{\"entities\":[\"A-new\"]}");
        MakeSlot(dir + "20261213-120000_levelB/", sceneB, "{\"entities\":[\"B-arch\"]}");

        const std::string found = autosave::FindArchiveFor(dir, sceneA);
        CHECK(found.find("20261213-110000_levelA") != std::string::npos, "A の世代のうち、いちばん新しいものを返す");
        CHECK(!found.empty() && found.back() == '/', "返すパスは末尾 '/' 付き（ScenePath にそのまま渡せる）");
        CHECK(autosave::FindArchiveFor(dir, root + "none.json").empty(), "退避が無いシーンは空");
        CHECK(autosave::FindArchiveFor(dir, "").empty(), "空のパスは空");

        // 別シーンの世代と本体は触らない
        CHECK(autosave::DiscardArchivesFor(dir, sceneA) == 2, "A の世代は 2 個とも消える");
        CHECK(!fs::exists(dir + "20261213-110000_levelA", ec) && !fs::exists(dir + "20261213-100000_levelA", ec), "A の世代フォルダは無くなる");
        CHECK(fs::exists(dir + "20261213-120000_levelB/scene.json", ec), "B の世代は残る");
        CHECK(SlotExists(dir), "スロット本体は残る");

        // 世代フォルダを 1 つだけ捨てる（フォルダごと。外は触らない）
        autosave::DiscardSlotDir(dir + "20261213-120000_levelB/", dir);
        CHECK(!fs::exists(dir + "20261213-120000_levelB", ec), "世代フォルダはフォルダごと消える");
        CHECK(SlotExists(dir), "本体は残る");

        // 本体を指定したときは、本体のファイルだけ消える（dir 自身は消さない）
        autosave::DiscardSlotDir(dir, dir);
        CHECK(!SlotExists(dir) && fs::exists(dir, ec), "本体は中身だけ消えて、フォルダは残る");
    }

    // ---- 世代の整理が消したものを返す（ログに出すため）----
    {
        fs::remove_all(dir, ec);
        for (int i = 0; i < 4; ++i)
            WriteFile(dir + "2026010" + std::to_string(i) + "-000000_x/scene.json", "{}");
        const std::vector<std::string> gone = autosave::PruneArchives(dir, 2);
        CHECK(gone.size() == 2, "消した世代のパスを返す");
        CHECK(!gone.empty() && gone[0].find("20260100-000000_x") != std::string::npos, "古いものから消す");
    }

    fs::remove_all(root, ec);

    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
