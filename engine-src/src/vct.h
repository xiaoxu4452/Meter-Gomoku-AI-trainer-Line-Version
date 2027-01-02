// SPDX-License-Identifier: GPL-3.0-only
//
// OneFox: Budgeted, zero-false-positive VCT (Victory by Continuous Threats) solver.
//
// Proof calculus (after Victor Allis's threat-space formalism and the validated
// reference semantics in jasonyandell/gomoku's vcf.py / threes_ref.py):
//  1. Budget (node count, depth) and branching caps truncate ONLY attacker (OR)
//     options. Defender (AND) reply sets are NEVER truncated.
//  2. Hitting a budget/depth cap always returns "unproven" and unwinds immediately;
//     "unproven" is never treated as "safe".
//  3. Forcing threes require passing the defender tempo guard (defender must have
//     no four-making or five-making reply on the next move). Given tempo safety,
//     any defender reply outside the union of {f} U comps over all threatened open
//     fours leaves one open four intact and has no defender four/five on the board,
//     so the open four is unstoppable. Requiring a win over the full bounded reply
//     union therefore proves a forced win with zero false positives.
//
// Scope: Freestyle 15x15 (overlines count as five; no forbidden moves).
// Header-only so CMake / MinGW build scripts need no source-list edits.

#ifndef ONEFOX_VCT_H
#define ONEFOX_VCT_H

#include "common.h"
#include <atomic>
#include <chrono>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>
#include <string>
#include <cstdio>

namespace vct {

constexpr int GRID = 32;
constexpr int GRID_CELLS = GRID * GRID;
constexpr int OFF = 6; // padded border >= 6 so +/-4 offsets from any board cell stay in-bounds

inline int padIndex(int x, int y) {
	return (y + OFF) * GRID + (x + OFF);
}

struct SolveResult {
	bool win = false;
	Square move = Square::NONE; // proven winning first move (only meaningful when win == true)
	std::vector<Square> pv;     // concrete winning line [att1, def1, att2, ...] ending on attacker's five
	int nodes = 0;
	bool hitCap = false;
};

class Solver {
public:
	std::vector<std::string> cert;
	void set_cancel_flag(const std::atomic<bool>* f) { cancelFlag_ = f; }
	void set_time_budget_ms(int ms) { timeBudgetMs_ = ms > 0 ? ms : 0; if (timeBudgetMs_ > 0) deadline_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeBudgetMs_); }

	Solver() {
		// Precompute 24 Chebyshev-radius-2 neighbor offsets and 32 collinear +/-1..4 offsets.
		int n = 0;
		for (int dy = -2; dy <= 2; ++dy)
			for (int dx = -2; dx <= 2; ++dx)
				if (dx != 0 || dy != 0)
					neigh2Off[n++] = dy * GRID + dx;
		int m = 0;
		constexpr int STRIDES[4] = {1, GRID, GRID + 1, GRID - 1};
		for (int d = 0; d < 4; ++d)
			for (int k = 1; k <= 4; ++k) {
				collinearOff[m++] = k * STRIDES[d];
				collinearOff[m++] = -k * STRIDES[d];
			}
	}

	// Build from a live Momoku position for `attacker` to move.
	template <typename PosT>
	SolveResult solve(const PosT& pos, Piece attacker, int maxDepth, int maxNodes, int maxThreeBranch) {
		uint8_t cells[225];
		const int gs = std::min(15, pos.gameSize());
		for (int y = 0; y < gs; ++y)
			for (int x = 0; x < gs; ++x) {
				Piece p = pos[Square(x, y)];
				cells[y * 15 + x] = (p == Empty || p == Invalid) ? 0 : (p == attacker ? 1 : 2);
			}
		return solveBoard(cells, maxDepth, maxNodes, maxThreeBranch);
	}

