#pragma once
// DataDoc / UNOB — 小さな JSON 系アセットの共通の読み口と、クック済みの共通バイナリ形式。
//
//   UNOB 形式（リトルエンディアン）:
//     "UNOB" | u16 版(=1) | u16 最小の読み手の版(=1) | u8 元の種類(Kind) | u8[3] 予約(0)
//     | varint 文字列表の個数 | (varint 長さ + UTF-8)*  | 値（型付きバイナリの木）
//     値: tag(1B) +
//         0 null / 1 false / 2 true / 3 整数(zigzag varint) / 4 符号なし整数(varint) / 5 f32 / 6 f64 /
//         7 文字列(表の index) / 8 オブジェクト(varint 個数, (キー index, 値)*) / 9 配列(varint 個数, 値*) /
//         10 f32 配列(varint 個数 + 生の float)  ← 全要素が「float で厳密に表せる実数」の配列だけ
//   JSON の値は 1 ビットも変えずに往復する（整数/符号なし/実数の別・キーの並び（nlohmann は昇順）まで一致）。
//
//   DataDoc::Parse は「JSON テキスト」と「UNOB」のどちらでも受け取り、nlohmann::json を返す。
//   各ローダーは json::parse の代わりにこれを呼ぶだけで、クック前（テキスト）もクック後（UNOB）も読める。
//   ヘッダだけで完結する（リンク先を選ばない）。
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#pragma warning(push)
#pragma warning(disable: 4189 4456 4458 4267 4996)
#include <nlohmann/json.hpp>
#pragma warning(pop)

namespace dx12e::datadoc
{

// 元の種類。UNOB のヘッダに入る（クック済みから元の拡張子を引けるように）。
enum class Kind : uint8_t
{
    Generic = 0,
    Material,        // .dxmat
    MatGraph,        // .dxmg
    Vfx,             // .uvfx
    Sequence,        // .dxseq
    UiAnim,          // .uianim
    SpriteAnim,      // .spranim
    AnimFsm,         // .animfsm
    TerrainLayers,   // .terrainlayers
    Prefab,          // .prefab
    InstSidecar,     // .inst/*.jsonl（1 行 = 1 インスタンスの数値配列）
    ImportOptions,   // *.import.json
    SceneFlow,       // sceneflow.json
    Splash,          // splash.json
    Loading,         // loading.json
    Network,         // network.json
    Hardware,        // hardware.json
    Scripting,       // scripting.json
    InputBindings,   // input_bindings.json
    Manifest,        // pak の __manifest__
    SceneCell,       // foo.parts/cell_*.json（.unoscene へ統合されるので出荷はしない）
    kCount
};

constexpr uint16_t kUnobVersion = 1;
constexpr uint16_t kUnobMinReader = 1;

inline bool IsUnob(const char* p, size_t n) { return n >= 12 && std::memcmp(p, "UNOB", 4) == 0; }
inline bool IsUnob(const std::string& s) { return IsUnob(s.data(), s.size()); }
inline bool IsUnob(const std::vector<uint8_t>& b) { return IsUnob(reinterpret_cast<const char*>(b.data()), b.size()); }

namespace detail
{
enum : uint8_t { kNull, kFalse, kTrue, kInt, kUint, kF32, kF64, kStr, kObj, kArr, kF32s };
constexpr int kMaxDepth = 128;

struct Writer
{
    std::string body;
    std::vector<std::string> strings;
    std::unordered_map<std::string, uint32_t> index;

