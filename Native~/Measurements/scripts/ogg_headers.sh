#!/bin/sh
# What the vendored stb_vorbis does with damaged Ogg headers, before and after the fixes: the
# four damaged .ogg fixtures and a good file whose vendor length is set to 2 GB.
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
for f in "$FX/damaged_ogg_comment_count.ogg" "$FX/damaged_ogg_comment_partial.ogg" "$FX/damaged_ogg_comment_negative.ogg" \
         "$T/vendor_2gb.ogg" "$FX/damaged_ogg_codebook_entries.ogg" "$FX/tone_44k_mono_2s.ogg"; do
    for which in before now; do
        "$T/$which/check" "$f" > "$T/out.txt" 2>&1
        rc=$?
        echo "$(basename "$f") $which: exit=$rc $(tail -1 "$T/out.txt")"
    done
done
