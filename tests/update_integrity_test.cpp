// 自動更新の安全性の純ロジック（core/UpdateIntegrity.h。標準ライブラリだけ）のテスト。
//   robocopy の終了コード / manifest の差分 / sha256 ファイルの解析 / Content-Length の照合 / 続行の判定 / 前回結果の解析
#include <cstdio>
#include <string>
#include <vector>

#include "core/UpdateIntegrity.h"

namespace ui = dx12e::updateintegrity;

static int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(cond)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

static bool Has(const std::vector<std::string>& v, const std::string& s)
{
    for (const auto& x : v) if (x == s) return true;
    return false;
}

static void TestRobocopy()
{
    for (int c : { 0, 1, 2, 3, 4, 5, 6, 7 }) CHECK(!ui::InterpretRobocopyExit(c).failed);
    for (int c : { 8, 9, 15, 16, 24 }) CHECK(ui::InterpretRobocopyExit(c).failed);
    CHECK(ui::InterpretRobocopyExit(-1).failed);   // 起動できなかった
    CHECK(ui::InterpretRobocopyExit(1).copied && !ui::InterpretRobocopyExit(1).extra);
    CHECK(ui::InterpretRobocopyExit(3).copied && ui::InterpretRobocopyExit(3).extra);
    CHECK(ui::InterpretRobocopyExit(4).mismatch);
    CHECK(!ui::InterpretRobocopyExit(0).copied);
}

static void TestPaths()
{
    CHECK(ui::NormalizeRelPath("a\\b\\c.dll\r") == "a/b/c.dll");
    CHECK(ui::NormalizeRelPath("./assets/x.png") == "assets/x.png");
    CHECK(ui::IsSafeRelPath("a/b.txt"));
    CHECK(!ui::IsSafeRelPath(""));
    CHECK(!ui::IsSafeRelPath("../x"));
    CHECK(!ui::IsSafeRelPath("a/../../x"));
    CHECK(!ui::IsSafeRelPath("/etc/x"));
    CHECK(!ui::IsSafeRelPath("C:/Windows/x"));
    CHECK(!ui::IsSafeRelPath("a//b"));
    CHECK(ui::IsUpdaterPrivatePath(".update_backup/v3/x.dll"));
    CHECK(ui::IsUpdaterPrivatePath(".UPDATE_MANIFEST.TXT"));
    CHECK(!ui::IsUpdaterPrivatePath("assets/.update_backup_like.txt"));
    // 日本語・韓国語（UTF-8）も通る
    CHECK(ui::IsSafeRelPath("\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0/\xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4.txt"));
}

static void TestManifest()
{
    const std::string oldText =
        "# comment\n"
        "DX12Engine.exe\r\n"
        "assets\\old_only.png\n"
        "assets/keep.png\n"
        "\n"
        "../evil.txt\n"            // 不正は捨てる
        ".update_backup/x\n"       // 管理ファイルは捨てる
        "Assets/Both.png\n";
    const auto oldM = ui::ParseManifest(oldText);
    CHECK(oldM.size() == 4);
    const std::vector<std::string> newM = { "DX12Engine.exe", "assets/keep.png", "assets/new_only.png", "assets/both.PNG" };
    const auto obsolete = ui::ComputeObsolete(oldM, newM);
    CHECK(obsolete.size() == 1);
    CHECK(Has(obsolete, "assets/old_only.png"));                 // 旧にあって新に無い
    CHECK(!Has(obsolete, "Assets/Both.png"));                    // 大文字小文字違いは同じファイル
    CHECK(!Has(obsolete, "user_file.txt"));                      // ユーザーのファイルは旧 manifest に無いので対象外
    CHECK(ui::ComputeObsolete({}, newM).empty());                // 旧 manifest が空なら何も消さない
    CHECK(ui::ComputeObsolete(oldM, oldM).empty());

    // 往復
    const std::string ser = ui::SerializeManifest({ "b.txt", "A/x.txt", "b.txt", "../bad" });
    const auto back = ui::ParseManifest(ser);
    CHECK(back.size() == 2);
    CHECK(back[0] == "A/x.txt" && back[1] == "b.txt");
}

