// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <cstddef>
#include <istream>
#include <memory>
#include <vector>

namespace Momoku::NNUE {

class WeightFrameReader {
  public:
	WeightFrameReader(std::istream& file, std::size_t maxBytes);
	~WeightFrameReader();
	WeightFrameReader(const WeightFrameReader&) = delete;
	WeightFrameReader& operator=(const WeightFrameReader&) = delete;

	void readExact(void* dst, std::size_t bytes);
	void skip(std::size_t bytes);
	void finish();
	std::vector<char> readAll();

  private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

std::vector<char> decodeWeightFrames(std::istream& file, std::size_t maxBytes);

} // namespace Momoku::NNUE
