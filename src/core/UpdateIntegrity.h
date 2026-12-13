#pragma once

// ===========================================================================
// 自動更新の安全性まわりの純ロジック（標準ライブラリだけ。単体テスト: tests/update_integrity_test.cpp）
//   ・robocopy の終了コードの解釈（8 以上 = 失敗）
//   ・旧版の manifest（インストールされていたファイルの一覧）と新版の差分 = 新版で消えたファイル
//   ・<zip>.sha256 / SHA256SUMS の解析と照合
//   ・ダウンロードしたバイト数と Content-Length の照合
//   ・上の結果を合わせた「続けてよいか」の判定（requireSha256 を true にすれば sha256 を必須にできる）
//   ・前回の更新の結果ファイル（update_result.txt）の解析と、次回起動時に出す文言
// ===========================================================================

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace dx12e::updateintegrity
{

// ---------------------------------------------------------------------------
// robocopy の終了コード
//   0 = 何もコピーしていない / 1 = コピーした / 2 = 余分なファイルがある / 4 = 不一致がある（ビットの組み合わせ）
//   8 以上 = コピーに失敗したファイルがある（8 = 一部失敗, 16 = 致命的）。MSDN の仕様。
// ---------------------------------------------------------------------------
struct RobocopyResult
{
    bool failed   = false;   // 8 以上（または負 = 起動できなかった）
    bool copied   = false;   // 1 ビット
    bool extra    = false;   // 2 ビット
    bool mismatch = false;   // 4 ビット
};

inline RobocopyResult InterpretRobocopyExit(int code)
{
    RobocopyResult r;
    if (code < 0 || code >= 8) { r.failed = true; return r; }
    r.copied   = (code & 1) != 0;
    r.extra    = (code & 2) != 0;
    r.mismatch = (code & 4) != 0;
    return r;
}

// ---------------------------------------------------------------------------
// 相対パスの扱い（manifest / バックアップ）
// ---------------------------------------------------------------------------
// '\' を '/' にし、先頭の "./" と末尾の空白・CR を取る。
inline std::string NormalizeRelPath(std::string p)
{
    for (char& c : p) if (c == '\\') c = '/';
    while (!p.empty() && (p.back() == '\r' || p.back() == '\n' || p.back() == ' ' || p.back() == '\t')) p.pop_back();
    size_t b = 0;
    while (b < p.size() && (p[b] == ' ' || p[b] == '\t')) ++b;
    p.erase(0, b);
    while (p.compare(0, 2, "./") == 0) p.erase(0, 2);
    return p;
}

// インストール先の中だけを指す安全な相対パスか（空 / 絶対パス / ドライブ指定 / ".." を含むものは不可）。
inline bool IsSafeRelPath(const std::string& normalized)
{
    if (normalized.empty()) return false;
    if (normalized[0] == '/') return false;
    if (normalized.find(':') != std::string::npos) return false;
    // Windows のファイル名に使えない文字（* ? < > | "）と制御文字。バッチ・robocopy へ渡すパスを安全にする。
    for (unsigned char c : normalized)
        if (c < 0x20 || c == '*' || c == '?' || c == '<' || c == '>' || c == '|' || c == '"') return false;
    size_t pos = 0;
    while (pos <= normalized.size())
    {
        size_t next = normalized.find('/', pos);
        if (next == std::string::npos) next = normalized.size();
        const std::string comp = normalized.substr(pos, next - pos);
        if (comp.empty() || comp == ".." || comp == ".") return false;
        pos = next + 1;
    }
    return true;
}

inline std::string LowerAscii(std::string s)
{
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

// 更新が触れない場所（バックアップ置き場・更新の管理ファイル）。manifest にも差分にも入れない。
// Windows は名前の末尾の '.' と空白を無視する（".update_backup." も同じ場所を指す）ので、各部分を同じ形にして比べる。
inline bool IsUpdaterPrivatePath(const std::string& normalized)
{
    std::string l = LowerAscii(normalized);
    const size_t slash = l.find('/');
    std::string first = slash == std::string::npos ? l : l.substr(0, slash);
    while (!first.empty() && (first.back() == '.' || first.back() == ' ')) first.pop_back();
    if (slash == std::string::npos) return first == ".update_manifest.txt" || first == ".update_backup";
    return first == ".update_backup";
}

// manifest（1 行 1 相対パス。# 始まりと空行は無視）を読む。不正なパスは捨てる。
inline std::vector<std::string> ParseManifest(const std::string& text)
{
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= text.size())
    {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = NormalizeRelPath(text.substr(pos, nl - pos));
        pos = nl + 1;
        if (line.empty() || line[0] == '#') continue;
        if (!IsSafeRelPath(line) || IsUpdaterPrivatePath(line)) continue;
        out.push_back(std::move(line));
    }
    return out;
}

// manifest の書き出し（重複なし・大文字小文字を区別せず整列。UTF-8・LF）。
inline std::string SerializeManifest(const std::vector<std::string>& files)
{
    std::vector<std::string> v;
    std::set<std::string> seen;
    for (const auto& f : files)
    {
        std::string n = NormalizeRelPath(f);
        if (!IsSafeRelPath(n) || IsUpdaterPrivatePath(n)) continue;
        if (seen.insert(LowerAscii(n)).second) v.push_back(std::move(n));
    }
    std::sort(v.begin(), v.end(), [](const std::string& a, const std::string& b) { return LowerAscii(a) < LowerAscii(b); });
    std::string out = "# Uno Engine update manifest (files shipped by the installed version)\n";
    for (const auto& n : v) { out += n; out += '\n'; }
    return out;
}

// 旧版にあって新版に無いファイル（= 新版で消えたもの）。ユーザーが置いたファイルは旧 manifest に無いので含まれない。
// 比較は大文字小文字を区別しない（Windows）。
inline std::vector<std::string> ComputeObsolete(const std::vector<std::string>& oldManifest,
                                                const std::vector<std::string>& newManifest)
{
    std::set<std::string> keep;
    for (const auto& n : newManifest) keep.insert(LowerAscii(NormalizeRelPath(n)));
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (const auto& o : oldManifest)
    {
        std::string n = NormalizeRelPath(o);
        if (!IsSafeRelPath(n) || IsUpdaterPrivatePath(n)) continue;
        const std::string key = LowerAscii(n);
        if (keep.count(key) || !seen.insert(key).second) continue;
        out.push_back(std::move(n));
    }
    return out;
}

// ---------------------------------------------------------------------------
// sha256 ファイルの解析
// ---------------------------------------------------------------------------
inline bool IsHex64(const std::string& s)
{
    if (s.size() != 64) return false;
    for (char c : s)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    return true;
}

// <zip名>.sha256 または SHA256SUMS の本文から、fileName の SHA-256（小文字 16 進 64 桁）を取り出す。
//   形式: "<hex>  <name>" / "<hex> *<name>" / "<hex>"（ハッシュだけ）。name にパスが付いていれば末尾の名前で比べる。
//   複数行のときは fileName に一致する行だけを採る。ハッシュだけの行は、有効な行がそれ 1 行のときに限り採る。
//   見つからない / 不正なら空文字列。
inline std::string ParseSha256Text(const std::string& text, const std::string& fileName)
{
    std::string bareOnly;
    int validLines = 0;
    size_t pos = 0;
    while (pos <= text.size())
    {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(pos, nl - pos);
        pos = nl + 1;
        // UTF-8 BOM / CR / 前後の空白
        if (line.compare(0, 3, "\xEF\xBB\xBF") == 0) line.erase(0, 3);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        size_t b = 0;
        while (b < line.size() && (line[b] == ' ' || line[b] == '\t')) ++b;
        line.erase(0, b);
        if (line.empty() || line[0] == '#') continue;

        const std::string hex = line.substr(0, 64);
        if (!IsHex64(hex)) continue;
        std::string rest = line.substr(64);
        if (!rest.empty() && rest[0] != ' ' && rest[0] != '\t' && rest[0] != '*') continue;   // 64 桁の直後が区切りでない
        ++validLines;
        size_t r = 0;
        while (r < rest.size() && (rest[r] == ' ' || rest[r] == '\t' || rest[r] == '*')) ++r;
        rest.erase(0, r);
        if (rest.empty()) { bareOnly = LowerAscii(hex); continue; }
        for (char& c : rest) if (c == '\\') c = '/';
        const size_t slash = rest.find_last_of('/');
        if (slash != std::string::npos) rest.erase(0, slash + 1);
        if (LowerAscii(rest) == LowerAscii(fileName)) return LowerAscii(hex);
    }
    if (!bareOnly.empty() && validLines == 1) return bareOnly;
    return {};
}

// ---------------------------------------------------------------------------
// 照合
// ---------------------------------------------------------------------------
enum class LengthCheck { Match, Mismatch, Unknown };

// 受信バイト数と Content-Length。Content-Length が無い（0）なら Unknown。
inline LengthCheck CheckContentLength(uint64_t received, uint64_t contentLength)
{
    if (contentLength == 0) return LengthCheck::Unknown;
    return received == contentLength ? LengthCheck::Match : LengthCheck::Mismatch;
}

enum class DigestCheck { Match, Mismatch, NotProvided };

// expected が空なら NotProvided。16 進の大文字小文字は区別しない。
inline DigestCheck CompareDigest(const std::string& expectedHex, const std::string& actualHex)
{
    if (expectedHex.empty()) return DigestCheck::NotProvided;
    return LowerAscii(expectedHex) == LowerAscii(actualHex) ? DigestCheck::Match : DigestCheck::Mismatch;
}

// ---------------------------------------------------------------------------
// 期待する SHA-256 の取得結果（<zip>.sha256 → SHA256SUMS の順に取りに行った結果をまとめる）
//
// ★この照合は「ダウンロードの破損・途中切断」を見つけるためのもの。真正性（作者が出した物か）の保証ではない:
//   sha256 は zip と同じリリース（同じ GitHub 上）に置くので、リリースを書き換えられる相手は zip と sha256 の両方を差し替えられる。
//   真正性には署名（minisign など）が要る。未実装（docs/UPDATE_INTEGRITY.md の「積み残し」）。
// ---------------------------------------------------------------------------
enum class FetchOutcome { Ok, NotFound, Failed, TooLarge };   // 1 回の取得: 200 / 404 / 通信・その他の HTTP エラー / 大きすぎる

struct ShaAttempt
{
    FetchOutcome outcome = FetchOutcome::Failed;
    std::string  body;      // outcome == Ok のときの本文
};

enum class ShaFetch
{
    Found,          // 期待値を取れた
    NotProvided,    // すべて 404（このリリースには sha256 が添付されていない）= 警告で続けてよい唯一の場合
    NetworkError,   // 通信の失敗・404 以外の HTTP エラー（検証情報が本当に無いのか分からない）= 中止
    TooLarge,       // 大きすぎる応答 = 中止
    BadFormat,      // 取れたが 64 桁の 16 進として読めない / 対象のファイルの行が無い = 中止
};

struct ShaLookup
{
    ShaFetch    status = ShaFetch::NotProvided;
    std::string hex;
};

// attempts は取りに行った順（<zip>.sha256, SHA256SUMS）。前の候補が 404 のときだけ次へ進む。
//   200 で期待値が読めた → Found / 通信失敗・サイズ超過 → 即その結果（中止側）/ 200 だが読めない → 次を試し、最後まで読めなければ BadFormat /
//   全部 404 → NotProvided。
inline ShaLookup ResolveSha256(const std::vector<ShaAttempt>& attempts, const std::string& fileName)
{
    ShaLookup r;
    bool sawBad = false;
    for (const ShaAttempt& a : attempts)
    {
        switch (a.outcome)
        {
        case FetchOutcome::NotFound: continue;
        case FetchOutcome::Failed:   r.status = ShaFetch::NetworkError; return r;
        case FetchOutcome::TooLarge: r.status = ShaFetch::TooLarge; return r;
        case FetchOutcome::Ok:
        {
            const std::string hex = ParseSha256Text(a.body, fileName);
            if (!hex.empty()) { r.status = ShaFetch::Found; r.hex = hex; return r; }
            sawBad = true;
            break;
        }
        }
    }
    r.status = sawBad ? ShaFetch::BadFormat : ShaFetch::NotProvided;
    return r;
}

struct IntegrityPolicy
{
    bool requireSha256 = false;   // true にすると sha256 が無いリリースは中止（既存リリースには sha256 が無いので既定は false）
};

struct IntegrityVerdict
{
    bool        proceed = true;
    bool        warn    = false;      // 続けるが警告をログへ
    std::string reason;               // 中止 / 警告の理由（UTF-8・標準語。窓とログに出す）
};

inline IntegrityVerdict DecideIntegrity(LengthCheck len, DigestCheck dig, const IntegrityPolicy& policy)
{
    IntegrityVerdict v;
    if (len == LengthCheck::Mismatch)
    {
        v.proceed = false;
        v.reason = "ダウンロードしたファイルの大きさがサーバーの案内と一致しません。通信が途中で切れた可能性があります。";
        return v;
    }
    if (dig == DigestCheck::Mismatch)
    {
        v.proceed = false;
        v.reason = "ダウンロードしたファイルの SHA-256 が公開されている値と一致しません。改ざんまたは破損の可能性があるため中止しました。";
        return v;
    }
    if (dig == DigestCheck::NotProvided)
    {
        if (policy.requireSha256)
        {
            v.proceed = false;
            v.reason = "このリリースには SHA-256 が添付されていないため、安全を確認できず中止しました。";
            return v;
        }
        v.warn = true;
        v.reason = "このリリースには SHA-256 が添付されていないため、ファイルの正しさを照合できませんでした。";
        return v;
    }
    if (len == LengthCheck::Unknown)
    {
        v.warn = true;
        v.reason = "サーバーが大きさを案内しなかったため、受信サイズの照合は省きました（SHA-256 は一致しています）。";
    }
    return v;
}

// 取得結果も含めた判定。NotProvided（404）以外で期待値を取れなかったときは、sha256 が必須でなくても中止する
// （通信エラーを「添付されていない」と取り違えて、照合を素通りさせない）。
inline IntegrityVerdict DecideIntegrityFull(LengthCheck len, ShaFetch fetch, DigestCheck dig, const IntegrityPolicy& policy)
{
    if (fetch == ShaFetch::NetworkError || fetch == ShaFetch::TooLarge || fetch == ShaFetch::BadFormat)
    {
        IntegrityVerdict v;
        v.proceed = false;
        v.reason = "更新ファイルの検証情報を取得できませんでした。後でもう一度お試しください。";
        return v;
    }
    return DecideIntegrity(len, fetch == ShaFetch::Found ? dig : DigestCheck::NotProvided, policy);
}

// ---------------------------------------------------------------------------
// 前回の更新の結果（更新バッチが書き、次回起動時に読む）
//   status=ok | rolled_back | rollback_failed / tag=vX.Y.Z / copy_exit=N / from_version=更新前の版
// ---------------------------------------------------------------------------
struct UpdateResult
{
    enum class Status { None, Ok, RolledBack, RollbackFailed };
    Status      status = Status::None;
    std::string tag;
    int         copyExit = 0;
    std::string fromVersion;   // 更新を始めたときの版（kEngineVersion）
};

// 前回が rollback_failed（戻す途中でも失敗＝インストール先が壊れているかもしれない）で、まだ同じ版のままなら、
// 新しい更新を始めない（上から重ねて壊れ方を増やさない）。別の版に入れ直されていれば解除。
inline bool ShouldBlockUpdate(const UpdateResult& last, const std::string& currentVersion)
{
    return last.status == UpdateResult::Status::RollbackFailed && (last.fromVersion.empty() || last.fromVersion == currentVersion);
}

// 退避・上書きに要る空き容量（バイト）。退避 + 純増分 + 余裕（既定 64MB）。
inline uint64_t RequiredFreeBytes(uint64_t backupBytes, uint64_t growBytes, uint64_t margin = 64ull * 1024 * 1024)
{
    return backupBytes + growBytes + margin;
}

inline UpdateResult ParseUpdateResult(const std::string& text)
{
    UpdateResult r;
    size_t pos = 0;
    while (pos <= text.size())
    {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(pos, nl - pos);
        pos = nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.compare(0, 3, "\xEF\xBB\xBF") == 0) line.erase(0, 3);
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "status")
        {
            if (v == "ok") r.status = UpdateResult::Status::Ok;
            else if (v == "rolled_back") r.status = UpdateResult::Status::RolledBack;
            else if (v == "rollback_failed") r.status = UpdateResult::Status::RollbackFailed;
        }
        else if (k == "tag") r.tag = v;
        else if (k == "from_version") r.fromVersion = v;
        else if (k == "copy_exit")
        {
            bool neg = false; size_t i = 0;
            if (!v.empty() && v[0] == '-') { neg = true; i = 1; }
            int n = 0;
            for (; i < v.size() && v[i] >= '0' && v[i] <= '9'; ++i) n = n * 10 + (v[i] - '0');
            r.copyExit = neg ? -n : n;
        }
    }
    return r;
}

// 次回起動時に利用者へ出す文言。出すものが無ければ空。
inline std::string UpdateResultMessage(const UpdateResult& r)
{
    switch (r.status)
    {
    case UpdateResult::Status::RolledBack:
        return "更新に失敗したため元の版に戻しました" + (r.tag.empty() ? std::string() : "（" + r.tag + " への更新）") +
               "。ほかのアプリがファイルを使っている可能性があります。しばらくしてからもう一度お試しください。";
    case UpdateResult::Status::RollbackFailed:
        return "更新に失敗し、元の版へ戻す途中でも失敗しました。エンジンを入れ直してください"
               "（インストール先の .update_backup フォルダに更新前のファイルが残っています）。";
    default:
        return {};
    }
}

} // namespace dx12e::updateintegrity
