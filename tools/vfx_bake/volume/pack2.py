"""計算の結果（blast.py の .npz）を .uvol 版 2 にまとめる。書式は docs/VFX_VOLUME_FORMAT.md。GPU（PyTorch）と cabinet.dll を使う。
  python pack2.py DIR out.uvol [--n 256 256 256] [--until 4.4] [--floor 0.03] [--every 0:1,0.5:2,1.6:3] [--start 0] [--film] [--check]
--film = 映像用。温度をぼかさない（描く側が 3 次の補間で読む）。無いとゲーム用で、直線補間の折れ目が四角く見えないよう温度を軽くぼかす
--check = 書いたファイルを読み直し、濃さの塊を元の値と比べる
--n は濃さの格子の上限。コマごとに中身のある箱を切り直して、この格子へ縮める（計算より細かくはしない方がよい）。--every = 秒:何コマに 1 枚
最後に、中身のある塊の割合（境目の 1 マスを含む数え方）とコマごとの大きさを出す。
"""
import argparse
import ctypes
import glob
import os
import struct

import numpy as np
import torch
import torch.nn.functional as F

from gasgpu import DEV, samp, soft

DMAX, TMAX = 1.3, 1.35


class Xpress:   # src/core/vfs/Compression.cpp と同じ呼び方（バッファモード）
    def __init__(self):
        self.c = ctypes.WinDLL("cabinet", use_last_error=True)
        self.h = ctypes.c_void_p()
        if not self.c.CreateCompressor(4, None, ctypes.byref(self.h)):
            raise ctypes.WinError(ctypes.get_last_error())
        self.c.Compress.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]

    def __call__(self, b):
        o = ctypes.create_string_buffer(len(b) + len(b) // 8 + 65536); n = ctypes.c_size_t()
        if not self.c.Compress(self.h, b, len(b), o, len(o), ctypes.byref(n)):
            raise ctypes.WinError(ctypes.get_last_error())
        return o.raw[:n.value]


def fit(A, lo, size, n):
    """A [C, z, y, x] の箱 lo..lo+size（格子の番号）を n へ、面積平均で縮める。A の外は 0（床の下だけ、端の値を続ける）。"""
    d = A.shape[1:]
    s = [size[a] / n[a] for a in range(3)]
    m = [max(1, int(np.ceil(s[a] * 1.25))) for a in range(3)]
    o = torch.zeros((A.shape[0],) + tuple(n), device=DEV)
    ax = lambda a, k: lo[a] + (torch.arange(n[a], device=DEV, dtype=torch.float32) + (k + 0.5) / m[a]) * s[a] - 0.5
    for i in range(m[0]):
        for j in range(m[1]):
            for k in range(m[2]):
                z, y, x = torch.meshgrid(ax(0, i), ax(1, j), ax(2, k), indexing="ij")
                out = (z < -0.5) | (z > d[0] - 0.5) | (y > d[1] - 0.5) | (x < -0.5) | (x > d[2] - 0.5)
                o += samp(A, z, y, x).masked_fill(out, 0)
    return o / (m[0] * m[1] * m[2])


def bricks(a):
    """a [z, y, x, ...] → (ページ表 u16, 塊 [B, 16, 16, 16, ...])。境目つき、床の側だけ端の値を続ける。"""
    n = a.shape[:3]; p = [-(-c // 14) for c in n]
    b = torch.zeros([c * 14 + 2 for c in p] + list(a.shape[3:]), dtype=a.dtype, device=a.device)
    b[1:n[0] + 1, 1:n[1] + 1, 1:n[2] + 1] = a
    b[:, 0] = b[:, 1]
    for d in range(3):
        b = b.unfold(d, 16, 14)
    b = b.reshape(p[0] * p[1] * p[2], *b.shape[3:])                  # [B, (成分), 16, 16, 16]
    use = (b != 0).flatten(1).any(1)
    page = torch.full((len(b),), 0xFFFF, dtype=torch.int32, device=a.device)
    page[use] = torch.arange(int(use.sum()), dtype=torch.int32, device=a.device)
    return page.cpu().numpy().astype("<u2"), b[use]


def bc4(b):
    """[B, 16, 16, 16] u8 → bytes。両端を少し内側へ寄せた候補も試して、誤差の小さい方を取る。"""
    out = []
    for c in b.split(2048):
        v = c.reshape(-1, 16, 4, 4, 4, 4).permute(0, 1, 2, 4, 3, 5).reshape(-1, 16).float()
        hi, lo = v.amax(1), v.amin(1)
        best = torch.full_like(hi, 1e9); r0, r1 = hi.clone(), lo.clone(); idx = torch.zeros_like(v, dtype=torch.int64)
        for k in range(3):
            a = (hi - torch.floor(k * (hi - lo) / 32)); e = (lo + torch.floor(k * (hi - lo) / 32))
            s = ((a[:, None] - v) * 7 / (a - e).clamp(min=1)[:, None]).clamp(0, 7).round()
            q = a[:, None] + (e - a)[:, None] * s / 7
            err = ((q - v) ** 2).sum(1)
            g = err < best
            best = torch.where(g, err, best); r0 = torch.where(g, a, r0); r1 = torch.where(g, e, r1)
            idx = torch.where(g[:, None], torch.where(s == 0, 0, torch.where(s == 7, 1, s + 1)).long(), idx)
        idx[hi == lo] = 0
        w = r0.long() | (r1.long() << 8)
        for k in range(16):
            w |= idx[:, k] << (16 + 3 * k)
        out.append(w.cpu().numpy().astype("<i8").tobytes())
    return b"".join(out)


def check(z, size, pages, cnt, q):
    c = ctypes.WinDLL("cabinet", use_last_error=True); h = ctypes.c_void_p(); o = ctypes.create_string_buffer(size); n = ctypes.c_size_t()
    c.CreateDecompressor(4, None, ctypes.byref(h))
    c.Decompress.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
    assert c.Decompress(h, z, len(z), o, size, ctypes.byref(n)) and n.value == size
    c.CloseDecompressor.argtypes = [ctypes.c_void_p]; c.CloseDecompressor(h)
    k = len(pages) if cnt[3] else 3
    tab = -(-2 * sum(pages[:k]) // 16) * 16
    assert size == tab + 2048 * (cnt[0] + cnt[1] + cnt[3]) + 16384 * cnt[2], (size, tab, cnt)
    s = q.shape; p = [-(-m // 14) for m in s]
    page = np.frombuffer(o.raw, "<u2", pages[0]).reshape(p)
    b = np.frombuffer(o.raw, "<u8", cnt[0] * 256, tab).reshape(-1, 256)
    hi, lo = (b & 255).astype(float), (b >> np.uint64(8) & np.uint64(255)).astype(float)
    ix = np.stack([(b >> np.uint64(16 + 3 * i) & np.uint64(7)).astype(int) for i in range(16)], -1)
    v = np.where(ix == 0, hi[..., None], np.where(ix == 1, lo[..., None], ((8 - ix) * hi[..., None] + (ix - 1) * lo[..., None]) / 7))
    v = v.reshape(-1, 16, 4, 4, 4, 4).transpose(0, 1, 2, 4, 3, 5).reshape(-1, 16, 16, 16)
    r = np.zeros([m * 14 for m in p], np.float32)
    for i, j, l in zip(*np.nonzero(page != 0xFFFF)):
        r[i * 14:i * 14 + 14, j * 14:j * 14 + 14, l * 14:l * 14 + 14] = v[page[i, j, l], 1:15, 1:15, 1:15]
    e = np.abs(r[:s[0], :s[1], :s[2]] - q.cpu().numpy())
    print(f"  読み直し: 差 平均 {e.mean():.3f} 最大 {e.max():.0f}（0〜255）", flush=True)


def edges(a):   # 箱の端の 1 マスは 0（床の側は除く）
    a[0] = 0; a[-1] = 0; a[:, -1] = 0; a[:, :, 0] = 0; a[:, :, -1] = 0
    return a


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src"); ap.add_argument("out")
    ap.add_argument("--n", type=int, nargs=3, default=(256, 256, 256), help="x y z")
    ap.add_argument("--start", type=float, default=0.0); ap.add_argument("--until", type=float, default=99.0)
    ap.add_argument("--floor", type=float, default=0.03); ap.add_argument("--every", default="0:1")
    ap.add_argument("--coarse", default="0:1", help="秒:倍率,…。箱をこの倍率に広げて詰める（間は直線）。後半のやわらかい煙を、書式を変えずに粗くする")
    ap.add_argument("--roof", type=float, default=1.4, help="煙が計算の箱の天井に届いた素材で、消し始める幅（m）")
    ap.add_argument("--film", action="store_true"); ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    n = tuple(int(c) for c in a.n[::-1]); nt = tuple(-(-c // 2) for c in n); nv = tuple(-(-c // 4) for c in n)
    ev = [tuple(float(c) for c in s.split(":")) for s in a.every.split(",")]
    fs, last = [], -99
    for k, f in enumerate(sorted(glob.glob(os.path.join(a.src, "f*.npz")))):
        t = float(np.load(f)["t"])
        if a.start - 1e-4 <= t <= a.until and k - last >= [e[1] for e in ev if t >= e[0] - 1e-6][-1]:
            fs.append(f); last = k
    tops = [(float(d["box"][4]), d["S"][:, -1].max() > a.floor) for d in map(np.load, fs)]
    roof = max((y for y, hit in tops if hit), default=None)   # 煙が計算の箱の天井に届いたときの、天井の高さ
    pack, table, most, body, fill = Xpress(), [], np.zeros(4, int), 0, []
    has_soil = any("E" in np.load(f) and np.load(f)["E"].max() > 0.02 for f in fs[::4])
    pages = [int(np.prod([-(-c // 14) for c in m])) for m in (n, nt, nv, nt)]
    with open(a.out, "wb") as fp:
        fp.write(b"\0" * (-(-(128 + 96 * len(fs)) // 4096) * 4096))
        for f in fs:
            d = np.load(f); g = lambda k: torch.as_tensor(d[k].astype(np.float32), device=DEV)
            S, T, V, G = g("S")[None], g("T")[None], g("V"), g("G")[None]
            E = g("E")[None] if "E" in d else torch.zeros_like(T)
            box, dx = d["box"].astype(float), float(d["dx"])
            if roof:   # 平らに切れないよう、天井の手前から濃さを差し引く（塊の形が残る）
                y = box[1] + (torch.arange(S.shape[2], device=DEV) + 0.5) * dx
                S = (S - 1.3 * ((y - roof + a.roof) / a.roof).clamp(0, 1)[None, None, :, None] ** 1.5).clamp(min=0)
            m = S[0] > a.floor; lo, hi = np.zeros(3), np.array(S.shape[1:], float)
            for ax in range(3):
                i = torch.nonzero(m.movedim(ax, 0).flatten(1).any(1))[:, 0]
                if len(i):
                    lo[ax], hi[ax] = int(i[0]) - 1.5, int(i[-1]) + 2.5
            lo[1] = 0; size = hi - lo
            k = float(np.interp(float(d["t"]), *zip(*[[float(c) for c in s.split(":")] for s in a.coarse.split(",")])))
            lo[[0, 2]] -= 0.5 * (k - 1) * size[[0, 2]]; size = size * k; hi = lo + size
            s = fit(S, lo, size, n)[0]
            s = torch.where(s < a.floor, torch.zeros_like(s), s)
            q = edges((s / DMAX * 255).round().clamp(0, 255).to(torch.uint8))
            near = lambda b: F.max_pool3d(F.adaptive_max_pool3d((q > 0).float()[None], b)[None], 3, 1, 1)[0, 0] > 0   # 中身と、そのすぐ外だけ残す
            tf = fit(T, lo / 2, size / 2, nt)[0]
            if not a.film:      # 半分だけ混ぜる。全部ぼかすと、割れ目の細い火と塊の暗い縁が消える
                tf = 0.5 * (tf + soft(tf))
            tq = edges((tf / TMAX * 255).round().clamp(0, 255).to(torch.uint8) * near(nt))
            eq = edges((fit(E, lo / 2, size / 2, nt)[0] * 255).round().clamp(0, 255).to(torch.uint8) * near(nt))
            v = fit(torch.cat((V, G)), lo / 4, size / 4, nv) * near(nv)
            r = max(float(v[:3].abs().max()), 1e-3)
            vq = edges((torch.cat((v[:3] / r, v[3:].clamp(0, 1))) * 127).round().to(torch.int8).permute(1, 2, 3, 0).contiguous())
            pg, bk = zip(*(bricks(c) for c in (q, tq, vq, eq)))
            if not has_soil:
                pg, bk = pg[:3], bk[:3]
            tab = b"".join(p.tobytes() for p in pg); tab += b"\0" * (-len(tab) % 16)
            raw = tab + bc4(bk[0]) + bc4(bk[1]) + bk[2].permute(0, 2, 3, 4, 1).contiguous().cpu().numpy().tobytes() + (bc4(bk[3]) if has_soil else b"")
            z = pack(raw); pos = fp.tell(); fp.write(z); fp.write(b"\0" * (-len(z) % 4096))
            cnt = ([len(b) for b in bk] + [0])[:4]; most = np.maximum(most, cnt); body += len(raw)
            org = box[:3] + lo[::-1] * dx; end = box[:3] + hi[::-1] * dx
            table.append(struct.pack("<f3f3ffQIIIIII", float(d["t"]) - a.start, *org, *end, r, pos, len(z), len(raw), *cnt).ljust(96, b"\0"))
            if a.check and len(fill) % 10 == 0:
                check(z, len(raw), pages, cnt, q)
            fill.append([c / p for c, p in zip(cnt, pages)])
            print(f"{float(d['t']):.3f} 塊 {cnt} 割合 {fill[-1][0]:.3f} 格子 {(size[0] * dx / n[0] * 100):.2f}cm 元 {len(raw) / 1e6:.2f}MB → {len(z) / 1e6:.2f}MB", flush=True)
        fp.seek(0)
        fp.write(struct.pack("<4s3I3I3I3Ifff4I", b"UVOL", 2, len(fs), 1, *n[::-1], *nt[::-1], *nv[::-1], DMAX, TMAX, 0.0, *(int(c) for c in most)).ljust(128, b"\0"))
        fp.write(b"".join(table))
    fl = np.array(fill)
    print(f"{len(fs)} コマ, {os.path.getsize(a.out) / 1e6:.1f} MB（展開後 {body / 1e6:.1f} MB）, 塊の割合 平均 濃さ {fl[:, 0].mean():.3f} 温度 {fl[:, 1].mean():.3f} 速度 {fl[:, 2].mean():.3f}, 最大 {fl[:, 0].max():.3f}")


if __name__ == "__main__":
    with torch.no_grad():
        main()
