# SPDX-License-Identifier: GPL-3.0-only
# Self-contained WebAssembly target for Momoku (included only under Emscripten).

option(MOMOKU_WASM_PTHREADS "Enable Emscripten pthreads (SharedArrayBuffer) for WASM build" OFF)
option(MOMOKU_WASM_LTO "Enable link-time optimization (-flto) for WASM Release builds" ON)
option(MOMOKU_WASM_BUILD_SIMD_TESTS "Build Node.js cross-backend NNUE SIMD oracle test" OFF)
set(MOMOKU_WASM_OUTPUT_NAME "momoku_wasm" CACHE STRING "Output basename for WASM JS/WASM files")
set(MOMOKU_WASM_MAX_THREADS 32 CACHE STRING "Hard ceiling on concurrent threads in WASM pthreads build")

set(wasm_simd_flags)
if(MOMOKU_NNUE_RESOLVED_ISA STREQUAL "WASM_SIMD")
    set(wasm_simd_flags -msimd128)
elseif(MOMOKU_NNUE_RESOLVED_ISA STREQUAL "WASM_SIMD_RELAXED")
    set(wasm_simd_flags -msimd128 -mrelaxed-simd)
endif()

if(wasm_simd_flags)
    target_compile_options(momoku_core PRIVATE ${wasm_simd_flags})
    target_compile_options(lz4 PRIVATE ${wasm_simd_flags})
endif()

add_executable(momoku_wasm
    "${PROJECT_SOURCE_DIR}/src/protocol/uci.cpp"
    "${PROJECT_SOURCE_DIR}/src/protocol/wasm_entry.cpp"
)
target_compile_definitions(momoku_wasm PRIVATE
    "MOMOKU_WASM_MAX_THREADS=${MOMOKU_WASM_MAX_THREADS}"
)
target_link_libraries(momoku_wasm PRIVATE momoku_core)
set_target_properties(momoku_wasm PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/wasm"
    OUTPUT_NAME "${MOMOKU_WASM_OUTPUT_NAME}"
    SUFFIX ".js"
)

if(wasm_simd_flags)
    target_compile_options(momoku_wasm PRIVATE ${wasm_simd_flags})
endif()

set(wasm_link_options
    "-sMODULARIZE=1"
    "-sEXPORT_NAME=MomokuModule"
    "-sENVIRONMENT=web,worker,node"
    "-sALLOW_MEMORY_GROWTH=1"
    "-sABORTING_MALLOC=0"
    "-sINITIAL_MEMORY=134217728"
    "-sMAXIMUM_MEMORY=1073741824"
    "-sSTACK_SIZE=4194304"
    "-sFORCE_FILESYSTEM=1"
    "-sEXPORTED_FUNCTIONS=['_momoku_init','_momoku_command','_momoku_stop','_momoku_has_pthreads','_momoku_isa','_momoku_hash_mb','_momoku_drain_lines','_free']"
    "-sEXPORTED_RUNTIME_METHODS=['ccall','FS','UTF8ToString']"
)

if(MOMOKU_WASM_LTO)
    foreach(wasm_target IN ITEMS momoku_core momoku_nnue lz4 momoku_wasm)
        target_compile_options(${wasm_target} PRIVATE -flto)
    endforeach()
    list(APPEND wasm_link_options "-flto")
endif()

if(MOMOKU_WASM_PTHREADS)
    foreach(wasm_target IN ITEMS momoku_core momoku_nnue lz4 momoku_wasm)
        target_compile_options(${wasm_target} PRIVATE -pthread)
    endforeach()
    # Size the pre-warmed worker pool dynamically to host hardwareConcurrency (+2 headroom),
    # capped at MOMOKU_WASM_MAX_THREADS (32 fits comfortably within MAXIMUM_MEMORY=1 GiB even
    # with Mix9SVQ NNUE ~9 MiB/thread + 512 MiB Hash).
    set(wasm_pool_expr "(Module.pthreadPoolSize||(Math.min(${MOMOKU_WASM_MAX_THREADS},Math.max(1,globalThis.navigator?.hardwareConcurrency||4))+2))")
    list(APPEND wasm_link_options
        "-pthread"
        "-sPTHREAD_POOL_SIZE=${wasm_pool_expr}"
        "-sDEFAULT_PTHREAD_STACK_SIZE=2097152"
    )
endif()

target_link_options(momoku_wasm PRIVATE ${wasm_link_options})

