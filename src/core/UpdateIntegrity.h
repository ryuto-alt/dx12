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
inline bool IsUpdaterPrivatePath(const std::string& normalized)
{
    const std::string l = LowerAscii(normalized);
    return l == ".update_manifest.txt" || l.compare(0, 15, ".update_backup/") == 0;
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

// ---------------------------------------------------------------------------
// 前回の更新の結果（更新バッチが書き、次回起動時に読む）
//   status=ok | rolled_back | rollback_failed / tag=vX.Y.Z / copy_exit=N
// ---------------------------------------------------------------------------
struct UpdateResult
{
    enum class Status { None, Ok, RolledBack, RollbackFailed };
    Status      status = Status::None;
    std::string tag;
    int         copyExit = 0;
};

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

// バックアップが要るか。大きさか更新日時が違うときだけ旧ファイルを退避する（同じものは戻す必要が無い）。
inline bool FileNeedsBackup(uint64_t srcSize, int64_t srcMtime, uint64_t dstSize, int64_t dstMtime)
{
    return srcSize != dstSize || srcMtime != dstMtime;
}

} // namespace dx12e::updateintegrity
