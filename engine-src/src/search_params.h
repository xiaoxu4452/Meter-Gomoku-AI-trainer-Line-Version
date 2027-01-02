// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.

#pragma once

#include "rule.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>

// Flat POD snapshot of all UCI-exposed search, pruning, ordering, and clock parameters.
// Copied onto each Worker at search start so hot search paths never touch std::map.
struct SearchParams {
	// NNUE evaluation scale
	int nnueValueScale = 100;

	// Forward-pruning thresholds
	int razorMaxDepth = 14;
	int razorBase = 43;
	int razorQuad = 12;
	int futilityMaxDepth = 24;
	int futilityBase = 35;
	int futilitySlope = 34;
	int futilityTtSlope = 42;
	int iirCutDepth = 7;
	int iirReduction = 2;
	int lmpDepthCoeff = 11; // tenths: 16 -> 1.6
	int lmpBase = 1;
	int trivialPruneDepth = 3;
	int dispersedPruneDepth = 3;
	int dispersedDistance = 2;
	int qsearchQuietLimit = 5;

	// Aspiration window
	int aspirationMinDepth = 5;
	int aspirationDeltaBase = 16;
	int aspirationDeltaDiv = 40483;

	// Move ordering / selection weights
	int policySelfWeight = 83;
	int policyOppWeight = 101;
	int historyThreatDiv = 161;
	int historyQuietDiv = 266;
	int counterMoveBonus = 29;
	int historyBonusQuad = 24;
	int historyBonusLin = 73;
	int historyBonusBias = 107;
	int nnuePolicyWeight = 52;
	int policyLmrBias = 486;
	int policyLmrScale = 252;
	int policyLmrMax = 500;
	int policyLmr2dSlope = 45;
	int policyLmrMaxSlope = 35;
	int policyLmrTtPv = 100;
	int policyLmrCutNode = 100;
	int policyLmrNotImproving = 50;
	int policyLmrGivesThreat = 100;
	int policyLmrUselessDefend = 4;
	// Rapfi-style PV delta LMR scaling: subtract `pct% * (beta-alpha)/rootDelta` plies at PV nodes.
	// 0 = off (strictly neutral).
	int pvDeltaLmrPct = 0;
	int policyPruneMaxDepth = 16;
	int policyPruneBias = 372;
	int policyPruneSlope = 24;
	// NNUE policy is skipped below this depth (in 0.5-ply units). 1 = 0.5f (default).
	int policyEvalMinDepth = 1;
	int lmrDeeperBase = 45;
	int lmrDeeperSlope = 2;

	// Singular extension & multi-cut pruning
	int singularMinDepth = 10;
	int singularTtDepthMargin = 6;
	int singularBetaSlope = 150;
	int singularDepthPct = 50;
	int singularDoubleExtMargin = 50;

	// Continuation history & fail-high bonus/malus scaling
	int cont1HistoryPct = 100;
	int cont2HistoryPct = 100;
	int historyHighFailMargin = 100;
	int historyMalusPct = 100;

	// Clock time management (only used for `go btime/wtime/binc/winc`).
	// moveOverhead: ms reserved per move for protocol / OS latency (fixed, never SPSA-tuned).
	// timeMovesToGo: assumed remaining own moves when splitting the clock.
	// timeOptimumPct / timeMaximumPct: soft per-move target and hard cap (percent of the target).
	// timeIterStopPct: no new iteration once this share of the target is used.
	// timePhaseAmpPct / timePhaseCenter / timePhaseWidth: sigmoid move-phase time curve.
	// timeFallSlope / timeStableSlope / timeInstabPct: per-iteration dynamic time adjustments.
	int moveOverhead = 10;
	int timeMovesToGo = 19;
	int timeOptimumPct = 106;
	int timeMaximumPct = 409;
	int timeIterStopPct = 63;
	int timePhaseAmpPct = 83;
	int timePhaseCenter = 53;
	int timePhaseWidth = 15;
	int timeFallSlope = 72;
	int timeStableSlope = 30;
	int timeInstabPct = 150;

