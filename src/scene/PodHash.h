#pragma once

// ===== パディングを除いた構造体の指紋（SceneSettingsHash.h が使う。依存は標準ライブラリだけ）=====
//
// ★なぜ要るか: 構造体のパディング（bool の後ろの穴など）の中身は未規定で、シーンの読み直し
//   （Play → Stop のスナップショット復元）で作り直した構造体は別のゴミを持つ。バイト列をそのまま混ぜると、
//   設定は 1 つも変わっていないのに指紋だけ変わり、Play して止めただけでタイトルに「*（未保存）」が付いていた。
// ★穴の位置は、既定構築を 0x00 埋めと 0xFF 埋めのバッファへ別々に行い、食い違うバイト = メンバーが書かない = パディング、で求める。
//   メンバーの値は 1 バイトも落とさない（偽陰性 = 変更の見落としは作らない）。
// ★前提: 全メンバーが既定メンバー初期化子を持つこと。持たないメンバーはゴミと区別できず、混ぜられない側に落ちる（= 変更の見落とし）。
//   tests/pod_hash_test.cpp が各設定型でこの前提（メンバーを書き換えたら指紋が変わる）を固定している。

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <type_traits>
#include <vector>

namespace dx12e::settingshash
{

// T の各バイトを混ぜるか（1）/ パディングとして除くか（0）。型ごとに 1 回だけ作る。
template <class T>
const std::vector<unsigned char>& KeepMask()
{
    static const std::vector<unsigned char> keep = [] {
        static_assert(std::is_trivially_copyable_v<T>, "trivially copyable でない設定は個別に混ぜる");
        alignas(T) unsigned char a[sizeof(T)];
        alignas(T) unsigned char b[sizeof(T)];
        std::memset(a, 0x00, sizeof(a));
        std::memset(b, 0xFF, sizeof(b));
        ::new (static_cast<void*>(a)) T;
        ::new (static_cast<void*>(b)) T;
        std::vector<unsigned char> k(sizeof(T), 1);
        for (size_t i = 0; i < sizeof(T); ++i)
            if (a[i] != b[i]) k[i] = 0;
        return k;
    }();
    return keep;
}

// 構造体 1 つを、パディングを除いて FNV-1a で v へ混ぜる。
template <class T>
inline void MixPod(std::uint64_t& v, const T& s)
{
    const std::vector<unsigned char>& keep = KeepMask<T>();
    const auto* b = reinterpret_cast<const unsigned char*>(&s);
    for (size_t i = 0; i < sizeof(T); ++i)
        if (keep[i]) { v ^= b[i]; v *= 1099511628211ull; }
}

// パディングの数（テスト用）
template <class T>
inline size_t PaddingBytes()
{
    size_t n = 0;
    for (unsigned char k : KeepMask<T>()) n += (k == 0);
    return n;
}

} // namespace dx12e::settingshash
