/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

#pragma once

// ============================================================================
// bot_levelgate.hpp — #344: which map cells sit behind a LEVEL door, and at what level.
//
// Dependency-free (stdlib only), like bot_pathcore.hpp / bot_zcore.hpp, so the engine
// (bot_zgraph.cpp, live bitmap) and tools/botnavsim (`levelrooms`, navdump flags) build the
// SAME index from the same algorithm.
//
// Why: the map-wide layers (flood bitmap, components, oracle, adjacency) are the view of a bot
// that passes every door, so they connect through level doors. The per-bot gate lives only in the
// door BFS (#341). Without this index the z-planner hands an under-level bot a floor hop behind a
// level door, and the selection code (hunts, POIs, roam legs) hands it destinations there. Owner
// rule: level requirements stay; gate the SELECTION.
//
// Model. Every level door is a wall. From each passable neighbour of each level door, flood
// 8-connected over flood-passable cells, crossing floor-change portals in BOTH directions (a
// one-way teleport counted both ways only makes a flood bigger, i.e. the error is always towards
// "not gated", never towards refusing a reachable place). A flood that exceeds `budget` cells is
// the WORLD side. A flood that completes is a bounded REGION. Each door joins the regions on its
// sides with weight = its required level. A region's gate = the bottleneck (min over paths of the
// max door level) from WORLD. Regions WORLD cannot reach through doors (boat islands, teleport-only
// areas) get gate 0: unknown, so never refused. Only regions with gate > 0 are kept.
// ============================================================================

#include <algorithm>
#include <cstdlib>
#include <cstdint>
#include <functional>
#include <queue>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace botnav {

inline constexpr uint16_t LEVEL_GATE_NOBODY = 0xFFFF; // aid 0: level_door.lua refuses every player

struct LevelDoor {
	int32_t x = 0, y = 0, z = 0;
	uint16_t req = 0; // aid - 1000, or LEVEL_GATE_NOBODY
};

struct LevelGatePortal {
	int32_t px = 0, py = 0, pz = 0; // the FC / teleport tile
	int32_t lx = 0, ly = 0, lz = 0; // where it lands
};

inline uint64_t lgKey(int32_t x, int32_t y, int32_t z) {
	return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | (static_cast<uint64_t>(static_cast<uint32_t>(y) & 0xFFFFFFu) << 8)
		| static_cast<uint64_t>(z & 0xFF);
}

struct LevelGateIndex {
	std::unordered_map<uint64_t, uint32_t> cellRoom; // cell -> gated room id (gate > 0 only)
	std::unordered_map<uint64_t, uint32_t> portalRoom; // portal tile -> gated room id
	std::vector<uint16_t> roomReq { 0 }; // [room] = required level; [0] = WORLD / none
	std::vector<uint32_t> roomCells { 0 };
	std::vector<LevelDoor> roomDoor { LevelDoor {} }; // the bottleneck door that sets the gate (for logs)
	// build stats
	uint32_t doors = 0, floods = 0, worldSides = 0, seededWorld = 0, regions = 0, gatedRooms = 0, unreachedRegions = 0;
	uint64_t visited = 0;
	bool built = false;

	void clear() {
		*this = LevelGateIndex {};
	}
	// Room of exactly this cell (or portal tile), 0 = none.
	uint32_t roomAt(int32_t x, int32_t y, int32_t z) const {
		const uint64_t k = lgKey(x, y, z);
		if (auto it = cellRoom.find(k); it != cellRoom.end()) {
			return it->second;
		}
		if (auto it = portalRoom.find(k); it != portalRoom.end()) {
			return it->second;
		}
		return 0;
	}
	// The room a target belongs to. A passable cell is answered exactly (every cell of a gated room is
	// stored, so a passable cell that is not stored is outside every gated room). A non-passable
	// target (a stair, a door cell, a counter) takes the first 8-neighbour that has a room. The
	// neighbour fallback is NOT used for passable cells: an outside cell diagonal to a room cell
	// across a wall corner would borrow the room.
	uint32_t roomNear(int32_t x, int32_t y, int32_t z, bool cellPassable) const {
		if (cellRoom.empty() && portalRoom.empty()) {
			return 0;
		}
		if (const uint32_t r = roomAt(x, y, z)) {
			return r;
		}
		if (cellPassable) {
			return 0;
		}
		for (int32_t dy = -1; dy <= 1; ++dy) {
			for (int32_t dx = -1; dx <= 1; ++dx) {
				if (dx || dy) {
					if (auto it = cellRoom.find(lgKey(x + dx, y + dy, z)); it != cellRoom.end()) {
						return it->second;
					}
				}
			}
		}
		return 0;
	}
	uint16_t reqOf(uint32_t room) const {
		return room < roomReq.size() ? roomReq[room] : 0;
	}
	// Does a bot of `level` in room `fromRoom` get refused a target in room `toRoom`? Refused when the
	// target room is gated above the bot's level and the bot is not already inside it.
	bool refuses(uint32_t level, uint32_t fromRoom, uint32_t toRoom) const {
		return toRoom != 0 && reqOf(toRoom) > level && fromRoom != toRoom;
	}
};

