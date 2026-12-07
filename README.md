# Ath - The Distributed Filesystem

[![CI](https://github.com/tomdionysus/ath/actions/workflows/ci.yml/badge.svg)](https://github.com/tomdionysus/ath/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/tag/tomdionysus/ath?sort=semver&label=release)](https://github.com/tomdionysus/ath/tags)
[![codecov](https://codecov.io/gh/tomdionysus/ath/graph/badge.svg)](https://codecov.io/gh/tomdionysus/ath)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

Ath is a distributed, general purpose POSIX filesystem. It is a C++20 library, libath, which a
program links to connect to an Ath cluster and use a filesystem on it directly, and a daemon,
`athd`, which is a store node of a cluster, a FUSE mount of one or more filesystems on Linux and
macOS, or both. Every node is equal: there are no monitors, metadata servers or standby pairs to
place, and a cluster heals itself after a node is lost or a split is mended. It runs on
[Dannan](https://github.com/tomdionysus/dannan), the network, and keeps what it stores in
[Dagda](https://github.com/tomdionysus/dagda), the store, with post-quantum cryptography
throughout.

Ath is at its start: the skeleton builds and tests, and serves nothing yet. The design is in
`TODO/2026-12-06-design.md` and the plan in `TODO/ACTIVE.md`.

## Building

See `CONTRIBUTING.md`. In short, on Debian 13 with the stack's packages installed (`dannan-boost1.92-dev`,
`libdannan-dev`, `libdagda-dev`):

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DATH_BUILD_TESTING=ON
cmake --build build
build/ath_tests
```

## Licence

GNU GPLv3. See `LICENSE`.
