#!/bin/sh
# The native test suite, whole output.
#   sh run_tests.sh <UNAudioTests binary> <Native~/Tests/fixtures> > tests_<build>.log
. "$(dirname "$0")/log_header.sh"
log_header "run_tests.sh $*"
UNA_TEST_FIXTURES_DIR="$2" "$1" 2>&1
echo "# exit=$?"
