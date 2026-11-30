#!/bin/sh
# What the reader spends on files built to be expensive: the hostile fixtures, and files that
# sit just inside and just outside the unpack budget (see UnpackBudget in
# Native~/Source/Bundle/UnityBundle.h) for a 3 KB, a 4 MB and a 32 MB file.
#   sh unpack_budget.sh <una_bundle_probe> <repo> <scratch dir> > unpack_budget.txt
# The generated files are real LZMA archives of zeros (the content that expands most);
# `truncate` only pads the file, which is what its budget is computed from.
. "$(dirname "$0")/log_header.sh"
log_header "unpack_budget.sh"
P="$1"; R="$2"; T="$3"
GEN="$R/Native~/Tools/gen_hostile_bundle_fixtures.py"
FX="$R/Native~/Tests/fixtures/bundles"
mkdir -p "$T"
show() { "$P" cost "$1" | sed "s#file=[^ ]*#file=$2#"; }
echo "# hostile fixtures in the repository"
for f in hostile_lzma_bomb_3gb.bin hostile_lzma_clip_100mb.bin hostile_lzma_clip_2gb.bin \
         hostile_lz4_block_4gb.bin hostile_lzma_block_4gb.bin lzma_spread_clips.bin lzma_many_files.bin; do
    show "$FX/$f" "$f"
done
echo "# honest fixtures, for comparison"
for f in linux_lz4.bundle linux_lzma.bundle linux_raw.bundle linux_notree.bundle android_lz4.bundle; do show "$FX/$f" "$f"; done
edge() {  # name, gap bytes before the clip object, clip bytes, file padded to (0 = as it is)
    python3 -I "$GEN" --bomb "$T/$1.bin" "$2" "$3"
    if [ "$4" != 0 ]; then truncate -s "$4" "$T/$1.bin"; fi
    show "$T/$1.bin" "$1(gap=$2,clip=$3)"
}
echo "# 3 KB file: budget 2 MB (the floor)"
edge small_open_inside 2000000 16 0
edge small_open_outside 2200000 16 0
edge small_clip_inside 0 2000000 0
edge small_clip_outside 0 2200000 0
echo "# 4 MB file: budget 64 MB"
edge mid_open_inside 66000000 16 4194304
edge mid_clip_inside 0 66000000 4194304
edge mid_clip_outside 0 68000000 4194304
echo "# 32 MB file: budget 512 MB; a clip is at most 512 MB"
edge big_both_inside 260000000 260000000 33554432
edge big_clip_inside 0 530000000 33554432
edge big_clip_over_512mb 0 540000000 33554432
echo "# 200 clips in one LZMA block (lzma_spread_clips.bin inside a 1 MB file): every read decodes the block again"
cp "$FX/lzma_spread_clips.bin" "$T/spread_padded.bin" && truncate -s 1048576 "$T/spread_padded.bin"
show "$T/spread_padded.bin" "lzma_spread_clips.bin(padded to 1 MB)"
echo "# 400 serialized files in one LZMA block (lzma_many_files.bin inside a 1 MB file): Open is one pass"
cp "$FX/lzma_many_files.bin" "$T/many_padded.bin" && truncate -s 1048576 "$T/many_padded.bin"
show "$T/many_padded.bin" "lzma_many_files.bin(padded to 1 MB)"
