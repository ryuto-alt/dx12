// UNO_SHADING_V2 の軸（W1-C3 / MH-0a）の静的な検査。GPU も DXC も使わず、宣言表と C++ のソースをテキストとして読む。
//
//   1. lane_c.cmake の *V2_PS は、V1 の宣言（ShaderManifest.cmake）と FILE / ENTRY / PROFILE / DEFINES が同じで、
//      DEFINES に UNO_SHADING_V2=1 が 1 つ増えただけ。NEW が付いている（-HV 2021 -WX）。
//   2. V1 の宣言に UNO_SHADING_V2 が入っていない（V1 の .cso を変えていない）。
//   3. ApplicationPipeline.cpp が、結線済みの V2 の .cso 名をすべて参照している。
//   4. BrdfV2.hlsli が UNO_SHADING_V2 で守られた区画で、include するのは Lighting.hlsli だけ（W2-C3）。ShaderRegistry の staticDeps と BakeForBuild の V2 対応。
//   5. GraphMaterialSystem が rev=1 のキーを変えない形になっている（|sv の接尾辞は rev>1 のときだけ）。
//
// 実行: ctest --output-on-failure -R ShadingV2Axis

#include <filesystem>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef DX12E_SOURCE_ROOT
#error DX12E_SOURCE_ROOT が必要
#endif

namespace
{
int g_failures = 0;
int g_checks   = 0;

void Check(bool ok, const std::string& msg)
{
    ++g_checks;
    if (!ok) { ++g_failures; std::printf("  NG  %s\n", msg.c_str()); }
}

std::string ReadFile(const std::string& rel)
{
    std::ifstream f(std::string(DX12E_SOURCE_ROOT) + "/" + rel, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

struct Decl
{
    std::string name, file, entry, profile;
    std::set<std::string> defines;
    bool isNew = false;
};

std::vector<std::string> Tokens(const std::string& s)
{
    std::vector<std::string> t;
    std::istringstream in(s);
    std::string w;
    while (in >> w) t.push_back(w);
    return t;
}

// uno_shader(...) を 1 行 1 宣言として読む（この 2 つの表は 1 行 1 宣言）。
std::vector<Decl> ParseDecls(const std::string& text)
{
    std::vector<Decl> out;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line))
    {
        const std::size_t p = line.find("uno_shader(");
        if (p == std::string::npos) continue;
        if (line.find_first_not_of(" \t") != p) continue;   // コメントアウトは拾わない
        const std::size_t e = line.rfind(')');
        if (e == std::string::npos) continue;
        const auto tok = Tokens(line.substr(p + 11, e - p - 11));
        Decl d;
        enum { None, Name, File, Entry, Profile, Defs, Deps } mode = None;
        for (const auto& w : tok)
        {
            if (w == "NAME") mode = Name;
            else if (w == "FILE") mode = File;
            else if (w == "ENTRY") mode = Entry;
            else if (w == "PROFILE") mode = Profile;
            else if (w == "DEFINES") mode = Defs;
            else if (w == "DEPENDS") mode = Deps;
            else if (w == "NEW") { d.isNew = true; mode = None; }
            else if (w == "PDB") mode = None;
            else if (mode == Name) d.name = w;
            else if (mode == File) d.file = w;
            else if (mode == Entry) d.entry = w;
            else if (mode == Profile) d.profile = w;
            else if (mode == Defs) d.defines.insert(w);
        }
        out.push_back(std::move(d));
    }
    return out;
}
} // namespace