    void Var(std::string& o, uint64_t v) { while (v >= 0x80) { o.push_back(static_cast<char>((v & 0x7F) | 0x80)); v >>= 7; } o.push_back(static_cast<char>(v)); }
    uint32_t Intern(const std::string& s)
    {
        auto it = index.find(s);
        if (it != index.end()) return it->second;
        const uint32_t id = static_cast<uint32_t>(strings.size());
        strings.push_back(s);
        index.emplace(s, id);
        return id;
    }
    template <class J> static bool FloatExact(const J& v) { return v.is_number_float() && static_cast<double>(static_cast<float>(v.template get<double>())) == v.template get<double>(); }
    // 深さの上限は読み側（Reader::Value）と同じ。超えるものは書かない（書けても読めないものを作らない）→ std::length_error
    template <class JT> void Value(const JT& v, int depth = 0)
    {
        using J = JT;
        if (depth > kMaxDepth) throw std::length_error("UNOB: 入れ子が深すぎます（上限 128）");
        switch (v.type())
        {
        case J::value_t::null: body.push_back(kNull); break;
        case J::value_t::boolean: body.push_back(v.template get<bool>() ? kTrue : kFalse); break;
        case J::value_t::number_integer:
        {
            const int64_t i = v.template get<int64_t>();
            body.push_back(kInt);
            Var(body, (static_cast<uint64_t>(i) << 1) ^ static_cast<uint64_t>(i >> 63));
            break;
        }
        case J::value_t::number_unsigned: body.push_back(kUint); Var(body, v.template get<uint64_t>()); break;
        case J::value_t::number_float:
        {
            const double d = v.template get<double>();
            const float f = static_cast<float>(d);
            if (static_cast<double>(f) == d) { body.push_back(kF32); body.append(reinterpret_cast<const char*>(&f), 4); }
            else { body.push_back(kF64); body.append(reinterpret_cast<const char*>(&d), 8); }
            break;
        }
        case J::value_t::string: body.push_back(kStr); Var(body, Intern(v.template get_ref<const std::string&>())); break;
        case J::value_t::object:
            body.push_back(kObj);
            Var(body, v.size());
            for (auto it = v.begin(); it != v.end(); ++it) { Var(body, Intern(it.key())); Value(it.value(), depth + 1); }
            break;
        case J::value_t::array:
        {
            bool allF = v.size() >= 2;
            if (allF) for (const auto& e : v) if (!FloatExact(e)) { allF = false; break; }
            if (allF)
            {
                body.push_back(kF32s);
                Var(body, v.size());
                for (const auto& e : v) { const float f = static_cast<float>(e.template get<double>()); body.append(reinterpret_cast<const char*>(&f), 4); }
            }
            else
            {
                body.push_back(kArr);
                Var(body, v.size());
                for (const auto& e : v) Value(e, depth + 1);
            }
            break;
        }
        default: body.push_back(kNull); break;   // binary / discarded は持たない
        }
    }
};

struct Reader
{
    const unsigned char* p;
    const unsigned char* end;
    std::vector<std::string> strings;
    // 展開の予算（バイト）。文字列表の 1 つを何度も参照させて入力の何千倍もの出力を作らせる攻撃（増幅）を止める。
    // 値 1 個あたり kNodeCost、文字列の参照は長さぶんを引く。予算は呼び出し側が入力の大きさの 64 倍 + 1 MB に設定する。
    uint64_t budget = ~0ull;
    static constexpr uint64_t kNodeCost = 24;
    bool Charge(uint64_t n)
    {
        if (n > budget) return false;
        budget -= n;
        return true;
    }
    void SetBudgetFor(size_t inputBytes) { budget = static_cast<uint64_t>(inputBytes) * 64ull + (1ull << 20); }

