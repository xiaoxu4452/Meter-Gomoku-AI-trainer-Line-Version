cmake_minimum_required(VERSION 3.21)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" MOMOKU_VERSION)
string(STRIP "${MOMOKU_VERSION}" MOMOKU_VERSION)
if(NOT MOMOKU_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR "VERSION must use MAJOR.MINOR.PATCH format, got '${MOMOKU_VERSION}'")
endif()

# Force English output to avoid encoding issues
if(WIN32)
    set(ENV{LANG} "en_US.UTF-8")
    set(ENV{LC_ALL} "en_US.UTF-8")
endif()

project(momoku VERSION "${MOMOKU_VERSION}" LANGUAGES CXX)

if(WIN32 AND CMAKE_SIZEOF_VOID_P LESS 8)
    message(FATAL_ERROR "Windows builds require a 64-bit toolchain target.")
endif()

include(CTest)
include(CheckIPOSupported)
include(cmake/NNUEArchitectures.cmake)

# Generate compile_commands.json for IDE IntelliSense
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The normal release uses SSE4.1 NNUE kernels. Local benchmarks may opt into the host
# ISA and/or interprocedural optimization through dedicated CMake presets; do
# not make an executable that happens to run on the developer's CPU the
# default distributable artifact.
option(MOMOKU_ENABLE_NATIVE "Optimize generated code for the build machine" OFF)
option(MOMOKU_ENABLE_IPO "Enable interprocedural optimization for Release" OFF)
option(MOMOKU_ENABLE_SANITIZERS "Enable ASan + UBSan on GCC/Clang" OFF)
option(MOMOKU_ENABLE_TSAN "Enable ThreadSanitizer on GCC/Clang" OFF)
set(MOMOKU_BUILD_LABEL "portable" CACHE STRING "Short label embedded in benchmark output")

if(MOMOKU_ENABLE_SANITIZERS AND MOMOKU_ENABLE_TSAN)
    message(FATAL_ERROR "MOMOKU_ENABLE_SANITIZERS and MOMOKU_ENABLE_TSAN cannot be enabled together")
endif()

find_package(Threads REQUIRED)

if(MOMOKU_ENABLE_IPO)
    check_ipo_supported(RESULT MOMOKU_IPO_SUPPORTED OUTPUT MOMOKU_IPO_ERROR LANGUAGES CXX)
    if(NOT MOMOKU_IPO_SUPPORTED)
        message(FATAL_ERROR "MOMOKU_ENABLE_IPO was requested but is unsupported: ${MOMOKU_IPO_ERROR}")
    endif()
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

# ---- Core engine library ----
add_library(momoku_core STATIC)

target_sources(momoku_core PRIVATE
    src/db/database.cpp
    src/db/db_search.cpp
    src/engine.cpp
    src/eval.cpp
    src/misc.cpp
    src/move.cpp
    src/position.cpp
    src/rules/renju.cpp
    src/search.cpp
    src/threads.cpp
    src/time_management.cpp
    src/tt.cpp
)

