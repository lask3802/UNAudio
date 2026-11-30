#!/usr/bin/env python3
"""Takes the setup-header fixes out of the vendored stb_vorbis one at a time and shows which
test notices: each of the tests added for them has to fail without its fix.

    python3 -I vorbis_setup_mutations.py <repo> <scratch dir>

Works on a copy of Native~ in the scratch directory, built with ASan + UBSan (GCC). Prints one
line per mutation: the Vorbis tests that failed, and the first sanitizer report if there was
one. A test that ends in a sanitizer report or a crash takes the tests after it with it, so
each mutation is run once per test.
"""
import os
import re
import shutil
import subprocess
import sys

repo, scratch = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
src = os.path.join(scratch, 'Native~')
build = os.path.join(scratch, 'build')
stb = os.path.join(src, 'ThirdParty', 'stb_vorbis.c')
flags = '-fsanitize=address,undefined,float-cast-overflow -fno-omit-frame-pointer -fno-sanitize-recover=undefined'
tests = ['Vorbis.LookupTableWhoseSizeOverflowsIsRefused', 'Vorbis.LookupTableOfTwoGigabytesIsRefused',
         'Vorbis.LookupValuesByTheGigabyteAreRefused', 'Vorbis.ResidueClassTablesByTheGigabyteAreRefused',
         'Vorbis.SetupHeaderAllocatesOutOfOneBudget', 'Vorbis.MappingWithSixteenSubmapsDecodes',
         'Vorbis.ResidueScratchMemoryIsNotTakenFromTheStack', 'Vorbis.DecodingFromACodebookWithNoEntriesInUseEnds',
         'Vorbis.ResidueAtTheEndOfABlockStaysInsideItsCodebookEntry']

subprocess.run(['sh', '-c', '. "$0/Native~/Measurements/scripts/log_header.sh"; UNA_REPO="$0" log_header "vorbis_setup_mutations.py <repo> <scratch>"', repo], check=True)
print('# build: ' + flags + '; ' + subprocess.run(['g++', '--version'], capture_output=True, text=True).stdout.splitlines()[0])
sys.stdout.flush()

if os.path.isdir(src):
    shutil.rmtree(src)
shutil.copytree(os.path.join(repo, 'Native~'), src, ignore=shutil.ignore_patterns('logs'))
original = open(stb).read()

FLOAT_LOOKUP1 = '''static int lookup1_values(int entries, int dim)
{
   int r = (int) floor(exp((float) log((float) entries) / dim));
   if ((int) floor(pow((float) r+1, dim)) <= entries)
      ++r;
   if (pow((float) r+1, dim) <= entries)
      return -1;
   if ((int) floor(pow((float) r, dim)) > entries)
      return -1;
   return r;
}'''


def cut(text, old, new, count=1):
    assert text.count(old) == count, (old, text.count(old))
    return text.replace(old, new)


def no_table_check(t):
    return cut(t, 'if (expanded > f->unaudio_setup_left / sizeof(c->multiplicands[0]))', 'if (0)')


def no_budget(t):
    t = cut(t, 'if (f->unaudio_setup_budget) {', 'if (0) {')
    return cut(t, 'if (sz < 0 || sz > UNAUDIO_SETUP_BYTES) return NULL;', 'if (sz < 0) return NULL;')


def fifteen_submaps(t):
    t = cut(t, 'uint8  submap_floor[16];', 'uint8  submap_floor[15];')
    return cut(t, 'uint8  submap_residue[16];', 'uint8  submap_residue[15];')


def residue_block_on_the_stack(t):
    # decode_residue takes its block with alloca(), as upstream does
    return cut(t, '''   if (f->alloc.alloc_buffer) {
      unaudio_block = temp_block_array(''', '''   if (1) {
      unaudio_block = temp_block_array(''')


def no_slot_for_an_empty_book(t):
    return cut(t, '''      } else if (c->sparse) {
         // UNAudio: a sparse book none''', '''      } else if (0) {
         // UNAudio: a sparse book none''')


def residue_end_sign(t):
    return cut(t, '''         effective = len*ch - (p_inter*ch + c_inter);
         if (effective <= 0) break;''', '''         effective = len*ch - (p_inter*ch - c_inter);''')


def float_lookup1(t):
    a = t.index('static int lookup1_values(int entries, int dim)')
    b = t.index('\n}\n', a) + 2
    return t[:a] + FLOAT_LOOKUP1 + t[b:]


mutations = [
    ('none', 'the code as it is', lambda t: t),
    ('no_table_check', 'the lookup table is not checked against the budget before it is allocated', no_table_check),
    ('no_budget', 'setup_malloc and setup_temp_malloc do not count; the check above still compares with 8 MB', no_budget),
    ('no_table_check_no_budget', 'both of the above', lambda t: no_budget(no_table_check(t))),
    ('fifteen_submaps', 'a mapping holds 15 floor and residue numbers', fifteen_submaps),
    ('residue_block_on_the_stack', 'decode_residue takes its block from the stack', residue_block_on_the_stack),
    ('no_slot_for_an_empty_book', 'a sparse codebook with no entry in use has no sorted_values', no_slot_for_an_empty_book),
    ('residue_end_sign', 'the end-of-block clamp of a type 2 residue as upstream has it', residue_end_sign),
    ('float_lookup1_values', 'lookup1_values as upstream has it, in floating point', float_lookup1),
]

configured = False
for name, what, mutate in mutations:
    open(stb, 'w').write(mutate(original))
    if not configured:
        subprocess.run(['cmake', '-S', src, '-B', build, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=RelWithDebInfo', '-DUNAUDIO_BUILD_TESTS=ON',
                        '-DCMAKE_C_FLAGS=' + flags, '-DCMAKE_CXX_FLAGS=' + flags], check=True, stdout=subprocess.DEVNULL)
        configured = True
    subprocess.run(['cmake', '--build', build, '--target', 'UNAudioTests'], check=True, stdout=subprocess.DEVNULL)
    failed, report = [], ''
    for test in tests:
        env = dict(os.environ, UNA_TEST_FIXTURES_DIR=os.path.join(src, 'Tests', 'fixtures'))
        try:
            r = subprocess.run([os.path.join(build, 'UNAudioTests'), '--gtest_filter=' + test], env=env, capture_output=True, text=True, timeout=600)
            out, code = r.stdout + r.stderr, r.returncode
        except subprocess.TimeoutExpired:
            out, code = 'timeout', -1
        m = re.search(r'(runtime error: .*|ERROR: AddressSanitizer: \S+|ERROR: LeakSanitizer.*|AddressSanitizer:DEADLYSIGNAL)', out)
        if code != 0 or m:
            why = 'sanitizer' if m else 'expectation' if '[  FAILED  ]' in out else 'exit %d' % code
            failed.append('%s(%s)' % (test.split('.')[1], why))
            if m and not report:
                where = re.search(r'(stb_vorbis\.c:\d+)', out[m.start():])
                report = m.group(1)[:90] + (' at ' + where.group(1) if where else '')
    print('mutation=%s (%s) failed=%s%s' % (name, what, ','.join(failed) or 'none', ' first_report="%s"' % report if report else ''))
    sys.stdout.flush()
open(stb, 'w').write(original)
