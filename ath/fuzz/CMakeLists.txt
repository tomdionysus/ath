#
# Ath - The Distributed Filesystem
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

# Each fuzz target as its own binary, ath_fuzz_<target>: a libFuzzer fuzzer where the compiler has
# libFuzzer, otherwise a replay driver over files. The harness is dannan::testing's; ath_tests
# smokes every target on each gate.
include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_FLAGS "-fsanitize=fuzzer")
check_cxx_source_compiles("#include <cstddef>
#include <cstdint>
extern \"C\" int LLVMFuzzerTestOneInput(const uint8_t*, size_t) { return 0; }" ATH_HAVE_LIBFUZZER)
unset(CMAKE_REQUIRED_FLAGS)
foreach(target ${ATH_FUZZ_TARGETS})
  add_executable(ath_fuzz_${target} ${target}_fuzz.cpp driver.cpp)
  set_target_properties(ath_fuzz_${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/fuzz)
  target_link_libraries(ath_fuzz_${target} PRIVATE ath dannan::testing ath_warnings)
  if(ATH_HAVE_LIBFUZZER)
    target_compile_definitions(ath_fuzz_${target} PRIVATE ATH_LIBFUZZER)
    target_compile_options(ath_fuzz_${target} PRIVATE -fsanitize=fuzzer)
    target_link_options(ath_fuzz_${target} PRIVATE -fsanitize=fuzzer)
  endif()
endforeach()
