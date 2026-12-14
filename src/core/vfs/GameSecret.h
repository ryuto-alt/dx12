#pragma once
//
// ゲームごとの秘密（32 バイト）。.unopak の鍵は
//   HKDF-SHA256( エンジン埋め込み秘密 || ゲームの秘密 , salt = pak ごとの乱数 )
// で導くので、別のゲームの exe では pak を開けない。
//
// ★置き場所: GameRuntime.exe（とエディタ exe）の専用 PE セクション ".unogs"（読み取り専用・64 バイト）。
//     offset 0  : magic "UNOGSEC1"（8 バイト）
//     offset 8  : 秘密（32 バイト。ビルド前は全部 0）
//     offset 40 : patched フラグ（u32。ビルドが秘密を書いたら 1）
//     offset 44 : 予約（20 バイト、0）
//   ビルド（BuildGame）は GameRuntime.exe のコピーの PE ヘッダを読み、セクション名 ".unogs" の
//   PointerToRawData を求めて、そこへ乱数を書き込む（PatchGameSecretInExe）。実行時は同じ領域を
//   volatile で読む（EmbeddedGameSecret）。
//
// ★強さの注意: 秘密は exe の中にあり、エンジンの秘密も exe に埋まっている。つまり鍵は exe から導ける。
//   これは「平文のアセットが転がらない」「ファイルを書き換えたら検出する」「別ゲームの pak を流用できない」
//   ための難読化と改ざん検知で、本格的な DRM ではない。
//   exe を書き換えるので、コードサイン済みの GameRuntime.exe ではビルド後に署名が無効になる（署名はビルド後に行うこと）。
//
#include <array>
#include <cstdint>
#include <string>
#include <filesystem>

namespace dx12e::vfs
{

inline constexpr std::size_t kGameSecretLen = 32;
using GameSecret = std::array<uint8_t, kGameSecretLen>;

// 実行中の exe に埋まっている秘密。patched が false（ビルドされていない exe）でも値（全 0）を返す。
GameSecret EmbeddedGameSecret(bool* outPatched = nullptr);

// 乱数の秘密を作る。
bool GenerateGameSecret(GameSecret& out);

// exe ファイルの ".unogs" セクションへ秘密を書く。失敗したら理由を err に入れて false。
bool PatchGameSecretInExe(const std::filesystem::path& exePath, const GameSecret& secret, std::string& err);

// exe ファイルから秘密を読む（テスト・検査用）。magic が無ければ false。
bool ReadGameSecretFromExe(const std::filesystem::path& exePath, GameSecret& out, bool& patched);

} // namespace dx12e::vfs
