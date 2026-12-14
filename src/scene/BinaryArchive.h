#pragma once
// BinaryArchive — エンジン内部用のコンパクトな型付きバイナリ（Play/Stop・Undo・コピペ・クック済みシーンの土台）。
//
// 形式（すべてリトルエンディアン）:
//   "UNOA" | u16 版 | u16 予約 | 文字列表（varint 個数, 各 varint 長 + UTF-8） | 根の値
//   値 = タグ 1 バイト + 本体:
//     0 null / 1 false / 2 true / 3 i64(zigzag varint) / 4 u64(varint) / 5 f32 / 6 f64
//     7 文字列（表の index varint）/ 8 オブジェクト（個数 + (キーの index, 値)*）/ 9 配列（個数 + 値*）/ 10 f32 配列（個数 + 生の f32*）
//   オブジェクト / 配列の個数は 3 バイト固定長の varint（書きながら後で埋めるため。上限 2,097,151）。
// 読む側は版が合わない・壊れている・途中で切れているデータを Valid()==false で拒否する（例外は投げない）。
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/serial/Archive.h"

namespace dx12e
{

class BinaryArchive final : public Archive
{
public:
    static constexpr uint32_t kVersion = 1;

    // 書く
    BinaryArchive();
    // 読む（data は呼び出し側が生きている間保持すること。中身はコピーしない文字列表を除き参照しない＝構築時にすべて解析する）
    BinaryArchive(const void* data, size_t size);

    bool IsReading() const override { return m_reading; }
    uint32_t FormatVersion() const override { return m_version; }
    bool Valid() const { return m_valid; }

    // 書き終わり: 全体のバイト列を返す（書く側のみ）
    std::string Finish();

    bool BeginObject(const char* key) override;
    bool BeginObjectAt(size_t index) override;
    void EndObject() override;
    bool BeginArray(const char* key, size_t& count) override;
    void EndArray() override;
    bool Has(const char* key) override;
    void Keys(std::vector<std::string>& out) override;

    void PutBool(const char* key, bool v) override;
    void PutI32(const char* key, int32_t v) override;
    void PutU32(const char* key, uint32_t v) override;
    void PutI64(const char* key, int64_t v) override;
    void PutU64(const char* key, uint64_t v) override;
    void PutF32(const char* key, float v) override;
    void PutF64(const char* key, double v) override;
    void PutStr(const char* key, const std::string& v) override;
    void PutF32s(const char* key, const float* v, size_t n) override;
    void PutTree(const char* key, const nlohmann::json& v) override;

    bool GetBool(const char* key, bool& out) override;
    bool GetI32(const char* key, int32_t& out) override;
    bool GetU32(const char* key, uint32_t& out) override;
    bool GetI64(const char* key, int64_t& out) override;
    bool GetU64(const char* key, uint64_t& out) override;
    bool GetF32(const char* key, float& out) override;
    bool GetF64(const char* key, double& out) override;
    bool GetStr(const char* key, std::string& out) override;
    bool GetF32s(const char* key, float* out, size_t n) override;
    bool GetStrAt(size_t index, std::string& out) override;
    bool GetTree(const char* key, nlohmann::json& out) override;

    // 読む側の入れ子の深さ（1 体ずつ読むループが、失敗しても次の体の位置を壊さないための保険）
    size_t ScopeDepth() const { return m_rstack.size(); }
    void RestoreScopeDepth(size_t d) { while (m_rstack.size() > d && m_rstack.size() > 1) m_rstack.pop_back(); }

    // 先頭が BinaryArchive の magic か（std::string に JSON とバイナリが混在する経路の判別用）
    static bool LooksBinary(const std::string& s) { return s.size() >= 4 && s[0] == 'U' && s[1] == 'N' && s[2] == 'O' && s[3] == 'A'; }

private:
    // ---- 書く側 ----
    struct WScope { size_t countPos; uint32_t count; bool isArray; };
    uint32_t Intern(const std::string& s);
    void WriteKey(const char* key);              // key があればキーの index を書く。配列要素なら count を数えるだけ
    void WVarint(uint64_t v);
    void WTag(uint8_t t) { m_body.push_back(static_cast<char>(t)); }
    void WJson(const nlohmann::json& v);
    void OpenScope(uint8_t tag, bool isArray);
    void CloseScope();

    // ---- 読む側 ----
    enum NodeType : uint8_t { kNull, kFalse, kTrue, kI64, kU64, kF32, kF64, kStr, kObj, kArr, kF32s, kStrRaw };
    struct Node
    {
        NodeType type = kNull;
        uint32_t key = 0;          // 親がオブジェクトのときのキー（文字列表の index）
        uint32_t count = 0;        // kObj / kArr / kF32s の個数
        uint64_t first = 0;        // kObj / kArr: 子の先頭（m_nodes の index）。kF32s: データ先頭のバイト位置。kI64/kU64/kF32/kF64: ビット列。kStr: 文字列表 index
    };
    void WStrValue(const std::string& s);
    bool NodeStr(const Node& n, std::string& out) const;
    struct KeyCacheEntry { const char* ptr = nullptr; uint32_t id = 0; };
    static constexpr size_t kKeyCache = 256;
    KeyCacheEntry m_keyCache[kKeyCache];
    bool Parse(const unsigned char* p, size_t n);
    bool ParseValue(const unsigned char*& p, const unsigned char* end, uint32_t nodeIndex, int depth);
    const Node* FindChild(const char* key) const;
    bool NodeToJson(uint32_t idx, nlohmann::json& out) const;
    bool NumberAt(const Node* n, double& d, int64_t& i, uint64_t& u) const;

    bool m_reading = false;
    bool m_valid = true;
    uint32_t m_version = kVersion;

    // 書く
    std::string m_body;
    std::vector<std::string> m_strings;
    std::unordered_map<std::string, uint32_t> m_stringIndex;
    std::vector<WScope> m_wstack;

    // 読む
    std::string m_data;                       // F32 配列の生データの参照先（コピーして保持）
    std::vector<Node> m_nodes;
    std::vector<std::string> m_rstrings;
    std::unordered_map<std::string, uint32_t> m_rindex;
    std::vector<uint32_t> m_rstack;
};

} // namespace dx12e