	// Correction-history eval adjustment scale (grafted from the experimental engine).
	// 0 = off (strictly neutral: NPS/behaviour identical to the prior release); 200 = validated setting.
	int corrHistoryPct = 0;

	// Rapfi test 2026-12-31 graft: scouts without a TT move have weak history support.
	// Boost NNUE policy weight and temper positive history in that case.
	int noTtPolicyPct = 0;      // 0 = NFC; policy weight * (100 + pct) / 100 when ttMove == NONE
	int noTtHistTemperPct = 0;  // 0 = NFC; positive history bonus scaled by (100 - pct) / 100 when ttMove == NONE
};

// Descriptor for a UCI-exposed SearchParams field.
//   category:  coarse legacy bucket ("nnue", "pruning", "aspiration", "ordering", "time")
//   tuneGroup: orthogonal SPSA cluster:
//     - "policy_lmr"      (13): Policy-LMR (2D/cap/node adjustments/useless-defend) + shallow Policy pruning
//     - "forward_pruning" (10): Razoring, RFP/Futility, continuous LMP slope, LMR re-search margins
//     - "singular"        (5):  Singular extension & multi-cut depth/beta/double-extension thresholds
//     - "ordering"        (11): NNUE policy weight, history/cont1/cont2 scaling, bonuses/malus, countermove
//     - "time"            (10): Clock allocation, phase curve, and per-iteration dynamic scaling (clock-only)
//     - "aspiration"      (3):  Aspiration window depth/delta
//     - "scale"           (1):  NNUE value scale
//     - "discrete"        (7):  Small-step (step=1) discrete thresholds (prefer direct SPRT/grid)
//     - "classical"       (2):  Classical-only policy weights (inactive under NNUE)
//     - "fixed"           (1):  Non-tunable safety/OS margins (MoveOverhead; never SPSA)
//   tuneScope: runtime & SPSA eligibility:
//     - "shared":    active in both NNUE and classical search (any search budget mode)
//     - "nnue":      active only when NNUE is enabled
//     - "classical": primary classical policy weights (under NNUE used only in qsearch P_VCF or when
//                    NNUEPolicyWeight=0; excluded from default NNUE SPSA to avoid noisy/near-dead dims)
//     - "clock":     active only in real-clock mode (`--mode clock`; ignored in nodes/movetime modes)
//     - "fixed":     excluded from automated SPSA selection (manual --param-spec override only)
struct TuneParamDesc {
	const char* name;
	int defaultValue;
	int minValue;
	int maxValue;
	int step;
	int SearchParams::* field;
	const char* category;
	const char* tuneGroup;
	const char* tuneScope;
};

