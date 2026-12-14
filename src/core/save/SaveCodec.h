#pragma once

// セーブファイル（.sav）の v1 バイナリ形式（SCENE_LOAD_UNOPAK_DESIGN §7）。
//
//   "UNSV" | u16 version(=1) | u16 flags(=0) | u32 bodyLen | body | HMAC-SHA256(32)
//   HMAC は先頭から body の終わりまで全部にかかる。鍵は HKDF-SHA256 で導く（下の DeriveSaveKey）。
//
//   body = 型付きバイナリの値（Lua → LuaJson::ToJson が作った JSON 木をそのまま符号化する。
//   循環参照の検出・関数の除外は ToJson 側で済んでいる）。LuaJson の "$タグ" は型コードへ置き換える:
//     0 null / 1 false / 2 true / 3 i64 / 4 u64 / 5 f64 / 6 string(u32 len) / 7 array(u32 n) / 8 object(u32 n, key, value)
//     9 vec3(f64 x3)   ← {"$vec3":[x,y,z]}
//     10 map(u32 n, (key value)*)   ← {"$map":[[k,v],...]}
//     11 special number(u8: 0 nan / 1 inf / 2 -inf)   ← {"$num":"nan"|"inf"|"-inf"}
//     12 bin(u32 len, bytes)   ← {"$bin":"<16進>"}
//   タグの形が崩れたもの（要素数違いなど）は普通のオブジェクトとして符号化するので、往復で中身は変わらない。
//
// ★これは「改ざん検知」であって DRM ではない。鍵の元はゲームごとの秘密（exe の .unogs セクション）なので、
//   exe を持つ人（＝プレイヤー）は鍵を取り出せる。目的は、セーブを手で書き換える / 別のゲームのセーブを持ち込む
//   のを「読み込み拒否」にして、うっかりの破損と素朴な改造を弾くこと。
// ★エディタ / 開発ビルド（秘密が書かれていない exe）は固定の開発用の鍵を使う（下の kDevKeyPhrase。公開値）。
//   開発中のセーブは配布ゲームのセーブとは互換にならない（それで正しい）。

#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace dx12e::save
{

using SaveKey = std::array<uint8_t, 32>;

inline constexpr std::string_view kSaveMagic = "UNSV";
inline constexpr uint16_t kSaveFormatVersion = 1;

// 開発ビルド用の固定フレーズ（秘密ではない）
inline constexpr std::string_view kDevKeyPhrase = "UnoEngine development save key v1 (public, not a secret)";

// このプロセスの HMAC 鍵。配布ゲーム（exe に秘密あり）: HKDF(エンジン秘密 || ゲーム秘密)。開発: HKDF(エンジン秘密 || 開発フレーズ)。
SaveKey DeriveSaveKey();
// テスト用に鍵を差し替える（nullptr で解除）
void SetSaveKeyOverrideForTest(const SaveKey* key);

enum class BinStatus
{
    Ok,
    NotBinary,    // 先頭が UNSV ではない（旧 JSON の可能性）
    BadFormat,    // 長さ・版・型コードが不正
    Tampered,     // HMAC が合わない（書き換え / 別のゲームのセーブ / 破損）
};

// 本体 JSON → ファイル全体のバイト列
std::string EncodeSaveBinary(const nlohmann::json& body);
// ファイル全体 → 本体 JSON。detail に人が読む補足。
BinStatus DecodeSaveBinary(std::string_view bytes, nlohmann::json& body, std::string& detail);
bool LooksLikeBinarySave(std::string_view bytes);

// 値だけの符号化（HMAC・ヘッダ無し）。テスト用に公開。
void EncodeValue(const nlohmann::json& j, std::string& out);
bool DecodeValue(std::string_view in, size_t& pos, nlohmann::json& out, int depth = 0);

} // namespace dx12e::save