static void TestSha256Parse()
{
    const std::string h = "0123456789abcdef0123456789ABCDEF0123456789abcdef0123456789abcdef";
    const std::string hl = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    CHECK(ui::ParseSha256Text(h + "  dx12-engine-v3.0.2.zip\n", "dx12-engine-v3.0.2.zip") == hl);
    CHECK(ui::ParseSha256Text(h + " *dx12-engine-v3.0.2.zip\r\n", "dx12-engine-v3.0.2.zip") == hl);
    CHECK(ui::ParseSha256Text(h + "\n", "dx12-engine-v3.0.2.zip") == hl);                    // ハッシュだけ
    CHECK(ui::ParseSha256Text("\xEF\xBB\xBF" + h + "  C:\\out\\dx12-engine-v3.0.2.zip", "DX12-ENGINE-V3.0.2.ZIP") == hl);   // BOM・パス・大小
    const std::string other = std::string(64, 'a');
    const std::string sums = other + "  Setup.exe\n" + h + "  dx12-engine-v3.0.2.zip\n";
    CHECK(ui::ParseSha256Text(sums, "dx12-engine-v3.0.2.zip") == hl);                        // SHA256SUMS から選ぶ
    CHECK(ui::ParseSha256Text(sums, "nothing.zip").empty());                                 // 無い名前
    CHECK(ui::ParseSha256Text(other + "\n" + h + "\n", "x.zip").empty());                    // ハッシュだけの行が複数なら採らない
    CHECK(ui::ParseSha256Text("", "x.zip").empty());
    CHECK(ui::ParseSha256Text("not a hash  x.zip", "x.zip").empty());
    CHECK(ui::ParseSha256Text(h.substr(0, 63) + "  x.zip", "x.zip").empty());                // 63 桁
    CHECK(ui::ParseSha256Text(h + "zz  x.zip", "x.zip").empty());                            // 64 桁の直後が区切りでない
}

static void TestChecks()
{
    CHECK(ui::CheckContentLength(1000, 1000) == ui::LengthCheck::Match);
    CHECK(ui::CheckContentLength(999, 1000) == ui::LengthCheck::Mismatch);
    CHECK(ui::CheckContentLength(1001, 1000) == ui::LengthCheck::Mismatch);
    CHECK(ui::CheckContentLength(1000, 0) == ui::LengthCheck::Unknown);
    CHECK(ui::CompareDigest("", "abc") == ui::DigestCheck::NotProvided);
    CHECK(ui::CompareDigest("ABC", "abc") == ui::DigestCheck::Match);
    CHECK(ui::CompareDigest("abd", "abc") == ui::DigestCheck::Mismatch);

    ui::IntegrityPolicy lax, strict;
    strict.requireSha256 = true;
    using L = ui::LengthCheck; using D = ui::DigestCheck;
    auto v = ui::DecideIntegrity(L::Match, D::Match, lax);
    CHECK(v.proceed && !v.warn);
    v = ui::DecideIntegrity(L::Mismatch, D::Match, lax);
    CHECK(!v.proceed && !v.reason.empty());
    v = ui::DecideIntegrity(L::Match, D::Mismatch, lax);
    CHECK(!v.proceed && !v.reason.empty());
    v = ui::DecideIntegrity(L::Match, D::NotProvided, lax);       // 既存リリース（sha256 無し）: 警告して続ける
    CHECK(v.proceed && v.warn);
    v = ui::DecideIntegrity(L::Match, D::NotProvided, strict);    // 将来の必須化: 中止
    CHECK(!v.proceed);
    v = ui::DecideIntegrity(L::Unknown, D::Match, strict);
    CHECK(v.proceed && v.warn);
    v = ui::DecideIntegrity(L::Mismatch, D::NotProvided, lax);
    CHECK(!v.proceed);

    // 4GB を超える大きさ（64 ビット）でも照合できる
    CHECK(ui::CheckContentLength(5ull * 1024 * 1024 * 1024, 5ull * 1024 * 1024 * 1024) == ui::LengthCheck::Match);
    CHECK(ui::CheckContentLength(1ull, 5ull * 1024 * 1024 * 1024 + 1) == ui::LengthCheck::Mismatch);
    CHECK(ui::CheckContentLength(1ull << 32, (1ull << 32) + 0) == ui::LengthCheck::Match);   // 32 ビットに切ると 0 になる値

    // 取得結果つきの判定: 404（提供なし）以外で期待値を取れなかったら、sha256 が必須でなくても中止する
    using F = ui::ShaFetch;
    auto f = ui::DecideIntegrityFull(L::Match, F::NotProvided, D::NotProvided, lax);
    CHECK(f.proceed && f.warn);                                    // 404 のときだけ警告で続ける
    f = ui::DecideIntegrityFull(L::Match, F::NotProvided, D::NotProvided, strict);
    CHECK(!f.proceed);
    for (F bad : { F::NetworkError, F::TooLarge, F::BadFormat })
    {
        f = ui::DecideIntegrityFull(L::Match, bad, D::NotProvided, lax);
        CHECK(!f.proceed);
        CHECK(f.reason.find("検証情報を取得できませんでした") != std::string::npos);
        CHECK(f.reason.find("後でもう一度お試しください") != std::string::npos);
    }
    f = ui::DecideIntegrityFull(L::Match, F::Found, D::Match, lax);
    CHECK(f.proceed && !f.warn);
    f = ui::DecideIntegrityFull(L::Match, F::Found, D::Mismatch, lax);
    CHECK(!f.proceed);
    f = ui::DecideIntegrityFull(L::Mismatch, F::Found, D::Match, lax);
    CHECK(!f.proceed);

    CHECK(ui::RequiredFreeBytes(100, 50, 10) == 160);
    CHECK(ui::RequiredFreeBytes(0, 0) == 64ull * 1024 * 1024);
}

