// Walking as a group. Dependency-free: used by the engine (bot_boss.cpp).
//
// With Expert PvP players walk through each other, so an ordinary path puts half a raid on the same tiles. Here a member only
// steps onto a tile nobody stands on and nobody else is about to step on. It waits a moment, takes a tile beside it, and only
// after a while (somebody stands in the only way) it squeezes through.
#pragma once

#include "bot_bosscore.hpp"

#include <array>
#include <unordered_map>
#include <vector>

namespace botboss {
	struct Crowd {
		static constexpr int32_t STRAIGHT = 2, DIAGONAL = 5; // a diagonal step takes longer, like in the server's own search
		static constexpr int32_t SIZE = 56; // the window round the way, tiles
		static constexpr uint16_t NEVER = 0xFFFF;
		static constexpr int64_t SQUEEZE_MS = 300, QUEUE_MS = 1500, GOING_MS = 600, STALE_MS = 4000;

		struct Way {
			Pt goal, last, claim; // `last`: the tile it came from, `claim`: the one it stepped onto last
			int32_t x0 = 0, y0 = 0;
			std::vector<uint16_t> cost; // what is left to the goal, for every tile of the window
			int64_t madeAt = 0, waitSince = 0;

			int32_t index(Pt p) const {
				const int32_t x = p.x - x0, y = p.y - y0;
				return p.z != goal.z || x < 0 || y < 0 || x >= SIZE || y >= SIZE ? -1 : y * SIZE + x;
			}
			int32_t left(Pt p) const {
				const int32_t i = index(p);
				return i < 0 || cost.empty() ? NEVER : cost[static_cast<size_t>(i)];
			}
		};
		std::unordered_map<uint32_t, Way> ways;
		std::unordered_map<int64_t, std::pair<uint32_t, int64_t>> going; // a tile -> who is about to step on it, since when
		int64_t squeezed = 0, steps = 0, plans = 0;

