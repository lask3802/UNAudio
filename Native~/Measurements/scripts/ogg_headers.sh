#!/bin/sh
# What the vendored stb_vorbis does with Ogg headers that cannot be trusted, before and after
# the fixes: the damaged .ogg fixtures, a good file whose vendor length is set to 2 GB, and
# the setup-header fixtures (Native~/Tools/gen_ogg_setup_fixtures.py). Before the fixes one of
# them takes 4.2 GB and a quarter of a minute.
#   sh ogg_headers.sh <repo> <scratch dir> <commit with the stb_vorbis.c to compare with>
. "$(dirname "$0")/log_header.sh"
log_header "ogg_headers.sh <repo> <scratch> $3"
R="$1"; T="$2"; S="$(cd "$(dirname "$0")" && pwd)"; FX="$R/Native~/Tests/fixtures"
mkdir -p "$T/now" "$T/before"
cp "$R/Native~/ThirdParty/stb_vorbis.c" "$T/now/"
git -C "$R" show "$3:Native~/ThirdParty/stb_vorbis.c" > "$T/before/stb_vorbis.c"
# tone_44k_mono_2s.ogg with the vendor length of its comment header set to 0x7FFFFFF0
python3 -I -c "import sys; d=bytearray(open(sys.argv[1],'rb').read()); n=d[26]; at=27+n+sum(d[27:27+n]); n=d[at+26]; p=at+27+n; assert d[p:p+7]==b'\\x03vorbis'; d[p+7:p+11]=(0x7FFFFFF0).to_bytes(4,'little'); open(sys.argv[2],'wb').write(d)" "$FX/tone_44k_mono_2s.ogg" "$T/vendor_2gb.ogg"
for which in before now; do
    cc -O2 -DNDEBUG -w -I"$T/$which" "$S/ogg_open_check.c" -lm -o "$T/$which/check" || exit 1
done
SETUP="$FX/damaged_ogg_lookup1_overflow.ogg $FX/damaged_ogg_lookup1_table.ogg $FX/damaged_ogg_lookup2_values.ogg
       $FX/damaged_ogg_residue_classdata.ogg $FX/ogg_setup_within_budget.ogg $FX/ogg_setup_over_budget.ogg $FX/ogg_sixteen_submaps.ogg
       $FX/ogg_residue_partitions.ogg $FX/damaged_ogg_empty_codebook.ogg"
run() {  # <label> <binary> <file>
    "$2" "$3" > "$T/out.txt" 2>&1
    rc=$?
    echo "$(basename "$3") $1: exit=$rc $(tail -1 "$T/out.txt")"
}
for f in "$FX/damaged_ogg_comment_count.ogg" "$FX/damaged_ogg_comment_partial.ogg" "$FX/damaged_ogg_comment_negative.ogg" \
         "$T/vendor_2gb.ogg" "$FX/damaged_ogg_codebook_entries.ogg" $SETUP "$FX/tone_44k_mono_2s.ogg"; do
    for which in before now; do
        run $which "$T/$which/check" "$f"
    done
done
# x86_64 refuses damaged_ogg_lookup1_overflow.ogg before the fixes too: the conversion that is
# undefined there happens to give a value that ends the open. On arm64 it does not; see
# logs/macos_m1/ogg_headers.txt. ogg_residue_partitions.ogg opens before and after: what it
# asks for is 2 MB of stack, which this process has and a decoder thread may not (the test
# Vorbis.ResidueScratchMemoryIsNotTakenFromTheStack decodes it on a thread of 512 KB).

# The setup-header files again as 32-bit x86 code, where size_t has 32 bits, and every .ogg
# fixture under ASan + UBSan in a 32-bit build of the current file. Skipped when this
# compiler cannot build with -m32.
if cc -m32 -O2 -DNDEBUG -w -I"$T/before" "$S/ogg_open_check.c" -lm -o "$T/before/check32" 2>/dev/null \
   && cc -m32 -O2 -DNDEBUG -w -I"$T/now" "$S/ogg_open_check.c" -lm -o "$T/now/check32" 2>/dev/null; then
    for f in $SETUP; do
        for which in before now; do
            run "$which 32-bit" "$T/$which/check32" "$f"
        done
    done
    if cc -m32 -O1 -g -w -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=undefined -I"$T/now" "$S/ogg_open_check.c" -lm -o "$T/now/check32_asan" 2>/dev/null; then
        files=0; reports=0
        for f in "$FX"/*.ogg; do
            files=$((files + 1))
            "$T/now/check32_asan" "$f" > "$T/out.txt" 2>&1 || reports=$((reports + 1))
            grep -E "runtime error|ERROR: " "$T/out.txt" | head -2
        done
        echo "32-bit ASan + UBSan, now: fixtures=$files exited_non_zero=$reports"
    else
        echo "32-bit ASan + UBSan: not built"
    fi
else
    echo "32-bit: not built (cc -m32 does not work here)"
fi
