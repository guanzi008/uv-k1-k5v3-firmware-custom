# SPDX-License-Identifier: Apache-2.0
# Keep the V7 build authoritative; this entry point stages and verifies it.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
    message(FATAL_ERROR "K10 native requires an out-of-source build: cmake -S . -B build/k10 ...")
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_program(K10PRO_MAKE NAMES gmake make REQUIRED)
set(K10PRO_V7_SOURCE "" CACHE PATH "Existing V7 checkout at the revision pinned by prepare_v7.py")
set(K10PRO_FRONTEND "combined" CACHE STRING "K10 Pro combined radios; si4732/bk1080 are regression-only configurations")
set_property(CACHE K10PRO_FRONTEND PROPERTY STRINGS combined si4732 bk1080)
set(K10PRO_PROFILE "ft8-aprs" CACHE STRING "K10 feature profile: scope, ft8, or ft8-aprs")
set_property(CACHE K10PRO_PROFILE PROPERTY STRINGS scope ft8 ft8-aprs)
set(K10PRO_CPS_VERSION "8.01.F4P6" CACHE STRING "Explicit CPS container version; does not change the application tag")
set(K10PRO_CROSS_COMPILE "arm-none-eabi-" CACHE STRING "GNU Arm toolchain prefix, optionally an absolute path")
set(K10PRO_HOST_CC "cc" CACHE STRING "Native C compiler for host tests")
set(K10PRO_JOBS "2" CACHE STRING "Parallel jobs for the staged GNU Make build")

if(NOT K10PRO_FRONTEND MATCHES "^(combined|si4732|bk1080)$")
    message(FATAL_ERROR "K10PRO_FRONTEND must be combined, si4732, or bk1080")
endif()
if(NOT K10PRO_PROFILE MATCHES "^(scope|ft8|ft8-aprs)$")
    message(FATAL_ERROR "K10PRO_PROFILE must be scope, ft8, or ft8-aprs")
endif()
if(NOT K10PRO_JOBS MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "K10PRO_JOBS must be a positive integer")
endif()
if(NOT K10PRO_V7_SOURCE)
    message(FATAL_ERROR "Set K10PRO_V7_SOURCE to an existing checkout of guanzi008/uv-k10pro-firmware at ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f. This build never downloads sources.")
endif()
get_filename_component(K10PRO_V7_SOURCE "${K10PRO_V7_SOURCE}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")

set(_k10_runner "${CMAKE_CURRENT_SOURCE_DIR}/cmake_build.py")
execute_process(
    COMMAND "${Python3_EXECUTABLE}" -B "${_k10_runner}"
            --source "${K10PRO_V7_SOURCE}" --action check-source
    RESULT_VARIABLE _k10_source_result
    OUTPUT_VARIABLE _k10_source_output
    ERROR_VARIABLE _k10_source_error
)
if(NOT _k10_source_result EQUAL 0)
    message(FATAL_ERROR "K10 V7 source check failed:\n${_k10_source_error}${_k10_source_output}")
endif()

set(_k10_args
    --source "${K10PRO_V7_SOURCE}"
    --build-root "${CMAKE_CURRENT_BINARY_DIR}"
    --frontend "${K10PRO_FRONTEND}"
    --profile "${K10PRO_PROFILE}"
    --cps-version "${K10PRO_CPS_VERSION}"
    --make "${K10PRO_MAKE}"
    --host-cc "${K10PRO_HOST_CC}"
    --cross-compile "${K10PRO_CROSS_COMPILE}"
    --jobs "${K10PRO_JOBS}"
)
# These are deliberately always-run targets. The runner hashes the local
# integration inputs on every invocation, so edits create a fresh stage and
# cannot silently reuse an earlier patched V7 checkout.
add_custom_target(k10pro_stage
    COMMAND "${Python3_EXECUTABLE}" -B "${_k10_runner}" ${_k10_args} --action stage
    COMMENT "Staging the pinned K10 V7 source with current native changes"
    USES_TERMINAL VERBATIM
)
add_custom_target(k10pro_host_tests
    COMMAND "${Python3_EXECUTABLE}" -B "${_k10_runner}" ${_k10_args} --action host-test
    COMMENT "Running K10 native tests with the host C compiler"
    USES_TERMINAL VERBATIM
)
add_custom_target(k10pro_firmware ALL
    COMMAND "${Python3_EXECUTABLE}" -B "${_k10_runner}" ${_k10_args} --action firmware
    COMMENT "Building and verifying K10 application RAW/ELF (no CPS package)"
    USES_TERMINAL VERBATIM
)
add_custom_target(k10pro_cps
    COMMAND "${Python3_EXECUTABLE}" -B "${_k10_runner}" ${_k10_args} --action cps
    COMMENT "Building verified K10 firmware and explicitly packaging the CPS container"
    USES_TERMINAL VERBATIM
)
message(STATUS "K10 native: ${K10PRO_FRONTEND}, profile ${K10PRO_PROFILE}")
message(STATUS "Host-only targets: k10pro_stage, k10pro_host_tests (no Arm compiler needed)")
message(STATUS "RAW/ELF output after verification: ${CMAKE_CURRENT_BINARY_DIR}/artifacts/${K10PRO_FRONTEND}-${K10PRO_PROFILE}")
message(STATUS "Explicit CPS target: k10pro_cps (container ${K10PRO_CPS_VERSION}; application tag unchanged)")