inline constexpr std::array<TuneParamDesc, 68> TUNE_PARAM_DESCS{{
	// NNUE evaluation scale
	{"NNUEValueScale", 100, 25, 400, 10, &SearchParams::nnueValueScale, "nnue", "scale", "nnue"},

	// Forward-pruning continuous cluster
	{"RazorMaxDepth", 14, 0, 24, 1, &SearchParams::razorMaxDepth, "pruning", "forward_pruning", "shared"},
	{"RazorBase", 43, 0, 500, 12, &SearchParams::razorBase, "pruning", "forward_pruning", "shared"},
	{"RazorQuad", 12, 0, 100, 2, &SearchParams::razorQuad, "pruning", "forward_pruning", "shared"},
	{"FutilityMaxDepth", 24, 0, 32, 1, &SearchParams::futilityMaxDepth, "pruning", "forward_pruning", "shared"},
	{"FutilityBase", 35, 0, 600, 15, &SearchParams::futilityBase, "pruning", "forward_pruning", "shared"},
	{"FutilitySlope", 34, 0, 100, 4, &SearchParams::futilitySlope, "pruning", "forward_pruning", "shared"},
	{"FutilityTtSlope", 42, 0, 100, 4, &SearchParams::futilityTtSlope, "pruning", "forward_pruning", "shared"},
	{"LMPDepthCoeff", 11, 4, 60, 2, &SearchParams::lmpDepthCoeff, "pruning", "forward_pruning", "shared"},
	{"LmrDeeperBase", 45, 0, 200, 10, &SearchParams::lmrDeeperBase, "pruning", "forward_pruning", "shared"},
	{"LmrDeeperSlope", 2, 0, 16, 1, &SearchParams::lmrDeeperSlope, "pruning", "forward_pruning", "shared"},

	// Singular extension & multi-cut cluster
	{"SingularMinDepth", 10, 4, 20, 1, &SearchParams::singularMinDepth, "pruning", "singular", "shared"},
	{"SingularTtDepthMargin", 6, 2, 12, 1, &SearchParams::singularTtDepthMargin, "pruning", "singular", "shared"},
	{"SingularBetaSlope", 150, 50, 400, 15, &SearchParams::singularBetaSlope, "pruning", "singular", "shared"},
	{"SingularDepthPct", 50, 25, 75, 5, &SearchParams::singularDepthPct, "pruning", "singular", "shared"},
	{"SingularDoubleExtMargin", 50, 10, 200, 10, &SearchParams::singularDoubleExtMargin, "pruning", "singular",
	 "shared"},

	// Discrete small-integer pruning thresholds (step=1; prefer direct SPRT/grid over noisy SPSA)
	{"IIRCutDepth", 7, 2, 20, 1, &SearchParams::iirCutDepth, "pruning", "discrete", "shared"},
	{"IIRReduction", 2, 0, 4, 1, &SearchParams::iirReduction, "pruning", "discrete", "shared"},
	{"LMPBase", 1, 1, 20, 1, &SearchParams::lmpBase, "pruning", "discrete", "shared"},
	{"TrivialPruneDepth", 3, 0, 12, 1, &SearchParams::trivialPruneDepth, "pruning", "discrete", "shared"},
	{"DispersedPruneDepth", 3, 0, 12, 1, &SearchParams::dispersedPruneDepth, "pruning", "discrete", "shared"},
	{"DispersedDistance", 2, 2, 10, 1, &SearchParams::dispersedDistance, "pruning", "discrete", "shared"},
	{"QSearchQuietLimit", 5, 0, 16, 1, &SearchParams::qsearchQuietLimit, "pruning", "discrete", "shared"},

	// Aspiration window cluster
	{"AspirationMinDepth", 5, 1, 16, 1, &SearchParams::aspirationMinDepth, "aspiration", "aspiration", "shared"},
	{"AspirationDeltaBase", 16, 4, 200, 4, &SearchParams::aspirationDeltaBase, "aspiration", "aspiration", "shared"},
	{"AspirationDeltaDiv", 40483, 4000, 200000, 4000, &SearchParams::aspirationDeltaDiv, "aspiration", "aspiration",
	 "shared"},

	// Primary classical policy weights (under NNUE used only in qsearch P_VCF or when NNUEPolicyWeight=0)
	{"PolicySelfWeight", 83, 0, 400, 10, &SearchParams::policySelfWeight, "ordering", "classical", "classical"},
	{"PolicyOppWeight", 101, 0, 400, 10, &SearchParams::policyOppWeight, "ordering", "classical", "classical"},

	// Move ordering & history gravity cluster
	{"HistoryThreatDiv", 161, 16, 1024, 16, &SearchParams::historyThreatDiv, "ordering", "ordering", "shared"},
	{"HistoryQuietDiv", 266, 16, 1024, 32, &SearchParams::historyQuietDiv, "ordering", "ordering", "shared"},
	{"Cont1HistoryPct", 100, 0, 300, 15, &SearchParams::cont1HistoryPct, "ordering", "ordering", "shared"},
	{"Cont2HistoryPct", 100, 0, 300, 15, &SearchParams::cont2HistoryPct, "ordering", "ordering", "shared"},
	{"CounterMoveBonus", 29, 0, 200, 5, &SearchParams::counterMoveBonus, "ordering", "ordering", "shared"},
	{"HistoryBonusQuad", 24, 0, 100, 5, &SearchParams::historyBonusQuad, "ordering", "ordering", "shared"},
	{"HistoryBonusLin", 73, 0, 400, 15, &SearchParams::historyBonusLin, "ordering", "ordering", "shared"},
	{"HistoryBonusBias", 107, 0, 500, 20, &SearchParams::historyBonusBias, "ordering", "ordering", "shared"},
	{"HistoryHighFailMargin", 100, 0, 400, 20, &SearchParams::historyHighFailMargin, "ordering", "ordering", "shared"},
	{"HistoryMalusPct", 100, 25, 200, 10, &SearchParams::historyMalusPct, "ordering", "ordering", "shared"},
	{"NNUEPolicyWeight", 52, 0, 500, 8, &SearchParams::nnuePolicyWeight, "ordering", "ordering", "nnue"},

	// Policy-LMR & shallow NNUE policy pruning cluster
	{"PolicyLmrBias", 486, 0, 600, 20, &SearchParams::policyLmrBias, "pruning", "policy_lmr", "nnue"},
	{"PolicyLmrScale", 252, 0, 1000, 25, &SearchParams::policyLmrScale, "pruning", "policy_lmr", "nnue"},
	{"PolicyLmrMax", 500, 0, 1000, 25, &SearchParams::policyLmrMax, "pruning", "policy_lmr", "nnue"},
	{"PolicyLmr2dSlope", 45, 0, 150, 5, &SearchParams::policyLmr2dSlope, "pruning", "policy_lmr", "nnue"},
	{"PolicyLmrMaxSlope", 35, 0, 100, 5, &SearchParams::policyLmrMaxSlope, "pruning", "policy_lmr", "nnue"},
	{"PolicyLmrTtPv", 100, 0, 300, 15, &SearchParams::policyLmrTtPv, "pruning", "policy_lmr", "nnue"},
	{"PolicyLmrCutNode", 100, 0, 300, 15, &SearchParams::policyLmrCutNode, "pruning", "policy_lmr", "nnue"},
	{"PolicyLmrNotImproving", 50, 0, 250, 15, &SearchParams::policyLmrNotImproving, "pruning", "policy_lmr", "nnue"},
	{"PolicyLmrGivesThreat", 100, 0, 300, 15, &SearchParams::policyLmrGivesThreat, "pruning", "policy_lmr", "nnue"},
	{"PolicyLmrUselessDefend", 4, 0, 6, 1, &SearchParams::policyLmrUselessDefend, "pruning", "policy_lmr", "nnue"},
	{"PvDeltaLmrPct", 0, 0, 200, 25, &SearchParams::pvDeltaLmrPct, "pruning", "policy_lmr", "nnue"},
	{"PolicyPruneMaxDepth", 16, 0, 32, 2, &SearchParams::policyPruneMaxDepth, "pruning", "policy_lmr", "nnue"},
	{"PolicyPruneBias", 372, 0, 600, 20, &SearchParams::policyPruneBias, "pruning", "policy_lmr", "nnue"},
	{"PolicyPruneSlope", 24, 1, 80, 4, &SearchParams::policyPruneSlope, "pruning", "policy_lmr", "nnue"},
	{"PolicyEvalMinDepth", 1, 1, 16, 1, &SearchParams::policyEvalMinDepth, "pruning", "policy_lmr", "nnue"},

	// Clock time management (MoveOverhead is fixed; time cluster is clock-only and must be tuned in --mode clock)
	{"MoveOverhead", 10, 0, 500, 5, &SearchParams::moveOverhead, "time", "fixed", "fixed"},
	{"TimeMovesToGo", 19, 6, 60, 2, &SearchParams::timeMovesToGo, "time", "time", "clock"},
	{"TimeOptimumPct", 106, 25, 300, 10, &SearchParams::timeOptimumPct, "time", "time", "clock"},
	{"TimeMaximumPct", 409, 100, 1000, 50, &SearchParams::timeMaximumPct, "time", "time", "clock"},
	{"TimeIterStopPct", 63, 20, 100, 5, &SearchParams::timeIterStopPct, "time", "time", "clock"},
	{"TimePhaseAmpPct", 83, 0, 200, 10, &SearchParams::timePhaseAmpPct, "time", "time", "clock"},
	{"TimePhaseCenter", 53, 16, 100, 4, &SearchParams::timePhaseCenter, "time", "time", "clock"},
	{"TimePhaseWidth", 15, 4, 40, 2, &SearchParams::timePhaseWidth, "time", "time", "clock"},
	{"TimeFallSlope", 72, 0, 200, 10, &SearchParams::timeFallSlope, "time", "time", "clock"},
	{"TimeStableSlope", 30, 0, 100, 5, &SearchParams::timeStableSlope, "time", "time", "clock"},
	{"TimeInstabPct", 150, 0, 400, 15, &SearchParams::timeInstabPct, "time", "time", "clock"},
	{"CorrHistoryPct", 0, 0, 400, 25, &SearchParams::corrHistoryPct, "nnue", "onefox", "shared"},
	{"NoTtPolicyPct", 0, 0, 200, 10, &SearchParams::noTtPolicyPct, "ordering", "ordering", "nnue"},
	{"NoTtHistTemperPct", 0, 0, 100, 10, &SearchParams::noTtHistTemperPct, "ordering", "ordering", "nnue"},
}};