	// Pure array entry point: cells[y*15+x] is 0=empty, 1=attacker, 2=defender.
	SolveResult solveBoard(const uint8_t* cells, int maxDepth, int maxNodes, int maxThreeBranch) {
		SolveResult res;
		cert.clear();
		maxDepth_ = std::max(1, maxDepth);
		maxNodes_ = std::max(64, maxNodes);
		maxThreeBranch_ = std::clamp(maxThreeBranch, 1, MAX_THREE_CAP);

		resetBoard(cells);

		// Terminal guards mirroring reference (engine normally only calls on non-terminal boards):
		// if defender already has 5, attacker has no forced win; if attacker already has 5, win is immediate.
		if (boardHasFive<2>())
			return res;
		if (boardHasFive<1>()) {
			for (int idx = 0; idx < GRID_CELLS; ++idx)
				if (b[idx] == 0) {
					const int x = (idx & (GRID - 1)) - OFF;
					const int y = (idx / GRID) - OFF;
					res.win = true;
					res.move = Square(x, y);
					return res;
				}
			return res;
		}

		const int winSq = attack(1);
		if (winSq >= 0) {
			res.win = true;
			// Extract a concrete shortest-principal line in a fresh solver instance so PV tracking
			// never perturbs main search. Root move comes from the PV line so line[0] == move.
			Solver pvSolver;
			pvSolver.maxDepth_ = maxDepth_;
			pvSolver.maxNodes_ = maxNodes_ * 2 + 100000;
			pvSolver.maxThreeBranch_ = maxThreeBranch_;
			pvSolver.resetBoard(cells);
			pvSolver.set_time_budget_ms(2000);
			std::vector<int> pvIdx;
			pvSolver.attack(1, &pvIdx);
			for (const int sq : pvIdx)
				res.pv.emplace_back((sq & (GRID - 1)) - OFF, (sq / GRID) - OFF);
			if (!res.pv.empty()) {
				res.move = res.pv[0];
			} else {
				const int x = (winSq & (GRID - 1)) - OFF;
				const int y = (winSq / GRID) - OFF;
				res.move = Square(x, y);
			}
		}
		res.nodes = nodes_;
		res.hitCap = hitCap_ || overCap();
		return res;
	}

	void addCert(int depth, const char* tag, int m, int a, int b) {
		char buf[128];
		std::snprintf(buf, sizeof(buf), "d=%d %-5s m=(%d,%d) a=%d b=%d", depth, tag, (m & 31) - OFF, (m >> 5) - OFF, a, b);
		cert.emplace_back(buf);
	}

private:
	void resetBoard(const uint8_t* cells) {
		std::memset(b, 3, sizeof(b)); // 3 = border wall (never empty, never an attacker/defender stone)
		for (int y = 0; y < 15; ++y)
			for (int x = 0; x < 15; ++x)
				b[padIndex(x, y)] = 0;
		std::memset(seenStamp, 0, sizeof(seenStamp));
		std::memset(replyMark, 0, sizeof(replyMark));
		stampGen_ = 0;
		replyStampGen_ = 0;
		nodes_ = 0;
		hitCap_ = false;
		occN_ = 0;
		deadline_ = {};
		timeBudgetMs_ = 0;
		for (int y = 0; y < 15; ++y)
			for (int x = 0; x < 15; ++x) {
				const uint8_t v = cells[y * 15 + x];
				if (v != 1 && v != 2)
					continue;
				const int idx = padIndex(x, y);
				b[idx] = v;
				occList[occN_++] = idx;
			}
	}

	static constexpr int MAX_THREE_CAP = 16;
	static constexpr int MAX_TRACK_DEPTH = 32;
	static constexpr uint8_t DIRS_S[4] = {1, GRID, GRID + 1, GRID - 1};

	uint8_t b[GRID_CELLS] = {};
	int occList[230] = {};
	int occN_ = 0;

	uint32_t seenStamp[GRID_CELLS] = {};
	uint32_t stampGen_ = 0;
	uint32_t replyMark[GRID_CELLS] = {};
	uint32_t replyStampGen_ = 0;

	int neigh2Off[24] = {};
	int collinearOff[32] = {};

