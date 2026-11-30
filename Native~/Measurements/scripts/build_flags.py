#!/usr/bin/env python3
"""What the native library is really compiled with, per target, from the compile commands
themselves (not from CMakeLists.txt), and what that leaves in the binary.

    python3 build_flags.py <repo> <scratch> [--ndk <android.toolchain.cmake>] > build_flags.txt

Host target always (Linux or macOS). On macOS also iOS (Xcode generator, Release, iphoneos, the
way the plugin is built). With --ndk the three Android ABIs. For each target:

  flags   the optimization, architecture, LTO and definition flags of four translation units
  macros  what the preprocessor has defined for a probe unit compiled with those flags: NDEBUG,
          __OPTIMIZE__, the instruction sets, and the SIMD switches of Core/Simd.h, dr_mp3 and
          dr_flac (stb_vorbis has no SIMD code to switch)
  binary  references to an assert function left in the built library, and how many instructions
          with vector operands each of the four objects holds: on x86 packed SSE mnemonics on xmm
          registers (scalar SSE is not counted) and anything on ymm or zmm; on ARM a NEON arrangement
          (.4s, .16b, ...) or a q register. A count, to tell "none" from "some": not a measure of speed

Nothing here runs the code: speed is measured by build_variants.sh.
"""
import json, os, re, shlex, subprocess, sys

UNITS = ["Source/Decode/Resampler.cpp", "Source/Engine/MixKernels.cpp", "Source/Decode/VorbisSource.cpp", "Source/Decode/Mp3Source.cpp"]
PROBE = r'''
#include "Core/Simd.h"
#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#define DR_MP3_FLOAT_OUTPUT
#define DR_MP3_ONLY_MP3
#include "../ThirdParty/dr_mp3.h"
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_OGG
#include "../ThirdParty/dr_flac.h"
'''
MACROS = ["NDEBUG", "__OPTIMIZE__", "__OPTIMIZE_SIZE__", "__FAST_MATH__", "__SSE2__", "__SSE4_1__", "__AVX__", "__AVX2__", "__FMA__",
          "__ARM_NEON", "__aarch64__", "UNA_SSE2", "UNA_NEON", "UNA_NO_SIMD", "DRMP3_HAVE_SIMD", "DRMP3_HAVE_SSE", "DRMP3_HAVE_ARMV6",
          "DRFLAC_SUPPORT_SSE2", "DRFLAC_SUPPORT_SSE41", "DRFLAC_SUPPORT_NEON", "DR_FLAC_NO_SIMD", "DR_MP3_NO_SIMD"]
KEEP = re.compile(r"^(-O.*|-m.*|-flto.*|-ffast-math|-fno-math-errno|-std=.*|-g.*|-arch|-target|--target=.*|-DNDEBUG|-DUNA_.*|-DUNAUDIO_.*|-fPIC|-fvisibility.*)$")
DROP_WITH_ARG = {"-o", "-MT", "-MF", "-MQ", "--serialize-diagnostics", "-index-store-path", "-index-unit-output-path"}
DROP = {"-c", "-MD", "-MMD", "-MP"}

def run(cmd, **kw):
    # LC_ALL=C: the parsing below reads the tools' English output
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=dict(os.environ, LC_ALL="C", LANG="C"), **kw)

def expanded(args):
    """Xcode keeps most of a compile command in a response file (@<path>): read it in."""
    out = []
    for a in args:
        if a.startswith("@") and os.path.exists(a[1:]): out += shlex.split(open(a[1:]).read())
        else: out.append(a)
    return out

def shown(args):
    out, i = [], 0
    while i < len(args):
        a = args[i]
        if a in ("-arch", "-target") and i + 1 < len(args):
            out.append(a + " " + args[i + 1]); i += 2; continue
        if KEEP.match(a): out.append(a)
        i += 1
    return out

