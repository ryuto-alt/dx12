#pragma once

// git のマージドライバの入口（`DX12Engine.exe --git-merge-scene <base> <ours> <theirs> <path>`）。
// docs/GIT_POWERUP_DESIGN.md 2-E。GPU も窓も使わない。純粋なマージは SceneMerge.h。
//
// git からの呼ばれ方（`merge.unoscene.driver = "<exe>" --git-merge-scene %O %A %B %P`）:
//   base / ours / theirs は git が作った一時ファイル。path はリポジトリ内の相対パス（作業ディレクトリ = 作業ツリーの最上位）。
//   分割保存のセルファイル（<名前>.parts/cell_<x>_<z>.json）や .prefab も 1 ファイルとして同じ手順で扱う。
//   base が空・読めないとき（両側が同じファイルを追加した場合）は、空のシーンを base とする。
//   UTF-8 の BOM は読み飛ばす。UTF-16 など JSON として読めないものは失敗（終了コード 2）。
//
// 結果:
//   ・競合なし : マージ結果を ours のファイルへ書く。終了コード 0。以前の競合の一覧があれば消す。
//   ・競合あり : 競合したところは ours の値で書く。競合の一覧を
//                <project>/.dx12/merge-conflicts/<ConflictFileName(シーンの相対パス)> へ書き、終了コード 1。
//                （git はこれをコンフリクトとして扱い、ファイルは ours の値のままマージ中の状態で止まる）
//   ・失敗     : ours には触らず、終了コード 2（JSON として読めない・競合の一覧を書けない・例外など）。
//                メッセージは標準エラーへ。例外は外へ出さない。
//   書く順序: 競合の一覧を先に書き、ours は同じフォルダの一時ファイル経由（core/AtomicFile）で置き換える。
//             一覧を書けなければ ours には触らない。
//   分割保存のセルファイル: マージ後に "seq" は捨てる（次の保存でエンジンが作り直す。それまでの並びは「つなぎ順」）。
//             ルート（foo.json）の parts[].count は、作業ツリーのセルファイルから数え直す（読めなければ count を消す）。
//   競合が増える場合（SceneMerge.h）: マージ後に親が消えた子・親子の循環・旧形式の同名エンティティの増減。
//
// project = path を含むプロジェクトのルート。path から上へたどって `*.dx12proj` のあるフォルダを探す。
// 見つからないときは作業ディレクトリ（作業ツリーの最上位）を project とみなす。
//
// ■ 競合の一覧ファイル（<project>/.dx12/merge-conflicts/*.json）の形式（UI 側はこれを読む）
// {
//   "format": 1,
//   "scene": "assets/scenes/foo.json",          // project からの相対パス（"/" 区切り）
//   "resolution": "ours",                        // 書き出した結果は競合を ours の値で解決したもの
//   "conflicts": [                               // 配列。順番はエンティティの識別子順 → ルート設定
//     {
//       "type": "field",                         // "field" | "component" | "entity" | "setting"
//       "key": "12f903ab6e26d879",               // エンティティの識別子（guid。旧形式は "~名前#出現順"）。setting は空
//       "guid": "12f903ab6e26d879",              // guid（旧形式は空）
//       "entityName": "Door",                    // 表示用の名前
//       "component": "transform",                // field は属するコンポーネント。エンティティ直下の値（name など）は空。
//                                                //   component は競合したコンポーネント名。setting はルートのキー名
//       "field": "position",                     // field のときフィールド名。component / entity の競合は空。
//                                                //   setting は子のキー（キー全体が値なら空）
//       "base":   [0,0,0],                       // 祖先の値。無かった側はキーごと無い
//       "ours":   [1,0,0],                       // 自分の値（結果に書かれた値）
//       "theirs": [0,0,2]                        // 相手の値
//     }
//   ]
// }
// type の意味: field = 同じフィールドを両側で別の値にした / component = コンポーネントを片側が削除・片側が変更 /
//   entity = エンティティを片側が削除・片側が変更（base / ours / theirs はエンティティ丸ごと）/ setting = ルート設定。
// 値の無い側（ours が削除など）は該当のキーが無い。解決は SceneMerge.h の ApplyConflictChoice を使う。
// 追加の注意（SceneMerge.h の規則 4〜6）:
//   ・親が消えた子: 親のエンティティを結果へ残し（子のローカル座標が飛ばない）、type = "entity"・key = 親の識別子で報告する。
//     ApplyConflictChoice で ours を選ぶと ours の状態（ours が削除していれば削除）へそろえる。
//   ・親子の循環: ours と違う親を持つ側を ours の親へ戻し、type = "field"・field = "parentGuid"（旧形式は "parentKey"）で報告する。
//   ・旧形式（guid なし）の同名エンティティが片側で増減: key = "~名前"（"#" なし）の type = "entity"。
//     base / ours / theirs は同名エンティティの配列。結果は ours の群のまま。
//   ・旧形式の親は "parentKey"（親の識別子の文字列。"~名前#出現順"）で出す。内部名は出さない。

#include <string>

namespace dx12e::scenemerge
{

// 戻り値: 0 = 競合なし / 1 = 競合あり / 2 = 失敗。message が null でなければ人向けの 1 行を返す。
int RunMergeDriver(const std::string& basePath, const std::string& oursPath, const std::string& theirsPath,
                   const std::string& repoRelPath, std::string* message = nullptr);

// path（作業ディレクトリからの相対 or 絶対）を含むプロジェクトのルート（*.dx12proj のあるフォルダ）。無ければ空。
std::string FindProjectRoot(const std::string& anyPathInProject);

// 競合の一覧ファイル名: プロジェクトからの相対パス "assets/scenes/a.json" → "assets%2Fscenes%2Fa.json.json"
// （"/" と "\" は "%2F"、"%" は "%25"。別のパスが同じ名前にならない）
std::string ConflictFileName(const std::string& relPathFromProject);

// <project>/.dx12/merge-conflicts/<ConflictFileName>
std::string ConflictFilePath(const std::string& projectRoot, const std::string& relPathFromProject);

} // namespace dx12e::scenemerge
