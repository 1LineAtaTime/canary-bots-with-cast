/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

#pragma once

// ============================================================================
// bot_lookaheadcore.hpp -- #425 the waypoint follower's look-ahead skip, dependency-free (std only), so
// the engine (followWaypoints / advanceHuntWaypoint) and the offline simulator (tools/botnavsim
// `lookahead`) run the SAME scan.
//
// A bot that drifted past the waypoint it is walking to (a chase in a fight) skips ahead to the
// FARTHEST later row within `matchDist` (Chebyshev) of it, scanning at most `maxAhead` rows. The scan
// stops at:
//   - #344 an action row (floor change, door, lever/use_with, machete, NPC, teleport): it only runs on
//     arrival, so skipping past one loses it ("held" when a later row was in range);
//   - a floor change (the next row on another floor) or a row off the bot's floor;
//   - #413 a row farther from the bot than both `spurMin` and the row being walked to, when a later row
//     is in range: the route leaves and comes back (an out-and-back spur ahead of the bot);
//   - #425 a match whose skip would cut the TIP of an out-and-back spur the bot is inside of
//     (tipCut below). The #413 rule is a pure distance floor and loses to a bot standing between two
//     close rows: 1278's bot at (32856,32500,9), 3 tiles from the tip row 521 and 4 from 522, skipped
//     both to 523 (3 tiles) on the return leg.
// ============================================================================

