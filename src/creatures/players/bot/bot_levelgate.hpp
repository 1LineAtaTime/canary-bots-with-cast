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

// A quest script's aid on a level-door ITEM, not a level requirement. The Dream Courts Seven Keys doors
// (actions_questDoors.lua, aid 23101) are gate-of-expertise items 30033-30036, which sit in LevelDoorTable,
// so `aid - 1000` read them as "level 22101". Owner rule: bots pass quest / item gates (level gates stay),
// and the script itself passes a bot (#353); closing_door.lua's step-in passes a bot on these aids too.
// Every nav layer (flood, door BFS, level-gate index, navdump, botnavsim --level) treats such a door as a
// quest door a bot passes.
inline constexpr bool isQuestAidOnLevelDoor(uint32_t aid) {
	return aid == 23101;
}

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
	uint32_t links = 0; // #346: scripted crossings (buildLevelGateLinks) the floods crossed like portals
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
// `links` (#346): scripted crossings from buildLevelGateLinks. A flood crosses one both ways, cell to
// cell (the routes' walking rows; no neighbours), and a link is not a graph portal, so it never enters
// `portalRoom`.
template <class Passable>
inline void buildLevelGateIndex(const std::vector<LevelDoor>& doorList, const std::vector<LevelGatePortal>& portals,
                                const std::vector<LevelDoor>& worldSeeds, Passable&& passable, uint32_t budget,
                                LevelGateIndex& out, const std::vector<LevelGatePortal>& links = {}) {
	out.clear();
	out.doors = static_cast<uint32_t>(doorList.size());
	out.links = static_cast<uint32_t>(links.size());
	const uint32_t nPortals = static_cast<uint32_t>(portals.size());
	auto crossing = [&](uint32_t i) -> const LevelGatePortal& { return i < nPortals ? portals[i] : links[i - nPortals]; };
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
	adj.reserve((portals.size() + links.size()) * 9);
	for (uint32_t i = 0; i < nPortals + links.size(); ++i) {
		const auto& p = crossing(i);
		if (i >= nPortals) {
			adj.emplace_back(lgKey(p.px, p.py, p.pz), i);
		}
		for (int32_t dy = -1; dy <= 1 && i < nPortals; ++dy) {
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
							const auto& p = crossing(it->second);
							if (it->second < nPortals) {
								touched.push_back(it->second);
							}
							push(p.lx, p.ly, p.lz);
							if (it->second >= nPortals) {
								push(p.px, p.py, p.pz);
								continue;
							}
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

// ---- #346: scripted crossings the authored data already uses ----
//
// The index floods over the static flood bitmap, which cannot see a scripted gate: Yalahar's quarter
// gates (a use_with on the gate mechanism moves the player through, hunts 1231 / 1274 / 1276 / 1389),
// levers that open a wall, elevator levers, machete grass. A region whose only other way in is such a
// mechanism, and that also has a level door, was called gated by that door. The routes in the data
// say where those mechanisms are and where a player stands before and after one, so each one becomes
// a link the floods cross both ways: the walking row before it <-> the walking row after it.
//
// A link only ever makes a flood bigger (towards "not gated"), so the risk is a link that bypasses a
// level door. Refused:
//  - a mechanism ON a door (the door layer already models doors) or next to a level door (a script
//    "using" the level door);
//  - a side row that is a level door, or not a floor cell;
//  - a mechanism whose before-row cannot walk up to it without crossing a level door;
//  - a side that a level door separates from the other side, or from the mechanism (reachable on foot
//    with the level doors open, not with them walled): the route walks through the level door there,
//    whatever the mechanism does.
// A pair already connected on foot is dropped: the floods join it anyway.
enum : uint8_t { LG_ROW_WALK = 0, LG_ROW_CROSS = 1, LG_ROW_OTHER = 2 }; // node/stand/door | use_with/action/machete | the rest

struct LevelGateRow {
	int32_t x = 0, y = 0, z = 0;
	uint8_t kind = LG_ROW_OTHER;
};

struct LevelGateLinkStats {
	uint32_t crossings = 0, links = 0, noSide = 0, onDoor = 0, nearLevelDoor = 0, farLinks = 0, sideUnreached = 0, throughDoor = 0, onFoot = 0, dup = 0;
};

// `passable`: the static flood predicate. `isDoorCell(x, y, z)`: a door-table door on that cell.
template <class Passable, class IsDoor>
inline std::vector<LevelGatePortal> buildLevelGateLinks(const std::vector<std::vector<LevelGateRow>>& routes,
                                                        const std::vector<LevelDoor>& levelDoors, Passable&& passable,
                                                        IsDoor&& isDoorCell, LevelGateLinkStats& st, int32_t maxStep = 30,
                                                        int32_t sideBox = 10) {
	std::unordered_set<uint64_t> levelDoorSet;
	for (const auto& d : levelDoors) {
		levelDoorSet.insert(lgKey(d.x, d.y, d.z));
	}
	auto cheb = [](int32_t ax, int32_t ay, int32_t bx, int32_t by) { return std::max(std::abs(ax - bx), std::abs(ay - by)); };
	auto nearLevelDoor = [&](const LevelGateRow& m) {
		for (int32_t dy = -1; dy <= 1; ++dy) {
			for (int32_t dx = -1; dx <= 1; ++dx) {
				if (levelDoorSet.count(lgKey(m.x + dx, m.y + dy, m.z))) {
					return true;
				}
			}
		}
		return false;
	};
	// Can `from` walk to within `arrive` of `to` (same floor, inside a box round c), with the level doors
	// walled or open? One byte per box cell, so the few hundred short floods of a boot cost milliseconds.
	std::vector<uint8_t> seen;
	std::vector<std::pair<int32_t, int32_t>> q;
	auto walks = [&](const LevelGateRow& from, const LevelGateRow& to, int32_t arrive, const LevelGateRow& c, int32_t box, bool doorsOpen) {
		if (from.z != to.z || from.z != c.z || cheb(from.x, from.y, c.x, c.y) > box) {
			return false;
		}
		const int32_t w = 2 * box + 1;
		seen.assign(static_cast<size_t>(w) * static_cast<size_t>(w), 0);
		q.clear();
		auto enter = [&](int32_t x, int32_t y) {
			if (cheb(x, y, c.x, c.y) > box) {
				return;
			}
			auto& s = seen[static_cast<size_t>(y - c.y + box) * static_cast<size_t>(w) + static_cast<size_t>(x - c.x + box)];
			if (s) {
				return;
			}
			s = 1;
			if (passable(x, y, c.z) && (doorsOpen || !levelDoorSet.count(lgKey(x, y, c.z)))) {
				q.emplace_back(x, y);
			}
		};
		enter(from.x, from.y);
		for (size_t qi = 0; qi < q.size(); ++qi) {
			const auto [cx, cy] = q[qi];
			if (cheb(cx, cy, to.x, to.y) <= arrive) {
				return true;
			}
			for (int32_t dy = -1; dy <= 1; ++dy) {
				for (int32_t dx = -1; dx <= 1; ++dx) {
					enter(cx + dx, cy + dy);
				}
			}
		}
		return false;
	};
	auto isFloor = [&](const LevelGateRow& r) { return !levelDoorSet.count(lgKey(r.x, r.y, r.z)) && passable(r.x, r.y, r.z); };
	auto behindDoor = [&](const LevelGateRow& from, const LevelGateRow& to, int32_t arrive, const LevelGateRow& c) {
		return !walks(from, to, arrive, c, maxStep, false) && walks(from, to, arrive, c, maxStep, true);
	};
	std::vector<LevelGatePortal> out;
	std::unordered_set<uint64_t> have;
	for (const auto& rows : routes) {
		for (size_t i = 0; i < rows.size(); ++i) {
			const auto& m = rows[i];
			if (m.kind != LG_ROW_CROSS) {
				continue;
			}
			++st.crossings;
			const LevelGateRow* a = nullptr;
			const LevelGateRow* b = nullptr;
			for (size_t j = i; j-- > 0 && i - j <= 3;) {
				if (rows[j].kind == LG_ROW_WALK) {
					a = &rows[j];
					break;
				}
				if (rows[j].kind == LG_ROW_OTHER) {
					break;
				}
			}
			for (size_t j = i + 1; j < rows.size() && j - i <= 3; ++j) {
				if (rows[j].kind == LG_ROW_WALK) {
					b = &rows[j];
					break;
				}
				if (rows[j].kind == LG_ROW_OTHER) {
					break;
				}
			}
			if (!a || !b) {
				++st.noSide;
				continue;
			}
			if (isDoorCell(m.x, m.y, m.z)) {
				++st.onDoor;
				continue;
			}
			if (nearLevelDoor(m)) {
				++st.nearLevelDoor;
				continue;
			}
			if (cheb(a->x, a->y, m.x, m.y) > maxStep || cheb(b->x, b->y, m.x, m.y) > maxStep) {
				++st.farLinks;
				continue;
			}
			// Lower cell key first, so neither the list nor the cache key depends on the route order.
			const uint64_t ka = lgKey(a->x, a->y, a->z), kb = lgKey(b->x, b->y, b->z);
			const uint64_t pair = std::min(ka, kb) * 0x9E3779B97F4A7C15ull ^ std::max(ka, kb);
			if (ka == kb || have.count(pair)) {
				++st.dup;
				continue;
			}
			if (!isFloor(*a) || !isFloor(*b) || !walks(*a, m, 1, m, sideBox, false)) {
				++st.sideUnreached;
				continue;
			}
			if (walks(*a, *b, 0, m, maxStep, false)) {
				++st.onFoot;
				continue;
			}
			if (walks(*a, *b, 0, m, maxStep, true) || behindDoor(*b, m, 1, m)) {
				++st.throughDoor;
				continue;
			}
			have.insert(pair);
			const auto& lo = ka < kb ? *a : *b;
			const auto& hi = ka < kb ? *b : *a;
			out.push_back(LevelGatePortal { lo.x, lo.y, lo.z, hi.x, hi.y, hi.z });
			++st.links;
		}
	}
	// Deterministic order (the cache key hashes this list).
	std::sort(out.begin(), out.end(), [](const LevelGatePortal& l, const LevelGatePortal& r) {
		return std::tie(l.px, l.py, l.pz, l.lx, l.ly, l.lz) < std::tie(r.px, r.py, r.pz, r.lx, r.ly, r.lz);
	});
	return out;
}

// #346: the inputs of buildLevelGateIndex, hashed (order-sensitive: callers sort seeds and links). The
// engine caches the built index in the zgraph cache under this key, with the passability bitmap's own
// totals mixed in by the caller. Bump LEVEL_GATE_ALGO when the algorithm above changes.
inline constexpr uint32_t LEVEL_GATE_ALGO = 3; // 1 = #344, 2 = #346 links, 3 = links cell to cell
inline uint64_t levelGateInputKey(const std::vector<LevelDoor>& doors, const std::vector<LevelGatePortal>& portals,
                                  const std::vector<LevelDoor>& seeds, const std::vector<LevelGatePortal>& links, uint32_t budget) {
	uint64_t h = 1469598103934665603ull;
	auto mix = [&](uint64_t v) {
		for (int i = 0; i < 8; ++i) {
			h = (h ^ ((v >> (i * 8)) & 0xFF)) * 1099511628211ull;
		}
	};
	mix(LEVEL_GATE_ALGO);
	mix(budget);
	auto door = [&](const LevelDoor& d) {
		mix(lgKey(d.x, d.y, d.z));
		mix(d.req);
	};
	auto cross = [&](const LevelGatePortal& p) {
		mix(lgKey(p.px, p.py, p.pz));
		mix(lgKey(p.lx, p.ly, p.lz));
	};
	mix(doors.size());
	for (const auto& d : doors) door(d);
	mix(portals.size());
	for (const auto& p : portals) cross(p);
	mix(seeds.size());
	for (const auto& d : seeds) door(d);
	mix(links.size());
	for (const auto& p : links) cross(p);
	return h;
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
