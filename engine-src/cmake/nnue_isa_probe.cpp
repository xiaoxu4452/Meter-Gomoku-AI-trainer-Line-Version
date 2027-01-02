// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.

// Compile-time probe used by cmake/NNUEArchitectures.cmake (momoku_native_isa) to verify
// that the active compiler really supports the selected x86-64 or ARM64 NNUE backend intrinsics.

#if defined(USE_NEON)
#include <arm_neon.h>

int main() {
#if (!defined(__aarch64__) && !defined(_M_ARM64)) || (!defined(__ARM_NEON) && !defined(__ARM_NEON__))
#error "NEON NNUE requires AArch64 NEON"
#endif
	int32x4_t acc = vdupq_n_s32(0);
	int8x16_t a = vdupq_n_s8(0);
#if defined(USE_NEON_I8MM)
#if !defined(__ARM_FEATURE_MATMUL_INT8) || !defined(__ARM_FEATURE_DOTPROD)
#error "NEON_I8MM NNUE requires ARMv8.2 DotProd and I8MM"
#endif
	acc = vdotq_s32(acc, a, a);
	acc = vmmlaq_s32(acc, a, a);
#elif defined(USE_NEON_DOTPROD)
#if !defined(__ARM_FEATURE_DOTPROD)
#error "NEON_DOTPROD NNUE requires ARMv8.2 DotProd"
#endif
	acc = vdotq_s32(acc, a, a);
#else
	acc = vaddq_s32(acc, acc);
#endif
	(void)a;
	return vgetq_lane_s32(acc, 0);
}
#else
#include <immintrin.h>

int main() {
#if defined(USE_AVX512)
#if !defined(__AVX512F__) || !defined(__AVX512BW__) || !defined(__AVX512DQ__)
#error "AVX512 NNUE requires native AVX512 F/BW/DQ"
#endif
	__m512i z = _mm512_setzero_si512();
#if defined(USE_VNNI)
#if !defined(_MSC_VER) && (!defined(__AVX512VNNI__) || !defined(__AVX512VL__))
#error "AVX512VNNI NNUE requires native AVX512 VNNI/VL"
#endif
	z = _mm512_dpbusd_epi32(z, z, z);
	z = _mm512_dpwssd_epi32(z, z, z);
#else
	z = _mm512_maddubs_epi16(z, z);
#endif
	(void)z;
#elif defined(USE_AVX2)
#if !defined(__AVX2__) || (!defined(_MSC_VER) && !defined(__FMA__))
#error "AVX2 NNUE requires native AVX2/FMA"
#endif
	__m256i y = _mm256_setzero_si256();
#if defined(USE_VNNI_INT8)
#if !defined(_MSC_VER) && (!defined(__AVXVNNI__) || !defined(__AVXVNNIINT8__))
#error "AVX2VNNIINT8 NNUE requires native AVX-VNNI and AVX-VNNI-INT8"
#endif
	y = _mm256_dpbusd_avx_epi32(y, y, y);
	y = _mm256_dpbssd_epi32(y, y, y);
	y = _mm256_dpwssd_avx_epi32(y, y, y);
#elif defined(USE_VNNI)
#if !defined(_MSC_VER) && !defined(__AVXVNNI__)
#error "AVX2VNNI NNUE requires native AVX-VNNI"
#endif
	y = _mm256_dpbusd_avx_epi32(y, y, y);
	y = _mm256_dpwssd_avx_epi32(y, y, y);
#else
	y = _mm256_maddubs_epi16(y, y);
#endif
	(void)y;
#else
#if !defined(_MSC_VER) && (!defined(__SSSE3__) || !defined(__SSE4_1__))
#error "SSE NNUE requires native SSSE3/SSE4.1"
#endif
	__m128i x = _mm_setzero_si128();
	x = _mm_max_epi8(_mm_maddubs_epi16(x, x), x);
	(void)x;
#endif
	return 0;
}
#endif