	int maxDepth_ = 7;
	int maxNodes_ = 20000;
	int maxThreeBranch_ = 6;
	int nodes_ = 0;
	bool hitCap_ = false;
	const std::atomic<bool>* cancelFlag_ = nullptr;
	int timeBudgetMs_ = 0;
	std::chrono::steady_clock::time_point deadline_{};
	bool overCap() const {
		if (nodes_ >= maxNodes_) return true;
		if (cancelFlag_ && cancelFlag_->load(std::memory_order_relaxed)) return true;
		if (timeBudgetMs_ > 0 && (nodes_ & 1023) == 0 && std::chrono::steady_clock::now() >= deadline_) return true;
		return false;
	}

	struct FourEntry {
		int m;
		int nComps;
		int c0; // first completion square
	};
	struct ThreatSet {
		uint16_t cells[8];
		uint8_t n;
	};
	struct ThreeEntry {
		int m;
		int numThreats;
		int storedThreats; // == numThreats (never truncated, needed for sound reply union)
		ThreatSet t[32];   // at most 32 collinear follow-up squares -> at most 32 threats
	};

	// Per-depth workspace allocated once inside the heap-allocated Solver object.
	FourEntry fourBuf[MAX_TRACK_DEPTH][120];
	ThreeEntry topThreeBuf[MAX_TRACK_DEPTH][MAX_THREE_CAP];
	ThreeEntry scratchThree_;
	int candBuf[MAX_TRACK_DEPTH][225];
	int replyList[64];

	static inline int popcnt16(unsigned int v) {
		return __builtin_popcount(v & 0xFFFFu);
	}

	template <int WHO>
	bool boardHasFive() const {
		for (int i = 0; i < occN_; ++i) {
			const int p = occList[i];
			if (b[p] == WHO && makesFiveThrough<WHO>(p))
				return true;
		}
		return false;
	}

	template <int WHO, int S>
	static inline void line9Fixed(const uint8_t* bp, int p, unsigned int& own9, unsigned int& empty9) {
		own9 = 0;
		empty9 = 0;
		const int base = p - 4 * S;
#pragma GCC unroll 9
		for (int k = 0; k < 9; ++k) {
			const uint8_t v = bp[base + k * S];
			own9 |= static_cast<unsigned int>(v == WHO) << k;
			empty9 |= static_cast<unsigned int>(v == 0) << k;
		}
	}

	static inline bool fiveIn9(unsigned int own9) {
		return ((own9 & 0x1Fu) == 0x1Fu) || (((own9 >> 1) & 0x1Fu) == 0x1Fu) ||
			   (((own9 >> 2) & 0x1Fu) == 0x1Fu) || (((own9 >> 3) & 0x1Fu) == 0x1Fu) ||
			   (((own9 >> 4) & 0x1Fu) == 0x1Fu);
	}

	template <int WHO, int S>
	static inline bool makesFiveFixed(const uint8_t* bp, int p) {
		unsigned int o, e;
		line9Fixed<WHO, S>(bp, p, o, e);
		return fiveIn9(o);
	}

	template <int WHO, int S>
	static inline int completionsFixed(const uint8_t* bp, int p, int* outCells, int& n) {
		unsigned int own9, empty9;
		line9Fixed<WHO, S>(bp, p, own9, empty9);
#pragma GCC unroll 5
		for (int w = 0; w < 5; ++w) {
			const unsigned int wn = (own9 >> w) & 0x1Fu;
			const unsigned int emptyWin = (empty9 >> w) & 0x1Fu;
			if (__builtin_popcount(wn) == 4 && emptyWin != 0) {
				const int k = w + __builtin_ctz(emptyWin);
				const int target = (p - 4 * S) + k * S;
				bool dup = false;
				for (int j = 0; j < n; ++j)
					if (outCells[j] == target) {
						dup = true;
						break;
					}
				if (!dup)
					outCells[n++] = target;
			}
		}
		return n;
	}

	template <int WHO>
	bool makesFiveThrough(int p) const {
		return makesFiveFixed<WHO, 1>(b, p) || makesFiveFixed<WHO, GRID>(b, p) ||
			   makesFiveFixed<WHO, GRID + 1>(b, p) || makesFiveFixed<WHO, GRID - 1>(b, p);
	}