def for_probe(args, source):
    """The same command with the unit replaced by the probe and -dM -E instead of compiling."""
    out, i = [], 0
    while i < len(args):
        a = args[i]
        if a in DROP_WITH_ARG: i += 2; continue
        if a in DROP or a == source or a.endswith(os.path.basename(source)) and not a.startswith("-"): i += 1; continue
        out.append(a); i += 1
    return out

def report(target, repo, scratch, commands):
    """commands: {unit: (argv, cwd)}"""
    for unit in UNITS:
        if unit not in commands: print("target=%s unit=%s flags=not-found" % (target, unit)); continue
        argv = expanded(commands[unit][0])
        opt = [a for a in argv if re.match(r"^-O", a)]
        print("target=%s unit=%s compiler=%s last_O=%s flags=%s" % (target, unit, os.path.basename(argv[0]), opt[-1] if opt else "none", " ".join(shown(argv))))
    unit = UNITS[0]
    if unit in commands:
        argv, cwd = commands[unit]
        probe = os.path.join(scratch, "probe_%s.cpp" % target)
        open(probe, "w").write(PROBE)
        src = [a for a in argv if a.endswith("Resampler.cpp")][0]
        r = run(for_probe(argv, src) + ["-I", os.path.join(repo, "Native~", "Source"), "-dM", "-E", probe], cwd=cwd)
        defined = {}
        for line in r.stdout.splitlines():
            m = re.match(r"#define (\w+)(?: (.*))?$", line)
            if m and m.group(1) in MACROS: defined[m.group(1)] = (m.group(2) or "").strip() or "defined"
        if r.returncode != 0: print("target=%s macros=probe-failed %s" % (target, r.stdout.strip().splitlines()[-1][:160] if r.stdout.strip() else ""))
        print("target=%s macros %s" % (target, " ".join("%s=%s" % (k, defined.get(k, "undefined")) for k in MACROS)))

def from_json(path, repo):
    out = {}
    for e in json.load(open(path)):
        for unit in UNITS:
            if e["file"].endswith("Native~/" + unit) and "unaudio_core" in e.get("output", e.get("command", "")) and unit not in out:
                out[unit] = (shlex.split(e["command"]) if "command" in e else e["arguments"], e["directory"])
    return out

def from_xcode_log(path):
    out = {}
    for line in open(path, errors="replace"):
        line = line.strip()
        if " -c " not in line or "clang" not in line.split(" ")[0]: continue
        argv = shlex.split(line)   # xcodebuild escapes the ~ of Native~: compare the arguments, not the text
        for unit in UNITS:
            if unit not in out and any(a.endswith("Native~/" + unit) for a in argv): out[unit] = (argv, None)
    return out

def binary(target, lib, objdump, nm):
    if not os.path.exists(lib): print("target=%s binary=missing %s" % (target, os.path.basename(lib))); return
    r = run(nm + [lib])
    asserts = sorted(set(m.group(0) for m in re.finditer(r"_*assert(_rtn|_fail|2)?\b", r.stdout) if " U " in r.stdout[max(0, m.start() - 24):m.start()]))
    print("target=%s library=%s assert_references=%s" % (target, os.path.basename(lib), ",".join(asserts) if asserts else "none"))
    r = run(objdump + [lib])
    member, counts, total = None, {}, {}
    for line in r.stdout.splitlines():
        m = re.search(r"(\w+)(?:\.cpp|\.mm|\.c)?\.o\)?:\s+file format", line)   # Resampler.cpp.o (cmake), Resampler.o (Xcode)
        if m: member = m.group(1); continue
        if member is None or "\t" not in line: continue
        total[member] = total.get(member, 0) + 1
        ops = line.split("\t")[-1] if line.count("\t") < 2 else "\t".join(line.split("\t")[1:])
        # arm64: "fmla v0.4s, ..." (GNU syntax) or "fmla.4s v0, ..." (Apple's objdump); q registers on either ARM
        if re.search(r"\.(16b|8b|8h|4h|4s|2s|2d)\b", ops) or re.search(r"\bq(\d|[12]\d|3[01])\b", ops): counts.setdefault(member, [0, 0])[0] += 1
        elif re.search(r"\b[a-z0-9]*p[sd]\b.*%?xmm|%?xmm.*\b[a-z0-9]*p[sd]\b|\bp[a-z]+[bwdq]\b.*xmm", ops) and "ymm" not in ops: counts.setdefault(member, [0, 0])[0] += 1
        elif "ymm" in ops or "zmm" in ops: counts.setdefault(member, [0, 0])[1] += 1
    for unit in UNITS:
        o = os.path.splitext(os.path.basename(unit))[0]
        if o not in total: print("target=%s object=%s not-in-library" % (target, o)); continue
        c = counts.get(o, [0, 0])
        print("target=%s object=%s instructions=%d with_128bit_vector_operands=%d with_256bit_or_wider=%d" % (target, o, total[o], c[0], c[1]))

