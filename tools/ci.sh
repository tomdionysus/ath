#!/bin/sh
#
# Ath - The Distributed Filesystem
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#
# One CI step on Debian 13, on a build node (arm64) or a local container. Every gate runs on the build
# nodes; GitHub's CI (.github/workflows/ci.yml) builds and runs the suite and gates nothing.
#
#   tools/ci.sh boost      the stack's Boost, by the pinned Dannan's own step (every build needs it)
#   tools/ci.sh check      the header block on every source, and clang-format (committed or not)
#   tools/ci.sh release    g++ release build, warnings as errors, and the tests
#   tools/ci.sh clang      the same with clang++ (and -Wthread-safety)
#   tools/ci.sh signed-char  the release build with char signed, as on x86-64 and macOS, and the tests
#   tools/ci.sh asan       AddressSanitizer and UndefinedBehaviorSanitizer
#   tools/ci.sh tsan       ThreadSanitizer
#   tools/ci.sh coverage   a coverage build's tests; lcov report build-ci/coverage.info
#   tools/ci.sh fuzz       each libFuzzer target (ath/fuzz/) from its seeds, under ASan and UBSan,
#                          ATH_FUZZ_SECONDS each (default 60); a finding lands in build-ci/fuzz/findings/
#
# Builds go under build-ci/ (ATH_CI_OUT to move it), one job per CPU (ATH_CI_JOBS to set it: no more
# than the cores claimed on a shared build node). Dannan and Dagda are linked as installed packages,
# never built here: libdannan-dev and libdagda-dev at the versions CMakeLists.txt pins, from the
# stack's apt repository, or a sibling's install prefix named by ATH_PREFIX_PATH. The asan, tsan and
# fuzz steps need their instrumented packages, under ATH_ASAN_PREFIX and ATH_TSAN_PREFIX. Needs g++
# cmake ninja-build pkg-config libssl-dev zlib1g-dev libyaml-cpp-dev libgtest-dev libfuse3-dev openssl,
# the stack's Boost (dannan-boost1.92-dev), and for its step clang, clang-format or lcov.

set -eu

top=$(cd "$(dirname "$0")/.." && pwd)
out=${ATH_CI_OUT:-$top/build-ci}
jobs=${ATH_CI_JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}
step=${1:-}
prefix=${ATH_PREFIX_PATH:-}
asan_prefix=${ATH_ASAN_PREFIX:-/opt/dannan/asan;/opt/dagda/asan}
tsan_prefix=${ATH_TSAN_PREFIX:-/opt/dannan/tsan;/opt/dagda/tsan}

# Warnings are errors in every build but the sanitizers': instrumented, g++ warns inside libstdc++
# and Asio, not in Ath. The release and clang steps hold the warning gate.
configure() {
  dir="$1"
  shift
  cmake -S "$top" -B "$out/$dir" -G Ninja -DATH_BUILD_TESTING=ON -DATH_WARNINGS_AS_ERRORS=ON \
    -DCMAKE_PREFIX_PATH="$prefix" "$@"
  cmake --build "$out/$dir" -j "$jobs"
}

# Fails unless the libdannan and libdagda under the sanitizer prefix call the runtime: a gate that
# links an uninstrumented library checks only Ath.
instrumented() {
  for name in libdannan libdagda; do
    library=$(echo "$prefix" | tr ';' '\n' | while read -r dir; do
      [ -d "$dir" ] && find "$dir" -name "$name.so.*" -type f
    done | head -n 1)
    [ -n "$library" ] || { echo "no $name under $prefix"; return 1; }
    count=$(nm -D --undefined-only "$library" | grep -c "$1" || true)
    echo "$library: $count $1 symbols"
    [ "$count" -gt 0 ]
  done
}

