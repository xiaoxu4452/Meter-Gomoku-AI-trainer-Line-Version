// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.

#include "backend.h"
#include "nnue_accumulator.h"

namespace Momoku::NNUE {

std::tuple<float, float, float> Accumulator::evaluateValue(const Weight& w) const {
	assert(!deferred[currentVersion]);
	return backend::evalValueHead(valueSumTable[currentVersion], w.buckets[0]);
}

void Accumulator::evaluatePolicy(const Weight& w, const int* candidates, int count, float* scores) const {
	assert(!deferred[currentVersion]);
	const uint16_t* curOuterTbl = versionOuterIndexTable + currentVersion * outerCells;
	backend::evalPolicyHead(valueSumTable[currentVersion], w.buckets[0], mapConv, curOuterTbl, candidates, count,
							scores);
}

} // namespace Momoku::NNUE
