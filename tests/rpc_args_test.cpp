// RpcValue/RpcArgs(net:rpc の引数シリアライズ)の往復テスト。
// GPU非依存・DirectXMathのみ依存の純ロジック。
#include "network/Rpc.h"

#include <cstdio>

using namespace dx12e;

static int g_failures = 0;

#define CHECK(cond) \
    do { if (!(cond)) { std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); ++g_failures; } } while (0)

static void TestRoundtripAllTypes()
{
    RpcArgs args;
    args.push_back(RpcValue{});                                  // Nil
    args.push_back(RpcValue::MakeBool(true));
    args.push_back(RpcValue::MakeBool(false));
    args.push_back(RpcValue::MakeNumber(3.14159265358979));
    args.push_back(RpcValue::MakeNumber(-42.0));
    args.push_back(RpcValue::MakeString("hello, rpc"));
    args.push_back(RpcValue::MakeString(""));
    args.push_back(RpcValue::MakeVec3({ 1.0f, 2.0f, 3.0f }));

    NetWriter w;
    WriteRpcArgs(w, args);

    NetReader r(w.Data().data(), w.Data().size());
    RpcArgs out = ReadRpcArgs(r);

    CHECK(out.size() == args.size());
    if (out.size() != args.size()) return;

    CHECK(out[0].type == RpcValue::Type::Nil);

    CHECK(out[1].type == RpcValue::Type::Bool);
    CHECK(out[1].b == true);
    CHECK(out[2].type == RpcValue::Type::Bool);
    CHECK(out[2].b == false);

    CHECK(out[3].type == RpcValue::Type::Number);
    CHECK(out[3].num > 3.14159265358978 && out[3].num < 3.14159265358980);
    CHECK(out[4].type == RpcValue::Type::Number);
    CHECK(out[4].num == -42.0);

    CHECK(out[5].type == RpcValue::Type::String);
    CHECK(out[5].str == "hello, rpc");
    CHECK(out[6].type == RpcValue::Type::String);
    CHECK(out[6].str == "");

    CHECK(out[7].type == RpcValue::Type::Vec3);
    CHECK(out[7].vec.x == 1.0f && out[7].vec.y == 2.0f && out[7].vec.z == 3.0f);
}

static void TestEmptyArgsRoundtrip()
{
    RpcArgs args;
    NetWriter w;
    WriteRpcArgs(w, args);
    NetReader r(w.Data().data(), w.Data().size());
    RpcArgs out = ReadRpcArgs(r);
    CHECK(out.empty());
}

// 壊れた / 悪意のあるパケットを渡しても、確保で落ちず NetReadError で返ること。
template <typename F>
static bool ThrowsNetReadError(F&& f)
{
    try { f(); }
    catch (const NetReadError&) { return true; }
    catch (...) { return false; }
    return false;
}

static void TestHostileCounts()
{
    // 件数が 4G 近いのに本体が無い（reserve で数十 GB を確保させる攻撃）
    {
        NetWriter w; w.WriteU32(0xFFFFFFFFu);
        NetReader r(w.Data().data(), w.Data().size());
        CHECK(ThrowsNetReadError([&] { ReadRpcArgs(r); }));
    }
    // 件数が残りバイト数より多い（1 件ぶんしか無いのに 1000 件と言う）
    {
        NetWriter w; w.WriteU32(1000); w.WriteU8(static_cast<u8>(RpcValue::Type::Nil));
        NetReader r(w.Data().data(), w.Data().size());
        CHECK(ThrowsNetReadError([&] { ReadRpcArgs(r); }));
    }
    // 途中で切れている（Number の本体が足りない）
    {
        NetWriter w; w.WriteU32(1); w.WriteU8(static_cast<u8>(RpcValue::Type::Number)); w.WriteU8(1);
        NetReader r(w.Data().data(), w.Data().size());
        CHECK(ThrowsNetReadError([&] { ReadRpcArgs(r); }));
    }
    // 文字列の長さが残りより長い
    {
        NetWriter w; w.WriteU32(1); w.WriteU8(static_cast<u8>(RpcValue::Type::String)); w.WriteU32(0x7FFFFFFFu);
        NetReader r(w.Data().data(), w.Data().size());
        CHECK(ThrowsNetReadError([&] { ReadRpcArgs(r); }));
    }
    // 不正な型タグ
    {
        NetWriter w; w.WriteU32(1); w.WriteU8(200);
        NetReader r(w.Data().data(), w.Data().size());
        CHECK(ThrowsNetReadError([&] { ReadRpcArgs(r); }));
    }
    // 空のパケット
    {
        NetReader r(static_cast<const u8*>(nullptr), 0);
        CHECK(ThrowsNetReadError([&] { ReadRpcArgs(r); }));
    }
    // ReadCount の境界: ちょうど収まる件数は通り、1 件多いと落ちる
    {
        NetWriter w; w.WriteU32(2); w.WriteU64(1); w.WriteU32(2); w.WriteU64(3); w.WriteU32(4);
        NetReader ok(w.Data().data(), w.Data().size());
        CHECK(ok.ReadCount(12) == 2);
        NetWriter w2; w2.WriteU32(3); w2.WriteU64(1); w2.WriteU32(2); w2.WriteU64(3); w2.WriteU32(4);
        NetReader bad(w2.Data().data(), w2.Data().size());
        CHECK(ThrowsNetReadError([&] { bad.ReadCount(12); }));
    }
}

int main()
{
    TestRoundtripAllTypes();
    TestEmptyArgsRoundtrip();
    TestHostileCounts();

    if (g_failures == 0) { std::printf("RpcArgsTests: all passed\n"); return 0; }
    std::printf("RpcArgsTests: %d failure(s)\n", g_failures);
    return 1;
}
