// UnoTestPch(cmake/UnoDevBuild.cmake の L13)の置き場。中身は無い。
// プリコンパイル済みヘッダー(src/pch.h)を 1 回だけ作り、テスト exe の TU が REUSE_FROM で共有する。
namespace uno_test_pch_stub {
extern const int kAnchor;
const int kAnchor = 0;
}  // namespace uno_test_pch_stub