template <typename Fn> inline void forEachTuneParam(Fn&& fn) {
	for (const auto& desc : TUNE_PARAM_DESCS)
		fn(desc);
}

inline const TuneParamDesc* findTuneParam(std::string_view name) {
	for (const auto& desc : TUNE_PARAM_DESCS)
		if (name == desc.name)
			return &desc;
	return nullptr;
}

// Freestyle NNUE-tuned default search parameters (matches SearchParams{}).
constexpr SearchParams makeFreestyleDefaultSearchParams() noexcept {
	return SearchParams{};
}

// Standard (exact-5, overlines do not win) NNUE-tuned default search parameters.
// Core pruning/ordering/LMR fields were tuned via 29-parameter SPSA strictly on
// bench/openings/stc_standard_256.json (Polyak-Ruppert average of the final 50 iterations).
// All tunable search/clock parameters are pinned explicitly here so future Freestyle
// tuning updates to SearchParams{} cannot silently drift Standard defaults.
constexpr SearchParams makeStandardDefaultSearchParams() noexcept {
	SearchParams p{};
	p.nnueValueScale = 95;
	p.razorMaxDepth = 14;
	p.razorBase = 64;
	p.razorQuad = 14;
	p.futilityMaxDepth = 23;
	p.futilityBase = 1;
	p.futilitySlope = 32;
	p.futilityTtSlope = 53;
	p.iirCutDepth = 8;
	p.iirReduction = 2;
	p.lmpDepthCoeff = 12;
	p.lmpBase = 1;
	p.trivialPruneDepth = 3;
	p.dispersedPruneDepth = 3;
	p.dispersedDistance = 2;
	p.qsearchQuietLimit = 5;
	p.aspirationMinDepth = 5;
	p.aspirationDeltaBase = 9;
	p.aspirationDeltaDiv = 39166;
	p.policySelfWeight = 83;
	p.policyOppWeight = 101;
	p.historyThreatDiv = 159;
	p.historyQuietDiv = 253;
	p.counterMoveBonus = 32;
	p.historyBonusQuad = 23;
	p.historyBonusLin = 75;
	p.historyBonusBias = 122;
	p.nnuePolicyWeight = 60;
	p.policyLmrBias = 465;
	p.policyLmrScale = 233;
	p.policyLmrMax = 540;
	p.policyLmr2dSlope = 45;
	p.policyLmrMaxSlope = 35;
	p.policyLmrTtPv = 100;
	p.policyLmrCutNode = 100;
	p.policyLmrNotImproving = 50;
	p.policyLmrGivesThreat = 100;
	p.policyLmrUselessDefend = 2;
	p.policyPruneMaxDepth = 16;
	p.policyPruneBias = 372;
	p.policyPruneSlope = 24;
	p.lmrDeeperBase = 45;
	p.lmrDeeperSlope = 2;
	p.singularMinDepth = 10;
	p.singularTtDepthMargin = 6;
	p.singularBetaSlope = 150;
	p.singularDepthPct = 50;
	p.singularDoubleExtMargin = 50;
	p.cont1HistoryPct = 100;
	p.cont2HistoryPct = 100;
	p.historyHighFailMargin = 100;
	p.historyMalusPct = 100;
	p.timeMovesToGo = 20;
	p.timeOptimumPct = 100;
	p.timeMaximumPct = 400;
	p.timeIterStopPct = 60;
	p.timePhaseAmpPct = 80;
	p.timePhaseCenter = 52;
	p.timePhaseWidth = 14;
	p.timeFallSlope = 60;
	p.timeStableSlope = 30;
	p.timeInstabPct = 150;
	return p;
}

