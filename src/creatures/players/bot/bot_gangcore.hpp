/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

#pragma once

// #256 raid approach: where a raid member walks to attack from, dependency-free so the engine
// (bot_combat.cpp gangApproach) and the offline simulator (tools/botnavsim `gangpz`) run the SAME code.
//
// Canary refuses any attack from inside a protection zone. The approach used to be "within 1 tile of
// the victim" with the stock walker, whose goal test knows no PZ and whose last resort is a random
// tile up to 5 away from the aim: next to a temple or a depot both can end inside the PZ, where the
// member stood for the rest of the raid. Here a tile is a goal only if it is OUTSIDE a PZ and has line
// of sight to the victim; walking THROUGH a PZ is allowed (a recruit often starts inside one) but
// costs extra, so an equally long way round is taken.

#include <cstddef>
#include <vector>

#include "creatures/players/bot/bot_pathcore.hpp"

namespace botnav {

inline constexpr int32_t GANG_PZ_STEP_COST = 30; // three ordinary steps per PZ tile crossed
inline constexpr size_t GANG_LEG_STEPS = 12; // one leg, then look again: the victim moves

// `Base` is an ordinary path Provider that also answers `bool inPz(const Position&) const`.
template <class Base>
struct GangApproachProvider : Base {
	int32_t tileWalkCost(const Position& p) const {
		const int32_t c = Base::tileWalkCost(p);
		return (c >= 0 && Base::inPz(p)) ? c + GANG_PZ_STEP_COST : c;
	}
	// Consulted by the kernel's goal test only (PathParams::clearSight).
	bool sightClear(const Position& from, const Position& to) const {
		return !Base::inPz(from) && Base::sightClear(from, to);
	}
};

// Path to a tile outside every PZ with line of sight to `victim`: next to it if there is one, else
// within 4, else within `maxRange`. Empty path + true = the start tile already is such a tile.
template <class Provider>
bool findGangApproach(const Position& from, const Position& victim, int32_t maxRange, int32_t maxSearchDist,
                      const Provider& prov, PathNodePool& pool, std::vector<Position>& path) {
	PathParams pp;
	pp.fullPathSearch = true;
	pp.allowDiagonal = true;
	pp.clearSight = true;
	pp.maxSearchDist = maxSearchDist;
	pp.minTargetDist = 1; // never the victim's own tile
	for (const int32_t d : { 1, 4, maxRange }) {
		if (d > maxRange) {
			continue;
		}
		pp.maxTargetDist = d;
		if (findPath(from, victim, path, pp, prov, pool)) {
			return true;
		}
	}
	path.clear();
	return false;
}

} // namespace botnav
