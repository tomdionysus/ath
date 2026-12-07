# Ath - Completed

The record, newest first, with the gate counts.

## Step 3a: the data layer (2026-12-07)

- `ath/data/ports.h`: the `Hash` port (the shape of Dannan 0.15.0's `crypto::Hash`) and the `PieceStore` port;
  `PieceRef` (the SHA-256 name, the opaque object id, the size).
- `ath/data/extent_map.{h,cpp}`: the extent map (design 4.9, decision 13), with holes, joining, punch, truncate,
  SEEK_DATA and SEEK_HOLE, a bound of 4096 extents, and stored form version 1, which refuses what a write could not
  have made.
- `ath/adapters/sha256_hash`: the real hash, over Dannan's `identity::sha256`. Fakes in `ath/test/fakes/`.
- The first fuzz target, `extent_map` (a taken form is canonical), with `ath/fuzz/` building `ath_fuzz_<target>` and
  the suite smoking every target.
- Gate: `check` passed and `release` 34 of 34 on a build node.

## Linking the stack as packages (2026-12-07)

- CMake finds Dannan (0.14) and Dagda (0.7.1, exact) with `find_package`; FetchContent and the `boost` step are gone.
- `tools/ci.sh` takes `ATH_PREFIX_PATH`, and the sanitizer prefixes for asan, tsan and fuzz.
- The GitHub workflows install `dannan-boost1.92-dev`, `libdannan-dev` 0.14.1 and `libdagda-dev` 0.7.1 from the
  tomcully.com repository; the ASan and TSan jobs wait for sanitized packages.
- Gate: `release` 7 of 7 on a build node, against the packages unpacked to a private prefix.

## Step 2: the operation tables (2026-12-07)

- `docs/operations.md`: the common rules, POSIX's table for the agreed engine and the merged engine's own (M.1 to
  M.20 with lettered additions), each rule with an identifier for tests to cite. Part 3 reviewed by the Macha session
  against Macha's code; decisions 16 to 22. No gate: documents only.

## Step 2, part: Macha's map answered (2026-12-06)

- Macha's map of its filesystem (`docs/ath-map.md`) read; its eleven questions answered; the rulings it raised
  recorded as decisions 9 to 13 and 15. No gate: documents only.

## Step 1: the skeleton (2026-12-06)

- The standard C++20 stack skeleton, from tir-ml's: CMake with Dannan 0.14.0 and Dagda 0.7.1 fetched at their tags,
  the sanitizer switch, the warnings target; libath (`ath/`, the version only), `athd` on Dannan's node-program
  helper, serving nothing; `ath_tests` with the version, the daemon's `--version`, and the IoC check (with a FUSE
  pattern added: only the FUSE adapter names libfuse); `tools/ci.sh`; the CI, CodeQL and Dependabot workflows;
  `CLAUDE.md`, `CONTRIBUTING.md`, `docs/principles-and-laws.md` stated for a filesystem with Ath's invariants.
- Gates: `release` 7 of 7 passed; `check` passed.

## The design (2026-12-06)

- `TODO/2026-12-06-design.md`: what Ath is, the decisions, what it stands on (checked against Dannan 0.14.0, Dagda
  0.7.1 and Macha), the architecture, moving Macha's filesystem, the order of work, proof and invariants. The
  Dannan, Dagda and Macha sessions' answers are folded in.