		static int64_t key(Pt p) {
			return (static_cast<int64_t>(p.z) << 40) | (static_cast<int64_t>(p.y) << 20) | p.x;
		}
		bool has(uint32_t id, Pt goal, Pt from, int64_t now) const {
			const auto it = ways.find(id);
			return it != ways.end() && it->second.goal == goal && it->second.left(from) != NEVER && now - it->second.madeAt < STALE_MS;
		}
		/** The cost of every tile round the way from `from` to `goal`. False: too far, or no way at all. */
		template <class Free>
		bool plan(uint32_t id, Pt from, Pt goal, const Free &isFree, int64_t now) {
			if (from.z != goal.z || dist(from, goal) > SIZE / 2 - 4) {
				ways.erase(id);
				return false;
			}
			++plans;
			Way &w = ways[id];
			if (!(w.goal == goal)) {
				w.last = {};
			}
			w.goal = goal;
			w.madeAt = now;
			w.x0 = (from.x + goal.x) / 2 - SIZE / 2;
			w.y0 = (from.y + goal.y) / 2 - SIZE / 2;
			w.cost.assign(static_cast<size_t>(SIZE) * SIZE, NEVER);
			// Costs are small whole numbers: a ring of lists instead of a heap.
			constexpr size_t RINGS = DIAGONAL + 1;
			std::array<std::vector<Pt>, RINGS> open;
			std::vector<int8_t> known(w.cost.size(), -1); // asked once per tile
			w.cost[static_cast<size_t>(w.index(goal))] = 0;
			open[0].push_back(goal);
			int32_t enough = NEVER;
			size_t waiting = 1;
			for (int32_t c = 0; waiting > 0 && c <= enough; ++c) {
				auto &now_ = open[static_cast<size_t>(c) % RINGS];
				for (size_t i = 0; i < now_.size(); ++i) {
					const Pt p = now_[i];
					--waiting;
					if (w.cost[static_cast<size_t>(w.index(p))] != c) {
						continue; // a shorter way was found since
					}
					if (p == from) {
						enough = c + 5 * STRAIGHT; // a little more, for the steps beside the way
					}
					for (const Pt r : RING) {
						const Pt q { p.x + r.x, p.y + r.y, p.z };
						const int32_t k = w.index(q);
						if (k < 0) {
							continue;
						}
						const int32_t n = c + (r.x != 0 && r.y != 0 ? DIAGONAL : STRAIGHT);
						if (w.cost[static_cast<size_t>(k)] <= n) {
							continue;
						}
						int8_t &f = known[static_cast<size_t>(k)];
						if (f < 0) {
							f = q == from || isFree(q) ? 1 : 0;
						}
						if (f == 0) {
							continue;
						}
						w.cost[static_cast<size_t>(k)] = static_cast<uint16_t>(n);
						open[static_cast<size_t>(n) % RINGS].push_back(q);
						++waiting;
					}
				}
				now_.clear();
			}
			if (enough != NEVER) {
				return true;
			}
			ways.erase(id);
			return false;
		}
		/**
		 * The next tile, unset: it waits. `on(p)`: 0 = nobody, 1 = another member stands there, 3 = one that is on the move (it is waited for), 2 = something that cannot be walked through.
		 * Only after plan(). `rush`: past the others at once.
		 */
		template <class On>
		Pt next(uint32_t id, Pt from, const On &on, int64_t now, bool rush = false) {
			const auto it = ways.find(id);
			if (it == ways.end()) {
				return {};
			}
			Way &w = it->second;
			const int32_t here = w.left(from);
			if (here == NEVER) {
				return {};
			}
			// Already on somebody's tile: on at once, standing there would be worse.
			const bool inside = on(from) != 0;
			const int64_t waited = w.waitSince != 0 ? now - w.waitSince : 0;
			Pt best, through;
			int32_t bestC = FAR_AWAY, throughC = FAR_AWAY;
			for (const Pt r : RING) {
				const Pt q { from.x + r.x, from.y + r.y, from.z };
				const int32_t c = w.left(q);
				if (c == NEVER) {
					continue;
				}
				const int32_t all = c + (r.x != 0 && r.y != 0 ? DIAGONAL : STRAIGHT);
				// Straight on, or beside the way: never back, and never to where it just came from.
				if (all > here + DIAGONAL || c > here || (c == here && q == w.last)) {
					continue;
				}
				const int32_t who = on(q);
				const auto g = going.find(key(q));
				const bool claimed = g != going.end() && g->second.first != id && now - g->second.second < GOING_MS;
				if (who == 0 && !claimed) {
					if (all < bestC) {
						bestC = all;
						best = q;
					}
				} else if (who != 2 && c < here && all < throughC && (inside || rush || waited >= (who == 1 ? SQUEEZE_MS : QUEUE_MS))) {
					throughC = all;
					through = q;
				}
			}
			if (!best.set() && through.set()) {
				best = through;
				++squeezed;
			}
			if (!best.set()) {
				if (w.waitSince == 0) {
					w.waitSince = now;
				}
				return {};
			}
			++steps;
			w.waitSince = 0;
			w.last = from;
			unclaim(id, w); // whoever walks on leaves its tile to the next one at once
			w.claim = best;
			going[key(best)] = { id, now };
			return best;
		}
		void unclaim(uint32_t id, const Way &w) {
			if (const auto g = going.find(key(w.claim)); g != going.end() && g->second.first == id) {
				going.erase(g);
			}
		}
		bool waitsLong(uint32_t id, int64_t now, int64_t ms) const {
			const auto it = ways.find(id);
			return it != ways.end() && it->second.waitSince != 0 && now - it->second.waitSince >= ms;
		}
		void forget(uint32_t id) {
			if (const auto it = ways.find(id); it != ways.end()) {
				unclaim(id, it->second);
				ways.erase(it);
			}
		}
		/** Old claims go. */
		void tidy(int64_t now) {
			std::erase_if(going, [&](const auto &g) { return now - g.second.second >= GOING_MS; });
		}
	};
}
