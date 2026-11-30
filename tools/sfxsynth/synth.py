#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
UI 効果音の合成部品（numpy だけ。外部の素材は 0。シード固定で毎回同じ出力）。

出典: Graphite Gauge の motion/synth.py（v4、sha256 1902f5ef7de2d9990bf0b9b7c9192befbbc2f79e70599507923056ebe4efbd74）のうち、
UI 効果音に使う部分を移植した。部品は 7 つ（tick / pin / glide / bell / thump / sweep / square）。乱数のシードも出典と同じ。
出典との差分（W2-NB-B1）:
  - 起動音（splash_d / startup_intro / splash_ratchet）、試聴版、スペクトログラム、シート用の JSON は持ち込まない
    （起動音は tools/gen_boot_sound_calibrate.py が正）。
  - 部品の式、フィルタ、カーブ、ラウドネスの計算は出典のまま（27 種が出典の WAV とバイト一致するように）。
  - WAV は決定論のヘッダ（wave モジュール）で書く。キューの表と音量の規則は cues.py、書き出しは gen_ui_sounds.py。
音量は WAV に焼かない（ピーク −1 dBFS で正規化して書き、鳴らす音量は cues.json の gainDb で持つ）。
"""
from __future__ import annotations

import io
import math
import wave

import numpy as np

SR = 48000

# ---------------------------------------------------------------- 音名（ブランドの調 = D の add9: D E F# A。G#3 だけが調の外）
NOTE = {
    "D1": 36.708, "D2": 73.416, "A3": 220.000, "G#3": 207.652, "E4": 329.628, "A4": 440.000,
    "D5": 587.330, "E5": 659.255, "F#5": 739.989, "A5": 880.000, "D4": 293.665,
    "E6": 1318.51, "A6": 1760.00, "D7": 2349.32, "E7": 2637.02, "F#7": 2959.96,
}


def db(x: float) -> float:
    return 10 ** (x / 20.0)


def t_axis(sec: float) -> np.ndarray:
    return np.arange(int(round(sec * SR))) / SR


# ---------------------------------------------------------------- フィルタ（RBJ biquad / TPT SVF）
def biquad_coef(kind: str, f: float, q: float):
    w0 = 2 * math.pi * f / SR
    c, s = math.cos(w0), math.sin(w0)
    al = s / (2 * q)
    if kind == "bp":     # 帯域通過（ピーク 0dB）
        b = [al, 0.0, -al]
    elif kind == "lp":
        b = [(1 - c) / 2, 1 - c, (1 - c) / 2]
    elif kind == "hp":
        b = [(1 + c) / 2, -(1 + c), (1 + c) / 2]
    else:
        raise ValueError(kind)
    a = [1 + al, -2 * c, 1 - al]
    return [bb / a[0] for bb in b], [1.0, a[1] / a[0], a[2] / a[0]]


def lfilter(b, a, x: np.ndarray) -> np.ndarray:
    y = np.zeros_like(x)
    x1 = x2 = y1 = y2 = 0.0
    b0, b1, b2 = b
    _, a1, a2 = a
    for i in range(len(x)):
        xi = x[i]
        yi = b0 * xi + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2
        x2, x1, y2, y1 = x1, xi, y1, yi
        y[i] = yi
    return y


def filt(kind: str, x: np.ndarray, f: float, q: float = 0.707) -> np.ndarray:
    b, a = biquad_coef(kind, f, q)
    return lfilter(b, a, x)


def svf_bp_sweep(x: np.ndarray, f0: float, f1: float, q: float, shape) -> np.ndarray:
    """中心周波数が f0→f1 へ shape(u) で動く帯域通過（TPT 状態変数フィルタ）。"""
    n = len(x)
    y = np.zeros_like(x)
    ic1 = ic2 = 0.0
    k = 1.0 / q
    for i in range(n):
        u = i / max(1, n - 1)
        f = f0 * (f1 / f0) ** shape(u)        # 対数周波数で補間
        g = math.tan(math.pi * f / SR)
        a1 = 1 / (1 + g * (g + k))
        v3 = x[i] - ic2
        v1 = a1 * ic1 + g * a1 * v3
        v2 = ic2 + g * v1
        ic1 = 2 * v1 - ic1
        ic2 = 2 * v2 - ic2
        y[i] = v1 * k                          # 正規化した BP
    return y


# ---------------------------------------------------------------- カーブ（モーションと同じ式。音の時間変化もこれに乗せる）
def bezier(p1x, p1y, p2x, p2y):
    def bx(t): return 3 * (1 - t) ** 2 * t * p1x + 3 * (1 - t) * t ** 2 * p2x + t ** 3
    def by(t): return 3 * (1 - t) ** 2 * t * p1y + 3 * (1 - t) * t ** 2 * p2y + t ** 3

    def f(x):
        lo, hi = 0.0, 1.0
        for _ in range(40):
            m = (lo + hi) / 2
            if bx(m) < x: lo = m
            else: hi = m
        return by((lo + hi) / 2)
    return f


STANDARD = bezier(0.2, 0.8, 0.2, 1.0)


# ---------------------------------------------------------------- 7 つの部品
def noise(sec: float, seed: int) -> np.ndarray:
    return np.random.default_rng(seed).standard_normal(int(round(sec * SR)))


def env_exp(sec: float, att_ms: float, tau_ms: float) -> np.ndarray:
    t = t_axis(sec)
    a = np.clip(t / max(att_ms / 1000, 1e-6), 0, 1)
    return a * np.exp(-np.maximum(t - att_ms / 1000, 0) / (tau_ms / 1000))


def tick(len_ms=4.0, fc=3200.0, q=8.0, tau_ms=1.2, att_ms=0.2, seed=1, hp=False) -> np.ndarray:
    """ノイズのクリック（ラチェットの爪・リレーの接点）。"""
    sec = len_ms / 1000 + 0.004
    x = noise(sec, seed) * env_exp(sec, att_ms, tau_ms)
    y = filt("hp", x, fc, 0.707) if hp else filt("bp", x, fc, q)
    return y / (np.abs(y).max() + 1e-12)


def pin(f: float, len_ms: float, tau_ms: float, att_ms=0.5) -> np.ndarray:
    """短いサインの『ピン』（調律された金属片）。"""
    sec = len_ms / 1000
    t = t_axis(sec)
    y = np.sin(2 * math.pi * f * t) * env_exp(sec, att_ms, tau_ms)
    fade = np.minimum(1, (sec - t) / 0.002)       # 末尾 2ms で 0 へ（プチ音防止）
    return y * fade


def glide(f0: float, f1: float, len_ms: float, tau_ms: float, att_ms=1.0) -> np.ndarray:
    sec = len_ms / 1000
    t = t_axis(sec)
    u = t / sec
    f = f0 * (f1 / f0) ** np.array([STANDARD(v) for v in u])
    ph = 2 * math.pi * np.cumsum(f) / SR
    return np.sin(ph) * env_exp(sec, att_ms, tau_ms) * np.minimum(1, (sec - t) / 0.002)


def bell(f: float, len_s: float, tau_s: float, ratio=3.5, i0=2.2, i1=0.3, tau_i=0.4, detune_c=0.0) -> np.ndarray:
    """FM ベル（キャリア:モジュレータ = 1:ratio、変調指数 i0→i1 を tau_i で減衰）。"""
    t = t_axis(len_s)
    fc = f * 2 ** (detune_c / 1200)
    idx = i1 + (i0 - i1) * np.exp(-t / tau_i)
    y = np.sin(2 * math.pi * fc * t + idx * np.sin(2 * math.pi * fc * ratio * t))
    e = np.minimum(1, t / 0.003) * np.exp(-t / tau_s)
    return y * e * np.minimum(1, (len_s - t) / 0.01)


def thump(f0: float, f1: float, len_ms: float, tau_ms: float, drop_ms=40.0) -> np.ndarray:
    """ピッチが下がる低いサイン（『トン』）。"""
    sec = len_ms / 1000
    t = t_axis(sec)
    f = f1 + (f0 - f1) * np.exp(-t / (drop_ms / 1000 / 3))
    ph = 2 * math.pi * np.cumsum(f) / SR
    return np.sin(ph) * env_exp(sec, 2.0, tau_ms) * np.minimum(1, (sec - t) / 0.004)


def sweep(len_ms: float, f0: float, f1: float, q=4.0, seed=9, shape=STANDARD, env_shape="swell") -> np.ndarray:
    """柔らかい指針のスイープ（帯域ノイズの中心が動く）。長さはモーションの時間と同じにする。"""
    sec = len_ms / 1000
    t = t_axis(sec)
    x = noise(sec, seed)
    y = svf_bp_sweep(x, f0, f1, q, shape)
    u = t / sec
    if env_shape == "swell":      # 0→1→0（終端 25% で閉じる）
        e = np.minimum(1, u / 0.15) * np.minimum(1, (1 - u) / 0.25)
    else:                         # 先頭が最大で消えていく
        e = np.minimum(1, u / 0.05) * (1 - u) ** 1.5
    y = y * e
    return y / (np.abs(y).max() + 1e-12)


def square_lp(f: float, len_ms: float, lp: float, att_ms=3.0, rel_ms=20.0) -> np.ndarray:
    """矩形 → LPF 2 段（エラー・警告）。"""
    sec = len_ms / 1000
    t = t_axis(sec)
    y = np.sign(np.sin(2 * math.pi * f * t)) * 0.8
    y = filt("lp", y, lp, 0.707)
    y = filt("lp", y, lp, 0.707)
    e = np.minimum(1, t / (att_ms / 1000)) * np.minimum(1, (sec - t) / (rel_ms / 1000))
    return y * e


# ---------------------------------------------------------------- 配置と正規化
def place(buf: np.ndarray, x: np.ndarray, at_s: float, gain_db: float = 0.0):
    i = int(round(at_s * SR))
    if i >= len(buf):
        return
    n = min(len(x), len(buf) - i)
    buf[i:i + n] += x[:n] * db(gain_db)


def mk(sec: float) -> np.ndarray:
    return np.zeros(int(round(sec * SR)))


def normalize(x: np.ndarray, peak_db: float) -> np.ndarray:
    p = np.abs(x).max()
    return x * (db(peak_db) / p) if p > 0 else x


# ---------------------------------------------------------------- ラウドネス（BS.1770-4 の K 特性。出典のまま）
def k_coefs(fs: int):
    G, f0, Q = 3.999843853973347, 1681.974450955533, 0.7071752369554196
    K = math.tan(math.pi * f0 / fs)
    Vh = 10 ** (G / 20)
    Vb = Vh ** 0.4996667741545416
    a0 = 1 + K / Q + K * K
    b1 = [(Vh + Vb * K / Q + K * K) / a0, 2 * (K * K - Vh) / a0, (Vh - Vb * K / Q + K * K) / a0]
    a1 = [1.0, 2 * (K * K - 1) / a0, (1 - K / Q + K * K) / a0]
    f0, Q = 38.13547087602444, 0.5003270373238773
    K = math.tan(math.pi * f0 / fs)
    a0 = 1 + K / Q + K * K
    a2 = [1.0, 2 * (K * K - 1) / a0, (1 - K / Q + K * K) / a0]
    return b1, a1, [1.0, -2.0, 1.0], a2


def kweight(st: np.ndarray, fs: int) -> np.ndarray:
    b1, a1, b2, a2 = k_coefs(fs)
    x = st if st.ndim == 2 else st[None, :]
    return np.array([lfilter(b2, a2, lfilter(b1, a1, ch)) for ch in x])


def _block_lufs(z: np.ndarray, fs: int, win_s: float, hop_s: float, pad: bool):
    e = (z ** 2).sum(axis=0)
    w, h = int(win_s * fs), max(1, int(hop_s * fs))
    if pad:
        e = np.concatenate([np.zeros(w), e, np.zeros(w)])
    if len(e) < w:
        e = np.pad(e, (0, w - len(e)))
    c = np.concatenate([[0.0], np.cumsum(e)])
    idx = np.arange(0, len(e) - w + 1, h)
    ms = (c[idx + w] - c[idx]) / w
    return -0.691 + 10 * np.log10(ms + 1e-20)


def momentary_max(st: np.ndarray, fs: int = SR) -> float:
    """最大モーメンタリ・ラウドネス（400ms 窓、10ms 刻み。短い音は前後を無音で埋める）。"""
    return float(_block_lufs(kweight(st, fs), fs, 0.4, 0.01, True).max())


def body_ms(x: np.ndarray, fs: int = SR, drop_db: float = 20.0) -> float:
    """音の『本体』の長さ: 2ms 窓の RMS が最大から drop_db 下がる最後の時刻。"""
    m = x if x.ndim == 1 else x.mean(axis=0)
    w = int(0.002 * fs)
    n = len(m) // w
    r = np.sqrt((m[:n * w].reshape(n, w) ** 2).mean(axis=1))
    th = r.max() * 10 ** (-drop_db / 20)
    last = np.where(r >= th)[0].max()
    return (last + 1) * 2.0


# ---------------------------------------------------------------- WAV の入出力（決定論のバイト列）
def wav_bytes(x: np.ndarray, fs: int = SR) -> bytes:
    """モノラル float（±1）→ 16bit PCM の WAV バイト列。"""
    pcm = np.clip(np.round(x * 32767), -32768, 32767).astype("<i2")
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(fs)
        w.writeframes(pcm.tobytes())
    return buf.getvalue()


def read_wav(data: bytes):
    """WAV のバイト列 → (サンプルレート, チャンネル数, ビット幅, float のモノラル配列)。"""
    with wave.open(io.BytesIO(data), "rb") as w:
        ch, sw, fs, n = w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes()
        raw = w.readframes(n)
    a = np.frombuffer(raw, dtype="<i2").astype(np.float64) / 32768.0 if sw == 2 else np.zeros(0)
    if ch > 1 and len(a):
        a = a.reshape(-1, ch).mean(axis=1)
    return fs, ch, sw * 8, a