// `passable(x, y, z)`: the map-wide flood predicate (every door open). Level door cells are walled
// here, whatever the predicate says about them.
// `worldSeeds`: cells that are WORLD whatever the size of their region (temples, boat / carpet
// arrival points): a small boat island with a level door into a dungeon bigger than `budget` is the
// outside, not a room gated by that door.
template <class Passable>
inline void buildLevelGateIndex(const std::vector<LevelDoor>& doorList, const std::vector<LevelGatePortal>& portals,
                                const std::vector<LevelDoor>& worldSeeds, Passable&& passable, uint32_t budget,
                                LevelGateIndex& out) {
	out.clear();
	out.doors = static_cast<uint32_t>(doorList.size());
	std::unordered_set<uint64_t> doorSet;
	doorSet.reserve(doorList.size() * 2 + 1);
	for (const auto& d : doorList) {
		doorSet.insert(lgKey(d.x, d.y, d.z));
	}
	auto open = [&](int32_t x, int32_t y, int32_t z) {
		return !doorSet.count(lgKey(x, y, z)) && passable(x, y, z);
	};
	// Portal crossing table: (cell, portal) for each cell 8-adjacent to a portal tile and for its
	// landing. Sorted vector + equal_range: one allocation, not 250k little vectors.
	std::vector<std::pair<uint64_t, uint32_t>> adj;
	adj.reserve(portals.size() * 9);
	for (uint32_t i = 0; i < portals.size(); ++i) {
		const auto& p = portals[i];
		for (int32_t dy = -1; dy <= 1; ++dy) {
			for (int32_t dx = -1; dx <= 1; ++dx) {
				if (dx || dy) {
					adj.emplace_back(lgKey(p.px + dx, p.py + dy, p.pz), i);
				}
			}
		}
		adj.emplace_back(lgKey(p.lx, p.ly, p.lz), i);
	}
	std::sort(adj.begin(), adj.end());

	constexpr uint32_t WORLD = 0;
	std::unordered_map<uint64_t, uint32_t> region; // committed bounded regions, every one of them
	std::vector<std::vector<uint32_t>> regionPortals { {} };
	std::vector<uint32_t> regionCells { 0 };
	struct Edge {
		uint32_t a, b;
		uint16_t req;
		uint32_t door;
	};
	std::vector<Edge> edges;
	std::unordered_set<uint64_t> visited, worldSeen;
	std::vector<std::tuple<int32_t, int32_t, int32_t>> queue;
	std::vector<uint32_t> touched;

	for (uint32_t di = 0; di < doorList.size(); ++di) {
		const auto& d = doorList[di];
		worldSeen.clear();
		std::vector<uint32_t> sides;
		for (int32_t dy = -1; dy <= 1; ++dy) {
			for (int32_t dx = -1; dx <= 1; ++dx) {
				if (!dx && !dy) {
					continue;
				}
				const int32_t sx = d.x + dx, sy = d.y + dy;
				if (!open(sx, sy, d.z)) {
					continue;
				}
				const uint64_t sk = lgKey(sx, sy, d.z);
				uint32_t side;
				if (auto it = region.find(sk); it != region.end()) {
					side = it->second;
				} else if (worldSeen.count(sk)) {
					side = WORLD;
				} else {
					// Bounded flood from this side.
					++out.floods;
					visited.clear();
					queue.clear();
					touched.clear();
					visited.insert(sk);
					queue.emplace_back(sx, sy, d.z);
					bool exceeded = false;
					auto push = [&](int32_t x, int32_t y, int32_t z) {
						const uint64_t k = lgKey(x, y, z);
						if (visited.count(k) || !open(x, y, z)) {
							return;
						}
						visited.insert(k);
						queue.emplace_back(x, y, z);
					};
					for (size_t qi = 0; qi < queue.size() && !exceeded; ++qi) {
						const auto [cx, cy, cz] = queue[qi];
						for (int32_t ny = -1; ny <= 1; ++ny) {
							for (int32_t nx = -1; nx <= 1; ++nx) {
								if (nx || ny) {
									push(cx + nx, cy + ny, cz);
								}
							}
						}
						const uint64_t ck = lgKey(cx, cy, cz);
						auto rng = std::equal_range(adj.begin(), adj.end(), std::make_pair(ck, 0u),
							[](const auto& l, const auto& r) { return l.first < r.first; });
						for (auto it = rng.first; it != rng.second; ++it) {
							const auto& p = portals[it->second];
							touched.push_back(it->second);
							push(p.lx, p.ly, p.lz);
							for (int32_t ny = -1; ny <= 1; ++ny) {
								for (int32_t nx = -1; nx <= 1; ++nx) {
									if (nx || ny) {
										push(p.px + nx, p.py + ny, p.pz);
									}
								}
							}
						}
						if (visited.size() > budget) {
							exceeded = true;
						}
					}
					out.visited += visited.size();
					if (!exceeded) {
						for (const auto& w : worldSeeds) {
							if (visited.count(lgKey(w.x, w.y, w.z))) {
								exceeded = true; // a seeded region is WORLD
								++out.seededWorld;
								break;
							}
						}
					}
					if (exceeded) {
						++out.worldSides;
						worldSeen.swap(visited);
						side = WORLD;
					} else {
						side = static_cast<uint32_t>(regionCells.size());
						regionCells.push_back(static_cast<uint32_t>(visited.size()));
						for (const uint64_t k : visited) {
							region.emplace(k, side);
						}
						std::sort(touched.begin(), touched.end());
						touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
						regionPortals.push_back(touched);
					}
				}
				if (std::find(sides.begin(), sides.end(), side) == sides.end()) {
					sides.push_back(side);
				}
			}
		}
		for (size_t i = 0; i < sides.size(); ++i) {
			for (size_t j = i + 1; j < sides.size(); ++j) {
				edges.push_back(Edge { sides[i], sides[j], d.req, di });
			}
		}
	}
	const uint32_t nRegions = static_cast<uint32_t>(regionCells.size());
	out.regions = nRegions - 1;

	// Bottleneck from WORLD: best[r] = min over door paths of the max door level on the path.
	std::vector<std::vector<std::pair<uint32_t, uint32_t>>> g(nRegions); // (neighbour, edge idx)
	for (uint32_t e = 0; e < edges.size(); ++e) {
		g[edges[e].a].emplace_back(edges[e].b, e);
		g[edges[e].b].emplace_back(edges[e].a, e);
	}
	constexpr uint32_t UNREACHED = UINT32_MAX;
	std::vector<uint32_t> best(nRegions, UNREACHED), via(nRegions, UINT32_MAX);
	using QE = std::pair<uint32_t, uint32_t>; // (gate, region)
	std::priority_queue<QE, std::vector<QE>, std::greater<QE>> pq;
	best[WORLD] = 0;
	pq.emplace(0, WORLD);
	while (!pq.empty()) {
		const auto [b, r] = pq.top();
		pq.pop();
		if (b != best[r]) {
			continue;
		}
		for (const auto& [n, e] : g[r]) {
			const uint32_t nb = std::max<uint32_t>(b, edges[e].req);
			if (nb < best[n]) {
				best[n] = nb;
				via[n] = edges[e].door;
				pq.emplace(nb, n);
			}
		}
	}

	// Keep the gated regions only, renumbered 1..N.
	std::vector<uint32_t> roomOf(nRegions, 0);
	for (uint32_t r = 1; r < nRegions; ++r) {
		if (best[r] == UNREACHED) {
			++out.unreachedRegions;
			continue;
		}
		if (best[r] == 0) {
			continue;
		}
		roomOf[r] = static_cast<uint32_t>(out.roomReq.size());
		out.roomReq.push_back(static_cast<uint16_t>(std::min<uint32_t>(best[r], LEVEL_GATE_NOBODY)));
		out.roomCells.push_back(regionCells[r]);
		out.roomDoor.push_back(doorList[via[r]]);
		++out.gatedRooms;
	}
	for (const auto& [k, r] : region) {
		if (roomOf[r]) {
			out.cellRoom.emplace(k, roomOf[r]);
		}
	}
	for (uint32_t r = 1; r < nRegions; ++r) {
		if (!roomOf[r]) {
			continue;
		}
		for (const uint32_t pi : regionPortals[r]) {
			const auto& p = portals[pi];
			out.portalRoom.emplace(lgKey(p.px, p.py, p.pz), roomOf[r]);
		}
	}
	out.built = true;
}

