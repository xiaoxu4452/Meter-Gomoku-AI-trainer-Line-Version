// SPDX-License-Identifier: GPL-3.0-only

#include "nnue/weight_stream.h"

#include <lz4frame.h>

#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {
std::string frame(const std::string& contents) {
	std::string compressed(LZ4F_compressFrameBound(contents.size(), nullptr), '\0');
	size_t size = LZ4F_compressFrame(compressed.data(), compressed.size(), contents.data(), contents.size(), nullptr);
	if (LZ4F_isError(size))
		throw std::runtime_error(LZ4F_getErrorName(size));
	compressed.resize(size);
	return compressed;
}

std::string decode(const std::string& data, size_t limit) {
	std::istringstream input(data);
	auto bytes = Momoku::NNUE::decodeWeightFrames(input, limit);
	return {bytes.begin(), bytes.end()};
}

void expectFailure(const std::string& data, size_t limit) {
	try {
		decode(data, limit);
	} catch (const std::runtime_error&) {
		return;
	}
	throw std::runtime_error("Invalid weight stream was accepted");
}

template <typename Fn> void expectThrows(Fn&& fn, const char* message) {
	try {
		fn();
	} catch (const std::runtime_error&) {
		return;
	}
	throw std::runtime_error(message);
}

void testStreamingReader() {
	const std::string header = "Mix9SVQ-Header-20B!!";
	const std::string description(70000, 'd');
	const std::string bodyA(40000, 'a');
	const std::string bodyB(40000, 'b');
	const std::string full = header + description + bodyA + bodyB;

	// Split frames inside header, description, and body to test cross-frame reads and skips.
	const std::string multiFrame = frame(header.substr(0, 7)) + frame(header.substr(7) + description.substr(0, 1000)) +
								   frame(description.substr(1000) + bodyA.substr(0, 123)) +
								   frame(bodyA.substr(123) + bodyB);

	{
		std::istringstream input(multiFrame);
		Momoku::NNUE::WeightFrameReader reader(input, full.size());
		std::string gotHeader(header.size(), '\0');
		reader.readExact(nullptr, 0);
		reader.skip(0);
		reader.readExact(gotHeader.data(), gotHeader.size());
		if (gotHeader != header)
			throw std::runtime_error("Streaming header mismatch");
		reader.skip(description.size());
		std::string gotBody(bodyA.size() + bodyB.size(), '\0');
		reader.readExact(gotBody.data(), gotBody.size());
		if (gotBody != bodyA + bodyB)
			throw std::runtime_error("Streaming body mismatch");
		reader.finish();
	}

	// Empty valid LZ4 frame: finish() succeeds, reading 1 byte fails.
	{
		const std::string emptyFrame = frame("");
		std::istringstream input(emptyFrame);
		Momoku::NNUE::WeightFrameReader reader(input, 0);
		reader.finish();

		expectThrows(
			[&]() {
				std::istringstream in2(emptyFrame);
				Momoku::NNUE::WeightFrameReader r2(in2, 16);
				char c = 0;
				r2.readExact(&c, 1);
			},
			"Empty frame unexpectedly satisfied readExact");
	}

	// Reject unread trailing payload in buffer.
	expectThrows(
		[&]() {
			std::istringstream input(multiFrame);
			Momoku::NNUE::WeightFrameReader reader(input, full.size());
			reader.skip(full.size() - 1);
			reader.finish();
		},
		"Trailing buffered payload was accepted");

	// Reject unread trailing payload in a separate frame.
	expectThrows(
		[&]() {
			std::istringstream input(multiFrame + frame("x"));
			Momoku::NNUE::WeightFrameReader reader(input, full.size() + 1);
			reader.skip(full.size());
			reader.finish();
		},
		"Trailing frame payload was accepted");

	// Reject trailing junk after valid frame end.
	expectThrows(
		[&]() {
			std::istringstream input(multiFrame + "junk");
			Momoku::NNUE::WeightFrameReader reader(input, full.size());
			reader.skip(full.size());
			reader.finish();
		},
		"Trailing junk after valid frames was accepted");

	// Reject truncated frame footer.
	expectThrows(
		[&]() {
			std::string truncated = multiFrame;
			truncated.pop_back();
			std::istringstream input(truncated);
			Momoku::NNUE::WeightFrameReader reader(input, full.size());
			reader.skip(full.size());
			reader.finish();
		},
		"Truncated frame footer was accepted");

	// Reject unexpected EOF when reading more bytes than present.
	expectThrows(
		[&]() {
			std::istringstream input(multiFrame);
			Momoku::NNUE::WeightFrameReader reader(input, full.size() + 1);
			reader.skip(full.size());
			char extra = 0;
			reader.readExact(&extra, 1);
		},
		"Truncated payload was accepted");

	// Reject stream exceeding maxBytes.
	expectThrows(
		[&]() {
			std::istringstream input(multiFrame);
			Momoku::NNUE::WeightFrameReader reader(input, full.size() - 1);
			reader.skip(full.size() - 1);
			reader.finish();
		},
		"Oversized streaming payload was accepted");
}
} // namespace

int main() {
	try {
		const std::string first = "Mix9SVQ";
		const std::string second(100000, 'a');
		const auto payload = first + second;
		auto twoFrames = frame(first) + frame(second);
		if (decode(frame(payload), payload.size()) != payload || decode(twoFrames, payload.size()) != payload)
			throw std::runtime_error("Frame boundaries changed the decoded payload");
		expectFailure(twoFrames, payload.size() - 1);
		expectFailure(twoFrames + "junk", payload.size());
		twoFrames.pop_back();
		expectFailure(twoFrames, payload.size());
		testStreamingReader();
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