// Renju (Black forbidden moves, dual Black/White NNUE weights) NNUE-tuned default search parameters.
// Core 12-parameter pruning/ordering/LMR fields were tuned via Fishtest SPSA (10,000 pairs @ 20+0.2,
// r_end=0.0025, Polyak-Ruppert tail 25%) strictly on bench/openings/stc_uho_renju.json and validated
// on STC (+6.85 ± 5.01 Elo, H1_ACCEPTED) and held-out LTC (+4.92 ± 3.89 Elo, H1_ACCEPTED).
// All tunable search/clock parameters are pinned explicitly here so future Freestyle
// tuning updates to SearchParams{} never silently drift Renju.
constexpr SearchParams makeRenjuDefaultSearchParams() noexcept {
	SearchParams p{};
	p.nnueValueScale = 94;
	p.razorMaxDepth = 14;
	p.razorBase = 44;
	p.razorQuad = 12;
	p.futilityMaxDepth = 24;
	p.futilityBase = 34;
	p.futilitySlope = 33;
	p.futilityTtSlope = 45;
	p.iirCutDepth = 7;
	p.iirReduction = 2;
	p.lmpDepthCoeff = 12;
	p.lmpBase = 1;
	p.trivialPruneDepth = 3;
	p.dispersedPruneDepth = 3;
	p.dispersedDistance = 2;
	p.qsearchQuietLimit = 5;
	p.aspirationMinDepth = 5;
	p.aspirationDeltaBase = 9;
	p.aspirationDeltaDiv = 40483;
	p.policySelfWeight = 83;
	p.policyOppWeight = 101;
	p.historyThreatDiv = 161;
	p.historyQuietDiv = 266;
	p.counterMoveBonus = 29;
	p.historyBonusQuad = 24;
	p.historyBonusLin = 73;
	p.historyBonusBias = 107;
	p.nnuePolicyWeight = 53;
	p.policyLmrBias = 482;
	p.policyLmrScale = 256;
	p.policyLmrMax = 500;
	p.policyLmr2dSlope = 45;
	p.policyLmrMaxSlope = 35;
	p.policyLmrTtPv = 100;
	p.policyLmrCutNode = 100;
	p.policyLmrNotImproving = 50;
	p.policyLmrGivesThreat = 100;
	p.policyLmrUselessDefend = 2;
	p.policyPruneMaxDepth = 16;
	p.policyPruneBias = 351;
	p.policyPruneSlope = 25;
	p.lmrDeeperBase = 45;
	p.lmrDeeperSlope = 2;
	p.singularMinDepth = 10;
	p.singularTtDepthMargin = 6;
	p.singularBetaSlope = 150;
	p.singularDepthPct = 50;
	p.singularDoubleExtMargin = 50;
	p.cont1HistoryPct = 100;
	p.cont2HistoryPct = 100;
	p.historyHighFailMargin = 100;
	p.historyMalusPct = 100;
	p.timeMovesToGo = 20;
	p.timeOptimumPct = 100;
	p.timeMaximumPct = 400;
	p.timeIterStopPct = 60;
	p.timePhaseAmpPct = 80;
	p.timePhaseCenter = 52;
	p.timePhaseWidth = 14;
	p.timeFallSlope = 60;
	p.timeStableSlope = 30;
	p.timeInstabPct = 150;
	return p;
}

