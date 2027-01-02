/*
 *  Rapfi, a Gomoku/Renju playing engine supporting piskvork protocol.
 *  Copyright (C) 2022  Rapfi developers
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once
#include <filesystem>
#include <string>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <new>
#include <utility>

#if defined(__linux__)
#include <sys/mman.h>
#endif

namespace Momoku::NNUE {

namespace detail {
#if defined(__SANITIZE_ADDRESS__)
inline constexpr bool HasAsan = true;
#elif defined(__has_feature)
inline constexpr bool HasAsan = __has_feature(address_sanitizer);
#else
inline constexpr bool HasAsan = false;
#endif

inline constexpr size_t HugePageSize = 2 * 1024 * 1024;

inline size_t roundUpHugePage(size_t bytes) {
	return ((bytes + HugePageSize - 1) / HugePageSize) * HugePageSize;
}

inline void* allocLargePages(size_t bytes) {
#if defined(__linux__) && defined(MADV_HUGEPAGE)
	if constexpr (!HasAsan) {
		const size_t rounded = roundUpHugePage(bytes);
		void* mem = nullptr;
		if (posix_memalign(&mem, HugePageSize, rounded) == 0 && mem) {
			(void)madvise(mem, rounded, MADV_HUGEPAGE);
			return mem;
		}
	}
#else
	(void)bytes;
#endif
	return nullptr;
}

inline void freeLargePages(void* ptr, size_t bytes) noexcept {
	if (!ptr)
		return;
#if defined(__linux__) && defined(MADV_NOHUGEPAGE)
	if constexpr (!HasAsan) {
		(void)madvise(ptr, roundUpHugePage(bytes), MADV_NOHUGEPAGE);
	}
#else
	(void)bytes;
#endif
	std::free(ptr);
}
} // namespace detail

template <typename T> struct LargePageDeleter {
	bool huge = false;
	void operator()(T* ptr) const noexcept {
		if (!ptr)
			return;
		if (huge) {
			ptr->~T();
			detail::freeLargePages(ptr, sizeof(T));
		} else {
			delete ptr;
		}
	}
};

template <typename T, typename... Args>
std::unique_ptr<T, LargePageDeleter<T>> makeLargeUniqueIf(bool useHugePages, Args&&... args) {
	if (useHugePages) {
		if (void* mem = detail::allocLargePages(sizeof(T))) {
			try {
				return std::unique_ptr<T, LargePageDeleter<T>>(new (mem) T(std::forward<Args>(args)...),
															   LargePageDeleter<T>{true});
			} catch (...) {
				detail::freeLargePages(mem, sizeof(T));
				throw;
			}
		}
	}
	return std::unique_ptr<T, LargePageDeleter<T>>(new T(std::forward<Args>(args)...), LargePageDeleter<T>{false});
}

template <typename T, typename... Args> std::unique_ptr<T, LargePageDeleter<T>> makeLargeUnique(Args&&... args) {
	return makeLargeUniqueIf<T>(true, std::forward<Args>(args)...);
}

template <typename T, typename... Args> std::shared_ptr<T> makeLargeSharedIf(bool useHugePages, Args&&... args) {
	return std::shared_ptr<T>(makeLargeUniqueIf<T>(useHugePages, std::forward<Args>(args)...));
}

template <typename T, typename... Args> std::shared_ptr<T> makeLargeShared(Args&&... args) {
	return makeLargeSharedIf<T>(true, std::forward<Args>(args)...);
}

inline constexpr int ShapeNum = 442503;
/// Weights of one fully-connected layer (int8 weights + int32 biases).
template <int OutSize, int InSize> struct FCWeight {
	int8_t weight[OutSize * InSize];
	int32_t bias[OutSize];
};

constexpr uint32_t ArchHashBase = 0x84a071fe;
constexpr int FeatureDim = 64;
constexpr int PolicyDim = 32;
constexpr int ValueDim = 64;
constexpr int FeatDWConvDim = 32;
constexpr int PolicyPWConvDim = 16;
constexpr int NumHeadBucket = 1;

template <int OutSize, int InSize> struct StarBlockWeight {
	FCWeight<OutSize * 2, InSize> value_corner_up1;
	FCWeight<OutSize * 2, InSize> value_corner_up2;
	FCWeight<OutSize, OutSize> value_corner_down;
};

struct alignas(64) Weight {
	// 1  mapping layer
	int16_t codebook[2][65536][FeatureDim];
	uint16_t mapping_index[2][ShapeNum];
	char __padding_to_64bytes_0[36];

	// 2  Depthwise conv
	int16_t feature_dwconv_weight[9][FeatDWConvDim];
	int16_t feature_dwconv_bias[FeatDWConvDim];

	struct HeadBucket {
		// 3  Policy dynamic pointwise conv
		FCWeight<PolicyDim * 2, FeatureDim> policy_pwconv_layer_l1;
		FCWeight<PolicyPWConvDim * PolicyDim + PolicyPWConvDim, PolicyDim * 2> policy_pwconv_layer_l2;

		// 4  Value Group MLP (layer 1,2)
		StarBlockWeight<ValueDim, FeatureDim> value_corner;
		StarBlockWeight<ValueDim, FeatureDim> value_edge;
		StarBlockWeight<ValueDim, FeatureDim> value_center;
		StarBlockWeight<ValueDim, ValueDim> value_quad;

		// 5  Value MLP (layer 1,2,3)
		FCWeight<ValueDim, FeatureDim + ValueDim * 4> value_l1;
		FCWeight<ValueDim, ValueDim> value_l2;
		FCWeight<4, ValueDim> value_l3;

		// 6  Policy output linear
		float policy_output_weight[16];
		float policy_output_bias;
		char __padding_to_64bytes_1[44];
	} buckets[NumHeadBucket];
};

// Make sure we have proper alignment for SIMD operations
static_assert(offsetof(Weight, feature_dwconv_weight) % 64 == 0);
static_assert(offsetof(Weight, buckets) % 64 == 0);
static_assert(offsetof(Weight::HeadBucket, value_corner) % 64 == 0);
static_assert(offsetof(Weight::HeadBucket, value_l1) % 64 == 0);
static_assert(offsetof(Weight::HeadBucket, policy_output_weight) % 16 == 0);
static_assert(sizeof(Weight::HeadBucket) % 64 == 0);

struct NetworkHeader {
	uint32_t archHash = 0;
	uint32_t ruleMask = 0;
	uint32_t boardSizeMask = 0;
};

struct LoadedNetwork {
	std::shared_ptr<const Weight> weight;
	uint32_t ruleMask = 0;
	uint32_t boardSizeMask = 0;
};

NetworkHeader inspectNetworkHeader(const std::filesystem::path& path);
namespace detail {
inline std::filesystem::path utf8Path(const std::string& s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}
} // namespace detail
inline NetworkHeader inspectNetworkHeader(const std::string& s) { return inspectNetworkHeader(detail::utf8Path(s)); }
inline NetworkHeader inspectNetworkHeader(const char* s) { return inspectNetworkHeader(detail::utf8Path(s)); }
LoadedNetwork loadNetwork(const std::filesystem::path& path, uint32_t requiredRuleMask = 0, bool useHugePages = true);

} // namespace Momoku::NNUE
