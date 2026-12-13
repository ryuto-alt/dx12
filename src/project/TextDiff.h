#pragma once

// テキスト差分（純関数。GPU・ファイル・git に依存しない）。docs/GIT_POWERUP_DESIGN.md 2-B。
//
// 行単位は Myers の O(ND) 法。変更ブロック（連続する削除 + 追加）の中では、削除行と追加行を先頭から
// 順に 1 対 1 で組にして、行内を文字（UTF-8 のコードポイント）単位で再び差分し、変えた範囲を spans で返す。
//
// 比較の規則:
//   ・既定では改行コードの違い（CRLF / LF）は差分にしない（行の中身は末尾の '\r' を除いて比べる）。
//     違いそのものは DiffResult::oldEol / newEol / eolChanged で別に知らせる。
//   ・最終行の改行の有無の違いも行の差分にしない。oldFinalNewline / newFinalNewline / finalNewlineChanged で知らせる。
//   ・NUL バイトを含む入力は「バイナリ」として差分を取らない（binary = true）。
// 打ち切り:
//   ・どちらかの入力が maxBytes を超えたら差分を取らず、行数とバイト数だけを返す（truncated = true）。
//   ・編集距離が maxEditDistance を超えたら、先頭と末尾の一致を除いた真ん中を「全部削除 + 全部追加」にする
//     （approximate = true。結果は正しいが最小ではない）。

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dx12e::textdiff
{

enum class RowOp { Equal, Delete, Insert };

enum class EolStyle { None, Lf, CrLf, Mixed };

// 1 行ぶんの結果。text は改行（\n / \r\n）を含まない。
struct DiffRow
{
    RowOp       op = RowOp::Equal;
    int         oldLine = 0;     // 旧側の行番号（1 始まり）。Insert は 0
    int         newLine = 0;     // 新側の行番号（1 始まり）。Delete は 0
    std::string text;            // Equal は新側の文字列。Delete は旧側、Insert は新側
    // 行内で変わった範囲（text 内のバイト位置 [begin, end)）。組になった Delete / Insert 行だけに付く。
    // 空なら「行全体が変わった」か「組になっていない」。範囲は UTF-8 の文字境界に揃う。
    std::vector<std::pair<size_t, size_t>> spans;
};

// 「変更箇所へジャンプ」用: 連続する変更行（Delete / Insert）のかたまり。
struct ChangeBlock
{
    size_t firstRow = 0;   // rows の添字
    size_t rowCount = 0;
};

// 統合差分（unified diff）のかたまり（前後に contextLines 行の文脈を付けたもの）。
struct Hunk
{
    int    oldStart = 0, oldCount = 0;   // 旧側の開始行（1 始まり）と行数
    int    newStart = 0, newCount = 0;
    size_t firstRow = 0, rowCount = 0;   // rows の範囲
};

struct DiffOptions
{
    size_t maxBytes = 1024 * 1024;        // どちらかの入力がこれを超えたら要約のみ（設計書: 1MB 超）
    int    maxEditDistance = 2000;        // 行単位 Myers の打ち切り（メモリは D の 2 乗に比例）
    int    maxCharEditDistance = 400;     // 行内の文字単位 Myers の打ち切り
    size_t maxCharLineLength = 4000;      // これより長い行は文字単位の差分を取らない（コードポイント数）
    int    contextLines = 3;              // hunks の文脈の行数
    bool   ignoreEol = true;              // true: CRLF と LF の違いを差分にしない
    bool   charLevel = true;              // false: 行内の spans を計算しない
};

struct DiffResult
{
    bool binary = false;        // NUL を含む。rows は空
    bool truncated = false;     // 入力が大きすぎる。rows は空。件数は oldLines / newLines / oldBytes / newBytes のみ有効
    bool approximate = false;   // 編集距離の打ち切りで真ん中を丸ごと置き換えた
    bool identical = false;     // 行の中身が完全に同じ（改行コード・最終改行の違いは別に見る）

    size_t oldBytes = 0, newBytes = 0;
    size_t oldLines = 0, newLines = 0;

    size_t added = 0;           // Insert の行数（truncated / binary のときは 0）
    size_t removed = 0;         // Delete の行数
    size_t unchanged = 0;       // Equal の行数

    EolStyle oldEol = EolStyle::None, newEol = EolStyle::None;
    bool     eolChanged = false;           // 両方に改行があり、スタイルが違う
    bool     oldFinalNewline = false, newFinalNewline = false;   // 最終行が改行で終わっているか
    bool     finalNewlineChanged = false;  // 両方 1 行以上あり、最終改行の有無が違う

    std::vector<DiffRow>     rows;     // 全行（Equal を含む）。旧→新の順
    std::vector<ChangeBlock> changes;  // 変更のかたまり
    std::vector<Hunk>        hunks;    // 文脈つきのかたまり
};

// 差分を取る。入力は UTF-8（不正なバイト列でも壊れず、バイト単位で扱う）。
DiffResult Diff(std::string_view oldText, std::string_view newText, const DiffOptions& opt = {});

// 行に分ける（改行は含めない）。末尾が改行で終わるとき最後に空の行は作らない。"\r\n" の '\r' は取り除く。
std::vector<std::string> SplitLines(std::string_view text);

// 統合差分（unified diff）の文字列にする。ヘッダは "--- oldName" / "+++ newName"。差分が無ければ空文字列。
std::string ToUnifiedDiff(const DiffResult& r, const std::string& oldName, const std::string& newName);

// 汎用 Myers: 2 つの整数列の差分。delA[i] = a[i] が削除、insB[j] = b[j] が追加。
// 戻り値 false = maxD を超えたので打ち切った（delA / insB は先頭・末尾の一致以外を全部変更として埋める）。
bool MyersDiff(const std::vector<unsigned>& a, const std::vector<unsigned>& b, int maxD,
               std::vector<char>& delA, std::vector<char>& insB);

} // namespace dx12e::textdiff
