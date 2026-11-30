#!/usr/bin/env python3
"""Summary of repeated 'ps -T -o TID,SCH,RTPRIO,NI,PRI,PSR,CMD' listings of one Android process.

    python3 thread_sched_summary.py <raw listing> [name pattern]

One line per thread whose name matches the pattern (default: the UNAudio threads, anything with
"audio" in its name, the Unity main thread, and every thread seen with a real-time policy):
in how many samples it was seen, its scheduling policy (SCH: 0 other, 1 FIFO, 2 round robin),
real-time priority, nice value, and on which processors it was last seen running. The header
lines of the listing (the phone, each processor's top frequency) are passed through.
"""
import re, sys
pat = re.compile(sys.argv[2] if len(sys.argv) > 2 else r"UNAudio|[Aa]udio|AAudio|UnityMain|FMOD|Oboe")
threads, samples = {}, 0
for line in open(sys.argv[1], errors="replace"):
    if line.startswith("#"): sys.stdout.write(line); continue
    if line.startswith("sample="): samples += 1; continue
    m = re.match(r"\s*(\d+)\s+(\d+)\s+(\S+)\s+(-?\d+)\s+(-?\d+)\s+(\d+)\s+(.*\S)\s*$", line)
    if not m: continue
    tid, sch, rt, ni, pri, psr, name = m.groups()
    t = threads.setdefault((name, tid), {"n": 0, "sched": set(), "psr": {}})
    t["n"] += 1; t["sched"].add((sch, rt, ni)); t["psr"][psr] = t["psr"].get(psr, 0) + 1
print("samples=%d threads_seen=%d" % (samples, len(threads)))
for (name, tid), t in sorted(threads.items(), key=lambda kv: (kv[0][0], int(kv[0][1]))):
    rt = any(s[0] != "0" for s in t["sched"])
    if not (pat.search(name) or rt): continue
    sched = " ".join("policy=%s rtprio=%s nice=%s" % s for s in sorted(t["sched"]))
    cpus = " ".join("cpu%s:%d" % (c, n) for c, n in sorted(t["psr"].items(), key=lambda kv: int(kv[0])))
    print("thread=%s tid=%s seen=%d %s last_ran_on %s" % (name.replace(" ", "_"), tid, t["n"], sched, cpus))
