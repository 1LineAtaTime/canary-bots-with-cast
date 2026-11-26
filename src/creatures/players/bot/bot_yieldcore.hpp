/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

#pragma once

// #166 bot-to-bot yield: the step-aside search, dependency-free so the engine (bot_nav.cpp
// findYieldStep) and the offline simulator (tools/botnavsim `corridor`) run the SAME code.
//
// A bot standing in another bot's way looks for the NEAREST tile it can reach that is not on the
// other bot's path (and is not the other bot's own tile). Breadth-first over 8-neighbours, bounded
// by depth and node count, so in a dead-end corridor whose every tile lies on the other bot's path it
// finds nothing and the other bot is the one that has to give way.

#include <algorithm>
#include <cstdint>
#include <unordered_set>
#include <vector>

#include "game/movement/position.hpp"

namespace botnav {

inline uint64_t yieldPack(const Position& p) {
	return (static_cast<uint64_t>(p.x) << 32) | (static_cast<uint64_t>(p.y) << 16) | p.z;
}

// `open(from, to)`: may the yielding bot step from `from` onto `to` (walkable, empty, same floor,
// no floor change). `avoid`: packed tiles the step must not END on (the requester's path + tile).
// Fills `chain` with the tiles walked, start-exclusive. Returns false if no tile within reach.
template <class Open>
bool findYieldTile(const Position& start, const std::unordered_set<uint64_t>& avoid, const Open& open,
                   std::vector<Position>& chain, int32_t maxDepth = 10, size_t maxNodes = 220) {
	struct Node {
		Position pos;
		int32_t parent;
		int32_t depth;
	};
	std::vector<Node> nodes;
	nodes.reserve(maxNodes);
	std::unordered_set<uint64_t> seen;
	seen.reserve(maxNodes * 2);
	nodes.push_back({ start, -1, 0 });
	seen.insert(yieldPack(start));
	static constexpr int8_t kOff[8][2] = { { 0, -1 }, { 1, 0 }, { 0, 1 }, { -1, 0 }, { 1, -1 }, { 1, 1 }, { -1, 1 }, { -1, -1 } };
	int32_t goal = -1;
	for (size_t head = 0; head < nodes.size() && goal < 0 && nodes.size() < maxNodes; ++head) {
		const Node cur = nodes[head];
		if (cur.depth >= maxDepth) {
			continue;
		}
		for (const auto& o : kOff) {
			const Position n(static_cast<uint16_t>(cur.pos.x + o[0]), static_cast<uint16_t>(cur.pos.y + o[1]), cur.pos.z);
			const uint64_t k = yieldPack(n);
			if (!seen.insert(k).second) {
				continue;
			}
			if (!open(cur.pos, n)) {
				continue;
			}
			nodes.push_back({ n, static_cast<int32_t>(head), cur.depth + 1 });
			if (!avoid.count(k)) {
				goal = static_cast<int32_t>(nodes.size()) - 1;
				break;
			}
			if (nodes.size() >= maxNodes) {
				break;
			}
		}
	}
	chain.clear();
	if (goal < 0) {
		return false;
	}
	for (int32_t i = goal; i > 0; i = nodes[i].parent) {
		chain.push_back(nodes[i].pos);
	}
	std::reverse(chain.begin(), chain.end());
	return !chain.empty();
}

// Who steps aside, and where. In a 1-tile corridor the bot right in front usually cannot step off the
// requester's path itself: the next bot along is in ITS way too. So the request cascades: search again
// with idle bots' bodies treated as passable, and the first such bot on that way out is asked instead
// (its own avoid set grows by the tiles the bot behind it needs). Only the deepest bot that CAN step
// aside moves now; the ones behind it get through on a later ask, once it has gone.
//
// World interface (engine: live tiles; botnavsim: the dump + agent list):
//   bool walkable(id, from, to)  may agent `id` step there by the floor rules alone (walls, floor
//                            changes, its PZ-lock), bodies ignored
//   int  bodyAt(pos)         YIELD_NOBODY, an agent id >= 0 that may be asked, YIELD_MOVING (a bot
//                            already walking: it clears by itself) or YIELD_FIXED (a body that never
//                            moves: a human, a monster, an NPC, a busy bot)
//   Position posOf(id)
// MOVE: `mover` steps along `chain`. WAIT: the way out is held by a bot that is already moving, so
// the requester just waits. NONE: nobody can make room.
// #267: a search that SUCCEEDS can still be the wrong answer. Bots are solid to each other, so when
// one stands in a 1-wide alley the creature-aware A* of the bot meeting it head-on routes round the
// block: 90-100 tiles in Thais (32362,32229..32237,7) / (32356..32361,32237,7), where the alley is
// 10. A person waits a moment or the other one steps aside. A found path is a BOT DETOUR when the
// first body on the creature-blind path to the same aim is a bot and the found path is at least
// DETOUR_EXTRA_MIN steps longer than that blind path; then the yield runs before the detour does.
// `mayBeDetour` is the O(1) pre-gate: a blind path is never shorter than cheb - arrival, so a found
// path below cheb - arrival + extraMin cannot be a detour and costs no blind search.
inline constexpr int32_t DETOUR_EXTRA_MIN = 8;
inline bool mayBeDetour(size_t awareLen, int32_t cheb, int32_t arrival, int32_t extraMin = DETOUR_EXTRA_MIN) {
	return static_cast<int64_t>(awareLen) >= std::max<int64_t>(0, cheb - arrival) + extraMin;
}
inline bool isBotDetour(size_t awareLen, size_t blindLen, int32_t extraMin = DETOUR_EXTRA_MIN) {
	return awareLen >= blindLen + static_cast<size_t>(extraMin);
}

inline constexpr int32_t YIELD_NOBODY = -1;
inline constexpr int32_t YIELD_FIXED = -2;
inline constexpr int32_t YIELD_MOVING = -3;
enum class YieldPlan : uint8_t { NONE, MOVE, WAIT };

template <class World>
YieldPlan planYield(int32_t who, std::unordered_set<uint64_t> avoid, const World& w, int32_t depth,
                    int32_t& mover, std::vector<Position>& chain, int32_t maxDepth = 4) {
	const Position start = w.posOf(who);
	auto freeStep = [&](const Position& from, const Position& to) {
		return w.walkable(who, from, to) && w.bodyAt(to) == YIELD_NOBODY;
	};
	if (findYieldTile(start, avoid, freeStep, chain)) {
		mover = who;
		return YieldPlan::MOVE;
	}
	if (depth >= maxDepth) {
		return YieldPlan::NONE;
	}
	auto throughOthers = [&](const Position& from, const Position& to) {
		const int32_t b = w.bodyAt(to);
		return w.walkable(who, from, to) && b != YIELD_FIXED;
	};
	std::vector<Position> way;
	if (!findYieldTile(start, avoid, throughOthers, way)) {
		return YieldPlan::NONE;
	}
	for (const auto& t : way) {
		const int32_t next = w.bodyAt(t);
		if (next == YIELD_MOVING) {
			return YieldPlan::WAIT;
		}
		if (next >= 0 && next != who) {
			avoid.insert(yieldPack(start));
			for (const auto& p : way) {
				avoid.insert(yieldPack(p));
			}
			return planYield(next, std::move(avoid), w, depth + 1, mover, chain, maxDepth);
		}
	}
	return YieldPlan::NONE;
}

} // namespace botnav
