#pragma once

// 履歴（git log）の解析とコミットグラフのレーン割り当て（純関数。プロセスを起動しない）。
// docs/GIT_POWERUP_DESIGN.md 2-C。
//
// 入力は次のコマンドの標準出力（そのままの文字列）:
//   git log --topo-order -z --format=%H%x00%P%x00%an%x00%ae%x00%at%x00%D%x00%s -n 500
// -z により、1 件ぶんの 7 個のフィールドがすべて NUL（'\0'）で区切られ、件と件の間も NUL になる
// （つまり出力は NUL 区切りのトークン列で、7 トークンで 1 コミット）。
//
// 使い方（窓側）:
//   auto commits = ParseGitLog(output);                // 解析
//   GraphBuilder gb;  std::vector<GraphRow> rows;
//   gb.Append(commits, rows);                          // rows[i] が commits[i] の行
//   「さらに読む」で続きを取ったら、続きの解析結果を同じ gb に Append すれば線が続く。
//
// 描画の約束（1 行 = 上半分と下半分。列は左から 0 始まり）:
//   up      … 行の上端（列 fromCol）から、ノード（列 column）の中心へ向かう線。上の行から来て、このコミットで終わる。
//   down    … ノード（列 column）の中心から、行の下端（列 toCol）へ向かう線。親へ向かう。
//             fromCol/toCol が column と違う線は斜め（ブランチの分岐・合流）として描く。
//   through … このコミットと無関係に、行の上端から下端まで同じ列をまっすぐ通る線。
//   color   … 線ごとの色番号（0 から増える整数）。表示側が配色表の長さで割った余りで色を決める。
//             同じ枝の線は同じ番号を保つ（最初の親へ続く線は色を引き継ぐ）。

#include <string>
#include <vector>

namespace dx12e::githistory
{

enum class RefKind
{
    Head,           // 切り離された HEAD（"HEAD" だけのとき）
    Branch,         // ローカルブランチ
    RemoteBranch,   // リモート追跡ブランチ（origin/main など）
    Tag,
};

struct GitRef
{
    std::string name;       // "main" / "origin/main" / "v1.0"
    RefKind     kind = RefKind::Branch;
    bool        isHead = false;   // 今チェックアウトしているブランチ（"HEAD -> main" の main）。Head 種別でも true
};

struct GitCommit
{
    std::string              hash;        // 40 桁（SHA-256 リポジトリなら 64 桁）
    std::string              shortHash;   // 先頭 7 桁
    std::vector<std::string> parents;
    std::string              authorName;
    std::string              authorEmail;
    long long                time = 0;    // 作者日時（Unix 秒）
    std::vector<GitRef>      refs;        // %D の解析結果（表示順は git の出力順）
    std::string              subject;
};

struct ParseOptions
{
    // リモート追跡ブランチと見なす先頭の名前（"origin/main" の "origin"）。
    // 一覧に無い名前の "a/b" はローカルブランチ（feature/x など）として扱う。
    std::vector<std::string> remoteNames = {"origin", "upstream"};
};

struct ParseResult
{
    std::vector<GitCommit> commits;
    bool        incomplete = false;   // 末尾に 7 トークンに満たない端数があり、捨てた
};

// git log の出力を解析する。不正な入力でも落ちない（読めた分だけ返す）。
ParseResult ParseGitLogEx(const std::string& output, const ParseOptions& opt = {});
std::vector<GitCommit> ParseGitLog(const std::string& output, const ParseOptions& opt = {});

// %D の文字列（"HEAD -> main, tag: v1, origin/main"）だけの解析（テスト・再利用用）。
std::vector<GitRef> ParseRefNames(const std::string& decorations, const ParseOptions& opt = {});

struct GraphLine
{
    int fromCol = 0;
    int toCol = 0;
    int color = 0;
};

struct GraphThrough
{
    int col = 0;
    int color = 0;
};

struct GraphRow
{
    int  column = 0;            // このコミットのノードの列
    int  color = 0;             // ノードの色番号
    bool isMerge = false;       // 親が 2 つ以上
    std::vector<GraphLine>    up;
    std::vector<GraphLine>    down;
    std::vector<GraphThrough> through;
    int  columnCount = 1;       // この行で使う列の数（描画幅の目安。線とノードの最大の列 + 1）
};

// レーン割り当て。コミットは --topo-order（子が親より先）の並びで渡すこと。
// 続きを読んだときは同じインスタンスへ Append し続けると線が連続する。
class GraphBuilder
{
public:
    // commits ぶんの行を out の末尾へ足す（out.size() が commits.size() だけ増える）。
    void Append(const std::vector<GitCommit>& commits, std::vector<GraphRow>& out);

    // 状態を捨てて最初から（再読み込み時）
    void Reset();

    // 今まだ親を待っているレーンの数（テスト用）
    int ActiveLanes() const;

private:
    std::vector<std::string> m_lane;   // 各レーンが次に待つコミットの hash（空 = 空きレーン）
    std::vector<int>         m_color;  // 各レーンの色番号
    int                      m_nextColor = 0;
};

// 1 回で全部割り当てる便利関数
std::vector<GraphRow> LayoutGraph(const std::vector<GitCommit>& commits);

} // namespace dx12e::githistory