static void TestShaLookup()
{
    using O = ui::FetchOutcome; using F = ui::ShaFetch;
    const std::string hex(64, 'a');
    auto ok = [&](const std::string& body) { ui::ShaAttempt a; a.outcome = O::Ok; a.body = body; return a; };
    auto oc = [&](O o) { ui::ShaAttempt a; a.outcome = o; return a; };

    CHECK(ui::ResolveSha256({ ok(hex + "  app.zip\n") }, "app.zip").status == F::Found);
    CHECK(ui::ResolveSha256({ ok(hex + "  app.zip\n") }, "app.zip").hex == hex);
    CHECK(ui::ResolveSha256({ oc(O::NotFound), ok(hex + "  app.zip\n") }, "app.zip").status == F::Found);   // .sha256 が無く SHA256SUMS にある
    CHECK(ui::ResolveSha256({ oc(O::NotFound), oc(O::NotFound) }, "app.zip").status == F::NotProvided);      // すべて 404 だけが「提供なし」
    CHECK(ui::ResolveSha256({}, "app.zip").status == F::NotProvided);
    CHECK(ui::ResolveSha256({ oc(O::Failed) }, "app.zip").status == F::NetworkError);
    CHECK(ui::ResolveSha256({ oc(O::NotFound), oc(O::Failed) }, "app.zip").status == F::NetworkError);      // 1 つ目 404・2 つ目が通信失敗
    CHECK(ui::ResolveSha256({ oc(O::Failed), ok(hex + "  app.zip\n") }, "app.zip").status == F::NetworkError);   // 失敗したら次で見つかっても進まない
    CHECK(ui::ResolveSha256({ oc(O::TooLarge) }, "app.zip").status == F::TooLarge);
    CHECK(ui::ResolveSha256({ ok("not a hash\n") }, "app.zip").status == F::BadFormat);
    CHECK(ui::ResolveSha256({ ok(hex + "  other.zip\n") }, "app.zip").status == F::BadFormat);                    // 別のファイルの行だけ
    CHECK(ui::ResolveSha256({ ok("garbage"), ok(hex + "  app.zip\n") }, "app.zip").status == F::Found);          // 1 つ目が読めなくても 2 つ目で見つかれば採る
    CHECK(ui::ResolveSha256({ ok("garbage"), oc(O::NotFound) }, "app.zip").status == F::BadFormat);
}

