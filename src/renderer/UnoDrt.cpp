#include "renderer/UnoDrt.h"
#include "renderer/ColorPipelineMath.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

namespace dx12e::drt
{
namespace
{
using color::Mat3;
using color::V3;

constexpr double kPi = 3.14159265358979323846;

// ---- 簡略化した CAM（CAM16 の行列、完全順応、F_L の冪 0.42）----
constexpr Mat3 kM16 = { 0.401288, 0.650173, -0.051461, -0.250268, 1.204414, 0.045854, -0.002079, 0.048952, 0.953127 };
constexpr double kExp = 0.42;
constexpr double kC = 0.69;

struct Cam
{
    Mat3 m16Inv, xyzToRec709, abInv;
    V3 w;               // 基準白（D65）の錐体応答
    double fl, aw, cz;
    Cam()
    {
        m16Inv = color::Inverse(kM16);
        xyzToRec709 = color::Inverse(color::kRec709ToXyz);
        const V3 xyzW = color::Mul(color::kRec709ToXyz, V3{ 1, 1, 1 });
        w = color::Mul(kM16, xyzW);
        const double la = 100.0, k = 1.0 / (5.0 * la + 1.0), k4 = k * k * k * k;
        fl = 0.2 * k4 * (5.0 * la) + 0.1 * (1.0 - k4) * (1.0 - k4) * std::cbrt(5.0 * la);
        const double z = 1.48 + std::sqrt(0.2);
        cz = kC * z;
        aw = 3.05 * Compress(1.0);
        // (A, a, b) → (Ra, Ga, Ba)
        const Mat3 fwd = { 2.0, 1.0, 0.05, 1.0, -12.0 / 11.0, 1.0 / 11.0, 1.0 / 9.0, 1.0 / 9.0, -2.0 / 9.0 };
        abInv = color::Inverse(fwd);
    }
    double Compress(double v) const   // 符号つき。v は基準白 = 1 のスケール
    {
        const double s = std::pow(fl * std::fabs(v), kExp);
        const double r = 400.0 * s / (27.13 + s);
        return v < 0.0 ? -r : r;
    }
    double Expand(double ra) const
    {
        const double a = (std::min)(std::fabs(ra), 399.0);
        const double s = 27.13 * a / (400.0 - a);
        const double v = std::pow(s, 1.0 / kExp) / fl;
        return ra < 0.0 ? -v : v;
    }
};
const Cam& GetCam() { static const Cam c; return c; }

struct Jmh { double j, m, h; };

Jmh ToJmh(const Cam& cam, V3 rgb709)
{
    const V3 lms = color::Mul(kM16, color::Mul(color::kRec709ToXyz, rgb709));
    const double ra = cam.Compress(lms.x / cam.w.x), ga = cam.Compress(lms.y / cam.w.y), ba = cam.Compress(lms.z / cam.w.z);
    const double A = (std::max)(2.0 * ra + ga + 0.05 * ba, 0.0);
    const double a = ra - 12.0 * ga / 11.0 + ba / 11.0;
    const double b = (ra + ga - 2.0 * ba) / 9.0;
    return { 100.0 * std::pow(A / cam.aw, cam.cz), std::sqrt(a * a + b * b), std::atan2(b, a) };
}

V3 FromJmh(const Cam& cam, double j, double m, double h)
{
    const double A = cam.aw * std::pow((std::max)(j, 0.0) / 100.0, 1.0 / cam.cz);
    const V3 r = color::Mul(cam.abInv, V3{ A, m * std::cos(h), m * std::sin(h) });
    const V3 lms = { cam.Expand(r.x) * cam.w.x, cam.Expand(r.y) * cam.w.y, cam.Expand(r.z) * cam.w.z };
    return color::Mul(cam.xyzToRec709, color::Mul(cam.m16Inv, lms));
}

bool InGamut(V3 c, double peak)
{
    const double lo = -1e-4, hi = peak * (1.0 + 1e-4);
    return c.x >= lo && c.y >= lo && c.z >= lo && c.x <= hi && c.y <= hi && c.z <= hi;
}
}  // namespace

Tonescale MakeTonescale(double n)
{
    Tonescale t;
    t.n = n;
    const double nr = 100.0, c = 0.18, cd = 10.013, wg = 0.14, rMin = 128.0, rMax = 896.0;
    const double rHit = rMin + (rMax - rMin) * (std::log(n / nr) / std::log(10000.0 / nr));
    const double m0 = n / nr;
    const double m1 = 0.5 * (m0 + std::sqrt(m0 * (m0 + 4.0 * t.t1)));
    const double u = std::pow((rHit / m1) / ((rHit / m1) + 1.0), t.g);
    const double m = m1 / u;
    const double wi = std::log(n / 100.0) / std::log(2.0);
    const double ct = cd / nr * (1.0 + wi * wg);
    const double gip = 0.5 * (ct + std::sqrt(ct * (ct + 4.0 * t.t1)));
    const double q = std::pow(gip / m, 1.0 / t.g);
    const double gipp2 = -m1 * q / (q - 1.0);
    const double w2 = c / gipp2;
    t.s2 = w2 * m1;
    const double u2 = std::pow((rHit / m1) / ((rHit / m1) + w2), t.g);
    t.m2 = m1 / u2;
    return t;
}

double TonescaleNits(const Tonescale& t, double y)
{
    y = (std::max)(y, 0.0);
    const double f = t.m2 * std::pow(y / (y + t.s2), t.g);
    const double h = (std::max)(0.0, f * f / (f + t.t1));
    return h * 100.0;
}

Drt::Drt(double peakNits) : m_ts(MakeTonescale(peakNits)), m_peak(peakNits / 100.0) {}

double Drt::NeutralJ(double y)
{
    const Cam& c = GetCam();
    const double a = 3.05 * c.Compress((std::max)(y, 0.0));
    return 100.0 * std::pow(a / c.aw, c.cz);
}
double Drt::NeutralY(double j)
{
    const Cam& c = GetCam();
    const double a = c.aw * std::pow((std::max)(j, 0.0) / 100.0, 1.0 / c.cz);
    return c.Expand(a / 3.05);
}

void Drt::Eval(const double ap1[3], double out[3]) const
{
    const Cam& cam = GetCam();
    const V3 rgb = color::Mul(color::kAp1ToRec709, V3{ ap1[0], ap1[1], ap1[2] });
    const Jmh in = ToJmh(cam, rgb);
    if (!(in.j > 1e-9)) { out[0] = out[1] = out[2] = 0.0; return; }

    // J のトーンスケール（無彩色軸の関係で Y に直して表と同じ式を掛け、表示基準の J へ戻す）
    const double yScene = NeutralY(in.j);
    const double yDisp = (std::min)(TonescaleNits(m_ts, yScene) / 100.0, m_peak);   // 白の制限: ピークで頭打ち
    const double jOut = NeutralJ(yDisp);
    // M は A（無彩色応答）の比で縮める＝相対的な彩度を保つ
    const double k = std::pow(jOut / in.j, 1.0 / cam.cz);
    double m = in.m * k;

    // ガマット圧縮: J と h を固定して M だけ縮める
    V3 c = FromJmh(cam, jOut, m, in.h);
    if (!InGamut(c, m_peak))
    {
        double lo = 0.0, hi = 1.0;
        for (int i = 0; i < 9; ++i)
        {
            const double mid = 0.5 * (lo + hi);
            if (InGamut(FromJmh(cam, jOut, m * mid, in.h), m_peak)) lo = mid; else hi = mid;
        }
        m *= lo;
        c = FromJmh(cam, jOut, m, in.h);
    }
    out[0] = (std::min)((std::max)(c.x, 0.0), m_peak);
    out[1] = (std::min)((std::max)(c.y, 0.0), m_peak);
    out[2] = (std::min)((std::max)(c.z, 0.0), m_peak);
}

std::vector<float> BuildTable(double peakNits, int size, int threads)
{
    std::vector<float> t(static_cast<size_t>(size) * size * size * 4);
    if (threads <= 0) threads = static_cast<int>((std::min)(8u, (std::max)(1u, std::thread::hardware_concurrency())));
    const Drt drt(peakNits);
    GetCam();   // 静的初期化をスレッドの外で済ませる
    auto work = [&](int z0, int z1)
    {
        for (int b = z0; b < z1; ++b)
            for (int g = 0; g < size; ++g)
                for (int r = 0; r < size; ++r)
                {
                    const double in[3] = { color::ShaperToLinear(r / (size - 1.0)), color::ShaperToLinear(g / (size - 1.0)),
                                           color::ShaperToLinear(b / (size - 1.0)) };
                    double o[3];
                    drt.Eval(in, o);
                    float* p = &t[((static_cast<size_t>(b) * size + g) * size + r) * 4];
                    p[0] = static_cast<float>(o[0]); p[1] = static_cast<float>(o[1]); p[2] = static_cast<float>(o[2]); p[3] = 1.0f;
                }
    };
    std::vector<std::thread> pool;
    for (int i = 0; i < threads; ++i)
        pool.emplace_back(work, size * i / threads, size * (i + 1) / threads);
    for (auto& th : pool) th.join();
    return t;
}

uint16_t FloatToHalf(float f)
{
    uint32_t x; std::memcpy(&x, &f, 4);
    const uint32_t sign = (x >> 16) & 0x8000u;
    int32_t e = static_cast<int32_t>((x >> 23) & 0xFF) - 127 + 15;
    uint32_t mant = x & 0x7FFFFFu;
    if (((x >> 23) & 0xFF) == 0xFF) return static_cast<uint16_t>(sign | 0x7C00u | (mant ? 0x200u : 0u));
    if (e >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
    if (e <= 0)
    {
        if (e < -10) return static_cast<uint16_t>(sign);
        mant |= 0x800000u;
        const int shift = 14 - e;
        uint32_t h = mant >> shift;
        if ((mant >> (shift - 1)) & 1u) ++h;
        return static_cast<uint16_t>(sign | h);
    }
    uint32_t h = sign | (static_cast<uint32_t>(e) << 10) | (mant >> 13);
    if (mant & 0x1000u) ++h;   // 四捨五入（繰り上がりは指数へ伝わる）
    return static_cast<uint16_t>(h);
}

}  // namespace dx12e::drt
