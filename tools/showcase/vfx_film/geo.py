"""形を作って .glb に書く小さな道具（numpy だけ）。座標はエンジンと同じ（x 右、y 上、z 奥、m）。面は外から見て反時計回り。"""
import json, struct
import numpy as np


def rot(pitch=0, yaw=0, roll=0):
    p, y, r = np.radians([pitch, yaw, roll])
    rx = np.array([[1, 0, 0], [0, np.cos(p), -np.sin(p)], [0, np.sin(p), np.cos(p)]])
    ry = np.array([[np.cos(y), 0, np.sin(y)], [0, 1, 0], [-np.sin(y), 0, np.cos(y)]])
    rz = np.array([[np.cos(r), -np.sin(r), 0], [np.sin(r), np.cos(r), 0], [0, 0, 1]])
    return ry @ rx @ rz


def align(d):
    """+Y を向き d へ回す行列"""
    d = np.asarray(d, float); d = d / np.linalg.norm(d)
    a = np.array([1.0, 0, 0]) if abs(d[0]) < 0.9 else np.array([0, 0, 1.0])
    x = np.cross(d, a); x /= np.linalg.norm(x)
    return np.stack([x, d, np.cross(x, d)], axis=1)


class Mesh:
    """材質ごとに頂点（位置・法線・UV）と三角形をためる"""
    def __init__(self, tile):
        self.tile = tile                       # 材質 -> 模様 1 回ぶんの長さ m
        self.d = {}
        self.rng = np.random.default_rng(7)

    def add(self, mat, P, N, UV, T):
        P, N, UV, T = np.asarray(P, float), np.asarray(N, float), np.asarray(UV, float), np.asarray(T, int)
        n = np.cross(P[T[:, 1]] - P[T[:, 0]], P[T[:, 2]] - P[T[:, 0]])
        flip = (n * N[T].mean(axis=1)).sum(1) < 0
        T = T.copy(); T[flip] = T[flip][:, [0, 2, 1]]
        self.d.setdefault(mat, []).append((P, N, UV / self.tile.get(mat, 1.0), T))

    _box = None

    @classmethod
    def _boxtopo(cls):
        """面取りした箱: 面 6 + 稜 12 + 角 8。頂点は (符号 3 つ, 属する面の軸) で表す"""
        if cls._box:
            return cls._box
        V, T = [], []   # V: (s(3), 軸, UV の軸)
        def poly(vs, uvaxis):
            b = len(V); V.extend((s, a, uvaxis) for s, a in vs)
            T.extend((b, b + k, b + k + 1) for k in range(1, len(vs) - 1))
        for a in range(3):
            u, v = [(1, 2), (0, 2), (0, 1)][a]
            for s in (-1, 1):
                q = []
                for cu, cv in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
                    c = [0, 0, 0]; c[a], c[u], c[v] = s, cu, cv; q.append((tuple(c), a))
                poly(q, a)
        for a in range(3):      # 稜: 軸 w に沿い、面 a と b の間
            for b in range(a + 1, 3):
                w = 3 - a - b
                for sa in (-1, 1):
                    for sb in (-1, 1):
                        def c(sw):
                            k = [0, 0, 0]; k[a], k[b], k[w] = sa, sb, sw; return tuple(k)
                        poly([(c(-1), a), (c(1), a), (c(1), b), (c(-1), b)], a)
        for sx in (-1, 1):
            for sy in (-1, 1):
                for sz in (-1, 1):
                    poly([((sx, sy, sz), 0), ((sx, sy, sz), 1), ((sx, sy, sz), 2)], 0)
        cls._box = (np.array([v[0] for v in V], float), np.array([v[1] for v in V]), np.array([v[2] for v in V]), np.array(T))
        return cls._box

    def box(self, mat, c, size, R=None, bevel=0.012, uvrot=False, jitter=0.0):
        S, A, U, T = self._boxtopo()
        h = np.asarray(size, float) / 2
        b = min(bevel, h.min() * 0.45)
        n = np.zeros_like(S); n[np.arange(len(S)), A] = S[np.arange(len(S)), A]
        p = S * (h - b) + n * b
        if jitter:                              # 角を欠けさせる（同じ角は同じだけ動かす）
            k = ((S + 1) / 2 @ [1, 2, 4]).astype(int)
            p = p - S * self.rng.uniform(0, jitter, (8, 3))[k]
        off = self.rng.uniform(0, 7, 2)
        ax = np.array([[2, 1], [0, 2], [0, 1]])[U]
        uv = np.take_along_axis(p, ax, 1)
        if uvrot:
            uv = uv[:, ::-1]
        R = np.eye(3) if R is None else R
        self.add(mat, p @ R.T + c, n @ R.T, uv + off, T)

    def tube(self, mat, pts, r, seg=12, cap=True):
        """回転体。pts = 軸に沿った点の列、r = それぞれの半径（数値でもよい）。まっすぐな筒用"""
        pts = np.asarray(pts, float); r = np.broadcast_to(np.asarray(r, float), len(pts))
        R = align(pts[-1] - pts[0]); a = np.linspace(0, 2 * np.pi, seg + 1)
        ring = np.stack([np.cos(a), np.zeros_like(a), np.sin(a)], 1) @ R.T
        axis = R[:, 1]; t = (pts - pts[0]) @ axis
        L, N, UV, T = [], [], [], []
        for i in range(len(pts) - 1):           # 段ごとに頂点を分ける（段の角を立てる）
            dt, dr = t[i + 1] - t[i], r[i + 1] - r[i]
            nn = ring * dt - axis * dr; nn /= np.maximum(np.linalg.norm(nn, axis=1, keepdims=True), 1e-9)
            b = sum(len(x) for x in L)
            sl = np.hypot(dt, dr)
            L.append(np.concatenate([pts[i] + ring * r[i], pts[i + 1] + ring * r[i + 1]])); N.append(np.concatenate([nn, nn]))
            rr = max(r[i], r[i + 1])
            UV.append(np.concatenate([np.stack([a * rr, np.full_like(a, t[i])], 1), np.stack([a * rr, np.full_like(a, t[i] + sl)], 1)]))
            for k in range(seg):
                T += [(b + k, b + k + 1, b + seg + 1 + k), (b + k + 1, b + seg + 2 + k, b + seg + 1 + k)]
        self.add(mat, np.concatenate(L), np.concatenate(N), np.concatenate(UV), T)
        if cap:
            for i, s in ((0, -1), (-1, 1)):
                if r[i] > 1e-4:
                    P = np.concatenate([[pts[i]], pts[i] + ring * r[i]])
                    self.add(mat, P, np.tile(axis * s, (len(P), 1)), np.concatenate([[[0, 0]], np.stack([np.cos(a), np.sin(a)], 1) * r[i]]), [(0, k + 1, k + 2) for k in range(seg)])

    def cyl(self, mat, a, b, r, seg=12, bevel=0.0, cap=True):
        a, b = np.asarray(a, float), np.asarray(b, float)
        if bevel:
            d = (b - a) / np.linalg.norm(b - a) * bevel
            self.tube(mat, [a, a + d, b - d, b], [r - bevel, r, r, r - bevel], seg, cap)
        else:
            self.tube(mat, [a, b], [r, r], seg, cap)

    def torus(self, mat, c, R, rx, ry, r, seg=12, sub=6):
        """輪（楕円）。R の y 軸が輪の法線、x が rx、z が ry"""
        u, v = np.meshgrid(np.linspace(0, 2 * np.pi, seg + 1), np.linspace(0, 2 * np.pi, sub + 1), indexing="ij")
        cen = np.stack([np.cos(u) * rx, 0 * u, np.sin(u) * ry], -1)
        out = np.stack([np.cos(u) * ry, 0 * u, np.sin(u) * rx], -1); out /= np.linalg.norm(out, axis=-1, keepdims=True)
        n = out * np.cos(v)[..., None] + np.array([0, 1, 0]) * np.sin(v)[..., None]
        P, N = (cen + n * r).reshape(-1, 3) @ R.T + c, n.reshape(-1, 3) @ R.T
        i, j = np.meshgrid(np.arange(seg), np.arange(sub), indexing="ij"); k = (i * (sub + 1) + j).ravel()
        self.add(mat, P, N, np.stack([u * rx, v * r], -1).reshape(-1, 2), np.concatenate([np.stack([k, k + 1, k + sub + 1], 1), np.stack([k + 1, k + sub + 2, k + sub + 1], 1)]))

    def chain(self, mat, top, n, link=0.11, r=0.012, sway=0.0):
        """上から垂れた鎖。輪 n 個"""
        x, y, z = top
        for i in range(n):
            yaw = (90 if i % 2 else 0) + self.rng.uniform(-14, 14)
            c = np.array([x + sway * (i / n) ** 2, y - link * 0.80 * (i + 0.5), z])
            self.torus(mat, c, rot(0, yaw, 0) @ rot(90, 0, 0), link * 0.30, link * 0.52, r, 14, 7)
        return y - link * 0.80 * n

    def rivet(self, mat, p, n, r=0.022):
        R = align(n); a = np.linspace(0, 2 * np.pi, 7)
        ring = np.stack([np.cos(a), 0 * a, np.sin(a)], 1)
        P = np.concatenate([ring * r, ring * r * 0.7 + [0, r * 0.45, 0], [[0, r * 0.6, 0]]])
        N = np.concatenate([ring * 0.9 + [0, 0.4, 0], ring * 0.4 + [0, 0.9, 0], [[0, 1, 0]]]); N /= np.linalg.norm(N, axis=1, keepdims=True)
        T = [t for k in range(6) for t in ((k, k + 1, 7 + k), (k + 1, 8 + k, 7 + k), (7 + k, 8 + k, 14))]
        self.add(mat, P @ R.T + p, N @ R.T, P[:, [0, 2]], T)

    def rock(self, mat, c, size, R, seed, n=7, rough=0.35):
        """割れたコンクリートの塊: 細かく割った箱をノイズでへこませ、何枚かの面で切る。面ごとの法線"""
        g = np.random.default_rng(seed)
        P, T = [], []
        for a in range(3):
            u, v = [(1, 2), (0, 2), (0, 1)][a]
            for s in (-1, 1):
                i, j = np.meshgrid(np.linspace(-1, 1, n), np.linspace(-1, 1, n), indexing="ij")
                q = np.zeros((n * n, 3)); q[:, a], q[:, u], q[:, v] = s, i.ravel(), j.ravel()
                b = sum(len(x) for x in P); P.append(q)
                ii, jj = np.meshgrid(np.arange(n - 1), np.arange(n - 1), indexing="ij"); k = b + (ii * n + jj).ravel()
                T.append(np.concatenate([np.stack([k, k + 1, k + n], 1), np.stack([k + 1, k + n + 1, k + n], 1)]))
        P, T = np.concatenate(P), np.concatenate(T)
        for _ in range(7):                      # 平面で切る
            d = g.normal(size=3); d /= np.linalg.norm(d); h = g.uniform(0.62, 1.05)
            o = P @ d - h; P = P - np.outer(np.maximum(o, 0), d)
        for f in (2.3, 5.1):
            w = g.normal(size=(3, 3)) * f; ph = g.uniform(0, 6, 3)
            P = P * (1 + rough * 0.25 / f * np.sin(P @ w + ph).sum(1, keepdims=True))
        P = P * np.asarray(size) / 2
        Q = P[T].reshape(-1, 3); nn = np.cross(Q[1::3] - Q[::3], Q[2::3] - Q[::3]); L = np.linalg.norm(nn, axis=1)
        cen = Q.reshape(-1, 3, 3).mean(1); nn[(nn * cen).sum(1) < 0] *= -1
        ok = L > 1e-9; Q = Q.reshape(-1, 3, 3)[ok]; nn = nn[ok] / L[ok][:, None]
        ax = np.abs(nn).argmax(1); uvax = np.array([[2, 1], [0, 2], [0, 1]])[ax]
        uv = np.take_along_axis(Q, uvax[:, None, :].repeat(3, 1), 2).reshape(-1, 2)
        N = nn.repeat(3, 0)
        self.add(mat, Q.reshape(-1, 3) @ R.T + c, N @ R.T, uv + g.uniform(0, 5, 2), np.arange(len(Q) * 3).reshape(-1, 3))

    def tris(self):
        return sum(len(t[3]) for v in self.d.values() for t in v)

    def write(self, path):
        buf, views, accs, prims, mats = b"", [], [], [], []
        def acc(a, ctype, typ, target):
            nonlocal buf
            raw = a.tobytes(); views.append({"buffer": 0, "byteOffset": len(buf), "byteLength": len(raw), "target": target})
            buf += raw + b"\0" * (-len(raw) % 4)
            e = {"bufferView": len(views) - 1, "componentType": ctype, "count": len(a.reshape(-1)) if typ == "SCALAR" else len(a), "type": typ}
            if typ == "VEC3": e["min"], e["max"] = a.min(0).tolist(), a.max(0).tolist()
            accs.append(e); return len(accs) - 1
        for mat, parts in self.d.items():
            o, I = 0, []
            for p in parts:
                I.append(p[3] + o); o += len(p[0])
            P, N, U = (np.concatenate([p[k] for p in parts]).astype("<f4") for k in range(3))
            mats.append({"name": mat})
            prims.append({"attributes": {"POSITION": acc(P, 5126, "VEC3", 34962), "NORMAL": acc(N, 5126, "VEC3", 34962), "TEXCOORD_0": acc(U, 5126, "VEC2", 34962)},
                          "indices": acc(np.concatenate(I).astype("<u4").ravel(), 5125, "SCALAR", 34963), "material": len(mats) - 1})
        meshes = [{"name": m["name"], "primitives": [p]} for m, p in zip(mats, prims)]
        g = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": list(range(len(meshes)))}], "nodes": [{"mesh": i, "name": m["name"]} for i, m in enumerate(meshes)],
             "meshes": meshes, "materials": mats, "accessors": accs, "bufferViews": views, "buffers": [{"byteLength": len(buf)}]}
        j = json.dumps(g).encode(); j += b" " * (-len(j) % 4)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(struct.pack("<III", 0x46546C67, 2, 28 + len(j) + len(buf)) + struct.pack("<II", len(j), 0x4E4F534A) + j + struct.pack("<II", len(buf), 0x004E4942) + buf)
