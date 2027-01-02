cmake_minimum_required(VERSION 3.21)
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/NNUEArchitectures.cmake")

function(expect features expected)
    momoku_cpu_architectures("${features}" actual)
    if(NOT "${actual}" STREQUAL "${expected}")
        message(FATAL_ERROR "CPU features '${features}': expected '${expected}', got '${actual}'")
    endif()
endfunction()

expect("" "")
expect("sse41" "") # SSSE3 is also needed by the SSE kernel.
expect("ssse3;sse41" "SSE")
expect("ssse3;sse41;avx2" "SSE") # Missing FMA must not select AVX2.
expect("${avx2}" "AVX2;SSE")
expect("${avx2};avxvnni" "AVX2VNNI;AVX2;SSE")
expect("${avx2};avxvnniint8" "AVX2;SSE") # INT8 build also uses unsigned AVX-VNNI.
expect("${avx2};avxvnni;avxvnniint8" "AVX2VNNIINT8;AVX2VNNI;AVX2;SSE")
expect("${avx512};avx512vnni" "AVX512;AVX2;SSE") # Missing VL.
expect("${avx512};avx512vl;avx512vnni;avxvnni"
    "AVX512VNNI;AVX512;AVX2VNNI;AVX2;SSE")
expect("${avx512};avx512vl;avx512vnni;avxvnni;avxvnniint8"
    "AVX512VNNI;AVX512;AVX2VNNIINT8;AVX2VNNI;AVX2;SSE")

expect("neon" "NEON")
expect("neon;dotprod" "NEON_DOTPROD;NEON")
expect("neon;i8mm" "NEON") # I8MM build also uses DotProd for single-sample layers.
expect("neon;dotprod;i8mm" "NEON_I8MM;NEON_DOTPROD;NEON")

message(STATUS "NNUE architecture selection cases passed")
