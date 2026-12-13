#pragma once
#include <filesystem>
#include <string>

namespace dx12e
{

// ファイル / フォルダをごみ箱へ送る（完全削除しない）。アセットブラウザと各ツール窓が共通で使う。
//
// ごみ箱に入らない場所（ネットワークドライブ・サイズ超過・ごみ箱が無効）では、OS が「完全に削除します」の
// 確認を出す（FOF_WANTNUKEWARNING）。ユーザーが断る・失敗した場合は false を返し、ファイルは消さない。
// 呼び出し側は戻り値を見てから「削除しました」か失敗を知らせること。
//   why … 失敗の理由（標準語。null 可）
bool MoveToRecycleBin(const std::filesystem::path& path, std::string* why = nullptr);

} // namespace dx12e
