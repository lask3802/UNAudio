#!/usr/bin/env python3
"""Pair UNAudioAcousticBench (Linux Standalone Player) ACOUSTIC_CALL host timestamps
against `una_device_probe listen` ONSET_JSON capture events on the same CLOCK_MONOTONIC clock.

Usage:
    python3 Samples~/FieldBench/pair_linux_acoustic.py <player.log> <listen.log>
"""
import json
import re
import sys


def load_prefixed(path, prefix):
    out = []
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            idx = line.find(prefix)
            if idx != -1:
                raw = line[idx + len(prefix):].strip()
                if raw.startswith("{"):
                    raw = re.sub(r":-?F\d+(\s*\})", r":0.0\1", raw)
                    out.append(json.loads(raw))
    return out


def pct(vals, p):
    if not vals:
        return 0.0
    s = sorted(vals)
    idx = int(round(p * (len(s) - 1)))
    return s[max(0, min(len(s) - 1, idx))]


def main():
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <player.log> <listen.log>", file=sys.stderr)
        return 2
    calls = load_prefixed(sys.argv[1], "ACOUSTIC_CALL ")
    onsets = load_prefixed(sys.argv[2], "ONSET_JSON ")
    print(f"Total calls={len(calls)}, total onsets={len(onsets)}")

    by_engine = {}
    used = set()
    for c in calls:
        eng = c["engine"]
        t_call = c["call_ns"]
        rep = c.get("reported_ms", c.get("ring_est_ms", 0.0))
        entry = by_engine.setdefault(eng, {"trials": 0, "raw": [], "sub": [], "ac": [], "rep": []})
        entry["trials"] += 1
        if rep >= 0:
            entry["rep"].append(rep)
        best_i = None
        for i, o in enumerate(onsets):
            if i in used:
                continue
            dt_ms = (o["alsa_rx_ns"] - t_call) * 1e-6
            if 0.0 <= dt_ms <= 250.0:
                best_i = i
                break
        if best_i is not None:
            used.add(best_i)
            o = onsets[best_i]
            entry["raw"].append((o["read_done_ns"] - t_call) * 1e-6)
            entry["sub"].append(o["cap_sub_ms"])
            entry["ac"].append((o["alsa_rx_ns"] - t_call) * 1e-6)

    p50_map = {}
    for eng in ("unaudio", "unity"):
        e = by_engine.get(eng)
        if not e:
            continue
        p50_ac = pct(e["ac"], 0.5)
        p50_map[eng] = p50_ac
        row = {
            "engine": eng,
            "trials": e["trials"],
            "detected": len(e["ac"]),
            "raw_rt_p50_ms": round(pct(e["raw"], 0.5), 2),
            "cap_sub_p50_ms": round(pct(e["sub"], 0.5), 2),
            "acoustic_min_ms": round(pct(e["ac"], 0.0), 2),
            "acoustic_p50_ms": round(p50_ac, 2),
            "acoustic_p95_ms": round(pct(e["ac"], 0.95), 2),
            "acoustic_max_ms": round(pct(e["ac"], 1.0), 2),
            "reported_or_ring_p50_ms": round(pct(e["rep"], 0.5), 2),
        }
        print("LINUX_UNITY_ACOUSTIC_JSON " + json.dumps(row))
    if "unaudio" in p50_map and "unity" in p50_map:
        print(f"LINUX_UNITY_DELTA_MS {p50_map['unity'] - p50_map['unaudio']:+.2f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
