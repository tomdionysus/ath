#
# Ath - The Distributed Filesystem
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

cmake_minimum_required(VERSION 3.24)

# The tag, this number and `athd --version` are the same.
project(ath VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Executables at the top of the build tree: ./build/ath_tests, ./build/athd.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(ATH_BUILD_TESTING "Build ath_tests (GoogleTest)" OFF)
option(ATH_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(ATH_BUILD_FUZZING "Build each fuzz target as a libFuzzer binary (ath/fuzz/), with clang" OFF)
# Every parser of untrusted bytes, ath/fuzz/<format>_fuzz.cpp: smoked by ath_tests, and each its own
# binary with ATH_BUILD_FUZZING. None yet.
set(ATH_FUZZ_TARGETS )
find_package(OpenSSL 3 REQUIRED COMPONENTS Crypto SSL)
find_package(Threads REQUIRED)
include(GNUInstallDirs)

# Dannan's one sanitizer switch, honoured by name for Ath's own targets: `address` (ASan with UBSan)
# or `thread` (TSan). Dannan and Dagda must then be their instrumented packages, found through
# CMAKE_PREFIX_PATH (tools/ci.sh names the prefix).
set(DANNAN_SANITIZE "" CACHE STRING "Sanitizer for every target: empty, address or thread")
if(DANNAN_SANITIZE STREQUAL "address")
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
elseif(DANNAN_SANITIZE STREQUAL "thread")
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
elseif(NOT DANNAN_SANITIZE STREQUAL "")
  message(FATAL_ERROR "DANNAN_SANITIZE is address, thread or empty, not '${DANNAN_SANITIZE}'")
endif()

# Dannan, the network layer, and Dagda, the store: linked as their installed packages, never their
# sources (libdannan-dev and libdagda-dev from the stack's apt repository, or a sibling's install
# prefix in development). Dannan is found by minor, at least the pinned patch (its SameMinorVersion);
# Dagda's package matches its release exactly. Dannan moves to 0.15.0 for the crypto ports, atomic
# commit and several nodes in one process once it is packaged.
set(ATH_DANNAN_VERSION "0.14.0")
set(ATH_DAGDA_VERSION "0.7.1")
find_package(dannan ${ATH_DANNAN_VERSION} CONFIG REQUIRED)
find_package(dagda ${ATH_DAGDA_VERSION} EXACT CONFIG REQUIRED)

# Every TSan run passes the stack's one list of suppressions, which Dannan's package names;
# tools/ci.sh reads its path here.
if(DEFINED DANNAN_TSAN_SUPPRESSIONS)
  file(WRITE "${PROJECT_BINARY_DIR}/tsan-suppressions.path" "${DANNAN_TSAN_SUPPRESSIONS}")
endif()

# Only Ath's own code is instrumented for libFuzzer's coverage. The fuzz step builds with
# DANNAN_SANITIZE=address, against Dannan's and Dagda's ASan packages.
if(ATH_BUILD_FUZZING)
  add_compile_options(-fsanitize=fuzzer-no-link)
endif()

add_library(ath_warnings INTERFACE)
target_compile_options(ath_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  # The lock annotations are checked, not decorative.
  target_compile_options(ath_warnings INTERFACE -Wthread-safety)
endif()
if(ATH_WARNINGS_AS_ERRORS)
  target_compile_options(ath_warnings INTERFACE -Werror)
endif()

configure_file(ath/include/ath/version.h.in ${PROJECT_BINARY_DIR}/generated/ath/version.h @ONLY)

add_subdirectory(ath)
add_subdirectory(tools)

if(ATH_BUILD_TESTING)
  find_package(GTest 1.14 CONFIG REQUIRED)
  add_subdirectory(ath/test)
endif()

if(ATH_BUILD_FUZZING)
  if(NOT ATH_FUZZ_TARGETS)
    message(FATAL_ERROR "ATH_BUILD_FUZZING: there are no fuzz targets yet")
  endif()
  add_subdirectory(ath/fuzz)
endif()