	template <int WHO>
	inline int completionsThrough(int p, int* outCells) const {
		int n = 0;
		completionsFixed<WHO, 1>(b, p, outCells, n);
		completionsFixed<WHO, GRID>(b, p, outCells, n);
		completionsFixed<WHO, GRID + 1>(b, p, outCells, n);
		completionsFixed<WHO, GRID - 1>(b, p, outCells, n);
		return n;
	}

	// genCandidates writes into caller-provided buffer so nested calls never clobber parent buffers.
	inline int genCandidatesInto(int* outCands) {
		++stampGen_;
		if (stampGen_ == 0xFFFFFFFFu) {
			std::memset(seenStamp, 0, sizeof(seenStamp));
			stampGen_ = 1;
		}
		int n = 0;
		for (int i = 0; i < occN_; ++i) {
			const int s = occList[i];
			for (int k = 0; k < 24; ++k) {
				const int c = s + neigh2Off[k];
				if (b[c] == 0 && seenStamp[c] != stampGen_) {
					seenStamp[c] = stampGen_;
					outCands[n++] = c;
				}
			}
		}
		return n;
	}

	// Defender tempo guard: can side WHO make a four or a five on the next move?
	// (Either completes five immediately, or creates a position with >=1 five-completion.)
	template <int WHO>
	inline bool sideHasFourOrFive() {
		int cands[225];
		const int nCand = genCandidatesInto(cands);
		for (int i = 0; i < nCand; ++i) {
			const int c = cands[i];
			if (b[c] != 0)
				continue;
			b[c] = static_cast<uint8_t>(WHO);
			if (makesFiveThrough<WHO>(c)) {
				b[c] = 0;
				return true;
			}
			int comps[8];
			const int nc = completionsThrough<WHO>(c, comps);
			b[c] = 0;
			if (nc >= 1)
				return true;
		}
		return false;
	}

