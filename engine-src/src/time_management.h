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

#ifndef TIME_MANAGEMENT
#define TIME_MANAGEMENT

#include "common.h"
#include "misc.h"

struct LimitsType;
struct SearchParams;

class TimeManagement {
	TimePoint startTime;
	TimePoint optimumTime;
	TimePoint maximumTime;

  public:
	// Splits the remaining clock (`go btime/wtime/binc/winc`) into a soft per-move
	// target (optimum) and a hard cap (maximum). No-op without a clock.
	void init(const LimitsType& limits, Piece us, const SearchParams& params, int ply = 0);

	TimePoint optimum() const;
	TimePoint maximum() const;
	TimePoint elapsed_time() const {
		return now() - startTime;
	};
};

#endif