#include <algorithm>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace botla {

	struct Pt {
		int32_t x = 0;
		int32_t y = 0;
		int32_t z = 0;
	};

	enum class Kind : uint8_t {
		PLAIN, // node / stand
		BARRIER, // #344 action row (door, use_with, machete, action, npc_interact, teleport)
		FLOOR_CHANGE, // ladder, rope, hole, stairs, levitate (a barrier too)
	};

	struct Row {
		Pt p;
		Kind kind = Kind::PLAIN;
	};

	inline int32_t cheb(const Pt& a, const Pt& b) {
		return std::max(std::abs(a.x - b.x), std::abs(a.y - b.y));
	}

	struct Params {
		int32_t matchDist = 3; // PATROL_LOOKAHEAD_DIST
		int32_t maxAhead = 8; // PATROL_LOOKAHEAD_MAX
		int32_t spurMin = 4; // PATROL_LOOKAHEAD_SPUR_MIN (#413 / #420)
		bool tipGuard = true; // #425
		int32_t tipLookback = 8; // rows behind the cursor searched for the spur's base
		int32_t tipMargin = 5; // the tip must reach this much farther from the base than the match does
		int32_t tipMaxGap = 50; // a longer step between two rows is a jump (a teleport tile), not a walk
	};

	struct Result {
		int32_t skipTo = -1; // the row to skip to, -1 = none
		// #344: an action row stopped the scan while a row past it was in range
		int32_t heldBarrier = -1;
		int32_t heldWouldSkipTo = -1;
		// #413: a far row stopped the scan while a row past it was in range
		int32_t spurRow = -1;
		int32_t spurDist = 0;
		int32_t spurLimit = 0;
		int32_t spurWouldSkipTo = -1;
		// #425: a match refused because the skip would cut a spur tip
		int32_t tipRow = -1;
		int32_t tipBase = -1;
		int32_t tipDist = 0; // tip's distance from the base
		int32_t tipMatchDist = 0; // the refused match's distance from the base
		int32_t tipBotDist = 0; // the bot's distance from the base
		int32_t tipWouldSkipTo = -1;
	};

	// #425: would skipping from `cur` to `j` (rows cur..j-1 skipped) cut the tip of an out-and-back spur
	// the bot has not reached yet?
	//   base = the row behind the cursor (same floor, at most tipLookback back, no floor change or jump
	//          between) nearest to row j: where the route comes back to. With no row behind, the cursor.
	//   tip  = the skipped row farthest from the base.
	// A spur: the tip reaches more than tipMargin tiles farther from the base than row j does (the route
	// goes out and comes back), and the bot is still nearer the base than the tip (it has not been out
	// there). A drift along the route never trips it: the skipped rows lie between the base and row j.
	// A drift across a wide U-bend or a room corner does not either: row j is as far from the base as the
	// corner is. Purely geometric, so no distance floor and no off-by-one.
	template <class RowAt>
	inline bool tipCut(const Pt& bot, size_t cur, size_t j, RowAt&& rowAt, const Params& prm, Result& out) {
		const Pt target = rowAt(j).p;
		int32_t base = -1;
		int32_t baseToTarget = INT_MAX;
		const size_t lo = cur > static_cast<size_t>(prm.tipLookback) ? cur - static_cast<size_t>(prm.tipLookback) : 0;
		for (size_t p = cur; p-- > lo;) {
			const Row r = rowAt(p);
			if (r.p.z != bot.z || r.kind == Kind::FLOOR_CHANGE || cheb(r.p, rowAt(p + 1).p) > prm.tipMaxGap) {
				break;
			}
			const int32_t d = cheb(r.p, target);
			if (d < baseToTarget) {
				baseToTarget = d;
				base = static_cast<int32_t>(p);
			}
		}
		const Pt basePos = rowAt(base >= 0 ? static_cast<size_t>(base) : cur).p;
		int32_t tipD = -1;
		size_t tip = cur;
		for (size_t k = cur; k < j; ++k) {
			const int32_t d = cheb(basePos, rowAt(k).p);
			if (d > tipD) {
				tipD = d;
				tip = k;
			}
		}
		const int32_t matchD = cheb(basePos, target);
		const int32_t botD = cheb(basePos, bot);
		if (tipD <= matchD + prm.tipMargin || botD >= tipD) {
			return false;
		}
		out.tipRow = static_cast<int32_t>(tip);
		out.tipBase = base >= 0 ? base : static_cast<int32_t>(cur);
		out.tipDist = tipD;
		out.tipMatchDist = matchD;
		out.tipBotDist = botD;
		out.tipWouldSkipTo = static_cast<int32_t>(j);
		return true;
	}

	// The look-ahead scan. `rowAt(i)` returns row i (0 <= i < n); `cur` is the row being walked to.
	template <class RowAt>
	inline Result scan(const Pt& bot, size_t cur, size_t n, RowAt&& rowAt, const Params& prm) {
		Result out;
		const size_t scanLimit = std::min(cur + static_cast<size_t>(prm.maxAhead), n);
		for (size_t i = cur + 1; i < scanLimit; ++i) {
			const Row row = rowAt(i);
			if (row.kind != Kind::PLAIN) {
				if (row.kind == Kind::BARRIER) {
					for (size_t j = i + 1; j < scanLimit; ++j) {
						const Row rj = rowAt(j);
						if (rj.p.z == bot.z && cheb(bot, rj.p) <= prm.matchDist) {
							out.heldBarrier = static_cast<int32_t>(i);
							out.heldWouldSkipTo = static_cast<int32_t>(j);
							break;
						}
					}
				}
				break;
			}
			if (i + 1 < n && rowAt(i + 1).p.z != row.p.z) {
				break;
			}
			if (row.p.z != bot.z) {
				break;
			}
			// #413: an out-and-back spur ahead -- a later nearby row is the way back, not a drift.
			const int32_t limit = std::max(prm.spurMin, cheb(bot, rowAt(cur).p));
			const int32_t d = cheb(bot, row.p);
			if (d > limit) {
				for (size_t j = i + 1; j < scanLimit; ++j) {
					const Row rj = rowAt(j);
					if (rj.p.z == bot.z && cheb(bot, rj.p) <= prm.matchDist) {
						out.spurRow = static_cast<int32_t>(i);
						out.spurDist = d;
						out.spurLimit = limit;
						out.spurWouldSkipTo = static_cast<int32_t>(j);
						break;
					}
				}
				break;
			}
			if (d <= prm.matchDist) {
				if (prm.tipGuard && tipCut(bot, cur, i, rowAt, prm, out)) {
					break;
				}
				out.skipTo = static_cast<int32_t>(i); // keep scanning: the FARTHEST match wins
			}
		}
		return out;
	}

} // namespace botla