static void TestBlock()
{
    ui::UpdateResult r = ui::ParseUpdateResult("status=rollback_failed\ntag=v3.1.0\ncopy_exit=16\nfrom_version=3.0.2\n");
    CHECK(r.fromVersion == "3.0.2");
    CHECK(ui::ShouldBlockUpdate(r, "3.0.2"));       // まだ同じ版 → 更新を始めない
    CHECK(!ui::ShouldBlockUpdate(r, "3.1.0"));      // 入れ直されて版が変わった → 解除
    r = ui::ParseUpdateResult("status=rollback_failed\ntag=v3.1.0\n");
    CHECK(ui::ShouldBlockUpdate(r, "3.0.2"));       // from_version が無い古い結果は、安全側（止める）
    r = ui::ParseUpdateResult("status=rolled_back\ntag=v3.1.0\nfrom_version=3.0.2\n");
    CHECK(!ui::ShouldBlockUpdate(r, "3.0.2"));      // 戻せていれば次の更新を試してよい
    r = ui::ParseUpdateResult("status=ok\n");
    CHECK(!ui::ShouldBlockUpdate(r, "3.0.2"));
}

static void TestPrivatePaths()
{
    CHECK(ui::IsUpdaterPrivatePath(".update_manifest.txt"));
    CHECK(ui::IsUpdaterPrivatePath(".UPDATE_BACKUP/3.0.1/a.txt"));
    CHECK(ui::IsUpdaterPrivatePath(".update_backup"));
    CHECK(ui::IsUpdaterPrivatePath(".update_backup./x"));        // Windows は末尾の '.' を無視する
    CHECK(ui::IsUpdaterPrivatePath(".update_backup /x"));
    CHECK(ui::IsUpdaterPrivatePath(".update_manifest.txt."));
    CHECK(!ui::IsUpdaterPrivatePath("assets/.update_backup/x"));  // 入れ子は別物（直下だけが管理場所）
    CHECK(!ui::IsUpdaterPrivatePath("update_backup/x"));
    CHECK(!ui::IsUpdaterPrivatePath("a.txt"));

    // バッチ・robocopy へ渡せない文字
    for (const char* bad : { "a*b.txt", "a?b.txt", "a<b.txt", "a>b.txt", "a|b.txt", "a\"b.txt", "d/a*.txt" })
        CHECK(!ui::IsSafeRelPath(bad));
    CHECK(ui::IsSafeRelPath("a/b!c.txt"));      // ! は拒否しない（遅延展開は OFF で守る）
    CHECK(ui::IsSafeRelPath("a (1)/b&c %x.txt"));
}

static void TestResult()
{
    auto r = ui::ParseUpdateResult("status=rolled_back\ntag=v3.0.2\ncopy_exit=8\n");
    CHECK(r.status == ui::UpdateResult::Status::RolledBack && r.tag == "v3.0.2" && r.copyExit == 8);
    CHECK(ui::UpdateResultMessage(r).find("元の版に戻しました") != std::string::npos);
    r = ui::ParseUpdateResult("status=ok\r\ntag=v3.0.2\r\ncopy_exit=1\r\n");
    CHECK(r.status == ui::UpdateResult::Status::Ok);
    CHECK(ui::UpdateResultMessage(r).empty());
    r = ui::ParseUpdateResult("status=rollback_failed\ntag=v3\ncopy_exit=16\n");
    CHECK(r.status == ui::UpdateResult::Status::RollbackFailed);
    CHECK(!ui::UpdateResultMessage(r).empty());
    r = ui::ParseUpdateResult("");
    CHECK(r.status == ui::UpdateResult::Status::None && ui::UpdateResultMessage(r).empty());
    r = ui::ParseUpdateResult("status=bogus\n");
    CHECK(r.status == ui::UpdateResult::Status::None);
}

int main()
{
    TestRobocopy();
    TestPaths();
    TestManifest();
    TestSha256Parse();
    TestChecks();
    TestShaLookup();
    TestBlock();
    TestPrivatePaths();
    TestResult();
    std::printf("UpdateIntegrityTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
