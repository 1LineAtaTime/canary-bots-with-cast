/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

#pragma once

// ============================================================================
// bot_runawaycore.hpp -- What a keep-distance bot does about a target it cannot hit, most often one
// that runs away at low health. Dependency-free, so the unit tests run the same rules as the engine.
//
//   finish  step after a running target until it can be hit again, while that is safe
//   switch  otherwise take another monster that can be hit now
//   bench   a target whose health does not fall is left alone for a few seconds, not for the whole lap
// ============================================================================

#include <algorithm>
#include <array>
#include <cstdint>

namespace botrunaway {

	inline constexpr int64_t SWITCH_AFTER_MS = 1500; // out of reach or sight this long
	inline constexpr int64_t IN_REACH_MS = 1000;     // back for less than this, unhurt, does not count
	inline constexpr int64_t SWITCH_DWELL_MS = 3000; // between two switches (a party mirrors the target)
	inline constexpr int64_t SWITCH_SCAN_MS = 300;
	inline constexpr int64_t DROPPED_MS = 5000;      // the one switched away from is the last choice
	inline constexpr int64_t BENCH_MS = 7000;        // below the 8 s after which a fight counts as over
	inline constexpr int64_t STUCK_KITE_FACTOR = 2;  // damage is slower while running back along the route
	inline constexpr int64_t STUCK_KITE_AFTER_MS = 5000; // and until the bot has turned to fight again
	inline constexpr int64_t FRESH_MS = 1000;        // a target dropped for longer starts from zero
	inline constexpr int64_t FINISH_DRY_MS = 4000;   // without hurting it
	inline constexpr int64_t FINISH_MAX_MS = 12000;  // per target
	inline constexpr int32_t FINISH_MIN_HP_PCT = 60;
	inline constexpr int32_t FINISH_MAX_THREATS = 1;
	inline constexpr int32_t FINISH_RADIUS = 7;
	inline constexpr int32_t FINISH_MAX_WP_DIST = 12; // the retreat stops at 15 from the waypoint

	struct Bench {
		uint32_t id = 0;
		int64_t untilMs = 0;
	};

	struct Run {
		uint32_t target = 0;
		int64_t seenMs = 0;
		int32_t hp = 0;
		bool canHit = true;       // right now
		int64_t hitSinceMs = 0;
		int64_t unhitSinceMs = 0; // 0 = it can be hit, and not just for a glimpse
		bool fleeing = false;
		int64_t finishMs = 0;     // spent stepping after it
		int64_t finishDryMs = 0;  // the same since it last lost health
		int64_t finishTickMs = 0;

		// These outlive the target.
		int64_t switchedMs = 0;
		int64_t scannedMs = 0;
		uint32_t dropped = 0;
		int64_t droppedMs = 0;
		int64_t kiteMs = 0; // last tick of a kite
		std::array<Bench, 4> benched {};
	};

	// One tick with `id` as the target.
	inline void observe(Run &r, uint32_t id, int32_t hp, bool canHit, bool fleeing, int64_t now) {
		if (r.target != id || now - r.seenMs > FRESH_MS) {
			r.target = id;
			r.hp = hp;
			r.canHit = true;
			r.hitSinceMs = r.unhitSinceMs = 0;
			r.finishMs = r.finishDryMs = r.finishTickMs = 0;
		}
		r.seenMs = now;
		const bool hurt = hp < r.hp;
		if (hurt) {
			r.finishDryMs = 0;
		}
		r.hp = hp;
		r.fleeing = fleeing;
		// A runner steps in and out of sight: a glimpse too short for an attack must not start the wait over.
		const bool hitNow = hurt && (canHit || r.canHit);
		r.canHit = canHit;
		if (!canHit) {
			r.hitSinceMs = 0;
		} else if (r.hitSinceMs == 0) {
			r.hitSinceMs = now;
		}
		if (hitNow || (canHit && (r.unhitSinceMs == 0 || now - r.hitSinceMs >= IN_REACH_MS))) {
			r.unhitSinceMs = canHit ? 0 : now;
		} else if (!canHit && r.unhitSinceMs == 0) {
			r.unhitSinceMs = now;
		}
	}

	enum class Finish : uint8_t { Go, NotNeeded, Spent, Kiting, Health, Threats, Range, Drift, Count };

	struct Situation {
		bool kiting = false;
		int32_t hpPct = 100;
		int32_t threats = 0; // monsters nearer than the hold band that do not flee
		int32_t dist = 0;
		int32_t wpDist = 0;
	};

	inline Finish finishCheck(const Run &r, const Situation &s) {
		if (!r.fleeing || r.canHit) {
			return Finish::NotNeeded;
		}
		if (r.finishMs >= FINISH_MAX_MS || r.finishDryMs >= FINISH_DRY_MS) {
			return Finish::Spent;
		}
		if (s.kiting) {
			return Finish::Kiting;
		}
		if (s.hpPct < FINISH_MIN_HP_PCT) {
			return Finish::Health;
		}
		if (s.threats > FINISH_MAX_THREATS) {
			return Finish::Threats;
		}
		if (s.dist > FINISH_RADIUS) {
			return Finish::Range;
		}
		if (s.wpDist > FINISH_MAX_WP_DIST) {
			return Finish::Drift;
		}
		return Finish::Go;
	}

	// Only the time actually spent on it counts, not the ticks in which something blocked it.
	inline void spendFinish(Run &r, int64_t now) {
		const int64_t dt = now - r.finishTickMs;
		if (r.finishTickMs > 0 && dt > 0 && dt < 1000) {
			r.finishMs += dt;
			r.finishDryMs += dt;
		}
		r.finishTickMs = now;
	}

	// No way to it: the switch must not wait for the rest of the budget.
	inline void endFinish(Run &r) {
		r.finishDryMs = FINISH_DRY_MS;
	}

	inline bool switchDue(const Run &r, int64_t now) {
		return !r.canHit && r.unhitSinceMs > 0 && now - r.unhitSinceMs >= SWITCH_AFTER_MS
			&& now - r.switchedMs >= SWITCH_DWELL_MS && now - r.scannedMs >= SWITCH_SCAN_MS;
	}

	inline bool isDropped(const Run &r, uint32_t id, int64_t now) {
		return r.dropped == id && now - r.droppedMs < DROPPED_MS;
	}

	// Returns true when it goes straight back to the monster it left.
	inline bool noteSwitch(Run &r, uint32_t to, int64_t now) {
		const bool back = isDropped(r, to, now);
		r.dropped = r.target;
		r.droppedMs = now;
		r.switchedMs = now;
		return back;
	}

	inline void noteKill(Run &r) {
		r.target = 0;
		r.switchedMs = 0;
	}

	inline void bench(Run &r, uint32_t id, int64_t now) {
		auto &slot = *std::ranges::min_element(r.benched, {}, &Bench::untilMs);
		slot = { id, now + BENCH_MS };
		r.target = 0;
	}

	inline int64_t stuckLimit(Run &r, int64_t normalMs, bool kiting, int64_t now) {
		if (kiting) {
			r.kiteMs = now;
		}
		return r.kiteMs > 0 && now - r.kiteMs < STUCK_KITE_AFTER_MS ? normalMs * STUCK_KITE_FACTOR : normalMs;
	}

	inline bool isBenched(const Run &r, uint32_t id, int64_t now) {
		return std::ranges::any_of(r.benched, [&](const Bench &b) { return b.id == id && now < b.untilMs; });
	}

} // namespace botrunaway
