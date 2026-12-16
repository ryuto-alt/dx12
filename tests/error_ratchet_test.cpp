// エラー処理のラチェット（docs/ERROR_HANDLING.md）。
//
// src/ の次の 4 種類の書き方の件数が、基準値（tests/data/error_ratchet_baseline.json）より増えたら落とす。
//   catch_all     : catch (...)                       … 例外を握りつぶす所。型を絞るか、Logger で記録する
//   printf_family : printf / snprintf / fprintf ほか   … ログは Logger（core/Logger.h）を通す
//   raw_output    : std::cerr / std::cout / OutputDebugString … 同上
//   spdlog_direct : spdlog:: の直書き                  … Logger の外では使わない
// 減らすのは今回の範囲外。減ったときは基準値も下げる（このテストが「下げてよい」と表示する）。
//
// 使い方: ErrorRatchetTests <srcフォルダ> <基準値.json>
//         ErrorRatchetTests --print <srcフォルダ>        … いまの件数を JSON で出す（基準値を作り直すとき）
//
// 数え方: 拡張子 .cpp .h .hpp .inl .inc .cc .mm のファイル。行頭が // の行は数えない。
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace
{
struct Counts
{
    int catchAll = 0;
    int printfFamily = 0;
    int rawOutput = 0;
    int spdlogDirect = 0;
};

bool IsIdent(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

size_t SkipWs(const std::string& s, size_t i)
{
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return i;
}

// 行の中の catch (...) の数
int CountCatchAll(const std::string& line)
{
    int n = 0;
    size_t pos = 0;
    while ((pos = line.find("catch", pos)) != std::string::npos)
    {
        const bool leadOk = pos == 0 || !IsIdent(line[pos - 1]);
        size_t i = pos + 5;
        pos = i;
        if (!leadOk) continue;
        i = SkipWs(line, i);
        if (i >= line.size() || line[i] != '(') continue;
        i = SkipWs(line, i + 1);
        if (line.compare(i, 3, "...") != 0) continue;
        i = SkipWs(line, i + 3);
        if (i < line.size() && line[i] == ')') ++n;
    }
    return n;
}

// 行の中の「...printf(」の数（snprintf / vsnprintf / fprintf / printf など、末尾が printf の関数呼び出し）
int CountPrintfFamily(const std::string& line)
{
    int n = 0;
    size_t pos = 0;
    while ((pos = line.find("printf", pos)) != std::string::npos)
    {
        size_t i = SkipWs(line, pos + 6);
        pos += 6;
        if (i < line.size() && line[i] == '(') ++n;
    }
    return n;
}

// 語頭が識別子の途中でない token の出現数
int CountToken(const std::string& line, const char* token)
{
    int n = 0;
    const size_t len = std::char_traits<char>::length(token);
    size_t pos = 0;
    while ((pos = line.find(token, pos)) != std::string::npos)
    {
        if (pos == 0 || !IsIdent(line[pos - 1])) ++n;
        pos += len;
    }
    return n;
}

bool IsSourceExt(const fs::path& p)
{
    const std::string e = p.extension().string();
    return e == ".cpp" || e == ".h" || e == ".hpp" || e == ".inl" || e == ".inc" || e == ".cc" || e == ".mm";
}

Counts CountAll(const fs::path& src, std::map<std::string, Counts>* perFile)
{
    Counts total;
    for (const fs::directory_entry& de : fs::recursive_directory_iterator(src))
    {
        if (!de.is_regular_file() || !IsSourceExt(de.path())) continue;
        std::ifstream in(de.path(), std::ios::binary);
        std::string line;
        Counts c;
        while (std::getline(in, line))
        {
            const size_t first = line.find_first_not_of(" \t");
            if (first == std::string::npos) continue;
            if (line.compare(first, 2, "//") == 0) continue;
            c.catchAll += CountCatchAll(line);
            c.printfFamily += CountPrintfFamily(line);
            c.rawOutput += CountToken(line, "std::cerr") + CountToken(line, "std::cout") + CountToken(line, "OutputDebugString");
            c.spdlogDirect += CountToken(line, "spdlog::");
        }
        total.catchAll += c.catchAll;
        total.printfFamily += c.printfFamily;
        total.rawOutput += c.rawOutput;
        total.spdlogDirect += c.spdlogDirect;
        if (perFile) (*perFile)[de.path().lexically_relative(src).generic_string()] = c;
    }
    return total;
}

nlohmann::json ToJson(const Counts& c)
{
    return nlohmann::json{
        {"catch_all", c.catchAll},
        {"printf_family", c.printfFamily},
        {"raw_output", c.rawOutput},
        {"spdlog_direct", c.spdlogDirect},
    };
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 3 && std::string(argv[1]) == "--print")
    {
        std::printf("%s\n", ToJson(CountAll(argv[2], nullptr)).dump(2).c_str());
        return 0;
    }
    if (argc != 3)
    {
        std::printf("usage: ErrorRatchetTests <srcDir> <baseline.json> | --print <srcDir>\n");
        return 2;
    }
    const fs::path src = argv[1];
    std::ifstream bf(argv[2], std::ios::binary);
    if (!fs::is_directory(src) || !bf)
    {
        std::printf("FAIL: src か基準値が開けません (%s, %s)\n", argv[1], argv[2]);
        return 1;
    }
    const nlohmann::json base = nlohmann::json::parse(bf, nullptr, false);
    if (base.is_discarded())
    {
        std::printf("FAIL: 基準値の JSON が読めません\n");
        return 1;
    }

    std::map<std::string, Counts> perFile;
    const Counts now = CountAll(src, &perFile);
    const nlohmann::json nowJ = ToJson(now);

    int failures = 0;
    for (auto it = nowJ.begin(); it != nowJ.end(); ++it)
    {
        const std::string key = it.key();
        const int cur = it.value().get<int>();
        const int lim = base.value(key, 0);
        if (cur > lim)
        {
            ++failures;
            std::printf("FAIL %s: %d 件（基準値 %d）。増やさずに Logger（core/Logger.h）か結果型へ。docs/ERROR_HANDLING.md\n",
                        key.c_str(), cur, lim);
            // どのファイルが多いか（先頭 8 件）
            std::vector<std::pair<int, std::string>> top;
            for (const auto& [name, c] : perFile)
            {
                const int v = key == "catch_all" ? c.catchAll : key == "printf_family" ? c.printfFamily
                            : key == "raw_output" ? c.rawOutput : c.spdlogDirect;
                if (v > 0) top.push_back({v, name});
            }
            std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            for (size_t i = 0; i < top.size() && i < 8; ++i) std::printf("    %4d  %s\n", top[i].first, top[i].second.c_str());
        }
        else if (cur < lim)
        {
            std::printf("NOTE %s: %d 件（基準値 %d）。減ったので tests/data/error_ratchet_baseline.json も下げてよい\n",
                        key.c_str(), cur, lim);
        }
        else
        {
            std::printf("ok   %s: %d 件\n", key.c_str(), cur);
        }
    }
    std::printf("ErrorRatchetTests: failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}
