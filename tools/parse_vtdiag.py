#!/usr/bin/env python3
"""Parse a Vinyl Tracer diagnostics file (.vtdiag, see plugin/DiagRecorder.h).

Usage:
    parse_vtdiag.py <file.vtdiag> [--csv out.csv] [--window T0 T1]

Without --csv it prints the header/settings and a per-100 ms summary of the
output level and the applied gains. With --window it additionally prints
1 ms rows inside the given time range (seconds, file timeline).
"""
import argparse
import struct
import sys

FRAME = struct.Struct("<10f")  # inL inR outL outR speed quality qGain vGain mGain srcSec


def read_exact(f, n):
    data = f.read(n)
    if len(data) != n:
        raise EOFError("unexpected end of file")
    return data


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("path")
    ap.add_argument("--csv", default=None)
    ap.add_argument("--window", nargs=2, type=float, default=None)
    args = ap.parse_args()

    frames = []  # (index, inL, inR, outL, outR, speed, quality, qGain, vGain, mGain, srcSec)
    with open(args.path, "rb") as f:
        magic = read_exact(f, 8)
        if magic[:7] != b"VTDIAG1":
            sys.exit("not a VTDIAG1 file")
        version, sample_rate, start_ms, settings_len = struct.unpack("<IdqI", read_exact(f, 4 + 8 + 8 + 4))
        settings = read_exact(f, settings_len).decode("utf-8", "replace")
        print(f"version {version}, sampleRate {sample_rate}, start {start_ms}")
        print("settings:")
        for line in settings.strip().splitlines():
            print(f"  {line}")
        total = dropped = None
        while True:
            head = f.read(8)
            if len(head) == 0:
                break
            if head[:6] == b"VTEND1":
                total, dropped = struct.unpack("<qq", read_exact(f, 16))
                break
            (first_index,) = struct.unpack("<Q", head)
            (num,) = struct.unpack("<I", read_exact(f, 4))
            raw = read_exact(f, num * FRAME.size)
            for i in range(num):
                frames.append((first_index + i,) + FRAME.unpack_from(raw, i * FRAME.size))
    print(f"frames: {len(frames)}, footer total: {total}, dropped: {dropped}")
    if not frames:
        return
    sr = sample_rate
    t0 = frames[0][0] / sr

    if args.csv:
        with open(args.csv, "w") as out:
            out.write("frame,t_s,inL,inR,outL,outR,speed,quality,qGain,vGain,mGain,srcSec\n")
            for fr in frames:
                out.write(str(fr[0]) + "," + f"{fr[0]/sr:.6f}," + ",".join(f"{v:.6g}" for v in fr[1:]) + "\n")
        print(f"wrote {args.csv}")

    # 100 ms summary: output RMS (dBFS) and min gains per bin
    import math

    bins = {}
    for fr in frames:
        b = int((fr[0] / sr) // 0.1)
        e = bins.setdefault(b, [0.0, 0, 1.0, 1.0, 1.0, 1.0])
        e[0] += fr[3] * fr[3] + fr[4] * fr[4]
        e[1] += 1
        e[2] = min(e[2], fr[7])   # qGain
        e[3] = min(e[3], fr[8])   # vGain
        e[4] = min(e[4], fr[9])   # mGain
        e[5] = min(e[5], fr[6])   # quality
    print("\n  t (s)   out dBFS  qGainMin vGainMin mGainMin qualityMin")
    for b in sorted(bins):
        e = bins[b]
        rms = math.sqrt(e[0] / max(e[1] * 2, 1))
        db = 20 * math.log10(max(rms, 1e-9))
        print(f"{b/10:7.1f}  {db:8.1f}  {e[2]:8.3f} {e[3]:8.3f} {e[4]:8.3f} {e[5]:8.3f}")

    if args.window:
        lo, hi = args.window
        print(f"\n1 ms rows in [{lo}, {hi}] s:")
        print("  t (s)   out dBFS  speed  quality  qGain  vGain  mGain  srcSec")
        cur = None
        acc = None
        for fr in frames:
            t = fr[0] / sr
            if not (lo <= t < hi):
                continue
            ms = int(t * 1000)
            if acc is None or ms != cur:
                if acc is not None:
                    rms = math.sqrt(acc[0] / max(acc[1] * 2, 1))
                    db = 20 * math.log10(max(rms, 1e-9))
                    print(f"{cur/1000:7.3f}  {db:8.1f}  {acc[2]:+.2f}  {acc[3]:7.3f} {acc[4]:6.3f} {acc[5]:6.3f} {acc[6]:6.3f}  {acc[7]:.3f}")
                cur = ms
                acc = [0.0, 0, fr[5], 1.0, 1.0, 1.0, 1.0, fr[10]]
            acc[0] += fr[3] * fr[3] + fr[4] * fr[4]
            acc[1] += 1
            acc[3] = min(acc[3], fr[6])
            acc[4] = min(acc[4], fr[7])
            acc[5] = min(acc[5], fr[8])
            acc[6] = min(acc[6], fr[9])
        if acc is not None:
            rms = math.sqrt(acc[0] / max(acc[1] * 2, 1))
            db = 20 * math.log10(max(rms, 1e-9))
            print(f"{cur/1000:7.3f}  {db:8.1f}  {acc[2]:+.2f}  {acc[3]:7.3f} {acc[4]:6.3f} {acc[5]:6.3f} {acc[6]:6.3f}  {acc[7]:.3f}")


if __name__ == "__main__":
    main()
