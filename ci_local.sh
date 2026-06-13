#!/usr/bin/env bash
# Local GCC/Clang verification harness -- compiles every tool and test with the
# exact CI warning flags (-Wall -Wextra -Wpedantic -Werror) and runs the suite,
# without needing CMake. Reproduce the README's verification table with Docker:
#
#   # GCC, warning-free + tests
#   docker run --rm -v "$PWD:/src" -w /src gcc:14 bash ci_local.sh
#   # Clang
#   docker run --rm -e CXX=clang++ -v "$PWD:/src" -w /src silkeh/clang:19 bash ci_local.sh
#   # ASan + UBSan (GCC)
#   docker run --rm -e OPT="-O1 -g" -e EXTRA="-fsanitize=address,undefined" \
#     -e UBSAN_OPTIONS=halt_on_error=1 -v "$PWD:/src" -w /src gcc:14 bash ci_local.sh
#   # ThreadSanitizer needs ASLR lowered: run the binaries under `setarch -R`,
#   # or on a host with vm.mmap_rnd_bits<=28.
set -u
CXX="${CXX:-g++}"
STD="-std=c++20"
WARN="-Wall -Wextra -Wpedantic -Werror"
INC="-Iinclude -I."
OPT="${OPT:--O2}"
EXTRA="${EXTRA:-}"
PTHREAD="-pthread"
fail=0

echo "===================================================================="
echo "compiler: $($CXX --version | head -1)"
echo "flags: $STD $WARN $OPT $EXTRA"
echo "===================================================================="

tools="src/replay_itch.cpp src/bench_book.cpp src/bench_baseline.cpp backtest/run_backtest.cpp"
tests="tests/test_book_invariants.cpp tests/test_matching_semantics.cpp tests/test_itch_parser.cpp tests/test_determinism.cpp tests/test_mpmc.cpp tests/test_sobol.cpp tests/test_backtest.cpp tests/fuzz_itch.cpp"

echo "---- compiling tools (warning-free check) ----"
for t in $tools; do
  out="/tmp/$(basename "$t" .cpp)"
  if $CXX $STD $WARN $OPT $EXTRA $INC "$t" -o "$out" $PTHREAD 2>/tmp/err; then
    echo "  OK    $t"
  else
    echo "  FAIL  $t"; cat /tmp/err; fail=1
  fi
done

echo "---- compiling + running tests ----"
for t in $tests; do
  out="/tmp/$(basename "$t" .cpp)"
  if ! $CXX $STD $WARN $OPT $EXTRA $INC "$t" -o "$out" $PTHREAD 2>/tmp/err; then
    echo "  COMPILE-FAIL  $t"; cat /tmp/err; fail=1; continue
  fi
  if "$out" >/tmp/run.log 2>&1; then
    echo "  PASS  $t"
  else
    echo "  RUN-FAIL  $t"; tail -20 /tmp/run.log; fail=1
  fi
done

echo "===================================================================="
if [ "$fail" = 0 ]; then echo "ALL GREEN ($CXX)"; else echo "FAILURES ABOVE ($CXX)"; fi
echo "===================================================================="
exit $fail
