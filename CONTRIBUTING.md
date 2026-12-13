# Contributing to Ath

## Read first

`TODO/ACTIVE.md` is the plan, `TODO/COMPLETED.md` is the record and `TODO/2026-12-06-design.md` is the design. Ath
is a distributed POSIX filesystem, a hosted system on a stack with one set of conventions: Dannan the network layer
(`../dannan`) and Dagda the store (`../dagda`). Hosted systems use Dannan as their network layer and Dagda for what
they persist, and no code is duplicated between the projects.

`../dannan/CONTRIBUTING.md` is the reference text for the conventions the projects share. This file follows it in
everything but the project's name, its "Read first", and how it is built and tested.

The four laws and five disciplines (`docs/principles-and-laws.md`, stated for a filesystem, with the numbers every
project in the stack cites them by) govern every change here, cited by number.

## Branches

- `main` is the last stable state, reached only by merging `develop`.
- `develop` is where work happens.
- Work that needs isolation branches off `develop` as `feature/<short-name>` and merges back into `develop`.

## Tags and releases

- Tags are exactly `x.y.z` semver: annotated, no `v` prefix, no suffix, cut from `main`.
- The tag, the CMake `project(... VERSION ...)` and `athd --version` are the same number.

## Commits

- Subjects are short imperative prose, under 72 characters. No emoji, no ticket prefixes.
- Keep unrelated changes in separate commits. A commit that moves files does not change their content.
- A commit message ends with its last line of prose. No tool attribution trailers.

## Building and testing

Ath links its dependencies as installed packages and never builds their sources: from the stack's apt repository,
`dannan-boost1.92-dev`, `libdannan-dev` and `libdagda-dev` at the versions `CMakeLists.txt` pins (or a sibling's
install prefix, named with `-DCMAKE_PREFIX_PATH`), and from Debian the rest `tools/ci.sh` lists. Then:

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DATH_BUILD_TESTING=ON -DATH_WARNINGS_AS_ERRORS=ON
cmake --build build
build/ath_tests
```

The sanitizer and fuzz steps link Dannan's and Dagda's instrumented builds: the `libdannan-asan-dev`,
`libdagda-asan-dev`, `libdannan-tsan-dev` and `libdagda-tsan-dev` packages, under `/opt/dannan/asan`,
`/opt/dagda/asan`, `/opt/dannan/tsan` and `/opt/dagda/tsan` (or a source build of the pinned tag installed there
with the project's own sanitizer option); `ATH_ASAN_PREFIX` and `ATH_TSAN_PREFIX` override the prefixes.
`tools/ci.sh` runs each CI step (`check`, `release`, `signed-char`, `clang`, `asan`, `tsan`, `coverage`, `fuzz`) as CI runs it;
a branch's gate is `check`, `release` and `signed-char` on a build node.

- Tests come from the operation tables, the format specifications, the invariants and the laws, never from the
  current behaviour. A test is never deleted; a count that drops is a finding.
- Every parser of bytes from outside the process has a fuzz target in `ath/fuzz/`.
- `ath/test/ioc_check_test.cpp` holds the inversion-of-control rule: only the composition roots and the adapters
  name a clock, a thread, a socket, the environment, randomness, a file write, FUSE or Dannan's `Context`.

## Style

`.clang-format` (Google base, 160 columns), `snake_case` functions and files, `PascalCase` types, `_`-prefixed
private members, namespaces `ath::<subsystem>`, `#pragma once`, the header block on every source. Ath names no
cryptographic algorithm but the piece id, the plain SHA-256 of a piece's bytes: everything goes through Dannan's
crypto ports, and no RSA is used anywhere Ath runs or
serves.
