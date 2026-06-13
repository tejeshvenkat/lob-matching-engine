#!/usr/bin/env bash
# ThreadSanitizer check for the concurrency tests. Run in a container; the
# binaries are launched under `setarch -R` to disable ASLR, which the TSan
# runtime needs on recent kernels.  CXX defaults to g++; pass -e CXX=clang++.
set -u
CXX="${CXX:-g++}"
fail=0
echo "TSan with: $($CXX --version | head -1)"
for t in test_mpmc test_determinism; do
  if ! $CXX -std=c++20 -Wall -Wextra -Wpedantic -Werror -O1 -g -fsanitize=thread \
       -Iinclude -I. "tests/$t.cpp" -o "/tmp/$t" -pthread 2>/tmp/err; then
    echo "  COMPILE-FAIL $t"; cat /tmp/err; fail=1; continue
  fi
  if TSAN_OPTIONS=halt_on_error=1 setarch "$(uname -m)" -R "/tmp/$t" >/tmp/log 2>&1; then
    echo "  TSAN CLEAN: $t"
  else
    echo "  TSAN FAIL:  $t"; tail -25 /tmp/log; fail=1
  fi
done
[ "$fail" = 0 ] && echo "TSAN ALL CLEAN ($CXX)" || echo "TSAN FAILURES ($CXX)"
exit $fail
