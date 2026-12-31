#pragma once

// The rules of the residents: the few low-level bots that live around the NPCs of the starter islands.
// No game headers: shared by the engine, the unit tests and an offline check, so that check
// of the spots file and the check at server start are the same code.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <queue>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace botresident {
	// ---- Who and how many ----------------------------------------------------------------------------------

	enum class Island : uint8_t {
		Rookgaard,
		Dawnport,
		Newhaven,
	};
	inline constexpr size_t ISLANDS = 3;
	inline constexpr std::array<Island, ISLANDS> ALL_ISLANDS { Island::Rookgaard, Island::Dawnport, Island::Newhaven };

	inline constexpr std::string_view islandName(Island island) {
		constexpr std::array<std::string_view, ISLANDS> names { "Rookgaard", "Dawnport", "Newhaven" };
		return names[static_cast<size_t>(island)];
	}

	inline constexpr uint32_t islandTown(Island island) {
		constexpr std::array<uint32_t, ISLANDS> towns { 3, 2, 33 };
		return towns[static_cast<size_t>(island)];
	}

	// False when `townId` is not one of the starter islands.
	inline constexpr bool islandOfTown(uint32_t townId, Island &out) {
		for (const Island island : ALL_ISLANDS) {
			if (islandTown(island) == townId) {
				out = island;
				return true;
			}
		}
		return false;
	}

	// The land and the caves of the three islands, with nothing of the mainland inside. No bot starts a fight with a player
	// there. A fixed box and not the spots file: it also holds without residents, and costs nothing elsewhere.
	template <typename Place>
	constexpr bool onStarterIsland(const Place &p) {
		const int32_t x = p.x;
		const int32_t y = p.y;
		return (x >= 31930 && x <= 32200 && y >= 32020 && y <= 32310) // Rookgaard
			|| (x >= 31970 && x <= 32167 && y >= 31775 && y <= 31955) // Dawnport
			|| (x >= 32500 && x <= 32640 && y >= 32395 && y <= 32540); // Newhaven
	}

	inline constexpr int32_t FIGHT_LEASH = 5; // tiles from where a fight began
	inline constexpr int32_t FLEE_DISTANCE = 5; // at least this far from the attacker, without a protection zone

	inline constexpr int32_t RANKS = 20; // residents per island in the database
	inline constexpr int32_t RARE_RANK = 10; // the one above level 8
	inline constexpr int32_t RARE_LEVEL_MIN = 9;

	// Highest level of the rare one. Dawnport sends a character away at 20.
	inline constexpr int32_t rareLevelMax(Island island) {
		return island == Island::Dawnport ? 19 : 20;
	}

	// Level by rank (1-20), mixed so that the first few look natural too. 0 = the rare one, or no such rank.
	inline constexpr int32_t levelOfRank(int32_t rank) {
		constexpr std::array<int32_t, RANKS> levels { 4, 7, 2, 8, 5, 3, 6, 1, 8, 0, 5, 2, 7, 4, 8, 3, 6, 1, 7, 5 };
		return rank >= 1 && rank <= RANKS ? levels[static_cast<size_t>(rank - 1)] : 0;
	}

	// Residents per island for `mainBots` loaded mainland bots.
	inline constexpr int32_t countPerIsland(int32_t mainBots, int32_t percent) {
		if (mainBots <= 0 || percent <= 0) {
			return 0;
		}
		return static_cast<int32_t>(std::clamp<int64_t>((static_cast<int64_t>(mainBots) * percent + 50) / 100, 1, RANKS));
	}

	// How many of the loaded ones are online now. `hourPercent` counts only while the time of day is on.
	inline constexpr int32_t activeTarget(int32_t loaded, bool timeOfDay, int32_t hourPercent) {
		if (loaded <= 0 || !timeOfDay) {
			return std::max(loaded, 0);
		}
		return std::clamp((loaded * hourPercent + 50) / 100, 1, loaded);
	}

	// Awake residents allowed near a player: the island is small, so a low mainland limit must not empty it.
	inline constexpr int32_t wakeCapNear(int32_t mainCap) {
		return std::max(2, mainCap);
	}
	inline constexpr int32_t wakeCapAround(int32_t mainCap) {
		return std::max(4, mainCap);
	}
	inline constexpr int32_t NEAR_RADIUS = 7;
	inline constexpr int32_t AROUND_RADIUS = 50;
	inline constexpr int32_t ROAM_RADIUS = 30; // a player this close to a spot is "on the island"

	// ---- Where ---------------------------------------------------------------------------------------------

	struct Cell {
		int32_t x = 0;
		int32_t y = 0;
		int32_t z = 0;

		bool operator==(const Cell &) const = default;
	};

	inline constexpr int32_t distance(const Cell &a, const Cell &b) {
		return std::max(a.x > b.x ? a.x - b.x : b.x - a.x, a.y > b.y ? a.y - b.y : b.y - a.y);
	}

	inline constexpr uint64_t keyOf(const Cell &c) {
		return (static_cast<uint64_t>(static_cast<uint32_t>(c.x) & 0xFFFFF) << 28) | (static_cast<uint64_t>(static_cast<uint32_t>(c.y) & 0xFFFFF) << 8)
			| static_cast<uint64_t>(static_cast<uint32_t>(c.z) & 0xFF);
	}

	inline constexpr std::array<Cell, 8> NEIGHBOURS { { { 0, -1, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { -1, 0, 0 }, { 1, -1, 0 }, { 1, 1, 0 }, { -1, 1, 0 }, { -1, -1, 0 } } };

	enum class SpotKind : uint8_t {
		Npc,
		Temple,
		Street,
	};

	enum class Talk : uint8_t {
		None, // stands there and says nothing
		Hi, // "hi" and "bye"
	};

	inline constexpr bool parseIsland(std::string_view text, Island &out) {
		for (const Island island : ALL_ISLANDS) {
			if (islandName(island) == text) {
				out = island;
				return true;
			}
		}
		return false;
	}

	inline constexpr bool parseKind(std::string_view text, SpotKind &out) {
		constexpr std::array<std::string_view, 3> names { "npc", "temple", "street" };
		for (size_t i = 0; i < names.size(); ++i) {
			if (names[i] == text) {
				out = static_cast<SpotKind>(i);
				return true;
			}
		}
		return false;
	}

	// 0 north, 1 east, 2 south, 3 west; -1 = any.
	inline constexpr int32_t parseFacing(std::string_view text) {
		constexpr std::array<std::string_view, 4> names { "north", "east", "south", "west" };
		for (size_t i = 0; i < names.size(); ++i) {
			if (names[i] == text) {
				return static_cast<int32_t>(i);
			}
		}
		return -1;
	}

	struct Spot {
		Island island = Island::Rookgaard;
		std::string area; // a label for people; the real areas come from the map
		Cell pos;
		SpotKind kind = SpotKind::Street;
		int32_t radius = 0; // 0-2: the resident may stand this far from `pos`
		int32_t facing = -1; // see parseFacing
		std::string npc; // the NPC of a Npc spot: its name, or how it starts (lower case)
		Talk talk = Talk::None;
	};

	// What the map says about one tile. Both sides fill it from the same flags (see factsOf).
	struct TileFacts {
		bool walkable = false;
		bool scripted = false; // a step script, an action id or a unique id
		bool door = false;
		bool portal = false; // stairs, ladder, hole, teleport
		bool house = false;
		bool protectionZone = false;
	};

	// From the NavTileFlag / NavTriggerFlag bits of bot_navdump.hpp.
	inline constexpr TileFacts factsOf(uint8_t tileFlags, uint8_t triggerFlags) {
		return {
			.walkable = (tileFlags & (1 << 0)) != 0,
			.scripted = triggerFlags != 0,
			.door = (tileFlags & (1 << 3)) != 0,
			.portal = (tileFlags & ((1 << 1) | (1 << 2))) != 0,
			.house = (tileFlags & (1 << 6)) != 0,
			.protectionZone = (tileFlags & (1 << 4)) != 0,
		};
	}

	inline constexpr int32_t HOSTILE_DISTANCE = 6; // a tile this close to a hostile spawn is out
	inline constexpr int32_t SPOT_DISTANCE = 12; // a tile farther from every spot is out
	inline constexpr int32_t TALK_DISTANCE = 3; // a spot at an NPC is at most this far from it

	enum class Refusal : uint8_t {
		None,
		NotWalkable,
		Scripted,
		Door,
		Portal,
		House,
		NearHostile,
		TempleTile,
		Passage,
		CustomerTile,
		NearDoor,
		NpcMissing,
		NpcTooFar,
	};

	inline constexpr std::string_view refusalText(Refusal r) {
		constexpr std::array<std::string_view, 13> texts {
			"ok", "not walkable", "a scripted tile", "a door", "stairs, a hole or a teleport", "a house", "too close to a hostile monster",
			"the temple tile or next to it", "a one-wide passage", "the place of a customer", "too close to a door or stairs",
			"its NPC is not there", "too far from its NPC"
		};
		return texts[static_cast<size_t>(r)];
	}

	// Can anybody just walk over the tile, with nothing happening?
	inline constexpr Refusal plainTile(const TileFacts &f) {
		if (f.door) {
			return Refusal::Door;
		}
		if (f.portal) {
			return Refusal::Portal;
		}
		if (!f.walkable) {
			return Refusal::NotWalkable;
		}
		if (f.scripted) {
			return Refusal::Scripted;
		}
		return f.house ? Refusal::House : Refusal::None;
	}

	struct Npc {
		std::string name; // lower case
		Cell pos;
	};

	// What the two rules need besides the tiles.
	struct Surroundings {
		std::vector<Cell> hostile; // hostile spawns
		std::vector<Cell> temples; // where dead and new characters appear
		std::vector<Npc> npcs;
	};

	// WALK: a tile a resident may cross (the distance to a spot is the builder's part).
	template <typename Facts>
	Refusal walkRule(const Cell &c, const Surroundings &around, const Facts &facts) {
		if (const Refusal r = plainTile(facts(c)); r != Refusal::None) {
			return r;
		}
		const bool danger = std::ranges::any_of(around.hostile, [&](const Cell &m) { return m.z == c.z && distance(m, c) <= HOSTILE_DISTANCE; });
		return danger ? Refusal::NearHostile : Refusal::None;
	}

	// A tile where one standing person closes the way: walls on two opposite sides, or free neighbours that no longer
	// touch each other without it.
	template <typename Facts>
	bool isPassage(const Cell &c, const Facts &facts) {
		// Clockwise from the north, so two free neighbours that follow each other touch.
		constexpr std::array<Cell, 8> ring { { { 0, -1, 0 }, { 1, -1, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 }, { -1, 1, 0 }, { -1, 0, 0 }, { -1, -1, 0 } } };
		std::array<bool, 8> open {};
		for (size_t i = 0; i < ring.size(); ++i) {
			const TileFacts f = facts({ c.x + ring[i].x, c.y + ring[i].y, c.z });
			open[i] = f.walkable || f.door || f.portal;
		}
		if ((!open[0] && !open[4]) || (!open[2] && !open[6])) {
			return true;
		}
		int32_t groups = 0;
		for (size_t i = 0; i < ring.size(); ++i) {
			if (open[i] && !open[(i + 7) % 8]) {
				// Two free tiles left and right of a blocked corner still touch each other.
				const bool overCorner = i % 2 == 0 && open[(i + 6) % 8];
				groups += overCorner ? 0 : 1;
			}
		}
		return groups > 1;
	}

	// The tile in front of a counter: the NPC two tiles away in a straight line with something solid in between.
	template <typename Facts>
	bool isCustomerTile(const Cell &c, const std::vector<Npc> &npcs, const Facts &facts) {
		return std::ranges::any_of(npcs, [&](const Npc &npc) {
			if (npc.pos.z != c.z) {
				return false;
			}
			if (distance(npc.pos, c) <= 1) {
				return true;
			}
			const int32_t dx = npc.pos.x - c.x, dy = npc.pos.y - c.y;
			const bool straight = (dx == 0 && std::abs(dy) == 2) || (dy == 0 && std::abs(dx) == 2);
			return straight && !facts({ c.x + dx / 2, c.y + dy / 2, c.z }).walkable;
		});
	}

	// STAND: a tile a resident may stay on. It must not be in anybody's way there: two tiles from doors and stairs.
	template <typename Facts>
	Refusal standRule(const Cell &c, const Surroundings &around, const Facts &facts) {
		if (const Refusal r = walkRule(c, around, facts); r != Refusal::None) {
			return r;
		}
		if (std::ranges::any_of(around.temples, [&](const Cell &t) { return t.z == c.z && distance(t, c) <= 1; })) {
			return Refusal::TempleTile;
		}
		for (const Cell &step : NEIGHBOURS) {
			const TileFacts f = facts({ c.x + step.x, c.y + step.y, c.z });
			if (f.door || f.portal) {
				return Refusal::NearDoor;
			}
			// A chest, a lever, a bank: whoever uses it stands next to it.
			if (f.scripted) {
				return Refusal::CustomerTile;
			}
		}
		if (isCustomerTile(c, around.npcs, facts)) {
			return Refusal::CustomerTile;
		}
		return isPassage(c, facts) ? Refusal::Passage : Refusal::None;
	}

	inline const Npc* npcOf(const Spot &spot, const std::vector<Npc> &npcs) {
		const Npc* best = nullptr;
		for (const Npc &npc : npcs) {
			if (!spot.npc.empty() && npc.name.starts_with(spot.npc) && npc.pos.z == spot.pos.z && (!best || distance(npc.pos, spot.pos) < distance(best->pos, spot.pos))) {
				best = &npc;
			}
		}
		return best;
	}

	// The tiles residents may use: everything that passes WALK and is connected to a spot. An area is one connected
	// part on one floor, so the spots of an area always reach each other inside it.
	class CheckedSet {
	public:
		struct Node {
			Cell pos;
			int32_t area = -1;
			bool protectionZone = false;
		};
		struct CheckedSpot {
			Spot spot;
			Refusal refusal = Refusal::None;
			int32_t area = -1; // -1 = refused
			Cell npc; // where its NPC stands
			std::vector<Cell> places; // where the resident may stand, the spot itself first
			bool protectionZone = false;
		};
		struct Split {
			Island island;
			std::string label;
			int32_t areas = 0;
		};

		template <typename Facts>
		void build(const std::vector<Spot> &wanted, const Surroundings &all, const Facts &facts) {
			// Only the spawns close to a spot matter, and the world has tens of thousands of others.
			Surroundings around { .hostile = {}, .temples = all.temples, .npcs = all.npcs };
			std::ranges::copy_if(all.hostile, std::back_inserter(around.hostile), [&](const Cell &m) {
				return std::ranges::any_of(wanted, [&](const Spot &s) { return s.pos.z == m.z && distance(s.pos, m) <= SPOT_DISTANCE + HOSTILE_DISTANCE; });
			});
			nodes_.clear();
			index_.clear();
			spots_.clear();
			areaIsland_.clear();
			for (const Spot &spot : wanted) {
				CheckedSpot s { .spot = spot };
				s.refusal = standRule(spot.pos, around, facts);
				if (s.refusal == Refusal::None && spot.kind == SpotKind::Npc) {
					if (const Npc* npc = npcOf(spot, around.npcs); !npc) {
						s.refusal = Refusal::NpcMissing;
					} else if (s.npc = npc->pos; distance(npc->pos, spot.pos) > TALK_DISTANCE) {
						s.refusal = Refusal::NpcTooFar;
					}
				}
				spots_.push_back(std::move(s));
			}
			for (CheckedSpot &s : spots_) {
				if (s.refusal == Refusal::None) {
					const Node* known = at(s.spot.pos);
					s.area = known ? known->area : flood(s.spot, around, facts);
				}
			}
			for (CheckedSpot &s : spots_) {
				if (s.refusal == Refusal::None) {
					collectPlaces(s, around, facts);
				}
			}
		}

		const Node* at(const Cell &c) const {
			const auto it = index_.find(keyOf(c));
			return it == index_.end() ? nullptr : &nodes_[static_cast<size_t>(it->second)];
		}
		bool contains(const Cell &c) const {
			return at(c) != nullptr;
		}
		const std::vector<Node> &nodes() const {
			return nodes_;
		}
		const std::vector<CheckedSpot> &spots() const {
			return spots_;
		}
		int32_t areas() const {
			return static_cast<int32_t>(areaIsland_.size());
		}
		Island islandOfArea(int32_t area) const {
			return areaIsland_[static_cast<size_t>(area)];
		}

		// Labels whose spots do not reach each other.
		std::vector<Split> splits() const {
			std::vector<Split> out;
			std::vector<std::vector<int32_t>> seen;
			for (const CheckedSpot &s : spots_) {
				if (s.area < 0) {
					continue;
				}
				size_t i = 0;
				while (i < out.size() && (out[i].island != s.spot.island || out[i].label != s.spot.area)) {
					++i;
				}
				if (i == out.size()) {
					out.push_back({ s.spot.island, s.spot.area, 0 });
					seen.emplace_back();
				}
				if (std::ranges::find(seen[i], s.area) == seen[i].end()) {
					seen[i].push_back(s.area);
					out[i].areas++;
				}
			}
			std::erase_if(out, [](const Split &s) { return s.areas < 2; });
			return out;
		}

		// The cheapest way inside the set, without `from`; empty when there is none. A diagonal step takes three times
		// as long as a straight one in the game. `closed(cell)` = a tile to go around now.
		template <typename Closed>
		std::vector<Cell> findPath(const Cell &from, const Cell &to, const Closed &closed) const {
			const Node* goal = at(to);
			const Node* start = at(from);
			if (!goal || !start || start->area != goal->area) {
				return {};
			}
			return findNearest(from, closed, [&](const Cell &c) { return c == to; });
		}

		// The way to the closest tile (by walking) that `wanted` accepts; same rules as findPath.
		template <typename Closed, typename Wanted>
		std::vector<Cell> findNearest(const Cell &from, const Closed &closed, const Wanted &wanted) const {
			const auto start = index_.find(keyOf(from));
			if (start == index_.end()) {
				return {};
			}
			std::unordered_map<int32_t, std::pair<int32_t, int32_t>> best; // node -> cost, previous node
			using Open = std::pair<int32_t, int32_t>; // cost, node
			std::priority_queue<Open, std::vector<Open>, std::greater<>> open;
			best[start->second] = { 0, -1 };
			open.push({ 0, start->second });
			while (!open.empty()) {
				const auto [cost, node] = open.top();
				open.pop();
				if (cost > best[node].first) {
					continue;
				}
				const Cell c = nodes_[static_cast<size_t>(node)].pos;
				if (node != start->second && wanted(c)) {
					std::vector<Cell> path;
					for (int32_t n = node; n != start->second; n = best[n].second) {
						path.push_back(nodes_[static_cast<size_t>(n)].pos);
					}
					std::ranges::reverse(path);
					return path;
				}
				for (size_t i = 0; i < NEIGHBOURS.size(); ++i) {
					const Cell n { c.x + NEIGHBOURS[i].x, c.y + NEIGHBOURS[i].y, c.z };
					const auto it = index_.find(keyOf(n));
					if (it == index_.end() || (closed(n) && !wanted(n))) {
						continue;
					}
					const int32_t next = cost + (i < 4 ? 10 : 30);
					if (const auto known = best.find(it->second); known == best.end() || next < known->second.first) {
						best[it->second] = { next, node };
						open.push({ next, it->second });
					}
				}
			}
			return {};
		}

		// The spots a player at `c` is close to: is this player on one of the islands?
		bool nearIsland(const Cell &c, int32_t radius, Island &out) const {
			int32_t best = radius + 1;
			for (const CheckedSpot &s : spots_) {
				if (const int32_t d = distance(s.spot.pos, c); s.area >= 0 && d < best) {
					best = d;
					out = s.spot.island;
				}
			}
			return best <= radius;
		}

	private:
		template <typename Facts>
		int32_t flood(const Spot &from, const Surroundings &around, const Facts &facts) {
			const auto area = static_cast<int32_t>(areaIsland_.size());
			areaIsland_.push_back(from.island);
			std::vector<Cell> open { from.pos };
			const auto add = [&](const Cell &c) {
				index_[keyOf(c)] = static_cast<int32_t>(nodes_.size());
				nodes_.push_back({ c, area, facts(c).protectionZone });
			};
			add(from.pos);
			while (!open.empty()) {
				const Cell c = open.back();
				open.pop_back();
				for (const Cell &step : NEIGHBOURS) {
					const Cell n { c.x + step.x, c.y + step.y, c.z };
					if (contains(n) || !closeToSpot(n, from.island) || walkRule(n, around, facts) != Refusal::None) {
						continue;
					}
					add(n);
					open.push_back(n);
				}
			}
			return area;
		}

		bool closeToSpot(const Cell &c, Island island) const {
			return std::ranges::any_of(spots_, [&](const CheckedSpot &s) {
				return s.refusal == Refusal::None && s.spot.island == island && s.spot.pos.z == c.z && distance(s.spot.pos, c) <= SPOT_DISTANCE;
			});
		}

		template <typename Facts>
		void collectPlaces(CheckedSpot &s, const Surroundings &around, const Facts &facts) {
			s.protectionZone = facts(s.spot.pos).protectionZone;
			s.places.push_back(s.spot.pos);
			for (int32_t dy = -s.spot.radius; dy <= s.spot.radius; ++dy) {
				for (int32_t dx = -s.spot.radius; dx <= s.spot.radius; ++dx) {
					const Cell c { s.spot.pos.x + dx, s.spot.pos.y + dy, s.spot.pos.z };
					const Node* node = at(c);
					if (c == s.spot.pos || !node || node->area != s.area || standRule(c, around, facts) != Refusal::None) {
						continue;
					}
					if (s.spot.kind == SpotKind::Npc && distance(s.npc, c) > TALK_DISTANCE) {
						continue;
					}
					s.places.push_back(c);
				}
			}
		}

		std::vector<Node> nodes_;
		std::unordered_map<uint64_t, int32_t> index_;
		std::vector<CheckedSpot> spots_;
		std::vector<Island> areaIsland_;
	};

	// Who stands or walks where. One resident per spot, and no two on the same tile of neighbouring spots.
	class SpotBook {
	public:
		bool take(uint32_t guid, int32_t spot, const Cell &place) {
			if (!isFree(guid, spot, place)) {
				return false;
			}
			taken_[guid] = { spot, place };
			return true;
		}
		bool isFree(uint32_t guid, int32_t spot, const Cell &place) const {
			return std::ranges::none_of(taken_, [&](const auto &entry) {
				return entry.first != guid && (entry.second.first == spot || entry.second.second == place);
			});
		}
		void release(uint32_t guid) {
			taken_.erase(guid);
		}
		// -1 = none.
		int32_t spotOf(uint32_t guid) const {
			const auto it = taken_.find(guid);
			return it == taken_.end() ? -1 : it->second.first;
		}
		size_t size() const {
			return taken_.size();
		}

	private:
		std::unordered_map<uint32_t, std::pair<int32_t, Cell>> taken_;
	};
}
