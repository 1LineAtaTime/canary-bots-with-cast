/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

#pragma once

// Who in a team of bots walks to which body. No game headers, so the unit test covers the rules
// (tests/unit/creatures/combat/bot_partyloot_test.cpp); the engine side is bot_partyloot.cpp.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <tuple>
#include <vector>

namespace botpartyloot {
	inline constexpr int32_t LEASH = 8;            // tiles between a support, its body and the leader
	inline constexpr int32_t FIGHT_REACH = 3;      // tiles a caster may walk to a body during a fight
	inline constexpr int32_t LEADER_HANDICAP = 1;  // the leader leads: a support as close as it goes first
	inline constexpr int64_t RIPE_WAIT_MS = 800;   // longest wait beside a body that just fell
	inline constexpr int64_t FIGHT_WALK_MS = 2500;
	inline constexpr int64_t FIGHT_PAUSE_MS = 3000; // after every walk during a fight
	inline constexpr int64_t HEAL_PAUSE_MS = 3000;  // after the healer turned back to be able to heal
	inline constexpr int64_t HOLD_MAX_MS = 4000;    // the leader waits this long for the others ...
	inline constexpr int64_t HOLD_REST_MS = 9000;   // ... and again only after this long without waiting
	inline constexpr int64_t HOLD_STEP_MS = 200;    // the most that one look at it uses up of that time
	inline constexpr uint8_t REFUSALS_MAX = 2;      // so many bots could not reach it: left where it is
	inline constexpr int32_t HEAL_REACH = 7;        // tiles from which the healer can heal the leader

	// Why a bot does not walk to a body, or stopped doing it. Count = nothing is in the way.
	enum class End : uint8_t { Reached, Opened, Fight, Hit, Heal, Far, Floor, Retreat, Follow, Path, Time, Unable, Count };

	struct Walker {
		bool able = true;  // awake and free to act
		bool leader = false;
		bool caster = false; // keeps its distance: druid, sorcerer
		bool healer = false;
		bool hit = false;       // a monster is on it
		bool unsettled = false; // another floor than the leader, or on its way between floors
		bool separated = false;
		bool seesLeader = true;
		int32_t toLeader = 0;
	};

	struct Situation {
		bool combat = false; // a fight, or the leader gathers monsters
		bool retreat = false;
		bool hurt = false; // a member needs the healer
	};

	[[nodiscard]] constexpr End hinder(const Walker &w, const Situation &s) {
		if (!w.able) {
			return End::Unable;
		}
		if (s.retreat) {
			return End::Retreat;
		}
		if (w.unsettled) {
			return End::Floor;
		}
		if (w.leader) {
			return s.combat ? End::Fight : End::Count;
		}
		if (w.toLeader > LEASH || w.separated) {
			return End::Far;
		}
		if (w.hit) {
			return End::Hit;
		}
		if (s.combat && !w.caster) {
			return End::Fight;
		}
		if (w.healer && (s.hurt || w.toLeader > HEAL_REACH || !w.seesLeader)) {
			return End::Heal;
		}
		return End::Count;
	}

	// May a bot that nothing hinders go to this body? `dist` and `toLeader` are the body's.
	[[nodiscard]] constexpr bool inReach(const Walker &w, const Situation &s, int32_t dist, int32_t toLeader, int32_t radius) {
		if (dist > radius || (!w.leader && toLeader > (w.healer ? HEAL_REACH : LEASH))) {
			return false;
		}
		return !s.combat || (dist >= 2 && dist <= FIGHT_REACH);
	}

	struct Member {
		uint32_t guid = 0;
		int32_t x = 0, y = 0;
		bool leader = false;
		int32_t goal = -1; // index of the body it already walks to
	};

	struct Body {
		int32_t x = 0, y = 0;
	};

	struct Task {
		size_t member = 0, body = 0;
	};

	template <typename A, typename B>
	[[nodiscard]] int32_t tiles(const A &a, const B &b) {
		return std::max(std::abs(a.x - b.x), std::abs(a.y - b.y));
	}

	// Gives each free member at most one body and each body at most one member, the shortest walk first.
	// `may(member, body)` = that member could walk to that body; also asked for members that are busy.
	// Left for a later round: a body beside one that somebody already walks to (one action there opens
	// both), and a body that a busy member who may take it reaches sooner after its own.
	template <typename May>
	[[nodiscard]] std::vector<Task> share(const std::vector<Member> &members, const std::vector<Body> &bodies, May &&may) {
		std::vector<int32_t> goals(members.size(), -1);
		std::vector<bool> taken(bodies.size(), false);
		const auto take = [&](size_t m, size_t b) {
			goals[m] = static_cast<int32_t>(b);
			taken[b] = true;
		};

		struct Pair {
			int32_t cost;
			bool leader;
			uint32_t guid;
			size_t member, body;
		};
		std::vector<Pair> pairs;
		for (size_t m = 0; m < members.size(); ++m) {
			if (members[m].goal >= 0 && static_cast<size_t>(members[m].goal) < bodies.size()) {
				take(m, static_cast<size_t>(members[m].goal));
				continue;
			}
			for (size_t b = 0; b < bodies.size(); ++b) {
				if (may(m, b)) {
					pairs.push_back({ tiles(members[m], bodies[b]) + (members[m].leader ? LEADER_HANDICAP : 0),
					                  members[m].leader, members[m].guid, m, b });
				}
			}
		}
		std::sort(pairs.begin(), pairs.end(), [](const Pair &a, const Pair &b) {
			return std::tie(a.cost, a.leader, a.guid, a.body) < std::tie(b.cost, b.leader, b.guid, b.body);
		});

		std::vector<Task> tasks;
		for (const auto &p : pairs) {
			if (goals[p.member] >= 0 || taken[p.body]) {
				continue;
			}
			const auto &body = bodies[p.body];
			const int32_t mine = tiles(members[p.member], body);
			bool later = false;
			for (size_t o = 0; o < members.size() && !later; ++o) {
				if (goals[o] < 0) {
					continue;
				}
				const auto &first = bodies[static_cast<size_t>(goals[o])];
				later = tiles(first, body) <= 1 || (tiles(members[o], first) + tiles(first, body) < mine && may(o, p.body));
			}
			if (!later) {
				take(p.member, p.body);
				tasks.push_back({ p.member, p.body });
			}
		}
		return tasks;
	}

	// How long the leader stands still for the bodies between two fights. Its own walk does not use up
	// the time it has for the others.
	struct Hold {
		int64_t usedMs = 0;
		int64_t lastMs = 0; // last time it waited for the others
		bool waiting = false;

		bool update(bool fight, bool ownWalk, bool othersWalk, int64_t now) {
			if (fight) {
				usedMs = 0;
				waiting = false;
				return false;
			}
			if (ownWalk || !othersWalk) {
				waiting = false;
				return ownWalk;
			}
			if (lastMs == 0 || now - lastMs >= HOLD_REST_MS) {
				usedMs = 0;
				waiting = false;
			}
			if (waiting) {
				usedMs += std::min(now - lastMs, HOLD_STEP_MS);
			}
			if (usedMs >= HOLD_MAX_MS) {
				waiting = false;
				return false;
			}
			waiting = true;
			lastMs = now;
			return true;
		}
	};
}
