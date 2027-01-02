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

#include "backend.h"
#include "network.h"
#include <filesystem>
#include "weight_stream.h"

#include <array>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>

namespace Momoku::NNUE {
namespace {
constexpr uint32_t ArchHash =
	ArchHashBase ^ ((FeatDWConvDim / 8) << 20) ^ ((ValueDim / 8) << 14) ^ ((PolicyDim / 8) << 8) ^ (FeatureDim / 8);
constexpr uint32_t WeightMagic = 0xacd8cc6a;
constexpr uint32_t BoardSize15Bit = 1u << 14;
constexpr size_t PackedBytes = sizeof(Weight::codebook) / sizeof(int16_t) * 10 / 8;
constexpr size_t PayloadBytes = PackedBytes + sizeof(Weight::mapping_index) + sizeof(Weight::feature_dwconv_weight) +
								sizeof(Weight::feature_dwconv_bias) + sizeof(Weight::buckets);
using Header = std::array<uint32_t, 5>;
constexpr size_t MaxDescription = 1 << 20;

std::string formatRuleBits(uint32_t mask) {
	std::string out;
	auto append = [&](const char* name) {
		if (!out.empty())
			out += ", ";
		out += name;
	};
	if (mask & 0x1u)
		append("freestyle");
	if (mask & 0x2u)
		append("standard");
	if (mask & 0x4u)
		append("renju");
	if (mask & ~0x7u)
		append("other");
	return out.empty() ? "none" : out;
}

void validateRuleCompatibility(uint32_t weightRuleMask, uint32_t requiredRuleMask) {
	if (requiredRuleMask != 0 && (weightRuleMask & requiredRuleMask) == 0) {
		throw std::runtime_error("Mix9SVQ weights do not support rule '" + formatRuleBits(requiredRuleMask) +
								 "' (weight supports: " + formatRuleBits(weightRuleMask) + ")");
	}
}

void validateHeaderFields(const Header& header, uint32_t requiredRuleMask) {
	const auto [magic, arch, rules, sizes, description] = header;
	if (magic != WeightMagic || arch != ArchHash)
		throw std::runtime_error("Expected Mix9SVQ weights with matching architecture");
	if (!(sizes & BoardSize15Bit))
		throw std::runtime_error("Expected 15x15 Mix9SVQ weights");
	if (rules == 0)
		throw std::runtime_error("Mix9SVQ weights declare no supported rules");
	validateRuleCompatibility(rules, requiredRuleMask);
	if (description > MaxDescription)
		throw std::runtime_error("Invalid Mix9SVQ payload size");
}

struct FileFingerprint {
	uint64_t size = 0;
	uint64_t hashA = 0;
	uint64_t hashB = 0;