case "$step" in
  check)
    cd "$top"
    missing=0
    for f in $(git ls-files --cached --others --exclude-standard '*.h' '*.cpp' '*.h.in'); do
      if ! head -3 "$f" | grep -qx '// Ath - The Distributed Filesystem'; then
        echo "no header block: $f"
        missing=1
      fi
    done
    [ "$missing" = 0 ]
    # Debian's clang-format-19 package alone installs no unversioned name.
    format=$(command -v clang-format || command -v clang-format-19) || { echo "no clang-format"; exit 1; }
    git ls-files --cached --others --exclude-standard '*.h' '*.cpp' | xargs "$format" --dry-run -Werror
    ;;
  release)
    configure release -DCMAKE_BUILD_TYPE=Release
    "$out/release/ath_tests"
    ;;
  signed-char)
    # arm64's char is unsigned; this finds a char compared with or ordered against a byte, which
    # only goes wrong where char is signed. Ath alone is built so; the packages are as installed.
    configure signed-char -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS=-fsigned-char
    "$out/signed-char/ath_tests"
    ;;
  clang)
    CXX=clang++ configure clang -DCMAKE_BUILD_TYPE=Release
    "$out/clang/ath_tests"
    ;;
  asan)
    # Ath instrumented, linked to Dannan's and Dagda's ASan packages; the check proves they are
    # instrumented before the suite runs.
    prefix=$asan_prefix
    configure asan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DATH_WARNINGS_AS_ERRORS=OFF -DDANNAN_SANITIZE=address
    instrumented __asan_
    ASAN_OPTIONS=detect_stack_use_after_return=1 UBSAN_OPTIONS=print_stacktrace=1 "$out/asan/ath_tests"
    ;;
  tsan)
    prefix=$tsan_prefix
    configure tsan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DATH_WARNINGS_AS_ERRORS=OFF -DDANNAN_SANITIZE=thread
    instrumented __tsan_
    suppressions=$(cat "$out/tsan/tsan-suppressions.path")
    TSAN_OPTIONS="halt_on_error=1 second_deadlock_stack=1 suppressions=$suppressions" "$out/tsan/ath_tests"
    ;;
  coverage)
    configure coverage -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_FLAGS=--coverage -DCMAKE_EXE_LINKER_FLAGS=--coverage -DCMAKE_SHARED_LINKER_FLAGS=--coverage
    find "$out/coverage" -name '*.gcda' -delete
    (cd "$out/coverage" && ./ath_tests)
    ignore=inconsistent,inconsistent,mismatch,negative,unused
    lcov --quiet --capture --directory "$out/coverage" --ignore-errors "$ignore" --output-file "$out/all.info"
    lcov --quiet --extract "$out/all.info" "$top/ath/*" --ignore-errors "$ignore" --output-file "$out/library.info"
    lcov --quiet --remove "$out/library.info" "$top/ath/test/*" --ignore-errors "$ignore" --output-file "$out/coverage.info"
    rm "$out/all.info" "$out/library.info"
    lcov --summary "$out/coverage.info" --ignore-errors "$ignore"
    ;;
  fuzz)
    targets=$(sed -n 's/^set(ATH_FUZZ_TARGETS \(.*\))/\1/p' "$top/CMakeLists.txt")
    if [ -z "$(echo "$targets" | tr -d ' ')" ]; then
      echo "no fuzz targets yet"
      exit 0
    fi
    prefix=$asan_prefix
    CXX=clang++ configure fuzz -DCMAKE_BUILD_TYPE=RelWithDebInfo -DATH_BUILD_TESTING=OFF -DATH_BUILD_FUZZING=ON \
      -DATH_WARNINGS_AS_ERRORS=OFF -DDANNAN_SANITIZE=address
    mkdir -p "$out/fuzz/findings"
    # The targets side by side, one process each and at most $jobs at once: libFuzzer's -fork mode
    # leaks in its own driver, which would hide a leak in Ath's code.
    pids=""
    running=0
    failed=0
    for target in $targets; do
      mkdir -p "$out/fuzz/corpus/$target"
      "$out/fuzz/ath_fuzz_$target" -max_total_time="${ATH_FUZZ_SECONDS:-60}" -max_len=65536 -timeout=10 \
        -artifact_prefix="$out/fuzz/findings/$target-" "$out/fuzz/corpus/$target" > "$out/fuzz/$target.log" 2>&1 &
      pids="$pids $!"
      running=$((running + 1))
      if [ "$running" -ge "$jobs" ]; then
        for pid in $pids; do
          wait "$pid" || failed=1
        done
        pids=""
        running=0
      fi
    done
    for pid in $pids; do
      wait "$pid" || failed=1
    done
    for target in $targets; do
      echo "== $target"
      tail -n 3 "$out/fuzz/$target.log"
    done
    if [ "$failed" != 0 ]; then
      grep -h -A 30 '^==[0-9]*==ERROR\|deadly signal\|uncaught exception' "$out"/fuzz/*.log || true
      exit 1
    fi
    ;;
  *)
    echo "usage: tools/ci.sh check|release|signed-char|clang|asan|tsan|coverage|fuzz" >&2
    exit 2
    ;;
esac
