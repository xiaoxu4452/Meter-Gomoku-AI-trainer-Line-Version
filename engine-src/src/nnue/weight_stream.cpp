// SPDX-License-Identifier: GPL-3.0-only

#include "weight_stream.h"

#include <lz4frame.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace Momoku::NNUE {

struct WeightFrameReader::Impl {
	static constexpr std::size_t BufferSize = 65536;

	std::istream& file;
	std::size_t maxBytes;
	std::unique_ptr<LZ4F_dctx, decltype(&LZ4F_freeDecompressionContext)> context;
	std::array<char, BufferSize> inBuf{};
	std::array<char, BufferSize> outBuf{};
	std::size_t inPos = 0;
	std::size_t inLen = 0;
	std::size_t outPos = 0;
	std::size_t outLen = 0;
	std::size_t totalProduced = 0;
	bool frameComplete = false;

	Impl(std::istream& input, std::size_t limit) : file(input), maxBytes(limit), context(nullptr, nullptr) {
		LZ4F_dctx* raw = nullptr;
		if (LZ4F_isError(LZ4F_createDecompressionContext(&raw, LZ4F_VERSION)))
			throw std::runtime_error("Cannot initialize LZ4");
		context = {raw, LZ4F_freeDecompressionContext};
	}

	bool refill() {
		outPos = 0;
		outLen = 0;
		while (outLen == 0) {
			if (inPos == inLen) {
				file.read(inBuf.data(), static_cast<std::streamsize>(inBuf.size()));
				inLen = static_cast<std::size_t>(file.gcount());
				inPos = 0;
				if (inLen == 0) {
					if (file.bad() || !frameComplete)
						throw std::runtime_error("Incomplete NNUE weight stream");
					return false;
				}
			}

			while (inPos < inLen && outLen == 0) {
				std::size_t consumed = inLen - inPos;
				std::size_t produced = outBuf.size();
				const std::size_t rc =
					LZ4F_decompress(context.get(), outBuf.data(), &produced, inBuf.data() + inPos, &consumed, nullptr);
				if (LZ4F_isError(rc))
					throw std::runtime_error(LZ4F_getErrorName(rc));
				if (produced > maxBytes - totalProduced)
					throw std::runtime_error("Oversized NNUE weight frame");
				totalProduced += produced;
				outLen = produced;
				inPos += consumed;
				frameComplete = rc == 0;
				if (!produced && !consumed)
					throw std::runtime_error("Oversized NNUE weight frame");
			}
		}
		return true;
	}
};

WeightFrameReader::WeightFrameReader(std::istream& file, std::size_t maxBytes)
	: impl(std::make_unique<Impl>(file, maxBytes)) {}

WeightFrameReader::~WeightFrameReader() = default;

void WeightFrameReader::readExact(void* dst, std::size_t bytes) {
	auto* out = static_cast<char*>(dst);
	while (bytes > 0) {
		if (impl->outPos == impl->outLen && !impl->refill())
			throw std::runtime_error("Unexpected end of NNUE weight stream");
		const std::size_t take = std::min(bytes, impl->outLen - impl->outPos);
		std::memcpy(out, impl->outBuf.data() + impl->outPos, take);
		impl->outPos += take;
		out += take;
		bytes -= take;
	}
}

void WeightFrameReader::skip(std::size_t bytes) {
	while (bytes > 0) {
		if (impl->outPos == impl->outLen && !impl->refill())
			throw std::runtime_error("Unexpected end of NNUE weight stream");
		const std::size_t take = std::min(bytes, impl->outLen - impl->outPos);
		impl->outPos += take;
		bytes -= take;
	}
}

void WeightFrameReader::finish() {
	if (impl->outPos < impl->outLen || impl->refill())
		throw std::runtime_error("Trailing bytes in NNUE weight stream");
}

std::vector<char> WeightFrameReader::readAll() {
	std::vector<char> data;
	while (impl->outPos < impl->outLen || impl->refill()) {
		const char* begin = impl->outBuf.data() + impl->outPos;
		const char* end = impl->outBuf.data() + impl->outLen;
		data.insert(data.end(), begin, end);
		impl->outPos = impl->outLen;
	}
	return data;
}

std::vector<char> decodeWeightFrames(std::istream& file, std::size_t maxBytes) {
	WeightFrameReader reader(file, maxBytes);
	return reader.readAll();
}

} // namespace Momoku::NNUE
