#!/bin/sh
#
# Ath - The Distributed Filesystem
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#
# One CI step on Debian 13, as the nodes have it, in GitHub's runner, a local container or a build
# node; .github/workflows/ci.yml runs each as its own job.
#
#   tools/ci.sh boost      the stack's Boost, by the pinned Dannan's own step (every build needs it)
#   tools/ci.sh check      the header block on every source, and clang-format (committed or not)
#   tools/ci.sh release    g++ release build, warnings as errors, and the tests
#   tools/ci.sh clang      the same with clang++ (and -Wthread-safety)
#   tools/ci.sh asan       AddressSanitizer and UndefinedBehaviorSanitizer
#   tools/ci.sh tsan       ThreadSanitizer
#   tools/ci.sh coverage   a coverage build's tests; lcov report build-ci/coverage.info
#   tools/ci.sh fuzz       each libFuzzer target (ath/fuzz/) from its seeds, under ASan and UBSan,
#                          ATH_FUZZ_SECONDS each (default 60); a finding lands in build-ci/fuzz/findings/
#
# Builds go under build-ci/ (ATH_CI_OUT to move it), one job per CPU (ATH_CI_JOBS to set it: no more
# than the cores claimed on a shared build node). Dannan and Dagda are fetched at their pinned tags
# from the sibling checkouts when there are any, else from their public repositories
# (ATH_DANNAN_REPOSITORY and ATH_DAGDA_REPOSITORY to name others). Needs g++ cmake ninja-build
# libssl-dev zlib1g-dev libyaml-cpp-dev libgtest-dev openssl, the stack's Boost
# (dannan-boost1.92-dev), and for its step clang, clang-format or lcov.

set -eu

top=$(cd "$(dirname "$0")/.." && pwd)
out=${ATH_CI_OUT:-$top/build-ci}
jobs=${ATH_CI_JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}
step=${1:-}
if [ -z "${ATH_DANNAN_REPOSITORY:-}" ]; then
  if [ -d "$top/../dannan/.git" ]; then
    ATH_DANNAN_REPOSITORY=$top/../dannan
  else
    ATH_DANNAN_REPOSITORY=https://github.com/tomdionysus/dannan.git
  fi
fi
if [ -z "${ATH_DAGDA_REPOSITORY:-}" ]; then
  if [ -d "$top/../dagda/.git" ]; then
    ATH_DAGDA_REPOSITORY=$top/../dagda
  else
    ATH_DAGDA_REPOSITORY=https://github.com/tomdionysus/dagda.git
  fi
fi

# Warnings are errors in every build but the sanitizers': instrumented, g++ warns inside libstdc++
# and Asio, not in Ath. The release and clang steps hold the warning gate.
configure() {
  dir="$1"
  shift
  cmake -S "$top" -B "$out/$dir" -G Ninja -DATH_BUILD_TESTING=ON -DATH_WARNINGS_AS_ERRORS=ON \
    -DATH_DANNAN_REPOSITORY="$ATH_DANNAN_REPOSITORY" -DATH_DAGDA_REPOSITORY="$ATH_DAGDA_REPOSITORY" "$@"
  cmake --build "$out/$dir" -j "$jobs"
}

# Fails unless the sanitizer build's libdannan and libdagda call the runtime: a gate that links an
# uninstrumented library checks only Ath.
instrumented() {
  for name in libdannan libdagda; do
    library=$(find "$out/$1" -name "$name.so.*" -type f | head -n 1)
    count=$(nm -D --undefined-only "$library" | grep -c "$2" || true)
    echo "$library: $count $2 symbols"
    [ "$count" -gt 0 ]
  done
}

case "$step" in
  boost)
    # The stack's Boost, the version the pinned Dannan pins, by Dannan's own step at that tag:
    # installed unless it is already (dannan-boost<major.minor>-dev, under /opt/dannan; root or sudo).
    tag=$(sed -n 's/^set(ATH_DANNAN_TAG "\(.*\)")/\1/p' "$top/CMakeLists.txt")
    rm -rf "$out/dannan-src"
    mkdir -p "$out"
    git clone --quiet --depth 1 --branch "$tag" "$ATH_DANNAN_REPOSITORY" "$out/dannan-src"
    "$out/dannan-src/tools/ci.sh" boost
    ;;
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
    git ls-files --cached --others --exclude-standard '*.h' '*.cpp' | xargs clang-format --dry-run -Werror
    ;;
  release)
    configure release -DCMAKE_BUILD_TYPE=Release
    "$out/release/ath_tests"
    ;;
  clang)
    CXX=clang++ configure clang -DCMAKE_BUILD_TYPE=Release
    "$out/clang/ath_tests"
    ;;
  asan)
    # DANNAN_SANITIZE instruments Ath, Dannan and Dagda alike; the check proves it before the suite
    # runs.
    configure asan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DATH_WARNINGS_AS_ERRORS=OFF -DDANNAN_SANITIZE=address
    instrumented asan __asan_
    ASAN_OPTIONS=detect_stack_use_after_return=1 UBSAN_OPTIONS=print_stacktrace=1 "$out/asan/ath_tests"
    ;;
  tsan)
    configure tsan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DATH_WARNINGS_AS_ERRORS=OFF -DDANNAN_SANITIZE=thread
    instrumented tsan __tsan_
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
    echo "usage: tools/ci.sh boost|check|release|clang|asan|tsan|coverage|fuzz" >&2
    exit 2
    ;;
esac
