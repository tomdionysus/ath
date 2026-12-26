#
# Ath - The Distributed Filesystem
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

# Public headers are ath/include/ath/*.h, included as "ath/x.h"; everything else is included from
# the repository root as "ath/<subsystem>/x.h".

# libath: the filesystem as a library, linked into athd, the tools and the tests. Static for now; it
# gains an install and export target (find_package(ath), ath::ath) with its public interface
# (TODO/ACTIVE.md, step 3).
add_library(ath STATIC
  adapters/agreed_lock_registers.cpp
  adapters/agreed_prefix_claim.cpp
  adapters/client_door.cpp
  adapters/client_tls.cpp
  adapters/engine_capabilities.cpp
  adapters/head_fence.cpp
  adapters/making_marks.cpp
  adapters/message_stream.cpp
  adapters/object_piece_store.cpp
  adapters/served_volumes.cpp
  adapters/sha256_hash.cpp
  adapters/space_founder.cpp
  adapters/stored_lock_names.cpp
  adapters/stream_connection.cpp
  client/capabilities.cpp
  client/capability.cpp
  client/frames.cpp
  client/handles.cpp
  client/hello.cpp
  client/message.cpp
  client/open_sessions.cpp
  client/remote_locks.cpp
  client/remote_metadata.cpp
  client/remote_pieces.cpp
  client/remote_session.cpp
  client/remote_volume.cpp
  client/requests.cpp
  client/session.cpp
  data/extent_map.cpp
  fs/filesystem.cpp
  fs/write_buffer.cpp
  lock/collector.cpp
  lock/register_form.cpp
  lock/register_locks.cpp
  lock/walk.cpp
  lock/table.cpp
  merged/claim_form.cpp
  merged/edit.cpp
  merged/engine.cpp
  merged/format.cpp
  merged/joining.cpp
  merged/merge.cpp
  merged/mutation.cpp
  merged/ranges.cpp
  merged/space_heads.cpp
  merged/usage.cpp
  merged/usage_counts.cpp
  meta/acl.cpp
  meta/namespace.cpp
  meta/rules.cpp
  mount/errno.cpp
  mount/mount.cpp
  mount/mount_table.cpp
  node/create.cpp
  node/end.cpp
  node/making.cpp
  node/metadata_room.cpp
  node/settings.cpp
  node/space.cpp
  version.cpp
  volume/choose.cpp
)
target_include_directories(ath
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/generated>
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}>
)
target_link_libraries(ath
  PUBLIC dannan::dannan dagda::dagda OpenSSL::SSL OpenSSL::Crypto Threads::Threads
  PRIVATE ath_warnings
)
# The FUSE adapter: libfuse 3 on Linux. macFUSE is a later item; elsewhere libath builds without it.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(FUSE3 REQUIRED IMPORTED_TARGET fuse3>=3.17)
  target_sources(ath PRIVATE adapters/fuse_session.cpp)
  target_link_libraries(ath PRIVATE PkgConfig::FUSE3)
endif()
