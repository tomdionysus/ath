# Ath - The Distributed Filesystem

[![Release](https://img.shields.io/github/v/tag/tomdionysus/ath?sort=semver&label=release)](https://github.com/tomdionysus/ath/tags)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

Ath is a distributed, general purpose POSIX filesystem. It is a C++20 library, libath, which a
program links to connect to an Ath cluster and use a filesystem on it directly, and a daemon,
`athd`, which is a store node of a cluster, a FUSE mount of one or more filesystems on Linux and
macOS, or both. Every node is equal: there are no monitors, metadata servers or standby pairs to
place, and a cluster heals itself after a node is lost or a split is mended. It is part of the Tir
stack: it runs on [Dannan](https://github.com/tomdionysus/dannan), the network, and keeps what it stores in
[Dagda](https://github.com/tomdionysus/dagda), the store, with post-quantum cryptography
throughout.

Ath is in development: the filesystem engine, its store adapter, the mount layer and the FUSE
adapter build and test, and athd does not yet wire them into a running mount. The design is in
`TODO/2026-12-06-design.md` and the plan in `TODO/ACTIVE.md`.

## Building

See `CONTRIBUTING.md`. In short, on Debian 13 with the stack's packages installed (`dannan-boost1.92-dev`,
`libdannan-dev`, `libdagda-dev`):

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DATH_BUILD_TESTING=ON
cmake --build build
build/ath_tests
```

## Running a node

The package's `athd.service` starts once the clock is synchronised, when the time daemon's wait service is
enabled: `systemctl enable chrony-wait.service` with chrony, or `systemctl enable systemd-time-wait-sync.service`
with systemd-timesyncd. The package does not enable either; without one, athd starts anyway and the store's clock
checks guard it.

## Project map

[`LLMS.yaml`](LLMS.yaml) describes this project for people and for AI agents:
what it is, how to integrate with it, the standards it follows and where the
documentation is.

## Licence

GNU GPLv3. See `LICENSE`.