# ---- Meter web bridge target -------------------------------------------------
# Emits a MODULARIZE factory named Rapfi with the worker-facing sendCommand()
# method, using PiskvorkSession in meter mode. The weight package is preloaded
# at the MEMFS root so PiskvorkSession's exeDir="/" discovery finds it.
option(MOMOKU_WASM_WEB_METER "Build the Meter web bridge target (Rapfi factory)" OFF)
set(MOMOKU_WASM_WEB_WEIGHTS_DIR "" CACHE PATH "Directory preloaded as the web weight package")
set(MOMOKU_WASM_WEB_OUTPUT_NAME "rapfi-web-simd128" CACHE STRING "Output basename for the Meter web bridge")
if(MOMOKU_WASM_WEB_METER)
    if(NOT MOMOKU_WASM_WEB_WEIGHTS_DIR OR NOT IS_DIRECTORY "${MOMOKU_WASM_WEB_WEIGHTS_DIR}")
        message(FATAL_ERROR "MOMOKU_WASM_WEB_WEIGHTS_DIR must point to the staged weight directory")
    endif()
    add_executable(momoku_web_meter
        "${PROJECT_SOURCE_DIR}/src/protocol/piskvork.cpp"
        "${PROJECT_SOURCE_DIR}/src/protocol/wasm_meter_entry.cpp"
    )
    target_compile_definitions(momoku_web_meter PRIVATE
        "MOMOKU_WASM_MAX_THREADS=${MOMOKU_WASM_MAX_THREADS}"
    )
    target_link_libraries(momoku_web_meter PRIVATE momoku_core)
    set_target_properties(momoku_web_meter PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/wasm"
        OUTPUT_NAME "${MOMOKU_WASM_WEB_OUTPUT_NAME}"
        SUFFIX ".js"
    )
    if(wasm_simd_flags)
        target_compile_options(momoku_web_meter PRIVATE ${wasm_simd_flags})
    endif()
    set(web_link_options
        "-sMODULARIZE=1"
        "-sEXPORT_NAME=Rapfi"
        "-sENVIRONMENT=web,worker"
        "-sALLOW_MEMORY_GROWTH=1"
        "-sABORTING_MALLOC=0"
        "-sINITIAL_MEMORY=134217728"
        "-sMAXIMUM_MEMORY=2147483648"
        "-sSTACK_SIZE=4194304"
        "-sFORCE_FILESYSTEM=1"
        "-sEXPORTED_FUNCTIONS=['_meter_init','_meter_command','_meter_drain_lines','_meter_has_pthreads']"
        "-sEXPORTED_RUNTIME_METHODS=['ccall','cwrap']"
        "--preload-file" "${MOMOKU_WASM_WEB_WEIGHTS_DIR}@/"
        "--pre-js" "${PROJECT_SOURCE_DIR}/src/protocol/wasm_meter_pre.js"
    )
    if(MOMOKU_WASM_LTO)
        foreach(wasm_target IN ITEMS momoku_core momoku_nnue lz4 momoku_web_meter)
            target_compile_options(${wasm_target} PRIVATE -flto)
        endforeach()
        list(APPEND web_link_options "-flto")
    endif()
    if(MOMOKU_WASM_PTHREADS)
        foreach(wasm_target IN ITEMS momoku_core momoku_nnue lz4 momoku_web_meter)
            target_compile_options(${wasm_target} PRIVATE -pthread)
        endforeach()
        # Pre-warmed pool: PiskvorkSession's constructor synchronously waits for
        # its worker threads to reach idle_loop(), so workers must already be
        # loaded instead of being spawned lazily from the blocked runtime thread.
        # The web UI caps Lazy SMP at 8 workers; keep two spare workers for
        # startup/housekeeping instead of pre-warming one per logical core.
        set(web_pool_expr "(Module.pthreadPoolSize||(Math.min(8,Math.max(1,globalThis.navigator?.hardwareConcurrency||4))+2))")
        list(APPEND web_link_options
            "-pthread"
            "-sPTHREAD_POOL_SIZE=${web_pool_expr}"
            "-sDEFAULT_PTHREAD_STACK_SIZE=2097152"
        )
    endif()
    target_link_options(momoku_web_meter PRIVATE ${web_link_options})
endif()

if(MOMOKU_WASM_BUILD_SIMD_TESTS)
    set(wasm_simd_test_sources "${PROJECT_SOURCE_DIR}/tests/nnue_simd_tests.cpp")
    if(NOT MOMOKU_NNUE_RESOLVED_ISA STREQUAL "SCALAR")
        list(APPEND wasm_simd_test_sources "${PROJECT_SOURCE_DIR}/src/nnue/backends/backend_scalar.cpp")
    endif()
    add_executable(momoku_nnue_simd_tests ${wasm_simd_test_sources})
    target_include_directories(momoku_nnue_simd_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(momoku_nnue_simd_tests PRIVATE momoku_nnue)
    target_compile_options(momoku_nnue_simd_tests PRIVATE -ffp-contract=off ${wasm_simd_flags})
    set(wasm_test_link_options
        "-sENVIRONMENT=node"
        "-sALLOW_MEMORY_GROWTH=1"
        "-sINITIAL_MEMORY=134217728"
        "-sMAXIMUM_MEMORY=1073741824"
        "-sSTACK_SIZE=4194304"
    )
    if(MOMOKU_WASM_LTO)
        target_compile_options(momoku_nnue_simd_tests PRIVATE -flto)
        list(APPEND wasm_test_link_options "-flto")
    endif()
    if(MOMOKU_WASM_PTHREADS)
        target_compile_options(momoku_nnue_simd_tests PRIVATE -pthread)
        list(APPEND wasm_test_link_options "-pthread")
    endif()
    target_link_options(momoku_nnue_simd_tests PRIVATE ${wasm_test_link_options})
    set_target_properties(momoku_nnue_simd_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/wasm"
        SUFFIX ".js"
    )
endif()
