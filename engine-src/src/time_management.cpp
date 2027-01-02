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

#include "time_management.h"
#include "search.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <string>

TimePoint TimeManagement::optimum() const {
	return optimumTime;
}
TimePoint TimeManagement::maximum() const {
	return maximumTime;
}

void TimeManagement::init(const LimitsType& limits, Piece us, const SearchParams& params, int ply) {
	startTime = limits.startTime;
	optimumTime = maximumTime = TimePoint(0);
	if (!limits.use_time_management())
		return;

	// Stockfish/Rapfi-style split of a sudden-death clock with increment:
	// invest more of the clock in the decisive early/midgame (plies 0..50) and
	// taper smoothly toward increment-only pacing in deep endgames.
	const TimePoint time = std::max(TimePoint(0), limits.time[us]);
	const TimePoint inc = std::max(TimePoint(0), limits.inc[us]);
	const TimePoint overhead = std::max(0, params.moveOverhead);
	const TimePoint mtg = std::max(1, params.timeMovesToGo);

	const double phaseAmp = static_cast<double>(std::max(0, params.timePhaseAmpPct)) / 100.0;
	const double phaseCenter = static_cast<double>(params.timePhaseCenter);
	const double phaseWidth = static_cast<double>(std::max(1, params.timePhaseWidth));
	const double phaseScale = 0.75 + phaseAmp / (1.0 + std::exp((double(std::max(0, ply)) - phaseCenter) / phaseWidth));
	const TimePoint timeLeft = std::max(TimePoint(1), time + inc * (mtg - 1) - overhead * (2 + mtg));
	const TimePoint target =
		std::max(TimePoint(1), static_cast<TimePoint>(double(timeLeft) * double(std::max(1, params.timeOptimumPct)) *
													  phaseScale / (100.0 * double(mtg))));
	const TimePoint hardCap = std::max(TimePoint(1), time * 8 / 10 - overhead);

	maximumTime = std::clamp(target * std::max(100, params.timeMaximumPct) / 100, TimePoint(1), hardCap);
	optimumTime = std::clamp(target, TimePoint(1), maximumTime);
}
