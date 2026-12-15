#pragma once
// シーン先読みが温める 1 参照（旧 Application.h の先頭にあった定義。R4 段 6 で LoadingState.h からも使うため独立ヘッダへ）。
#include "resource/TextureLoader.h"   // TextureUsage

#include <string>

namespace dx12e
{
// テクスチャは (srgb, usage) までキーに入るので、
// パスだけでは実ロード経路のキャッシュキーと一致せず、先読みが空振りする。
struct SceneAssetRef
{
    std::string  path;                                  // assets 相対
    bool         isTexture = true;                      // false = モデル
    bool         srgb      = true;                      // 法線/ORM は false
    TextureUsage usage     = TextureUsage::BaseColor;   // 圧縮形式が変わる
};
}
