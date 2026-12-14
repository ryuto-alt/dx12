#pragma once
// JsonArchive — nlohmann::json の木を Archive として読み書きする（正本用。出力は従来の手書き json と同一）。
//   書く: root はオブジェクト（null なら object にする）。key の欄へ json を組み立てる（std::map なのでキー順は常に整列）。
//   読む: root は読み取り専用。
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "engine/serial/Archive.h"

namespace dx12e
{

class JsonArchive final : public Archive
{
public:
    // 書く
    explicit JsonArchive(nlohmann::json& root);
    // 読む
    explicit JsonArchive(const nlohmann::json& root);

    bool IsReading() const override { return m_reading; }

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

private:
    nlohmann::json* Slot(const char* key);            // 書く: key の欄（nullptr なら配列へ追加）を作って返す
    const nlohmann::json* Find(const char* key) const; // 読む

    bool m_reading = false;
    std::vector<nlohmann::json*> m_stack;
};

} // namespace dx12e