def main():
    repo, scratch = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    ndk = sys.argv[sys.argv.index("--ndk") + 1] if "--ndk" in sys.argv else None
    os.makedirs(scratch, exist_ok=True)
    src = os.path.join(repo, "Native~")
    host = "macos" if sys.platform == "darwin" else "linux"
    def configure(name, extra):
        b = os.path.join(scratch, name)
        r = run(["cmake", "-S", src, "-B", b, "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"] + extra)
        if r.returncode != 0: print("target=%s configure=failed %s" % (name, r.stdout.strip().splitlines()[-1][:200])); return None
        r = run(["cmake", "--build", b, "--target", "unaudio_core", "-j", "8"])
        if r.returncode != 0: print("target=%s build=failed %s" % (name, r.stdout.strip().splitlines()[-1][:200]))
        return b
    b = configure(host, ["-DCMAKE_BUILD_TYPE=Release"])
    if b:
        print("# target=%s: cmake -DCMAKE_BUILD_TYPE=Release (the default when none is given), default generator" % host)
        report(host, repo, scratch, from_json(os.path.join(b, "compile_commands.json"), repo))
        binary(host, os.path.join(b, "libunaudio_core.a"), ["objdump", "-d", "--no-show-raw-insn"], ["nm"])
    if host == "macos":
        b = os.path.join(scratch, "ios")
        run(["cmake", "-S", src, "-B", b, "-G", "Xcode", "-DCMAKE_SYSTEM_NAME=iOS", "-DCMAKE_OSX_ARCHITECTURES=arm64"])
        log = os.path.join(scratch, "ios_build.log")
        r = run(["cmake", "--build", b, "--config", "Release", "--target", "UNAudio", "--", "-sdk", "iphoneos", "CODE_SIGNING_ALLOWED=NO"])
        open(log, "w").write(r.stdout)
        print("# target=ios: cmake -G Xcode -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_ARCHITECTURES=arm64; cmake --build --config Release -- -sdk iphoneos (the static plugin)")
        report("ios", repo, scratch, from_xcode_log(log))
        binary("ios", os.path.join(b, "Release-iphoneos", "libUNAudio.a"), ["xcrun", "objdump", "-d", "--no-show-raw-insn"], ["nm"])
    if ndk:
        tools = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(ndk))), "toolchains", "llvm", "prebuilt")
        tools = os.path.join(tools, sorted(os.listdir(tools))[0], "bin")
        for abi in ("arm64-v8a", "armeabi-v7a", "x86_64"):
            name = "android_" + abi
            b = configure(name, ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_TOOLCHAIN_FILE=" + ndk, "-DANDROID_ABI=" + abi, "-DANDROID_PLATFORM=android-23"])
            if not b: continue
            print("# target=%s: cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=<ndk>/build/cmake/android.toolchain.cmake -DANDROID_ABI=%s -DANDROID_PLATFORM=android-23" % (name, abi))
            report(name, repo, scratch, from_json(os.path.join(b, "compile_commands.json"), repo))
            binary(name, os.path.join(b, "libunaudio_core.a"), [os.path.join(tools, "llvm-objdump"), "-d", "--no-show-raw-insn"], [os.path.join(tools, "llvm-nm")])

main()
