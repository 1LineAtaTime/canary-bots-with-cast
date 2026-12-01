/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

#pragma once

// ============================================================================
// bot_chasecore.hpp -- #352 combat movement kernel. Dependency-free (position.hpp + std only), so the
// engine and the offline simulator (tools/botnavsim `chasetrim`) run the SAME code.
//
// A walk list (dirList of the path searches, botPathToDirs, Creature::listWalkDir) is stored LAST STEP
// FIRST: the searches walk the parent chain back from the goal, and Creature::getNextStep pops the BACK.
// So the next step is dirs.back(), `dirs.resize(n)` keeps the END of the path, and a forward loop over
// the list visits tiles the walk never touches. Trim and scan walk lists only through these helpers.
// ============================================================================

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "creatures/players/bot/bot_walksync.hpp"

namespace botnav {

	// Visits the tiles of a walk in walking order (start excluded). Stops and returns true at the first
	// tile `pred` accepts.
	template <class Pred>
	inline bool anyWalkTile(const Position& start, const std::vector<Direction>& dirs, Pred&& pred) {
		Position p = start;
		for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) {
			p = walkStep(*it, p);
			if (pred(p)) {
				return true;
			}
		}
		return false;
	}

	// Keeps the first `n` steps of a path.
	inline void keepFirstSteps(std::vector<Direction>& dirs, size_t n) {
		if (dirs.size() > n) {
			dirs.erase(dirs.begin(), dirs.end() - static_cast<std::ptrdiff_t>(n));
		}
	}

	// Keeps the first `n` steps of a path, cut before the first tile `stop` accepts.
	template <class Pred>
	inline void keepFirstSteps(std::vector<Direction>& dirs, size_t n, const Position& start, Pred&& stop) {
		keepFirstSteps(dirs, n);
		size_t ok = 0;
		anyWalkTile(start, dirs, [&](const Position& p) {
			if (stop(p)) {
				return true;
			}
			ok++;
			return false;
		});
		keepFirstSteps(dirs, ok);
	}

	// Where a keep-distance bot may stand relative to its target: never farther than `reach` (what it can
	// hit from), never nearer than keepDist unless reach itself is shorter.
	struct HoldBand {
		int32_t lo = 1;
		int32_t hi = 1;
		bool contains(int32_t dist) const {
			return dist >= lo && dist <= hi;
		}
	};

	inline HoldBand holdBand(int32_t keepDist, int32_t reach) {
		HoldBand b;
		b.hi = std::max<int32_t>(1, reach);
		b.lo = std::clamp<int32_t>(keepDist, 1, b.hi);
		return b;
	}

	// What a bot can hit from: its vocation's range, less when the weapon in hand does not shoot that far
	// (a level 20-79 paladin's spears reach 3, not 5). weaponRange <= 1 = no ranged weapon in hand, or one whose
	// item data has no range (ItemType's default is 1, e.g. the eldritch wand): the vocation's range then, or
	// a mage whose spells reach 3 would walk up to its target.
	inline int32_t hitReach(int32_t vocationRange, int32_t weaponRange) {
		const int32_t voc = std::max<int32_t>(1, vocationRange);
		return weaponRange > 1 ? std::min(voc, weaponRange) : voc;
	}

} // namespace botnav
