// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.
//
// Momoku is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 3 of the License.
//
// Momoku is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with Momoku. If not, see <https://www.gnu.org/licenses/>.

#ifndef MISC
#define MISC

#include <chrono>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>

template <class T, int len> constexpr int arrLen(T (&)[len]) {
	return len;
}

template <typename T, std::size_t MaxSize> class ValueList {

  public:
	std::size_t size() const {
		return size_;
	}
	void push_back(const T& value) {
		values_[size_++] = value;
	}
	const T* begin() const {
		return values_;
	}
	const T* end() const {
		return values_ + size_;
	}
	const T& operator[](int index) const {
		return values_[index];
	}

  private:
	T values_[MaxSize];
	std::size_t size_ = 0;
};

class PRNG {
	uint64_t s;

	uint64_t rand64() {

		s ^= s >> 12, s ^= s << 25, s ^= s >> 27;
		return s * 2685821657736338717LL;
	}

  public:
	PRNG(uint64_t seed) : s(seed) {}

	template <typename T> T rand() {
		return T(rand64());
	}
};

inline uint64_t mulhi64(uint64_t a, uint64_t b) {
	uint64_t aL = (uint32_t)a, aH = a >> 32;
	uint64_t bL = (uint32_t)b, bH = b >> 32;
	uint64_t c1 = (aL * bL) >> 32;
	uint64_t c2 = aH * bL + c1;
	uint64_t c3 = aL * bH + (uint32_t)c2;
	return aH * bH + (c2 >> 32) + (c3 >> 32);
}

enum SyncCout { IO_LOCK, IO_UNLOCK };

#define sync_cout std::cout << IO_LOCK
#define sync_endl std::endl << IO_UNLOCK

std::ostream& operator<<(std::ostream& os, SyncCout sc);

using TimePoint = std::chrono::milliseconds::rep; // A value in milliseconds
static_assert(sizeof(TimePoint) == sizeof(int64_t), "TimePoint should be 64 bits");
inline TimePoint now() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

// aligned_large_pages_alloc() will return suitably aligned memory,
// if possible using large pages.

void* aligned_large_pages_alloc(size_t allocSize);

// aligned_large_pages_free() will free the previously memory allocated
// by aligned_large_pages_alloc(). The effect is a nop if mem == nullptr.

void aligned_large_pages_free(void* mem);

enum Test {
	mainn,
	qn,
	TTcutoff,
	betacutoff,
	vcfTTcutoff,
	vcfbetacutoff,
	moveCntpruning,
	dispersedT,
	razor,
	futility = 60,
};

extern size_t testData[128];

#endif