	// OR-node: attacker (side 1) to move. Returns proven winning square >= 0, or -1.
	int attack(int depth, std::vector<int>* pv = nullptr) {
		++nodes_;
		if (overCap() || depth > maxDepth_) {
			hitCap_ = true;
			return -1;
		}
		const int level = std::min(depth - 1, MAX_TRACK_DEPTH - 1);
		int* cands = candBuf[level];
		const int nCand = genCandidatesInto(cands);

		// Defender immediate five-completions: placing attacker stone m can only affect a
		// completion window by occupying its sole empty cell m == w (the other 4 cells are
		// defender stones), so defender still has an immediate five after m iff:
		// nDefFives >= 2 OR (nDefFives == 1 && defFirstFive != m).
		int nDefFives = 0;
		int defFirstFive = -1;
		for (int i = 0; i < nCand && nDefFives < 2; ++i) {
			const int c = cands[i];
			if (b[c] != 0)
				continue;
			b[c] = 2;
			const bool five = makesFiveThrough<2>(c);
			b[c] = 0;
			if (five) {
				if (nDefFives == 0)
					defFirstFive = c;
				++nDefFives;
			}
		}
		auto defenderImmediateFiveAfter = [&](int m) {
			return nDefFives >= 2 || (nDefFives == 1 && defFirstFive != m);
		};

		// 1. Immediate five for attacker.
		FourEntry* fours = fourBuf[level];
		int nFours = 0;
		for (int i = 0; i < nCand; ++i) {
			const int m = cands[i];
			b[m] = 1;
			if (makesFiveThrough<1>(m)) {
				addCert(depth, "FIVE", m, -1, 0);
				b[m] = 0;
				if (pv) pv->assign(1, m);
				return m;
			}
			int comps[8];
			const int nc = completionsThrough<1>(m, comps);
			b[m] = 0;
			if (nc >= 1 && nFours < 120)
				fours[nFours++] = {m, nc, comps[0]};
		}

		// Sort fours: double/open four (nComps >= 2) first (insertion sort, small list).
		for (int i = 1; i < nFours; ++i) {
			FourEntry key = fours[i];
			int j = i - 1;
			const int ka = (key.nComps >= 2) ? 1 : 0;
			while (j >= 0 && (((fours[j].nComps >= 2) ? 1 : 0) < ka)) {
				fours[j + 1] = fours[j];
				--j;
			}
			fours[j + 1] = key;
		}

		// 2. Fours (forced single-block recursion; double-four is an immediate win).
		for (int i = 0; i < nFours; ++i) {
			const int m = fours[i].m;
			const int nc = fours[i].nComps;
			const int block = fours[i].c0;
			b[m] = 1;
			occList[occN_++] = m;
			if (defenderImmediateFiveAfter(m)) {
				--occN_;
				b[m] = 0;
				continue;
			}
			if (nc >= 2) {
				addCert(depth, "DBL4", m, block, nc);
				--occN_;
				b[m] = 0;
				if (pv) {
					pv->assign(1, m);
					b[m] = 1;
					int comps2[8];
					const int n2 = completionsThrough<1>(m, comps2);
					int dSq = block, fSq = -1;
					b[dSq] = 2;
					for (int k = 0; k < n2; ++k) {
						const int c2 = comps2[k];
						if (b[c2] != 0) continue;
						b[c2] = 1;
						if (makesFiveThrough<1>(c2)) { b[c2] = 0; fSq = c2; break; }
						b[c2] = 0;
					}
					b[dSq] = 0;
					b[m] = 0;
					if (fSq >= 0) pv->push_back(dSq), pv->push_back(fSq);
				}
				return m;
			}
			b[block] = 2;
			occList[occN_++] = block;
			std::vector<int> subPv;
			const int sub = attack(depth + 1, pv ? &subPv : nullptr);
			--occN_;
			b[block] = 0;
			--occN_;
			b[m] = 0;
			if (sub >= 0) {
				if (pv) {
					pv->push_back(m);
					pv->push_back(block);
					pv->insert(pv->end(), subPv.begin(), subPv.end());
				}
				return m;
			}
			if (overCap()) {
				hitCap_ = true;
				return -1;
			}
		}

		// 3. Forcing threes: keep only the best `maxThreeBranch_` by threat count.
		ThreeEntry* topThrees = topThreeBuf[level];
		int nTop = 0;
		for (int i = 0; i < nCand; ++i) {
			const int m = cands[i];
			bool isFour = false;
			for (int j = 0; j < nFours; ++j)
				if (fours[j].m == m) {
					isFour = true;
					break;
				}
			if (isFour)
				continue;

			b[m] = 1;
			occList[occN_++] = m;
			// Soundness: must not hand defender an immediate five (already on board).
			if (defenderImmediateFiveAfter(m)) {
				--occN_;
				b[m] = 0;
				continue;
			}
			// Open-four threats reachable from follow-ups collinear with m.
			ThreeEntry* tmp = &scratchThree_;
			tmp->m = m;
			tmp->numThreats = 0;
			for (int k = 0; k < 32; ++k) {
				const int f = m + collinearOff[k];
				if (b[f] != 0)
					continue;
				b[f] = 1;
				int comps[8];
				const int nc = completionsThrough<1>(f, comps);
				b[f] = 0;
				if (nc >= 2 && tmp->numThreats < 32) {
					ThreatSet& ts = tmp->t[tmp->numThreats++];
					ts.n = 0;
					ts.cells[ts.n++] = f;
					for (int j = 0; j < nc && ts.n < 8; ++j) {
						bool dup = false;
						for (int q = 0; q < ts.n; ++q)
							if (ts.cells[q] == comps[j]) {
								dup = true;
								break;
							}
						if (!dup)
							ts.cells[ts.n++] = comps[j];
					}
				}
			}
			const int nThreats = tmp->numThreats;
			--occN_;
			b[m] = 0;
			if (nThreats == 0)
				continue;

			// Insert into topThrees (sorted descending by numThreats, size <= maxThreeBranch_).
			if (nTop < maxThreeBranch_ || nThreats > topThrees[nTop - 1].numThreats) {
				const int insertPosMax = std::min(nTop, maxThreeBranch_ - 1);
				int pos = insertPosMax;
				while (pos > 0 && topThrees[pos - 1].numThreats < nThreats) {
					if (pos < maxThreeBranch_)
						topThrees[pos] = topThrees[pos - 1];
					--pos;
				}
				topThrees[pos] = *tmp;
				topThrees[pos].storedThreats = nThreats;
				if (nTop < maxThreeBranch_)
					++nTop;
			}
		}

		// Precompute tempo guard independently per three after placing m.
		for (int t = 0; t < nTop; ++t) {
			const int m = topThrees[t].m;
			const int nTh = topThrees[t].storedThreats;
			b[m] = 1;
			occList[occN_++] = m;

			if (sideHasFourOrFive<2>()) {
				--occN_;
				b[m] = 0;
				continue;
			}

			// Fast disjoint-threat win: two threats with disjoint defeating sets.
			bool disjoint = false;
			for (int i = 0; i < nTh && !disjoint; ++i) {
				for (int j = i + 1; j < nTh; ++j) {
					const ThreatSet& A = topThrees[t].t[i];
					const ThreatSet& B = topThrees[t].t[j];
					bool overlap = false;
					for (int a = 0; a < A.n; ++a)
						for (int bIdx = 0; bIdx < B.n; ++bIdx)
							if (A.cells[a] == B.cells[bIdx]) {
								overlap = true;
								break;
							}
					if (!overlap) {
						disjoint = true;
						break;
					}
				}
			}
			if (disjoint) {
				addCert(depth, "FORK3", m, -1, nTh);
				--occN_;
				b[m] = 0;
				if (pv) {
					int dSq = -1;
					for (int q = 0; q < topThrees[t].t[0].n; ++q) {
						const int candD = topThrees[t].t[0].cells[q];
						if (b[candD] == 0) { dSq = candD; break; }
					}
					pv->push_back(m);
					if (dSq >= 0) {
						b[m] = 1; b[dSq] = 2;
						std::vector<int> subPv;
						const int sub = attack(depth + 1, &subPv);
						b[dSq] = 0; b[m] = 0;
						if (sub >= 0) {
							pv->push_back(dSq);
							pv->insert(pv->end(), subPv.begin(), subPv.end());
						}
					}
				}
				return m;
			}

			// Bounded sound reply union = U ({f} U comps), restricted to still-empty squares.
			++replyStampGen_;
			if (replyStampGen_ == 0xFFFFFFFFu) {
				std::memset(replyMark, 0, sizeof(replyMark));
				replyStampGen_ = 1;
			}
			int nReplies = 0;
			for (int i = 0; i < nTh; ++i)
				for (int j = 0; j < topThrees[t].t[i].n; ++j) {
					const int sq = topThrees[t].t[i].cells[j];
					if (b[sq] == 0 && replyMark[sq] != replyStampGen_) {
						replyMark[sq] = replyStampGen_;
						replyList[nReplies++] = sq;
					}
				}

			if (nReplies == 0) {
				--occN_;
				b[m] = 0;
				continue;
			}

			// AND-node: attacker must win against EVERY sound defender reply. Never truncate.
			if (depth + 1 > maxDepth_) {
				--occN_;
				b[m] = 0;
				continue;
			}
			bool allWin = true;
			int bestD = -1;
			std::vector<int> bestSubPv;
			for (int r = 0; r < nReplies; ++r) {
				const int d = replyList[r];
				b[d] = 2;
				occList[occN_++] = d;
				bool five = makesFiveThrough<2>(d);
				int sub = -1;
				std::vector<int> subPv;
				if (!five)
					sub = attack(depth + 2, pv ? &subPv : nullptr); // mirrors reference: _vct_defend(+1) -> _vct_attack(+1)
				--occN_;
				b[d] = 0;
				if (five || sub < 0) {
					allWin = false;
					break;
				}
				if (pv && subPv.size() >= bestSubPv.size()) {
					bestD = d;
					bestSubPv = std::move(subPv);
				}
			}
			--occN_;
			b[m] = 0;

			if (allWin) {
				if (pv && bestD >= 0) {
					pv->push_back(m);
					pv->push_back(bestD);
					pv->insert(pv->end(), bestSubPv.begin(), bestSubPv.end());
				}
				return m;
			}
			if (overCap()) {
				hitCap_ = true;
				return -1;
			}
		}

		return -1;
	}
};

} // namespace vct

#endif // ONEFOX_VCT_H
