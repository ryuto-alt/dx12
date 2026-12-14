#pragma once
//
// Archive — シーン / コンポーネントの直列化の抽象口（docs/SCENE_LOAD_UNOPAK_DESIGN.md §6.1）。
//
// 1 つのコードで「書く」と「読む」の両方に使える、名前付きフィールドの木（オブジェクト / 配列 / スカラー）。
//   JsonArchive   … 正本（.json シーン・.prefab）用。nlohmann::json の木へ書く / から読む。出力は従来とバイト一致。
//   BinaryArchive … エンジン内部（Play/Stop・Undo・コピペ・クック済み）用。型付き・リトルエンディアン・文字列表つき。
//
// 規則:
//  ・書く側: key != nullptr は「いまのオブジェクトの欄」、key == nullptr は「いまの配列の次の要素」。
//  ・読む側: Get* は「無い / 型が違う」で false を返し、out を触らない（＝既定値のまま残る後方互換）。
//    数値は整数 / 浮動小数のどれからでも読める（JSON の 1 と 1.0 を区別しない従来の挙動）。
//  ・このヘッダは具象コンポーネントにも nlohmann/json.hpp にも依存しない（json_fwd のみ）。
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace dx12e
{

class Archive
{
public:
    virtual ~Archive() = default;

    virtual bool IsReading() const = 0;
    bool IsWriting() const { return !IsReading(); }
    // 形式の版（JsonArchive は 0）。BinaryArchive は書き込み時の版 / 読み込んだファイルの版。
    virtual uint32_t FormatVersion() const { return 0; }

    // ---- 入れ物 ----
    // 書く: 新しいオブジェクトを開く（key==nullptr なら配列の要素）。読む: key の欄がオブジェクトなら入る。
    virtual bool BeginObject(const char* key) = 0;
    // 読む専用: いまの配列の index 番目の要素（オブジェクト）に入る。
    virtual bool BeginObjectAt(size_t index) = 0;
    virtual void EndObject() = 0;
    // 書く: count は予約の目安（0 でよい）。読む: 配列なら true で count に要素数。
    virtual bool BeginArray(const char* key, size_t& count) = 0;
    virtual void EndArray() = 0;

    // 読む専用
    virtual bool Has(const char* key) = 0;
    virtual void Keys(std::vector<std::string>& out) = 0;   // いまのオブジェクトの欄の名前

    // ---- 書く ----
    virtual void PutBool(const char* key, bool v) = 0;
    virtual void PutI32(const char* key, int32_t v) = 0;
    virtual void PutU32(const char* key, uint32_t v) = 0;
    virtual void PutI64(const char* key, int64_t v) = 0;
    virtual void PutU64(const char* key, uint64_t v) = 0;
    virtual void PutF32(const char* key, float v) = 0;
    virtual void PutF64(const char* key, double v) = 0;
    virtual void PutStr(const char* key, const std::string& v) = 0;
    virtual void PutF32s(const char* key, const float* v, size_t n) = 0;   // 小さな実数配列（ベクトル・色）
    // 外部の JSON の木をそのまま 1 つの欄として書く（シーン単位の設定・MissingModel の書き戻し用の橋。
    // BinaryArchive では型付きの木へ可逆に変換する）。
    virtual void PutTree(const char* key, const nlohmann::json& v) = 0;

    // ---- 読む ----
    virtual bool GetBool(const char* key, bool& out) = 0;
    virtual bool GetI32(const char* key, int32_t& out) = 0;
    virtual bool GetU32(const char* key, uint32_t& out) = 0;
    virtual bool GetI64(const char* key, int64_t& out) = 0;
    virtual bool GetU64(const char* key, uint64_t& out) = 0;
    virtual bool GetF32(const char* key, float& out) = 0;
    virtual bool GetF64(const char* key, double& out) = 0;
    virtual bool GetStr(const char* key, std::string& out) = 0;
    // 実数配列の先頭 n 個を読む（要素が n 個未満・数値でない要素があれば false で out は不変）
    virtual bool GetF32s(const char* key, float* out, size_t n) = 0;
    // いまの配列の index 番目が文字列なら読む
    virtual bool GetStrAt(size_t index, std::string& out) = 0;
    virtual bool GetTree(const char* key, nlohmann::json& out) = 0;
};

// 入れ物の RAII。ok が false（読めなかった）のときは End を呼ばない。
class ObjectScope
{
public:
    ObjectScope(Archive& a, const char* key) : m_a(a), m_ok(a.BeginObject(key)) {}
    ~ObjectScope() { if (m_ok) m_a.EndObject(); }
    ObjectScope(const ObjectScope&) = delete;
    ObjectScope& operator=(const ObjectScope&) = delete;
    explicit operator bool() const { return m_ok; }
private:
    Archive& m_a;
    bool m_ok;
};

class ObjectAtScope
{
public:
    ObjectAtScope(Archive& a, size_t i) : m_a(a), m_ok(a.BeginObjectAt(i)) {}
    ~ObjectAtScope() { if (m_ok) m_a.EndObject(); }
    ObjectAtScope(const ObjectAtScope&) = delete;
    ObjectAtScope& operator=(const ObjectAtScope&) = delete;
    explicit operator bool() const { return m_ok; }
private:
    Archive& m_a;
    bool m_ok;
};

class ArrayScope
{
public:
    ArrayScope(Archive& a, const char* key, size_t hint = 0) : m_a(a), m_count(hint), m_ok(a.BeginArray(key, m_count)) {}
    ~ArrayScope() { if (m_ok) m_a.EndArray(); }
    ArrayScope(const ArrayScope&) = delete;
    ArrayScope& operator=(const ArrayScope&) = delete;
    explicit operator bool() const { return m_ok; }
    size_t Count() const { return m_count; }
private:
    Archive& m_a;
    size_t m_count;
    bool m_ok;
};

// 型で振り分ける薄い口（反射のテンプレートや X マクロの展開が使う）。書く: Put / 読む: Get（無ければ false）。
inline void PutField(Archive& a, const char* k, bool v)               { a.PutBool(k, v); }
inline void PutField(Archive& a, const char* k, int32_t v)            { a.PutI32(k, v); }
inline void PutField(Archive& a, const char* k, uint32_t v)           { a.PutU32(k, v); }
inline void PutField(Archive& a, const char* k, float v)              { a.PutF32(k, v); }
inline void PutField(Archive& a, const char* k, const std::string& v) { a.PutStr(k, v); }
inline bool GetField(Archive& a, const char* k, bool& v)              { return a.GetBool(k, v); }
inline bool GetField(Archive& a, const char* k, int32_t& v)           { return a.GetI32(k, v); }
inline bool GetField(Archive& a, const char* k, uint32_t& v)          { return a.GetU32(k, v); }
inline bool GetField(Archive& a, const char* k, float& v)             { return a.GetF32(k, v); }
inline bool GetField(Archive& a, const char* k, std::string& v)       { return a.GetStr(k, v); }

} // namespace dx12e