target_include_directories(momoku_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(momoku_core PRIVATE
    NOMINMAX
)
target_compile_definitions(momoku_core PUBLIC
    "MOMOKU_BUILD_LABEL=\"${MOMOKU_BUILD_LABEL}\""
)

if(MOMOKU_ENABLE_NATIVE)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(momoku_core PRIVATE -march=native)
    else()
        message(WARNING "MOMOKU_ENABLE_NATIVE is not implemented for ${CMAKE_CXX_COMPILER_ID}")
    endif()
endif()

target_link_libraries(momoku_core PUBLIC Threads::Threads)

if(MOMOKU_ENABLE_SANITIZERS)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(momoku_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(momoku_core PUBLIC -fsanitize=address,undefined)
    else()
        message(WARNING "MOMOKU_ENABLE_SANITIZERS is only implemented for GCC/Clang")
    endif()
elseif(MOMOKU_ENABLE_TSAN)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(momoku_core PUBLIC -fsanitize=thread -fno-omit-frame-pointer)
        target_link_options(momoku_core PUBLIC -fsanitize=thread)
    else()
        message(WARNING "MOMOKU_ENABLE_TSAN is only implemented for GCC/Clang")
    endif()
endif()

# Core uses Windows APIs (VirtualAlloc, etc.)
if (WIN32)
    target_link_libraries(momoku_core PUBLIC
        kernel32
    )
endif()

# Legacy GBK/CP936 YXDB comment transcoding uses iconv on non-Windows native targets
# (built into glibc on Linux, separate libiconv on macOS/BSD).
if(NOT WIN32 AND NOT EMSCRIPTEN)
    find_package(Iconv REQUIRED)
    target_link_libraries(momoku_core PRIVATE Iconv::Iconv)
endif()

# ---- UCI-like Gomoku protocol engine ----
if(NOT EMSCRIPTEN)
    add_executable(momoku
        src/protocol/uci.cpp
        src/protocol/piskvork.cpp
        src/protocol/cli_main.cpp
    )
    target_link_libraries(momoku PRIVATE momoku_core)
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/engine-path-$<CONFIG>.txt" CONTENT "$<TARGET_FILE:momoku>\n")
endif()

if(BUILD_TESTING AND NOT EMSCRIPTEN)
    add_executable(momoku_position_tests
        tests/position_tests.cpp
    )
    target_link_libraries(momoku_position_tests PRIVATE momoku_core)
    target_compile_definitions(momoku_position_tests PRIVATE MOMOKU_TESTING)
    add_test(NAME momoku.position COMMAND momoku_position_tests)

    add_executable(momoku_search_tests
        tests/search_tests.cpp
    )
    target_link_libraries(momoku_search_tests PRIVATE momoku_core)
    add_test(NAME momoku.search COMMAND momoku_search_tests)

    add_executable(momoku_database_tests
        tests/database_tests.cpp
    )
    target_link_libraries(momoku_database_tests PRIVATE momoku_core lz4)
    target_compile_definitions(momoku_database_tests PRIVATE MOMOKU_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME momoku.database COMMAND momoku_database_tests)
endif()

option(MOMOKU_BUILD_BENCH "Build the local performance benchmark" OFF)
if(MOMOKU_BUILD_BENCH AND NOT EMSCRIPTEN)
    add_executable(momoku_bench
        bench/bench.cpp
    )
    target_link_libraries(momoku_bench PRIVATE momoku_core)
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/bench-path-$<CONFIG>.txt" CONTENT "$<TARGET_FILE:momoku_bench>\n")
endif()

# Keep ISA-specific inference kernels in their own compilation target.
set(MOMOKU_NNUE_STATIC_LINK ON CACHE INTERNAL "NNUE is linked into every executable")
enable_language(C)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(MOMOKU_NNUE_ISA "native" CACHE STRING "NNUE architecture: native or an explicit CPU target")
set(MOMOKU_ALL_NNUE_ISAS ${MOMOKU_NNUE_ARCHITECTURES} ${MOMOKU_NNUE_PORTABLE_ARCHITECTURES})
set_property(CACHE MOMOKU_NNUE_ISA PROPERTY STRINGS native ${MOMOKU_ALL_NNUE_ISAS})
if(EMSCRIPTEN)
    if(MOMOKU_NNUE_ISA STREQUAL "native")
        set(selected_isa "WASM_SIMD")
    elseif(MOMOKU_NNUE_ISA MATCHES "^(WASM_SIMD|WASM_SIMD_RELAXED|SCALAR)$")
        set(selected_isa "${MOMOKU_NNUE_ISA}")
    else()
        message(FATAL_ERROR
            "Unsupported Emscripten MOMOKU_NNUE_ISA: ${MOMOKU_NNUE_ISA} "
            "(use WASM_SIMD, WASM_SIMD_RELAXED, or SCALAR)")
    endif()
elseif(MOMOKU_NNUE_ISA STREQUAL "native")
    momoku_native_isa(selected_isa)
elseif(MOMOKU_NNUE_ISA IN_LIST MOMOKU_ALL_NNUE_ISAS)
    set(selected_isa "${MOMOKU_NNUE_ISA}")
else()
    message(FATAL_ERROR "Unsupported MOMOKU_NNUE_ISA: ${MOMOKU_NNUE_ISA}")
endif()
set(MOMOKU_NNUE_RESOLVED_ISA "${selected_isa}" CACHE INTERNAL "Actual NNUE architecture" FORCE)
momoku_isa_options("${MOMOKU_NNUE_RESOLVED_ISA}" nnue_options nnue_definitions)
momoku_isa_backend("${MOMOKU_NNUE_RESOLVED_ISA}" nnue_backend_source)
message(STATUS "NNUE architecture: ${MOMOKU_NNUE_ISA} -> ${MOMOKU_NNUE_RESOLVED_ISA} (${nnue_backend_source})")
add_subdirectory(third_party/lz4)
add_library(momoku_nnue STATIC
    src/nnue.cpp
    src/nnue/network.cpp
    src/nnue/nnue_accumulator.cpp
    src/nnue/weight_stream.cpp
    src/nnue/weights.cpp
    "${nnue_backend_source}")
target_compile_options(momoku_nnue PRIVATE ${nnue_options})
target_compile_definitions(momoku_nnue PRIVATE ${nnue_definitions})
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    # Keep float policy-head reduction bit-identical across compilers and ISAs.
    target_compile_options(momoku_nnue PRIVATE -ffp-contract=off)
endif()

target_link_libraries(momoku_nnue PRIVATE lz4 Threads::Threads)
if(MOMOKU_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(momoku_nnue PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(momoku_nnue PRIVATE -fsanitize=address,undefined)
elseif(MOMOKU_ENABLE_TSAN AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(momoku_nnue PRIVATE -fsanitize=thread -fno-omit-frame-pointer)
    target_link_options(momoku_nnue PRIVATE -fsanitize=thread)
endif()
target_link_libraries(momoku_core PUBLIC momoku_nnue PRIVATE lz4)

if(EMSCRIPTEN)
    include(cmake/WasmTarget.cmake)
endif()

set(MOMOKU_NNUE_TEST_WEIGHT "$ENV{MOMOKU_NNUE_WEIGHT}" CACHE FILEPATH "NNUE regression fixture")
if(NOT "${MOMOKU_NNUE_TEST_WEIGHT}" STREQUAL "" AND
   (NOT EXISTS "${MOMOKU_NNUE_TEST_WEIGHT}" OR IS_DIRECTORY "${MOMOKU_NNUE_TEST_WEIGHT}"))
    message(FATAL_ERROR "MOMOKU_NNUE_TEST_WEIGHT must name an existing file: '${MOMOKU_NNUE_TEST_WEIGHT}'")
endif()
if(BUILD_TESTING AND NOT EMSCRIPTEN)
    add_test(NAME momoku.nnue.architectures
        COMMAND ${CMAKE_COMMAND} -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/nnue_architectures.cmake")
    set(nnue_simd_test_sources tests/nnue_simd_tests.cpp)
    if(NOT nnue_backend_source STREQUAL "src/nnue/backends/backend_scalar.cpp")
        list(APPEND nnue_simd_test_sources src/nnue/backends/backend_scalar.cpp)
    endif()
    add_executable(momoku_nnue_simd_tests ${nnue_simd_test_sources})
    target_include_directories(momoku_nnue_simd_tests PRIVATE src)
    target_link_libraries(momoku_nnue_simd_tests PRIVATE momoku_nnue)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(momoku_nnue_simd_tests PRIVATE -ffp-contract=off)
    endif()
    if(MOMOKU_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(momoku_nnue_simd_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(momoku_nnue_simd_tests PRIVATE -fsanitize=address,undefined)
    elseif(MOMOKU_ENABLE_TSAN AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(momoku_nnue_simd_tests PRIVATE -fsanitize=thread -fno-omit-frame-pointer)
        target_link_options(momoku_nnue_simd_tests PRIVATE -fsanitize=thread)
    endif()
    add_test(NAME momoku.nnue.simd COMMAND momoku_nnue_simd_tests)
    add_executable(momoku_weight_stream_tests tests/weight_stream_tests.cpp src/nnue/weight_stream.cpp)
    target_include_directories(momoku_weight_stream_tests PRIVATE src)
    target_link_libraries(momoku_weight_stream_tests PRIVATE lz4)
    add_test(NAME momoku.nnue.frames COMMAND momoku_weight_stream_tests)
endif()
if(BUILD_TESTING AND NOT EMSCRIPTEN AND EXISTS "${MOMOKU_NNUE_TEST_WEIGHT}")
    add_test(NAME momoku.nnue.search COMMAND momoku_search_tests "${MOMOKU_NNUE_TEST_WEIGHT}" "${MOMOKU_NNUE_RESOLVED_ISA}")
endif()
# Each build tree owns its outputs, including different compilers and native/IPO
# settings with the same NNUE ISA. Consumers use engine-path-<Config>.txt.
if(NOT EMSCRIPTEN)
    set_target_properties(momoku PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin/$<LOWER_CASE:$<CONFIG>>"
        OUTPUT_NAME_RELEASE "momok_${PROJECT_VERSION}_nnue_release"
        OUTPUT_NAME_DEBUG "momok_${PROJECT_VERSION}_nnue_debug")
endif()

if(BUILD_TESTING AND NOT EMSCRIPTEN)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        set(protocol_driver "${CMAKE_CURRENT_SOURCE_DIR}/tests/protocol_replies.py")
        set(protocol_weight_args)
        if(EXISTS "${MOMOKU_NNUE_TEST_WEIGHT}")
            list(APPEND protocol_weight_args "${MOMOKU_NNUE_TEST_WEIGHT}")
        endif()
        add_test(NAME momoku.protocol.replies COMMAND "${Python3_EXECUTABLE}"
            "${protocol_driver}" "$<TARGET_FILE:momoku>" ${protocol_weight_args})
        add_test(NAME momoku.protocol.missing_weight COMMAND "${Python3_EXECUTABLE}"
            "${protocol_driver}" "$<TARGET_FILE:momoku>" --check-missing-weight)
        if(MOMOKU_ENABLE_TSAN)
            set(protocol_test_timeout 240)
        else()
            set(protocol_test_timeout 60)
        endif()
        set_tests_properties(momoku.protocol.replies momoku.protocol.missing_weight PROPERTIES TIMEOUT ${protocol_test_timeout})
    endif()
endif()
