#
# Ath - The Distributed Filesystem
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

add_executable(ath_tests
  adapters_agreed_lock_registers_test.cpp
  adapters_agreed_prefix_claim_test.cpp
  adapters_client_door_test.cpp
  adapters_client_tls_test.cpp
  adapters_making_marks_test.cpp
  adapters_message_stream_test.cpp
  adapters_object_piece_store_test.cpp
  adapters_served_volumes_test.cpp
  adapters_sha256_hash_test.cpp
  adapters_space_founder_test.cpp
  adapters_stored_lock_names_test.cpp
  adapters_stream_connection_test.cpp
  client_capabilities_test.cpp
  client_capability_test.cpp
  client_filesystem_test.cpp
  client_frames_test.cpp
  client_handles_test.cpp
  client_message_test.cpp
  client_open_sessions_test.cpp
  client_remote_locks_test.cpp
  client_remote_metadata_test.cpp
  client_remote_pieces_test.cpp
  client_remote_session_test.cpp
  client_remote_volume_test.cpp
  client_requests_test.cpp
  client_session_test.cpp
  data_extent_map_test.cpp
  data_fakes_test.cpp
  fs_filesystem_test.cpp
  fs_write_buffer_test.cpp
  fuzz_smoke_test.cpp
  ioc_check_test.cpp
  lock_collector_test.cpp
  lock_locks_test.cpp
  lock_table_test.cpp
  lock_walk_test.cpp
  merged_convergence_test.cpp
  merged_edit_test.cpp
  merged_engine_test.cpp
  merged_merge_test.cpp
  merged_nodes_test.cpp
  merged_ranges_test.cpp
  merged_format_test.cpp
  merged_usage_counts_test.cpp
  merged_usage_test.cpp
  meta_acl_test.cpp
  meta_fakes_test.cpp
  meta_namespace_test.cpp
  mount_mount_test.cpp
  mount_mount_table_test.cpp
  node_create_test.cpp
  node_end_test.cpp
  node_making_test.cpp
  node_metadata_room_test.cpp
  node_settings_test.cpp
  node_space_test.cpp
  packaging_unit_test.cpp
  tools_athd_test.cpp
  version_test.cpp
  volume_choose_test.cpp
)
# The fuzz targets, smoked by the suite (fuzz_smoke_test.cpp).
foreach(format ${ATH_FUZZ_TARGETS})
  target_sources(ath_tests PRIVATE ../fuzz/${format}_fuzz.cpp)
endforeach()
# The FUSE adapter, mounted for real where it is built (Linux); skipped without root and /dev/fuse.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_sources(ath_tests PRIVATE adapters_fuse_session_test.cpp)
endif()
target_link_libraries(ath_tests PRIVATE ath dannan::testing dannan::sim_checkers dagda::test_fixtures GTest::gtest_main ath_warnings)
# The process tests run the real daemon.
add_dependencies(ath_tests athd)
target_compile_definitions(ath_tests PRIVATE ATHD_BINARY="$<TARGET_FILE:athd>"
  ATH_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
  # Dannan's fixtures make their directories here, inside the build tree.
  DANNAN_TEST_TEMP_ROOT="${CMAKE_CURRENT_BINARY_DIR}/tmp")
