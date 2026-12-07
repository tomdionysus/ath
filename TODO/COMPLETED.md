# Ath - Completed

The record, newest first, with the gate counts.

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
