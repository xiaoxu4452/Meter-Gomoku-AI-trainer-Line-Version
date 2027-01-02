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

#pragma once

#include "common.h"

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// Game rule variants supported by Momoku.
// Bit indices match Rapfi's NNUE weight header `rule_mask`:
//   bit 0 (0x1) = Freestyle (5 or more in a row wins for both players)
//   bit 1 (0x2) = Standard  (exact 5 in a row wins; overlines do not win)
//   bit 2 (0x4) = Renju     (Black exact 5 wins and has forbidden moves; White 5+ wins)
enum class Rule : uint8_t {
	Freestyle = 0,
	Standard = 1,
	Renju = 2,
};

inline constexpr size_t RULE_NB = 3;
inline constexpr std::array<Rule, RULE_NB> ALL_RULES{{Rule::Freestyle, Rule::Standard, Rule::Renju}};

constexpr uint32_t ruleMaskBit(Rule rule) noexcept {
	return 1u << static_cast<uint8_t>(rule);
}

constexpr std::string_view ruleName(Rule rule) noexcept {
	switch (rule) {
	case Rule::Freestyle:
		return "freestyle";
	case Rule::Standard:
		return "standard";
	case Rule::Renju:
		return "renju";
	}
	return "freestyle";
}

// Per-rule TT Zobrist salt. Freestyle keeps salt 0 so its Zobrist keys and
// bench signatures stay bit-identical with historical Freestyle baselines.
constexpr Key ruleZobristSalt(Rule rule) noexcept {
	switch (rule) {
	case Rule::Freestyle:
		return 0ULL;
	case Rule::Standard:
		return 0x8c7f3b5a1e6d2409ULL;
	case Rule::Renju:
		return 0x4a9e6d2c71f853b1ULL;
	}
	return 0ULL;
}

constexpr bool ruleUsesSymmetricWeights(Rule rule) noexcept {
	return rule != Rule::Renju;
}

// Freestyle (both sides) and Renju White win on 5-or-more in a row;
// Standard (both sides) and Renju Black require exact 5 in a row.
constexpr bool ruleUsesExactFive(Rule rule, Piece side) noexcept {
	return rule == Rule::Standard || (rule == Rule::Renju && side == P1);
}

inline std::optional<Rule> parseRule(std::string_view text) {
	std::string lowered;
	lowered.reserve(text.size());
	for (unsigned char c : text)
		lowered.push_back(static_cast<char>(std::tolower(c)));
	if (lowered == "freestyle")
		return Rule::Freestyle;
	if (lowered == "standard")
		return Rule::Standard;
	if (lowered == "renju")
		return Rule::Renju;
	return std::nullopt;
}

inline std::string formatRuleMask(uint32_t ruleMask) {
	std::string out;
	auto append = [&](std::string_view name) {
		if (!out.empty())
			out += ", ";
		out += name;
	};
	for (Rule rule : ALL_RULES) {
		if (ruleMask & ruleMaskBit(rule))
			append(ruleName(rule));
	}
	if (ruleMask & ~0x7u)
		append("other");
	if (out.empty())
		return "none";
	return out;
}