int main()
{
    const std::string manifest = ReadFile("shaders/ShaderManifest.cmake");
    const std::string laneC    = ReadFile("shaders/manifest/lane_c.cmake");
    Check(!manifest.empty() && !laneC.empty(), "宣言表を読めない");

    const auto v1 = ParseDecls(manifest);
    std::map<std::string, Decl> v1ByName;
    for (const auto& d : v1)
    {
        v1ByName[d.name] = d;
        Check(d.defines.count("UNO_SHADING_V2=1") == 0, "V1 の宣言が UNO_SHADING_V2 を定義している: " + d.name);
    }

    std::vector<Decl> v2;
    for (const auto& d : ParseDecls(laneC))
        if (d.defines.count("UNO_SHADING_V2=1")) v2.push_back(d);
    Check(!v2.empty(), "V2 の宣言が 1 件も無い");

    std::set<std::string> v2Names;
    for (const auto& d : v2)
    {
        v2Names.insert(d.name);
        Check(d.isNew, "V2 に NEW が無い（-HV 2021 -WX が付かない）: " + d.name);
        const std::size_t p = d.name.rfind("V2_PS");
        Check(p != std::string::npos && p + 5 == d.name.size(), "V2 の名前の形が違う（<V1 の名前から _PS を除いたもの>V2_PS）: " + d.name);
        if (p == std::string::npos) continue;
        const std::string v1Name = d.name.substr(0, p) + "_PS";
        auto it = v1ByName.find(v1Name);
        Check(it != v1ByName.end(), "対になる V1 の宣言が無い: " + d.name + " → " + v1Name);
        if (it == v1ByName.end()) continue;
        const Decl& o = it->second;
        Check(o.file == d.file, d.name + ": FILE が V1 と違う");
        Check(o.entry == d.entry, d.name + ": ENTRY が V1 と違う");
        Check(o.profile == d.profile, d.name + ": PROFILE が V1 と違う（SM の引き上げは F 段で別の .cso）");
        std::set<std::string> want = o.defines;
        want.insert("UNO_SHADING_V2=1");
        Check(want == d.defines, d.name + ": DEFINES が「V1 + UNO_SHADING_V2=1」と違う");
    }

    // 結線済み（ApplicationPipeline.cpp が選ぶ）V2 の .cso
    const std::string pipe = ReadFile("src/core/ApplicationPipeline.cpp");
    for (const char* n : {"ForwardV2_PS", "ForwardPhysV2_PS", "ForwardMaskV2_PS", "ForwardMaskPhysV2_PS", "TerrainV2_PS", "TerrainPhysV2_PS"})
    {
        Check(v2Names.count(n) == 1, std::string("結線済みの V2 が宣言表に無い: ") + n);
        Check(pipe.find(std::string("L\"") + n + ".cso\"") != std::string::npos, std::string("ApplicationPipeline.cpp が参照していない: ") + n);
    }

    // ホットリロードの宣言表（ShaderRegistry.cpp）にも V2 が載っている（W1-FU-E-26）。
    // レジストリに無いと、V2 の .hlsl を保存しても V2 の .cso だけ再コンパイルされず古いまま動く。
    {
        const std::string reg = ReadFile("src/resource/ShaderRegistry.cpp");
        Check(!reg.empty(), "ShaderRegistry.cpp を読めない");
        for (const char* n : {"ForwardV2_PS", "ForwardPhysV2_PS", "TerrainV2_PS"})
        {
            const std::size_t p = reg.find(std::string("L\"") + n + ".cso\"");
            Check(p != std::string::npos, std::string("ShaderRegistry.cpp に V2 の .cso が無い: ") + n);
            if (p == std::string::npos) continue;
            const std::size_t e = reg.find("},", p);
            Check(e != std::string::npos && reg.substr(p, e - p).find("UNO_SHADING_V2=1") != std::string::npos,
                  std::string("ShaderRegistry.cpp の V2 の define に UNO_SHADING_V2=1 が無い: ") + n);
        }
    }

    // 空の枠
    const std::string brdf = ReadFile("shaders/forward/BrdfV2.hlsli");
    Check(brdf.find("#ifdef UNO_SHADING_V2") != std::string::npos, "BrdfV2.hlsli が UNO_SHADING_V2 で守られていない");
    Check(brdf.find("#ifndef UNO_BRDF_V2_HLSLI") != std::string::npos, "BrdfV2.hlsli にインクルードガードが無い");

    // W2-C3: BrdfV2.hlsli を #include してよいのは forward/Lighting.hlsli だけ（UnoV2* の本体はここへ移った）。
    //   include するシェーダを増やすときは、同じ変更で ShaderRegistry の staticDeps（ShaderIncludeDeps が検出）と
    //   GraphMaterialSystem::BakeForBuild の V2 対応（下で検査）が済んでいること。
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(fs::path(DX12E_SOURCE_ROOT) / "shaders", ec), end; !ec && it != end; it.increment(ec))
        {
            if (!it->is_regular_file()) continue;
            const std::string ext = it->path().extension().string();
            if (ext != ".hlsl" && ext != ".hlsli") continue;
            if (it->path().filename() == "BrdfV2.hlsli") continue;
            const std::string rel = fs::relative(it->path(), DX12E_SOURCE_ROOT).generic_string();
            const std::string src = ReadFile(rel);
            const bool includes = src.find("#include \"BrdfV2.hlsli\"") != std::string::npos || src.find("forward/BrdfV2.hlsli\"") != std::string::npos;
            // W2-C9: BRDF v2 の純関数（相関型 Smith / EON / 解析 E_F / VNDF）は PT と LUT v2 の積分も使う（-D UNO_BRDFV2_MATH_ONLY=1 で cbuffer を読む関数を除く）。
            const bool allowedMath = (rel == "shaders/pt/PtCommon.hlsli" || rel == "shaders/ibl/IntegrateBRDFV2.hlsl"
                                   || rel == "shaders/atmosphere/AtmosphereLuts.hlsl");   // 地平線の下の地面を床と同じ BRDF にする（AT_GROUND_V2 の .cso だけ）
            if (rel == "shaders/forward/Lighting.hlsli")
                Check(includes, "Lighting.hlsli が BrdfV2.hlsli を include していない（UnoV2* の本体は BrdfV2.hlsli）");
            else if (allowedMath)
            {
                Check(includes, rel + " が BrdfV2.hlsli を include していない（W2-C9 の純関数を使う）");
                Check(src.find("#define UNO_BRDFV2_MATH_ONLY 1") != std::string::npos, rel + " が UNO_BRDFV2_MATH_ONLY を定義していない（許可は純関数だけ）");
            }
            else
                Check(!includes, rel + " が BrdfV2.hlsli を直接 include している（許可は Lighting.hlsli / PtCommon.hlsli / IntegrateBRDFV2.hlsl / AtmosphereLuts.hlsl だけ）");
        }
        // UnoV2* の本体は BrdfV2.hlsli にあり、Lighting.hlsli には残っていない
        const std::string lighting = ReadFile("shaders/forward/Lighting.hlsli");
        for (const char* f : {"uint UnoV2Flags()", "float UnoV2MicroShadow(", "float UnoV2HorizonOcclusion(", "float UnoV2CapsIntersection(", "float UnoV2Gtso(", "static const uint UNO_V2_FLAG_CASCADE_DITHER"})
        {
            Check(brdf.find(f) != std::string::npos, std::string("BrdfV2.hlsli に無い: ") + f);
            Check(lighting.find(f) == std::string::npos, std::string("Lighting.hlsli に本体が残っている: ") + f);
        }
    }

    // 配布ビルド: Lighting.hlsli 経由で V2 の .cso / グラフ材質が BrdfV2.hlsli を使うので、
    //   ShaderRegistry の staticDeps に載り、BakeForBuild が V2 の版も焼く（pak のキーは _V2_PS.cso）。
    {
        const std::string reg = ReadFile("src/resource/ShaderRegistry.cpp");
        Check(reg.find("\"forward/BrdfV2.hlsli\"") != std::string::npos, "ShaderRegistry の staticDeps に forward/BrdfV2.hlsli が無い");
        for (const char* n : {"ForwardMaskV2_PS", "ForwardMaskPhysV2_PS", "TerrainPhysV2_PS"})
            Check(reg.find(std::string("L\"") + n + ".cso\"") != std::string::npos, std::string("ShaderRegistry.cpp に V2 の .cso が無い: ") + n);
        const std::string gms2 = ReadFile("src/renderer/GraphMaterialSystem.cpp");
        Check(gms2.find("ProjectUsesShadingV2") != std::string::npos, "BakeForBuild が shadingRevision=2 のシーンを判定していない");
        Check(gms2.find("_V2_PS.cso") != std::string::npos, "V2 のグラフ材質の pak キー（_V2_PS.cso）が無い");
        Check(gms2.find("job.rev = rev;") != std::string::npos, "BakeForBuild が V2 のジョブを作っていない");
        const std::string pipe2 = ReadFile("src/core/ApplicationPipeline.cpp");
        // 水・植生・VG の V2 は未登録（主の裁定待ち）なので、狭めた警告（それらが V2 の PSO を持つときだけ）が残っていること。
        Check(pipe2.find("WarnReloadAtV2(int w, int f, int v)") != std::string::npos, "水・植生・VG 用の狭めた警告（WarnReloadAtV2）が無い");
        Check(pipe2.find("ForwardV2_PS / ForwardPhysV2") == std::string::npos, "警告が登録済みの V2 の .cso まで名指ししている");
    }

    // ForwardGraph: rev=1 のキーを変えない
    const std::string gms = ReadFile("src/renderer/GraphMaterialSystem.cpp");
    Check(gms.find("if (job.rev > 1) psIn.extra") != std::string::npos, "ディスクキャッシュのキーが rev>1 のときだけの形になっていない");
    Check(gms.find("UNO_SHADING_V2=1") != std::string::npos, "ForwardGraph のコンパイル引数に UNO_SHADING_V2 が無い");
    const std::string gmh = ReadFile("src/renderer/GraphMaterialSystem.h");
    Check(gmh.find("rev > 1 ? static_cast<u64>(rev)") != std::string::npos, "VKey が rev=1 のとき従来の値になっていない");

    std::printf("ShadingV2Axis: %d checks, %d failures (V2 宣言 %zu 件)\n", g_checks, g_failures, v2.size());
    return g_failures == 0 ? 0 : 1;
}