// Per-rule default search parameters, indexed by Rule (Freestyle / Standard / Renju).
// Keeping all rule parameter tables in search_params.h lets rule.h stay a minimal rule-ID
// header and makes cross-rule parameter comparison and tuning self-contained.
inline constexpr std::array<SearchParams, RULE_NB> RULE_DEFAULT_SEARCH_PARAMS{{
	makeFreestyleDefaultSearchParams(), // Rule::Freestyle
	makeStandardDefaultSearchParams(),	// Rule::Standard
	makeRenjuDefaultSearchParams(),		// Rule::Renju
}};

constexpr const SearchParams& defaultSearchParams(Rule rule) noexcept {
	const size_t idx = static_cast<size_t>(rule);
	return RULE_DEFAULT_SEARCH_PARAMS[idx < RULE_NB ? idx : 0];
}

// Keep Freestyle defaults and TuneParamDesc::defaultValue strictly synchronized.
static_assert(
	[]() constexpr {
		const SearchParams& defaults = defaultSearchParams(Rule::Freestyle);
		for (const auto& desc : TUNE_PARAM_DESCS) {
			if (defaults.*(desc.field) != desc.defaultValue)
				return false;
		}
		return true;
	}(),
	"Freestyle defaultSearchParams must match TuneParamDesc::defaultValue");