// One row of an authored route, for levelGateOfRoute.
struct LevelGateStep {
	int32_t x = 0, y = 0, z = 0;
	uint32_t room = 0; // LevelGateIndex::roomNear of the row
	bool mechanism = false; // a row that moves the player by itself or opens a way: anything but node / stand / door
};

// The highest gate an authored route WALKS into: a row in a gated room that follows a row in another
// room on the same floor, within `maxStep` tiles, where neither that row, the row before it, nor the
// one before that is a mechanism. A route that gets in through a mechanism (Yalahar's west gate is a
// use_with on a gate tile, hunt 1231) did not use the level door: the index cannot see a scripted
// gate, so it calls such a region gated, and only the walked-in entries are trusted. `worst` = the
// row index of the entry that set the gate.
inline uint16_t levelGateOfRoute(const LevelGateIndex& idx, const std::vector<LevelGateStep>& s, size_t* worst = nullptr,
                                 int32_t maxStep = 30) {
	uint16_t gate = 0;
	for (size_t i = 1; i < s.size(); ++i) {
		const auto& a = s[i - 1];
		const auto& b = s[i];
		if (b.room == 0 || b.room == a.room) {
			continue;
		}
		const uint16_t req = idx.reqOf(b.room);
		if (req <= gate || a.z != b.z || std::max(std::abs(a.x - b.x), std::abs(a.y - b.y)) > maxStep) {
			continue;
		}
		if (a.mechanism || b.mechanism || (i >= 2 && s[i - 2].mechanism)) {
			continue;
		}
		gate = req;
		if (worst) {
			*worst = i;
		}
	}
	return gate;
}

} // namespace botnav