	friend bool operator<(const FileFingerprint& lhs, const FileFingerprint& rhs) noexcept {
		return std::tie(lhs.size, lhs.hashA, lhs.hashB) < std::tie(rhs.size, rhs.hashA, rhs.hashB);
	}
};

FileFingerprint fingerprintStream(std::istream& in) {
	constexpr uint64_t FnvOffset = 14695981039346656037ULL;
	constexpr uint64_t FnvPrime = 1099511628211ULL;
	uint64_t h1 = FnvOffset;
	uint64_t h2 = 0x9e3779b97f4a7c15ULL;
	uint64_t total = 0;
	std::array<unsigned char, 65536> buf;
	while (in) {
		in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
		const size_t n = static_cast<size_t>(in.gcount());
		if (n == 0)
			break;
		total += n;
		size_t i = 0;
		for (; i + 8 <= n; i += 8) {
			uint64_t word = 0;
			std::memcpy(&word, buf.data() + i, sizeof(word));
			h1 = (h1 ^ word) * FnvPrime;
			h2 ^= word + 0x9e3779b97f4a7c15ULL + (h2 << 6) + (h2 >> 2);
		}
		for (; i < n; ++i) {
			const uint64_t b = buf[i];
			h1 = (h1 ^ b) * FnvPrime;
			h2 = (h2 ^ (b * 0xbf58476d1ce4e5b9ULL)) * 0x94d049bb133111ebULL;
		}
	}
	if (in.bad())
		throw std::runtime_error("I/O error while reading NNUE weights");
	return {total, h1, h2};
}

LoadedNetwork readNetworkFromStream(std::istream& file, uint32_t requiredRuleMask, bool useHugePages) {
	WeightFrameReader reader(file, sizeof(Header) + MaxDescription + PayloadBytes);
	Header header{};
	reader.readExact(header.data(), sizeof(header));
	validateHeaderFields(header, requiredRuleMask);
	const auto [magic, arch, rules, sizes, description] = header;
	(void)magic;
	(void)arch;
	reader.skip(description);

	// Keep the large allocation separate so weak cache entries cannot retain it.
	auto w = makeLargeSharedIf<Weight>(useHugePages);
	// Four signed 10-bit codes occupy five little-endian bytes.
	static_assert(FeatureDim % 4 == 0);
	constexpr size_t RowsPerBatch = 256;
	constexpr size_t BookRows = std::extent_v<decltype(Weight::codebook), 1>;
	static_assert(BookRows % RowsPerBatch == 0);
	std::array<unsigned char, RowsPerBatch * FeatureDim / 4 * 5> packedBatch;
	for (auto& book : w->codebook) {
		for (size_t rowBase = 0; rowBase < BookRows; rowBase += RowsPerBatch) {
			reader.readExact(packedBatch.data(), packedBatch.size());
			const unsigned char* p = packedBatch.data();
			for (size_t r = 0; r < RowsPerBatch; ++r) {
				auto& row = book[rowBase + r];
				for (int i = 0; i < FeatureDim; i += 4, p += 5) {
					uint64_t bits = uint64_t(p[0]) | uint64_t(p[1]) << 8 | uint64_t(p[2]) << 16 | uint64_t(p[3]) << 24 |
									uint64_t(p[4]) << 32;
					for (int j = 0; j < 4; ++j, bits >>= 10)
						row[i + j] = int((bits & 1023) ^ 512) - 512;
				}
			}
		}
	}
	auto read = [&](auto& field) { reader.readExact(&field, sizeof(field)); };
	read(w->mapping_index);
	read(w->feature_dwconv_weight);
	read(w->feature_dwconv_bias);
	read(w->buckets);
	reader.finish();
	backend::preprocessWeights(*w);
	return {std::move(w), rules, sizes};
}

struct CachedNetwork {
	std::weak_ptr<const Weight> weight;
	uint32_t ruleMask = 0;
	uint32_t boardSizeMask = 0;
};
} // namespace

namespace {
inline std::string nnuePathToU8(const std::filesystem::path& p) {
	const auto u8 = p.u8string();
	return std::string(u8.begin(), u8.end());
}
} // namespace

NetworkHeader inspectNetworkHeader(const std::filesystem::path& path) {
	std::ifstream file(path, std::ios::binary);
	if (!file)
		throw std::runtime_error(std::string("Cannot open NNUE weights: ") + nnuePathToU8(path));
	WeightFrameReader reader(file, sizeof(Header) + MaxDescription + PayloadBytes);
	Header header{};
	reader.readExact(header.data(), sizeof(header));
	validateHeaderFields(header, 0);
	return {header[1], header[2], header[3]};
}

LoadedNetwork loadNetwork(const std::filesystem::path& path, uint32_t requiredRuleMask, bool useHugePages) {
	std::ifstream file(path, std::ios::binary);
	if (!file)
		throw std::runtime_error(std::string("Cannot open NNUE weights: ") + nnuePathToU8(path));
	const FileFingerprint fp = fingerprintStream(file);

	static std::mutex mutex;
	static std::map<std::pair<bool, FileFingerprint>, CachedNetwork> cache;
	std::lock_guard lock(mutex);
	std::erase_if(cache, [](const auto& entry) { return entry.second.weight.expired(); });
	const auto key = std::make_pair(useHugePages, fp);
	if (auto it = cache.find(key); it != cache.end()) {
		if (auto existing = it->second.weight.lock()) {
			validateRuleCompatibility(it->second.ruleMask, requiredRuleMask);
			return {std::move(existing), it->second.ruleMask, it->second.boardSizeMask};
		}
	}
	file.clear();
	file.seekg(0, std::ios::beg);
	if (!file)
		throw std::runtime_error(std::string("Cannot rewind NNUE weights: ") + nnuePathToU8(path));
	auto loaded = readNetworkFromStream(file, requiredRuleMask, useHugePages);
	cache[key] = {loaded.weight, loaded.ruleMask, loaded.boardSizeMask};
	return loaded;
}
} // namespace Momoku::NNUE