// Ensure every rule's default search parameters stay within declared [minValue, maxValue] bounds.
static_assert(
	[]() constexpr {
		for (Rule rule : ALL_RULES) {
			const SearchParams& defaults = defaultSearchParams(rule);
			for (const auto& desc : TUNE_PARAM_DESCS) {
				const int v = defaults.*(desc.field);
				if (v < desc.minValue || v > desc.maxValue)
					return false;
			}
		}
		return true;
	}(),
	"All per-rule defaultSearchParams must stay within TuneParamDesc [minValue, maxValue]");

// Validate parameter catalog uniqueness, orthogonal tuneGroup values, and tuneScope consistency.
static_assert(
	[]() constexpr {
		for (size_t i = 0; i < TUNE_PARAM_DESCS.size(); ++i) {
			const auto& d = TUNE_PARAM_DESCS[i];
			const std::string_view name(d.name);
			const std::string_view cat(d.category);
			const std::string_view grp(d.tuneGroup);
			const std::string_view scope(d.tuneScope);
			if (name.empty() || cat.empty() || grp.empty() || d.step < 1 || d.minValue > d.maxValue)
				return false;
			const bool validScope =
				(scope == "shared" || scope == "nnue" || scope == "classical" || scope == "clock" || scope == "fixed");
			if (!validScope)
				return false;
			if ((grp == "fixed") != (scope == "fixed"))
				return false;
			if ((grp == "classical") != (scope == "classical"))
				return false;
			if ((grp == "time") != (scope == "clock"))
				return false;
			for (size_t j = i + 1; j < TUNE_PARAM_DESCS.size(); ++j) {
				if (name == TUNE_PARAM_DESCS[j].name)
					return false;
			}
		}
		return true;
	}(),
	"TUNE_PARAM_DESCS names must be unique with valid tuneGroup/tuneScope invariants");

// Resolve effective SearchParams from a base defaults snapshot, preserving any explicitly
// overridden parameter while letting all non-overridden fields inherit the defaults.
template <typename LookupOverride>
inline SearchParams resolveSearchParams(const SearchParams& defaults, LookupOverride&& lookupOverride) {
	SearchParams resolved = defaults;
	forEachTuneParam([&](const TuneParamDesc& desc) {
		if (std::optional<int> overridden = lookupOverride(std::string_view(desc.name)))
			resolved.*(desc.field) = *overridden;
	});
	return resolved;
}

template <typename LookupOverride> inline SearchParams resolveSearchParams(Rule rule, LookupOverride&& lookupOverride) {
	return resolveSearchParams(defaultSearchParams(rule), static_cast<LookupOverride&&>(lookupOverride));
}
