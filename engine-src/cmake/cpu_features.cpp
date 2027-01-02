// SPDX-License-Identifier: GPL-3.0-only
// Configure-time helper; built without any of the selected NNUE ISA flags.
#include <cstdint>
#include <iostream>

#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>

struct Registers {
	unsigned a = 0, b = 0, c = 0, d = 0;
};

Registers cpuid(unsigned leaf, unsigned subleaf = 0) {
	Registers r;
	__cpuid_count(leaf, subleaf, r.a, r.b, r.c, r.d);
	return r;
}

uint64_t xcr0() {
	unsigned low, high;
	__asm__("xgetbv" : "=a"(low), "=d"(high) : "c"(0));
	return uint64_t(low) | (uint64_t(high) << 32);
}

int main() {
	const auto maxLeaf = cpuid(0).a;
	if (maxLeaf < 1)
		return 1;
	const auto basic = cpuid(1);
	auto emit = [](bool present, const char* name) {
		if (present)
			std::cout << name << ' ';
	};
	emit(basic.c & (1u << 9), "ssse3");
	emit(basic.c & (1u << 19), "sse41");
	// XGETBV is legal only with XSAVE and OSXSAVE. AVX also requires the OS
	// to save XMM/YMM state; AVX512 additionally needs opmask and ZMM state.
	const bool xsave = (basic.c & (3u << 26)) == (3u << 26);
	const uint64_t state = xsave ? xcr0() : 0;
	const bool avx = (basic.c & (1u << 28)) && (state & 0x6) == 0x6;
	const bool avx512 = avx && (state & 0xe6) == 0xe6;
	emit(avx && (basic.c & (1u << 12)), "fma");
	if (maxLeaf >= 7) {
		const auto extended = cpuid(7);
		emit(avx && (extended.b & (1u << 5)), "avx2");
		emit(avx512 && (extended.b & (1u << 16)), "avx512f");
		emit(avx512 && (extended.b & (1u << 17)), "avx512dq");
		emit(avx512 && (extended.b & (1u << 30)), "avx512bw");
		emit(avx512 && (extended.b & (1u << 31)), "avx512vl");
		emit(avx512 && (extended.c & (1u << 11)), "avx512vnni");
		if (extended.a >= 1) {
			const auto vnni = cpuid(7, 1);
			emit(avx && (vnni.a & (1u << 4)), "avxvnni");
			emit(avx && (vnni.d & (1u << 4)), "avxvnniint8");
		}
	}
	std::cout << '\n';
}
#elif defined(__aarch64__) || defined(_M_ARM64)
#if defined(__linux__)
#include <sys/auxv.h>
#ifndef HWCAP_ASIMDDP
#define HWCAP_ASIMDDP (1UL << 20)
#endif
#ifndef HWCAP2_I8MM
#define HWCAP2_I8MM (1UL << 13)
#endif
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#endif

int main() {
	auto emit = [](bool present, const char* name) {
		if (present)
			std::cout << name << ' ';
	};
	emit(true, "neon");
	bool hasDotProd = false;
	bool hasI8mm = false;
#if defined(__linux__)
	const unsigned long hwcap = getauxval(AT_HWCAP);
	const unsigned long hwcap2 = getauxval(AT_HWCAP2);
	hasDotProd = (hwcap & HWCAP_ASIMDDP) != 0;
	hasI8mm = (hwcap2 & HWCAP2_I8MM) != 0;
#elif defined(__APPLE__)
	auto sysctlFlag = [](const char* key) -> bool {
		int val = 0;
		size_t len = sizeof(val);
		return sysctlbyname(key, &val, &len, nullptr, 0) == 0 && val != 0;
	};
	hasDotProd = sysctlFlag("hw.optional.arm.FEAT_DotProd");
	hasI8mm = sysctlFlag("hw.optional.arm.FEAT_I8MM");
#endif
	emit(hasDotProd, "dotprod");
	emit(hasI8mm, "i8mm");
	std::cout << '\n';
}
#else
#error "Native NNUE detection currently supports x86 and ARM64 only"
#endif