    bool Var(uint64_t& out)
    {
        uint64_t v = 0;
        for (int sh = 0; sh < 64; sh += 7)
        {
            if (p >= end) return false;
            const unsigned char b = *p++;
            v |= static_cast<uint64_t>(b & 0x7F) << sh;
            if (!(b & 0x80)) { out = v; return true; }
        }
        return false;
    }
    template <class J> bool Value(J& out, int depth)
    {
        if (depth > kMaxDepth || p >= end || !Charge(kNodeCost)) return false;
        const uint8_t tag = *p++;
        uint64_t v = 0;
        switch (tag)
        {
        case kNull: out = nullptr; return true;
        case kFalse: out = false; return true;
        case kTrue: out = true; return true;
        case kInt: if (!Var(v)) return false; out = static_cast<int64_t>(v >> 1) ^ -static_cast<int64_t>(v & 1); return true;
        case kUint: if (!Var(v)) return false; out = static_cast<uint64_t>(v); return true;
        case kF32: { if (end - p < 4) return false; float f; std::memcpy(&f, p, 4); p += 4; out = static_cast<double>(f); return true; }
        case kF64: { if (end - p < 8) return false; double d; std::memcpy(&d, p, 8); p += 8; out = d; return true; }
        case kStr:
            if (!Var(v) || v >= strings.size() || !Charge(strings[static_cast<size_t>(v)].size())) return false;
            out = strings[static_cast<size_t>(v)];
            return true;
        case kObj:
        {
            if (!Var(v) || v > static_cast<uint64_t>(end - p)) return false;
            out = J::object();
            for (uint64_t i = 0; i < v; ++i)
            {
                uint64_t k;
                if (!Var(k) || k >= strings.size() || !Charge(strings[static_cast<size_t>(k)].size())) return false;
                J c;
                if (!Value(c, depth + 1)) return false;
                out[strings[static_cast<size_t>(k)]] = std::move(c);
            }
            return true;
        }
        case kArr:
        {
            if (!Var(v) || v > static_cast<uint64_t>(end - p)) return false;
            out = J::array();
            for (uint64_t i = 0; i < v; ++i)
            {
                J c;
                if (!Value(c, depth + 1)) return false;
                out.push_back(std::move(c));
            }
            return true;
        }
        case kF32s:
        {
            if (!Var(v) || v > static_cast<uint64_t>(end - p) / 4 || !Charge(v * 16)) return false;
            out = J::array();
            for (uint64_t i = 0; i < v; ++i) { float f; std::memcpy(&f, p, 4); p += 4; out.push_back(static_cast<double>(f)); }
            return true;
        }
        default: return false;
        }
    }
};
} // namespace detail

namespace detail
{
// 文字列表 + 本体（w.body）→ UNOB のバイト列
inline std::string Assemble(Writer& w, Kind kind)
{
    std::string out;
    out.reserve(w.body.size() + 64);
    out.append("UNOB", 4);
    const uint16_t ver = kUnobVersion, minr = kUnobMinReader;
    out.append(reinterpret_cast<const char*>(&ver), 2);
    out.append(reinterpret_cast<const char*>(&minr), 2);
    out.push_back(static_cast<char>(kind));
    out.append(3, '\0');
    w.Var(out, w.strings.size());
    for (const std::string& s : w.strings) { w.Var(out, s.size()); out.append(s); }
    out.append(w.body);
    return out;
}

// ヘッダ + 文字列表を読んで、本体の先頭に r を置く。
inline bool OpenUnob(const char* data, size_t n, Reader& r, Kind* kindOut, std::string* err)
{
    auto fail = [&](const char* m) { if (err) *err = m; return false; };
    if (!IsUnob(data, n)) return fail("UNOB ではありません");
    uint16_t ver, minr;
    std::memcpy(&ver, data + 4, 2);
    std::memcpy(&minr, data + 6, 2);
    if (minr > kUnobVersion) return fail("UNOB の版が新しすぎます。エンジンを更新してください");
    if (ver < kUnobMinReader) return fail("UNOB の版が古すぎます。再クックしてください");
    if (kindOut) *kindOut = static_cast<Kind>(static_cast<uint8_t>(data[8]));
    r.p = reinterpret_cast<const unsigned char*>(data) + 12;
    r.end = reinterpret_cast<const unsigned char*>(data) + n;
    r.SetBudgetFor(n);
    uint64_t sc;
    if (!r.Var(sc) || sc > static_cast<uint64_t>(r.end - r.p)) return fail("UNOB の文字列表が壊れています");
    r.strings.reserve(static_cast<size_t>(sc));
    for (uint64_t i = 0; i < sc; ++i)
    {
        uint64_t len;
        if (!r.Var(len) || len > static_cast<uint64_t>(r.end - r.p)) return fail("UNOB の文字列表が壊れています");
        r.strings.emplace_back(reinterpret_cast<const char*>(r.p), static_cast<size_t>(len));
        r.p += len;
    }
    return true;
}
} // namespace detail

// 数値の行列（インスタンスのサイドカーなど）。木を作らずに直接読み書きする。
//   本体 = オブジェクト {"n": 行数, "stride": 1 行の個数, "v": f32 配列（n * stride 個）}。一般の Parse でも普通の JSON として読める。
inline std::string EncodeUnobF32Rows(const float* v, uint64_t rows, uint32_t stride, Kind kind)
{
    detail::Writer w;
    const uint32_t kn = w.Intern("n"), ks = w.Intern("stride"), kv = w.Intern("v");
    w.body.push_back(detail::kObj);
    w.Var(w.body, 3);
    w.Var(w.body, kn); w.body.push_back(detail::kUint); w.Var(w.body, rows);
    w.Var(w.body, ks); w.body.push_back(detail::kUint); w.Var(w.body, stride);
    w.Var(w.body, kv); w.body.push_back(detail::kF32s);
    w.Var(w.body, rows * stride);
    if (rows * stride) w.body.append(reinterpret_cast<const char*>(v), static_cast<size_t>(rows * stride) * 4);
    return detail::Assemble(w, kind);
}

inline bool DecodeUnobF32Rows(const char* data, size_t n, std::vector<float>& out, uint64_t& rows, uint32_t& stride,
                              Kind* kind = nullptr, std::string* err = nullptr)
{
    auto fail = [&](const char* m) { if (err) *err = m; return false; };
    detail::Reader r{nullptr, nullptr, {}};
    if (!detail::OpenUnob(data, n, r, kind, err)) return false;
    if (r.p >= r.end || *r.p++ != detail::kObj) return fail("UNOB: 数値の行列ではありません");
    uint64_t cnt;
    if (!r.Var(cnt) || cnt != 3) return fail("UNOB: 数値の行列ではありません");
    bool gotN = false, gotS = false, gotV = false;
    uint64_t nv = 0;
    uint64_t strideV = 0;
    for (int i = 0; i < 3; ++i)
    {
        uint64_t k, x;
        if (!r.Var(k) || k >= r.strings.size() || r.p >= r.end) return fail("UNOB: 数値の行列が壊れています");
        const std::string& name = r.strings[static_cast<size_t>(k)];
        const uint8_t tag = *r.p++;
        if (name == "n" && tag == detail::kUint && r.Var(x)) { rows = x; gotN = true; }
        else if (name == "stride" && tag == detail::kUint && r.Var(x)) { strideV = x; gotS = true; }
        else if (name == "v" && tag == detail::kF32s && r.Var(nv) && nv <= static_cast<uint64_t>(r.end - r.p) / 4)
        {
            out.resize(static_cast<size_t>(nv));
            if (nv) std::memcpy(out.data(), r.p, static_cast<size_t>(nv) * 4);
            r.p += nv * 4;
            gotV = true;
        }
        else return fail("UNOB: 数値の行列が壊れています");
    }
    if (!gotN || !gotS || !gotV || strideV == 0 || strideV > 64 || rows > nv || rows * strideV != nv) return fail("UNOB: 数値の行列の大きさが合いません");
    stride = static_cast<uint32_t>(strideV);
    return true;
}

// json -> UNOB のバイト列。
template <class J>
inline std::string EncodeUnobT(const J& v, Kind kind = Kind::Generic)
{
    detail::Writer w;
    w.Value(v);
    std::string out;
    out.reserve(w.body.size() + 64);
    out.append("UNOB", 4);
    const uint16_t ver = kUnobVersion, minr = kUnobMinReader;
    out.append(reinterpret_cast<const char*>(&ver), 2);
    out.append(reinterpret_cast<const char*>(&minr), 2);
    out.push_back(static_cast<char>(kind));
    out.append(3, '\0');
    w.Var(out, w.strings.size());
    for (const std::string& s : w.strings) { w.Var(out, s.size()); out.append(s); }
    out.append(w.body);
    return out;
}

// UNOB -> json。失敗（壊れている / 版が新しい）は false と理由。
template <class J>
inline bool DecodeUnobT(const char* data, size_t n, J& out, Kind* kindOut = nullptr, std::string* err = nullptr)
{
    detail::Reader r{nullptr, nullptr, {}};
    if (!detail::OpenUnob(data, n, r, kindOut, err)) return false;
    if (!r.Value(out, 0)) { if (err) *err = "UNOB の本体が壊れています（または展開が大きすぎます）"; return false; }
    return true;
}

// 読み口。JSON テキスト / UNOB のどちらでも json を返す。nlohmann::json::parse と同じ約束:
//   allowExceptions=true なら失敗で nlohmann::json::parse_error を投げる（既存の try/catch がそのまま効く）。
//   false なら is_discarded() な json を返す。ignoreComments は JSON テキストのときだけ効く。
template <class J, class It>
inline J ParseT(It first, It last, bool allowExceptions = true, bool ignoreComments = false)
{
    const size_t n = static_cast<size_t>(last - first);
    if (n >= 12)
    {
        char head[4];
        It it = first;
        for (int i = 0; i < 4; ++i, ++it) head[i] = static_cast<char>(*it);
        if (std::memcmp(head, "UNOB", 4) == 0)
        {
            std::string tmp(n, '\0');
            It q = first;
            for (size_t i = 0; i < n; ++i, ++q) tmp[i] = static_cast<char>(*q);
            J out;
            if (DecodeUnobT<J>(tmp.data(), tmp.size(), out)) return out;
            // 壊れた UNOB: JSON として読めない入力と同じ失敗にする（parse_error / discarded）
            static const char kBad[] = "\x01UNOB";
            return J::parse(kBad, nullptr, allowExceptions);
        }
    }
    return J::parse(first, last, nullptr, allowExceptions, ignoreComments);
}
inline std::string EncodeUnob(const nlohmann::json& v, Kind kind = Kind::Generic) { return EncodeUnobT<nlohmann::json>(v, kind); }
inline bool DecodeUnob(const char* d, size_t n, nlohmann::json& out, Kind* k = nullptr, std::string* e = nullptr) { return DecodeUnobT<nlohmann::json>(d, n, out, k, e); }
template <class It>
inline nlohmann::json Parse(It first, It last, bool allowExceptions = true, bool ignoreComments = false) { return ParseT<nlohmann::json>(first, last, allowExceptions, ignoreComments); }
inline nlohmann::json Parse(const std::string& s, bool allowExceptions = true, bool ignoreComments = false) { return Parse(s.begin(), s.end(), allowExceptions, ignoreComments); }
inline nlohmann::json Parse(std::string_view s, bool allowExceptions = true, bool ignoreComments = false) { return Parse(s.begin(), s.end(), allowExceptions, ignoreComments); }
inline nlohmann::json Parse(const std::vector<uint8_t>& b, bool allowExceptions = true, bool ignoreComments = false) { return Parse(b.begin(), b.end(), allowExceptions, ignoreComments); }

// 拡張子・ファイル名 -> 種類。Generic = 登録なし。（クックの分類もここを使う）
inline Kind KindForPath(std::string_view path)
{
    std::string p(path);
    for (char& c : p) { if (c == '\\') c = '/'; c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
    const size_t slash = p.rfind('/');
    const std::string name = slash == std::string::npos ? p : p.substr(slash + 1);
    auto ends = [&](const char* s) { const size_t l = std::strlen(s); return name.size() >= l && name.compare(name.size() - l, l, s) == 0; };
    if (name == "__manifest__") return Kind::Manifest;
    if (ends(".import.json")) return Kind::ImportOptions;
    if (ends(".dxmat")) return Kind::Material;
    if (ends(".dxmg")) return Kind::MatGraph;
    if (ends(".uvfx")) return Kind::Vfx;
    if (ends(".dxseq")) return Kind::Sequence;
    if (ends(".uianim")) return Kind::UiAnim;
    if (ends(".spranim")) return Kind::SpriteAnim;
    if (ends(".animfsm")) return Kind::AnimFsm;
    if (ends(".terrainlayers")) return Kind::TerrainLayers;
    if (ends(".prefab")) return Kind::Prefab;
    if (ends(".jsonl") && p.find(".inst/") != std::string::npos) return Kind::InstSidecar;
    if (name == "sceneflow.json") return Kind::SceneFlow;
    if (name == "splash.json") return Kind::Splash;
    if (name == "loading.json") return Kind::Loading;
    if (name == "network.json") return Kind::Network;
    if (name == "hardware.json") return Kind::Hardware;
    if (name == "scripting.json") return Kind::Scripting;
    if (name == "input_bindings.json") return Kind::InputBindings;
    if (ends(".json") && p.find(".parts/") != std::string::npos) return Kind::SceneCell;
    return Kind::Generic;
}

} // namespace dx12e::datadoc
