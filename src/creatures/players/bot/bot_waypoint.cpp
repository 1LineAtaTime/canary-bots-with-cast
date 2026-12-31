/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_waypoint.cpp — unified waypoint following - city routes, travel, leaving, patrol
//
// BOT_NAV_REALISM Phase 11 module split. Compiles into the SAME libbot_engine.so
// as bot_engine.cpp, so /cavebot reload is unchanged. Shared includes, engine-local
// types and the BotEngine class declaration all live in bot_engine_impl.hpp.
//
// Carved out only after tools/botnavsim/module_promote.py reported zero external
// dependencies for this range.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

#include "map/house/house.hpp"   // House::getId — shrine hits are tagged with their house

// ============================================================================
// #228: unreachable waypoints on authored routes (patrol, travel_to, leaving, city routes).
//
// Soak 2026-11-24 (GM + cameras touring 14 cities): 83% of PROCBOT_SLOW sat next to a
// `wp-skip-pathfail`. A waypoint the chunked walker cannot reach (a lap wrapping to a wp0 128 tiles
// across Thais; a woken traveller 23-68 tiles off its route; a LEAVING walk from far away) failed the
// SAME search on every tick: up to 9 NODE candidates x (kernel + stock + 2 offset) 512-node searches,
// ~14 ms, for the 50 ticks (~10 s) the skip threshold needed -- and then again for the next waypoint,
// standing still all the while. The chunk target is a straight-line point 12 tiles out; across a river
// or a block of houses it lands inside the obstacle, so the walker never finds the route that exists.
//
// Now a failed search (a) walks the step field instead -- the planner's own BFS from the bot, exact
// passability, doors as openable -- to the nearest WALKABLE waypoint at or after the cursor
// (recoverUnreachableWp), at most once per tile per waypoint; and (b) arms a per-waypoint backoff, so a
// waypoint nothing reaches costs one search per window instead of one per tick, and is skipped after
// WP_PATHFAIL_SKIP_SEARCHES searches (~12 s, the old ~10 s) rather than 50 ticks.
// ============================================================================
namespace {
	constexpr uint32_t WP_PATHFAIL_SKIP_SEARCHES = 10;
	constexpr uint32_t WP_SKIP_CHAIN_WARN = 4; // consecutive skips on one tile -> [WP_SKIP_CHAIN]

	// Backoff after the n-th consecutive failed search for one waypoint: the first two retry on the
	// next tick (a creature in a corridor, a door being opened), then 0.5, 1, then 2 s.
	int64_t wpNavBackoffMs(uint32_t fails) {
		return fails <= 2 ? 0 : fails == 3 ? 500 : fails == 4 ? 1000 : 2000;
	}

	struct WpNavFail {
		const Waypoint* list = nullptr; // route identity: the vector's storage (+ index + position)
		size_t idx = SIZE_MAX;
		Position wp;
		int64_t retryAtMs = 0;
	};
	std::unordered_map<uint32_t, WpNavFail> s_wpNavFail;

	struct WpRecoverTry {
		const Waypoint* list = nullptr;
		size_t idx = SIZE_MAX;
		Position from;
	};
	std::unordered_map<uint32_t, WpRecoverTry> s_wpRecoverTry;

	struct WpSkipChain {
		Position at;
		uint32_t count = 0;
	};
	std::unordered_map<uint32_t, WpSkipChain> s_wpSkipChain;

	// #238: per bot, the off-floor waypoint being recovered (route identity as in WpNavFail).
	struct WpOffFloor {
		const Waypoint* list = nullptr;
		size_t idx = SIZE_MAX;
		Position wp;
		int64_t sinceMs = 0;      // first tick this waypoint was off-floor (bounds a deferred-plan wait)
		Position resumeTriedAt;   // the resume scan runs once per tile
		uint8_t hopFromZ = 0;     // != 0: a hop we started from this floor has not been judged yet
		uint8_t hops = 0;         // hops that changed the bot's floor
		bool giveUp = false;      // a hop failed, or the planner has no route: the old skip takes over
		bool havePlan = false;    // `hop` is planned from this floor; the bot is walking up to it
		uint8_t budget = 0;       // #299: hops this waypoint may take (set by its first plan; 0 = not planned)
		bool budgetOut = false;   // #299: counted once when the budget ran out
		Position wideTriedAt;     // #299: the cyclic route's wide resume, once per tile
		int64_t approachSinceMs = 0;
		ZPlannedHop hop;
		// #310: this waypoint's planner cost -- searches that ran out of their slice, calls slow enough to
		// make the tick a [PROCBOT_SLOW] on their own, and the total time in the planner.
		uint16_t aborts = 0;
		uint16_t slowPlans = 0;
		uint64_t planUs = 0;
	};
	std::unordered_map<uint32_t, WpOffFloor> s_wpOffFloor;

	// #420: a planned hop given its one attempt past the FC machine's 5-failure guard, per bot: the route
	// and the portal. The same portal on the same route is not re-armed twice (the guard then holds).
	struct WpHopRearm {
		const Waypoint* list = nullptr;
		Position portal;
	};
	std::unordered_map<uint32_t, WpHopRearm> s_wpHopRearm;
	constexpr uint8_t WP_FC_FAIL_GUARD = 5; // startFloorChange refuses at this many consecutive failures

	// #238: consecutive no-route verdicts for one route from one tile (see OffFloorWp::SKIPRUN).
	struct WpNoPlanRun {
		const Waypoint* list = nullptr;
		Position at;
		uint32_t count = 0;
		// #310: the last no-route verdict of this run (same route, same tile) was a plan that never finished
		// -- WP_OFFFLOOR_WAIT_MS of aborted slices -- at this time; 0 = the run has no such verdict.
		int64_t timedOutMs = 0;
	};
	std::unordered_map<uint32_t, WpNoPlanRun> s_wpNoPlanRun;

	// #310 (minor): the Z-REDIRECT demotion to the off-floor recovery runs on every call at its waypoint;
	// [WP_NAVFAIL] oracle= counts it once per waypoint, like the verdicts it sits beside.
	std::unordered_map<uint32_t, WpNavFail> s_wpOracleDemoted;
	std::unordered_map<uint32_t, WpNavFail> s_wpRedirectAway; // [Z_REDIRECT_AWAY] logs once per waypoint

	bool wpNavFailMatches(const WpNavFail& f, const std::vector<Waypoint>& wps, size_t idx, const Position& wp) {
		return f.list == wps.data() && f.idx == idx && f.wp == wp;
	}

	Direction stepDirection(const Position& from, const Position& to) {
		const int32_t dx = static_cast<int32_t>(to.x) - static_cast<int32_t>(from.x);
		const int32_t dy = static_cast<int32_t>(to.y) - static_cast<int32_t>(from.y);
		if (dx == 0) {
			return dy < 0 ? DIRECTION_NORTH : DIRECTION_SOUTH;
		}
		if (dy == 0) {
			return dx < 0 ? DIRECTION_WEST : DIRECTION_EAST;
		}
		if (dx > 0) {
			return dy < 0 ? DIRECTION_NORTHEAST : DIRECTION_SOUTHEAST;
		}
		return dy < 0 ? DIRECTION_NORTHWEST : DIRECTION_SOUTHWEST;
	}

	// The field's own path from its origin to `to` (or to the cheapest reached neighbour, for a tile the
	// flood never enters -- the stepsTo rule), as the cells AFTER the origin in walking order. Descends the
	// BFS distances, so every step is one 8-connected move between flood-passable cells.
	bool fieldPathCells(const botnav::ZStepField& f, const Position& origin, const Position& to, std::vector<Position>& cells) {
		cells.clear();
		int32_t cx = to.x, cy = to.y;
		int32_t d = f.at(cx, cy);
		if (d < 0) {
			for (int32_t dx = -1; dx <= 1; ++dx) {
				for (int32_t dy = -1; dy <= 1; ++dy) {
					const int32_t v = (dx || dy) ? f.at(to.x + dx, to.y + dy) : -1;
					if (v >= 0 && (d < 0 || v < d)) {
						d = v;
						cx = to.x + dx;
						cy = to.y + dy;
					}
				}
			}
			if (d < 0) {
				return false;
			}
		}
		static constexpr int32_t kD[8][2] = { { 0, 1 }, { 0, -1 }, { 1, 0 }, { -1, 0 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 } };
		while (d > 0) {
			cells.emplace_back(static_cast<uint16_t>(cx), static_cast<uint16_t>(cy), origin.z);
			bool moved = false;
			for (const auto& k : kD) {
				if (f.at(cx + k[0], cy + k[1]) == d - 1) {
					cx += k[0];
					cy += k[1];
					--d;
					moved = true;
					break;
				}
			}
			if (!moved) {
				break; // the seed of an origin the flood could not stand on: origin -> seed is one step
			}
		}
		std::reverse(cells.begin(), cells.end());
		return !cells.empty()
			&& std::max(std::abs(static_cast<int32_t>(cells.front().x) - static_cast<int32_t>(origin.x)),
			            std::abs(static_cast<int32_t>(cells.front().y) - static_cast<int32_t>(origin.y)))
			<= 1;
	}

	// #248: 1 in this many same-floor "unreachable" verdicts is checked with the real search anyway; a
	// search that then succeeds is counted as auditFalse (must stay 0) and simply walks.
	constexpr uint32_t WP_ORACLE_AUDIT_EVERY = 32;
	uint32_t s_wpOracleAuditSeq = 0;
	// #248: how far behind the cursor an action waypoint makes the static verdict untrustworthy.
	constexpr size_t WP_ORACLE_ACTION_LOOKBACK = 3;

	// A waypoint that can change the map the verdict was built from: a door, a gate mechanism or lever
	// (use_with), jungle grass (machete), a scripted action, an NPC that opens a way.
	bool wpMayChangeMap(WaypointType t) {
		return t == WaypointType::DOOR || t == WaypointType::ACTION || t == WaypointType::MACHETE
			|| t == WaypointType::USE_WITH || t == WaypointType::NPC_INTERACT;
	}

	// #248: the static flood does not know about a gate the route just opened (#288's Yalahar west gate:
	// use_with the mechanism, then walk through), so a verdict for the cursor or the waypoints just
	// before it on an action is not trusted -- those keep the real search.
	bool wpActionNearCursor(const std::vector<Waypoint>& wps, size_t idx, bool cyclic) {
		const size_t n = wps.size();
		for (size_t back = 0; back <= WP_ORACLE_ACTION_LOOKBACK && back < n; ++back) {
			if (back > idx && !cyclic) {
				break;
			}
			const size_t i = (idx + n - back) % n;
			if (wpMayChangeMap(wps[i].type)) {
				return true;
			}
		}
		return false;
	}

	// Which way the floor-change tile at `p` leads: -1 up, +1 down, 0 = a teleport, both ways, an
	// unknown flag or no floor change here (the caller keeps its own rule then).
	int fcTileDirection(const Position& p) {
		const auto tile = g_game().map.getTile(p);
		if (!tile || tile->hasFlag(TILESTATE_TELEPORT) || !tile->hasFlag(TILESTATE_FLOORCHANGE)) {
			return 0;
		}
		const bool down = tile->hasFlag(TILESTATE_FLOORCHANGE_DOWN);
		const bool up = tile->hasFlag(static_cast<uint32_t>(TILESTATE_FLOORCHANGE) & ~static_cast<uint32_t>(TILESTATE_FLOORCHANGE_DOWN));
		return down == up ? 0 : (down ? 1 : -1);
	}

	// #299: a waypoint on a walk-on floor-change tile is stepped ONTO (maxDist 0, arrival = the floor
	// changed). True when that floor change leads away from the route: the next waypoint is on this
	// same floor, or on a floor the other way. Hunt 80's patrol stands 15 and 28 sit on
	// (32745,31292,10), the stair UP to z9, between z10/z11 waypoints: every lap went up to z9 and came
	// back by WP_OFFFLOOR hops, and the off-floor resume then skipped half the lap. `botnavsim fcdir`
	// lists 207 + 64 such waypoints in the authored data. Teleports keep the old behaviour (their
	// destination is not a floor direction).
	//
	// A route that ENDS on a stair. A last NODE used to stop next to it anyway (the 9-tile pick) and
	// wait out the 30 s timeout there. Now it is judged by where the bot goes on (`after`): 2078's travel_to
	// climbs to its patrol's floor, 1259's and 2071's way home stops beside the stair. A last STAND, and every
	// planner leg (its last waypoint is the portal, never a NODE), is stepped onto as before.
	bool wpFcLeadsAway(const std::vector<Waypoint>& wps, size_t idx, bool cyclic, const Position* after) {
		const size_t n = wps.size();
		if (idx >= n) {
			return false;
		}
		const bool last = idx + 1 >= n && !cyclic;
		if (last ? wps[idx].type != WaypointType::NODE : n < 2) {
			return false;
		}
		const Position& p = wps[idx].pos;
		if (last && !after) {
			return fcTileDirection(p) != 0;
		}
		const Position& next = last ? *after : wps[idx + 1 < n ? idx + 1 : 0].pos;
		const int dir = fcTileDirection(p);
		if (dir == 0) {
			return false; // both (or neither, a flag we do not know): leave it to the route
		}
		if (next.z == p.z) {
			return true;
		}
		return dir > 0 ? next.z < p.z : next.z > p.z;
	}
}

bool BotEngine::recoverUnreachableWp(BotState& bot, const std::shared_ptr<Player>& player,
	const std::vector<Waypoint>& waypoints, size_t& waypointIdx, const WaypointFollowConfig& config) {
	if (!zGraphReady_ || !player || waypointIdx >= waypoints.size()) {
		return false;
	}
	BotCostScope costScope(BCB_RECOVER); // #395
	const Position at = bot.currentPos;
	// Once per tile per waypoint: a field walk that was cut short (a creature, a door that would not
	// open) is retried only after the bot has moved, never every tick from the same spot.
	auto& tried = s_wpRecoverTry[bot.guid];
	if (tried.list == waypoints.data() && tried.idx == waypointIdx && tried.from == at) {
		return false;
	}
	tried = { waypoints.data(), waypointIdx, at };
	// Candidates: the cursor and the waypoints after it, up to and INCLUDING the first one that is not a
	// plain NODE/STAND -- an NPC greet, a door, a ladder, a stair is walked to, never skipped past.
	const size_t n = waypoints.size();
	const size_t limit = config.cyclicRoute ? std::min(n, waypointIdx + WP_RESUME_CYCLIC_WINDOW) : n;
	// #248: the component labels answer "can the field reach any of them" in O(1) per waypoint. When none
	// of the candidates is in the bot's component the step field (a BFS of up to Z_END_LEG_BUDGET cells,
	// once per tile) would only confirm it.
	{
		bool anyReachable = false;
		for (size_t i = waypointIdx; i < limit && !anyReachable; ++i) {
			const Waypoint& w = waypoints[i];
			if (w.type == WaypointType::TELEPORT) {
				break;
			}
			anyReachable = w.pos.z == at.z && zSameFloorVerdict(at, w.pos) != 2;
			if (w.type != WaypointType::NODE && w.type != WaypointType::STAND) {
				break;
			}
		}
		if (!anyReachable) {
			s_wpNav60sNone++;
			return false;
		}
	}
	const ZStepPtr field = zWalkStepsFrom(at);
	if (!field) {
		return false;
	}
	int32_t best = -1;
	size_t bestIdx = waypointIdx;
	// #422: each candidate's walk steps (-1 = not walkable), indexed from the cursor.
	std::vector<int32_t> candSteps;
	candSteps.reserve(std::min<size_t>(limit - waypointIdx, 64));
	for (size_t i = waypointIdx; i < limit; ++i) {
		const Waypoint& w = waypoints[i];
		if (w.type == WaypointType::TELEPORT) {
			break;
		}
		int32_t st = -1;
		if (w.pos.z == at.z) {
			st = field->stepsTo(w.pos);
			// `<=`: of equally near waypoints take the later one (further along the route).
			if (st >= 0 && (best < 0 || st <= best)) {
				best = st;
				bestIdx = i;
			}
		}
		candSteps.push_back(st);
		if (w.type != WaypointType::NODE && w.type != WaypointType::STAND) {
			break;
		}
	}
	// #422: the nearest row is the resume point only for a bot that is really off its route. The walker
	// also fails for a bot ON its route -- a dogleg leg beyond the direct-first band (hunt 71 travel_from
	// wp 37 -> 38, cheb 41, 58 walk steps: the chunk aimed into a wall 9 tiles out) -- and the nearest row
	// then skipped the rows in between (wp 38 -> 42, the trainer-room pause rows 39-41 never walked). The
	// EARLIEST row whose walk is <= nearest * WP_RECOVER_SEQ_MULT + WP_RECOVER_SEQ_SLACK is taken: in
	// sequence when the bot can still walk there at a sane cost, the nearest only when the rows before it
	// are unwalkable or far behind (a woken traveller, a LEAVING walk started far from its first rows).
	const size_t nearestIdx = bestIdx;
	if (best >= 0) {
		const int32_t seqCap = best * WP_RECOVER_SEQ_MULT + WP_RECOVER_SEQ_SLACK;
		for (size_t k = 0; k < candSteps.size() && waypointIdx + k < nearestIdx; ++k) {
			if (candSteps[k] >= 0 && candSteps[k] <= seqCap) {
				best = candSteps[k];
				bestIdx = waypointIdx + k;
				s_wpNav60sSeqKept += static_cast<uint32_t>(nearestIdx - bestIdx);
				break;
			}
		}
	}
	const Position cur = waypoints[waypointIdx].pos;
	const int32_t curCheb = std::max(std::abs(static_cast<int32_t>(cur.x) - static_cast<int32_t>(at.x)),
		std::abs(static_cast<int32_t>(cur.y) - static_cast<int32_t>(at.y)));
	if (best < 0) {
		s_wpNav60sNone++;
		castLog(bot, fmt::format("{}: [WP_UNREACHABLE] wp {}/{} at ({},{},{}) cheb={} — no waypoint walkable from ({},{},{})",
			config.logPrefix, waypointIdx + 1, n, cur.x, cur.y, cur.z, curCheb, at.x, at.y, at.z));
		return false;
	}
	std::vector<Position> cells;
	if (!fieldPathCells(*field, at, waypoints[bestIdx].pos, cells)) {
		s_wpNav60sNone++;
		return false;
	}
	// The field treats an openable door as open. Open one we are standing at; stop in front of any later
	// one (the next failed search, from there, opens it).
	size_t walkLen = cells.size();
	for (size_t i = 0; i < cells.size(); ++i) {
		const auto tile = g_game().map.getTile(cells[i]);
		if (!tile || !tile->hasFlag(TILESTATE_BLOCKSOLID)) {
			continue;
		}
		if (i == 0 && tryOpenDoorAt(bot, player, cells[0])) {
			continue;
		}
		walkLen = i;
		break;
	}
	const size_t fromIdx = waypointIdx;
	if (bestIdx != waypointIdx) {
		waypointIdx = bestIdx;
		s_routeWpTimer.erase(bot.guid);
		s_wpNav60sResume++;
	}
	// #422: skipped = the 1-based rows the cursor jumps over (the cursor's own row included), "-" = none;
	// nearest = the row the old nearest-row pick would have taken (kept = rows walked in sequence instead).
	const std::string skipped = bestIdx == fromIdx ? std::string("-")
		: bestIdx == fromIdx + 1               ? fmt::format("{}", fromIdx + 1)
		                                       : fmt::format("{}-{}", fromIdx + 1, bestIdx);
	s_wpNav60sSkippedWps += static_cast<uint32_t>(bestIdx - fromIdx);
	botlog::debug("[WP_RECOVER] bot='{}' route={} wp {}->{}/{} steps={} walk={} cheb={} at=({},{},{}) to=({},{},{}) skipped={} nearest={} kept={}",
		bot.name, config.logPrefix, fromIdx + 1, bestIdx + 1, n, best, walkLen, curCheb, at.x, at.y, at.z,
		waypoints[bestIdx].pos.x, waypoints[bestIdx].pos.y, waypoints[bestIdx].pos.z, skipped, nearestIdx + 1,
		nearestIdx - bestIdx);
	wpRankFollow(bot, config.logPrefix, waypoints, fromIdx, WpRankEv::STUCK); // #6
	immuneBoxNoteTry(bot, player, "wp_recover"); // #8: a recovery from (nearly) the same tile again = the last one failed
	if (walkLen == 0) {
		// Resumed, but the first step is a door that will not open: the caller backs off as usual.
		return bestIdx != fromIdx;
	}
	std::vector<Direction> dirs;
	dirs.reserve(walkLen);
	Position prev = at;
	for (size_t i = 0; i < walkLen; ++i) {
		dirs.push_back(stepDirection(prev, cells[i]));
		prev = cells[i];
	}
	std::reverse(dirs.begin(), dirs.end()); // end-first: the walker pops from the back
	// A fresh per-waypoint clock for a walk that is actually under way: a 75-step field walk must not
	// arrive to find the stuck timer it started under already spent.
	s_routeWpTimer.erase(bot.guid);
	botStartAutoWalk(bot, player, dirs);
	s_wpNav60sWalk++;
	return true;
}

// ============================================================================
// #238: off-floor waypoints on authored routes.
//
// Soak 2026-11-24 (#228 build, GM + cameras, 38.5 min): 1,098 `wp-skip-z-mismatch` against 77
// `wp-skip-pathfail`, in 163 runs; 58 of them consumed the route to its last waypoint. A waypoint on
// another floor with no walk-on-FC tile under it had no recovery at all: followWaypoints counted 10
// calls (~1.8 s) and skipped it, then the next, with the bot standing still until the route ran out.
// The bots were on the wrong floor for ordinary reasons -- a depot locker walk down to Ab'Dendriel's
// z8 lockers followed by a `depot~*` route that starts on z7 (Bier Salgado: 56 skips, 100 s), an
// arrival tile on another floor than its route (Farmine z10, Kazordoon z11), a stray stair.
//
// Now, after WP_OFFFLOOR_DEBOUNCE calls of mismatch: (a) resume at the waypoint on the bot's OWN floor
// that the step field reaches soonest, scanning forward (never past a teleport, never past an action
// waypoint on this floor), exactly like #228's recovery and #229's wake resume; else (b) plan the
// floor hop to the waypoint with the z-planner and hand it to the FC machine -- what goTo's callers
// get for a cross-floor target -- up to WP_OFFFLOOR_MAX_HOPS floors; else the old skip.
// ============================================================================
namespace {
	constexpr uint32_t WP_OFFFLOOR_DEBOUNCE = 3; // mismatch calls before acting (a z change in flight)
	// #310: how long a timed-out plan from one tile shortens the next off-floor waypoints' wait (see below).
	constexpr int64_t WP_OFFFLOOR_CARRY_MS = 30000;
	// #310: a zPlanNextHop call at least this long is counted as slow: the [PROCBOT_SLOW] line (bot_tick.cpp
	// ProcTimer, > 10 ms of processBot) then fires for that tick whatever else the bot did.
	constexpr uint64_t WP_PLAN_SLOW_US = 10000;
	// #246: steps a progress-tracked route may walk without getting closer and still count as moving:
	// the best walk-step distance so far + slack, within [MIN, MAX]. Off the field the distance is
	// 100000 + Chebyshev, so MAX is what applies there. The Thais pocket costs ~20 (11 in, ~10 out).
	constexpr int32_t WP_WALK_NOGAIN_SLACK = 16;
	constexpr int32_t WP_WALK_NOGAIN_MIN = 24;
	constexpr int32_t WP_WALK_NOGAIN_MAX = 120;

	// Judge the hop started for this bot's off-floor waypoint (the FC machine owned the ticks in
	// between): a floor change happened or it did not. Called from recoverOffFloorWp and, because a
	// hop that lands ON the waypoint's floor never re-enters it, from followWaypoints' same-floor path.
	void wpOffFloorJudge(const BotState& bot, const std::string& prefix, size_t idx, size_t n) {
		auto it = s_wpOffFloor.find(bot.guid);
		if (it == s_wpOffFloor.end() || it->second.hopFromZ == 0) {
			return;
		}
		auto& st = it->second;
		const Position& at = bot.currentPos;
		const bool moved = at.z != st.hopFromZ;
		botlog::debug("[WP_OFFFLOOR] bot='{}' route={} wp {}/{} ({},{},{}) hop {} z={}->{} at=({},{},{})",
			bot.name, prefix, idx + 1, n, st.wp.x, st.wp.y, st.wp.z, moved ? "ok" : "FAILED",
			st.hopFromZ, at.z, at.x, at.y, at.z);
		if (moved) {
			st.hops++;
			s_wpOff60sHopOk++;
		} else {
			st.giveUp = true;
			s_wpOff60sHopFail++;
		}
		st.hopFromZ = 0;
	}
}

BotEngine::OffFloorWp BotEngine::recoverOffFloorWp(BotState& bot, const std::shared_ptr<Player>& player,
	const std::vector<Waypoint>& waypoints, size_t& waypointIdx, const WaypointFollowConfig& config) {
	if (!zGraphReady_ || !player || waypointIdx >= waypoints.size() || bot.fcState != FloorChangeState::NONE) {
		return OffFloorWp::NONE;
	}
	BotCostScope costScope(BCB_RECOVER); // #395
	const Position at = bot.currentPos;
	const Position wp = waypoints[waypointIdx].pos;
	const size_t n = waypoints.size();
	const int64_t now = OTSYS_TIME();
	auto& st = s_wpOffFloor[bot.guid];
	if (st.list != waypoints.data() || st.idx != waypointIdx || st.wp != wp) {
		st = WpOffFloor {};
		st.list = waypoints.data();
		st.idx = waypointIdx;
		st.wp = wp;
		st.sinceMs = now;
	}
	wpOffFloorJudge(bot, config.logPrefix, waypointIdx, n);

	// Resume on this floor: the waypoint after the cursor, within `window`, that the step field reaches
	// soonest (never past a teleport or past an action / floor-change waypoint on this floor). #248: the
	// component labels drop the waypoints the field cannot reach first, and when none is left the field
	// (a BFS of up to Z_END_LEG_BUDGET cells) is not built at all.
	auto tryResume = [&](size_t window, const char* how) -> bool {
		const size_t limit = std::min(n, waypointIdx + window);
		// One scan, run twice: first only "is any candidate in the bot's component", then the field.
		auto scan = [&](const botnav::ZStepField* field, int32_t& best, size_t& bestIdx) {
			for (size_t i = waypointIdx + 1; i < limit; ++i) {
				const Waypoint& w = waypoints[i];
				if (w.type == WaypointType::TELEPORT || botIsNpcTravel(w)) { // #401: nor past an NPC ride
					break;
				}
				if (w.pos.z != at.z) {
					continue; // another floor: what the old skip chain walked past, one 1.8 s at a time
				}
				if (zSameFloorVerdict(at, w.pos) != 2) {
					const int32_t steps = field ? field->stepsTo(w.pos) : 0;
					// `<=`: of equally near waypoints take the later one (further along the route).
					if (steps >= 0 && (best < 0 || steps <= best)) {
						best = steps;
						bestIdx = i;
						if (!field) {
							return;
						}
					}
				}
				if (w.type != WaypointType::NODE && w.type != WaypointType::STAND) {
					break; // an action / floor change on this floor is walked to, never skipped past
				}
			}
		};
		int32_t best = -1;
		size_t bestIdx = waypointIdx;
		scan(nullptr, best, bestIdx);
		if (best < 0) {
			return false;
		}
		const ZStepPtr field = zWalkStepsFrom(at);
		if (!field) {
			return false;
		}
		best = -1;
		bestIdx = waypointIdx;
		scan(field.get(), best, bestIdx);
		if (best < 0) {
			return false;
		}
		const Position to = waypoints[bestIdx].pos;
		botlog::debug("[WP_OFFFLOOR] bot='{}' route={} wp {}/{} ({},{},{}) at=({},{},{}) resume{} -> wp {} ({},{},{}) steps={}",
			bot.name, config.logPrefix, waypointIdx + 1, n, wp.x, wp.y, wp.z, at.x, at.y, at.z, how,
			bestIdx + 1, to.x, to.y, to.z, best);
		wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::OFFFLOOR); // #6
		waypointIdx = bestIdx;
		s_routeWpTimer.erase(bot.guid);
		s_wpOffFloor.erase(bot.guid);
		s_wpNoPlanRun.erase(bot.guid);
		s_wpOff60sResume++;
		return true;
	};
	// #299: a patrol lap does not skip ahead past more than a few of its own waypoints before the hop
	// to the cursor's floor has had its chance; the full window is the fallback when there is no hop.
	// `st` is gone once a resume succeeds, so it is read before the call.
	auto tryWideResume = [&]() -> bool {
		if (!config.cyclicRoute || WP_RESUME_CYCLIC_WINDOW <= WP_OFFFLOOR_CYCLIC_NEAR || st.wideTriedAt == at) {
			return false;
		}
		st.wideTriedAt = at;
		return tryResume(WP_RESUME_CYCLIC_WINDOW, " (wide)");
	};

	// (a) Resume on this floor. Once per tile -- and not at all while walking up to a planned hop.
	if (!st.havePlan && st.resumeTriedAt != at) {
		st.resumeTriedAt = at;
		if (tryResume(config.cyclicRoute ? WP_OFFFLOOR_CYCLIC_NEAR : n, "")) {
			return OffFloorWp::RESUMED;
		}
	}

	// (b) Plan the floor hop to the waypoint itself.
	const uint8_t budget = st.budget ? st.budget : WP_OFFFLOOR_MAX_HOPS;
	if (st.giveUp || st.hops >= budget) {
		if (st.hops >= budget && !st.budgetOut) {
			st.budgetOut = true;
			s_wpOff60sBudgetOut++;
			botlog::debug("[WP_OFFFLOOR] bot='{}' route={} wp {}/{} ({},{},{}) at=({},{},{}) out of hops ({}/{})",
				bot.name, config.logPrefix, waypointIdx + 1, n, wp.x, wp.y, wp.z, at.x, at.y, at.z, st.hops, budget);
		}
		if (tryWideResume()) {
			return OffFloorWp::RESUMED;
		}
		return OffFloorWp::NONE;
	}
	if (st.havePlan && st.hop.portal.pos.z != at.z) {
		st.havePlan = false; // the floor changed under the approach: plan again from here
	}
	if (!st.havePlan) {
		ZPlannedHop hop;
		size_t planHops = 0;
		const uint64_t planT0 = botMonoUs();
		const bool planned = zPlanNextHop(bot, wp, hop, false, &planHops);
		const uint64_t planUs = botMonoUs() - planT0;
		st.planUs += planUs;
		if (planUs >= WP_PLAN_SLOW_US) {
			st.slowPlans++;
			s_wpOff60sSlowPlans++;
		}
		if (!planned && lastZPlanResult_ == ZPlanResult::ABORTED) {
			st.aborts++;
			s_wpOff60sAborts++;
		}
		if (!planned) {
			const bool planWait = lastZPlanWasWait();
			// #310: one search slice per waypoint once the goal has timed out. The wait below exists for a
			// cold cache, and each of its retries is a whole aborted search slice (~15 ms, a PROCBOT_SLOW
			// tick): ~4 per waypoint, and a run of far waypoints (1388 travel_to wp 7-9) paid it for each.
			// When the previous off-floor waypoint of THIS route, from THIS tile, already spent its whole
			// window without a finished plan, a later one still gets its search -- any plan that finishes
			// in it (ok, fail, cached verdict) is used exactly as before -- but an aborted slice or the
			// planner's own backoff is now the no-plan at once. A deferral ran no search and still waits.
			bool carry = false;
			if (planWait && lastZPlanResult_ != ZPlanResult::DEFERRED) {
				if (auto rit = s_wpNoPlanRun.find(bot.guid); rit != s_wpNoPlanRun.end() && rit->second.list == waypoints.data()
				    && rit->second.at == at && rit->second.timedOutMs > 0 && now - rit->second.timedOutMs <= WP_OFFFLOOR_CARRY_MS) {
					carry = true;
				}
			}
			// #310: the planner's own verdict that waiting cannot help: this abort (or the backoff now answering
			// for the pair) STALLED -- it computed no new flood, so the slice went into the search itself over
			// warm floods, and the retry after the backoff repeats it to the same depth; or the exact pair
			// stalled before (lastZPlanStalled_, bot_zgraph.cpp ZStallEntry). The old wait spent its 3 s on
			// that backoff plus one more identical search. Like planScopedWalk (#116 review round 2), which
			// stops waiting once the backoff arms; a cold-cache abort (free retry, or armed while its floods
			// were still growing) and a deferral still wait as before.
			const bool stalled = planWait && !carry && lastZPlanStalled_;
			if (planWait && !carry && !stalled && now - st.sinceMs < WP_OFFFLOOR_WAIT_MS) {
				s_wpOff60sWait++;
				return OffFloorWp::WAIT; // cold cache: "not yet", not "no route"
			}
			if (stalled) {
				s_wpOff60sStalled++;
			}
			st.giveUp = true;
			s_wpOff60sNoPlan++;
			if (tryWideResume()) {
				return OffFloorWp::RESUMED;
			}
			auto& run = s_wpNoPlanRun[bot.guid];
			const bool sameRun = run.list == waypoints.data() && run.at == at;
			run.count = sameRun ? run.count + 1 : 1;
			if (!sameRun) {
				run.timedOutMs = 0;
			}
			if (planWait) {
				run.timedOutMs = now;
			}
			run.list = waypoints.data();
			run.at = at;
			const char* why = carry ? "carry" : stalled ? "stalled" : planWait ? "wait" : "fail";
			// Soak 2026-11-25: script 1262's patrol leaves z10 by an NPC teleport and ends on z14, so
			// its lap wrap to wp 1 on z8 has no way back; the bot skip-lapped the 74 waypoints at
			// 1.8 s each, indefinitely (169 of the tour's 174 remaining z-mismatch skips).
			if (run.count >= WP_OFFFLOOR_NOPLAN_RUN) {
				// #248: the run also passes plain waypoints on this floor that the labels prove the bot
				// cannot walk to; it stops at one it may reach, at any action waypoint, and at a teleport.
				size_t to = waypointIdx + 1;
				while (to < n && waypoints[to].type != WaypointType::TELEPORT && !botIsNpcTravel(waypoints[to]) // #401
				       && (waypoints[to].pos.z != at.z
				           || ((waypoints[to].type == WaypointType::NODE || waypoints[to].type == WaypointType::STAND)
				               && zSameFloorVerdict(at, waypoints[to].pos) == 2))) {
					++to;
				}
				botlog::debug("[WP_OFFFLOOR] bot='{}' route={} wp {}/{} ({},{},{}) at=({},{},{}) noplan x{} why={} waitedMs={} -> skip run to wp {}/{} "
					"aborts={} slowPlans={} planMs={:.1f}",
					bot.name, config.logPrefix, waypointIdx + 1, n, wp.x, wp.y, wp.z, at.x, at.y, at.z, run.count,
					why, now - st.sinceMs, std::min(to + 1, n), n, st.aborts, st.slowPlans, st.planUs / 1000.0);
				if (audFor(AUD_PATHOUT, bot.guid)) [[unlikely]] {
					botAudPathout(bot, "stuck", config.logPrefix, waypointIdx, n, "wp-skip-offfloor-run",
						static_cast<int64_t>(to - waypointIdx));
				}
				s_wpOff60sSkipRun++;
				s_wpOff60sSkipRunWps += static_cast<uint32_t>(to - waypointIdx);
				s_wpNoPlanRun.erase(bot.guid);
				s_wpOffFloor.erase(bot.guid);
				s_routeWpTimer.erase(bot.guid);
				wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::OFFFLOOR); // #6
				waypointIdx = to;
				return OffFloorWp::SKIPRUN;
			}
			botlog::debug("[WP_OFFFLOOR] bot='{}' route={} wp {}/{} ({},{},{}) at=({},{},{}) noplan why={} waitedMs={} -> skip ({} in a row) "
				"aborts={} slowPlans={} planMs={:.1f}",
				bot.name, config.logPrefix, waypointIdx + 1, n, wp.x, wp.y, wp.z, at.x, at.y, at.z, why, now - st.sinceMs,
				run.count, st.aborts, st.slowPlans, st.planUs / 1000.0);
			return OffFloorWp::NONE;
		}
		if (st.budget == 0) {
			// #299: the whole route's length decides, plus one hop of slack for a stair the FC machine
			// takes instead of the planned one. Never below the old flat cap.
			st.budget = static_cast<uint8_t>(std::clamp<size_t>(planHops + 1, WP_OFFFLOOR_MAX_HOPS, WP_OFFFLOOR_HOP_CAP));
		}
		if (st.hops >= WP_OFFFLOOR_MAX_HOPS) {
			s_wpOff60sBudget++; // a hop the old flat cap would have refused
		}
		st.hop = hop;
		st.havePlan = true;
		st.approachSinceMs = now;
		s_wpNoPlanRun.erase(bot.guid);
		s_wpOff60sHop++;
		botlog::debug("[WP_OFFFLOOR] bot='{}' route={} wp {}/{} ({},{},{}) at=({},{},{}) hop {} {} at ({},{},{}) lands ({},{},{}) plan={} budget={} "
			"aborts={} slowPlans={} planMs={:.1f}",
			bot.name, config.logPrefix, waypointIdx + 1, n, wp.x, wp.y, wp.z, at.x, at.y, at.z,
			botnav::zPortalKindName(hop.portal.kind), hop.portal.goesDown ? "DOWN" : "UP",
			hop.portal.pos.x, hop.portal.pos.y, hop.portal.pos.z,
			hop.portal.landing.x, hop.portal.landing.y, hop.portal.landing.z, planHops, st.budget,
			st.aborts, st.slowPlans, st.planUs / 1000.0);
	}
	// Approach with fcState left at NONE, like planScopedWalk's ZLEG: the FC machine owns the WHOLE
	// tick once engaged, so entering it 40 tiles out would silence self-defense and combat for the
	// walk. Within Z_FC_ENGAGE_DIST (or once the plain walk cannot make it) the machine takes over;
	// its planned-hop leg has the bounded wide search.
	const Position portal = st.hop.portal.pos;
	const int32_t hopDist = std::max(std::abs(static_cast<int32_t>(portal.x) - static_cast<int32_t>(at.x)),
		std::abs(static_cast<int32_t>(portal.y) - static_cast<int32_t>(at.y)));
	if (hopDist > Z_FC_ENGAGE_DIST && now - st.approachSinceMs < 60000) {
		if (!player->listWalkDir.empty() || goTo(bot, portal, 3)) {
			return OffFloorWp::HOP;
		}
	}
	if (!player->listWalkDir.empty()) {
		player->listWalkDir.clear();
		player->stopEventWalk();
	}
	// #420: startFloorChange silently refuses once the bot has WP_FC_FAIL_GUARD consecutive FC failures,
	// and only a reroll or an FC success clears that count -- neither happens inside an authored route.
	// So a bot that failed a few greedy stairs earlier in the hunt logged `hop ... plan=N` here for every
	// later off-floor row, never walked one, and skipped each row 1.4 s later on the z mismatch (2068
	// LEAVING wp 2-40, 2068 / 1282 travel_to; 35 cases before round 9). A planned hop is the planner's
	// verdict for a portal not yet blacklisted, so it gets ONE attempt per portal per route: the guard is
	// lowered to one short of the cap, and a failure puts it straight back (and blacklists the portal on
	// the planned-hop give-up path, so the next plan goes elsewhere).
	uint8_t& fcFails = s_fcConsecutiveFailures[bot.guid];
	if (fcFails >= WP_FC_FAIL_GUARD) {
		auto& rearm = s_wpHopRearm[bot.guid];
		if (rearm.list == waypoints.data() && rearm.portal == portal) {
			botlog::debug("[WP_OFFFLOOR] bot='{}' route={} wp {}/{} ({},{},{}) at=({},{},{}) hop refused fcFails={} portal=({},{},{}) already re-armed",
				bot.name, config.logPrefix, waypointIdx + 1, n, wp.x, wp.y, wp.z, at.x, at.y, at.z, static_cast<int>(fcFails),
				portal.x, portal.y, portal.z);
			st.havePlan = false;
			st.giveUp = true;
			s_wpOff60sHopRefused++;
			return OffFloorWp::NONE;
		}
		botlog::debug("[WP_OFFFLOOR] bot='{}' route={} wp {}/{} ({},{},{}) at=({},{},{}) hop rearm fcFails={} portal=({},{},{})",
			bot.name, config.logPrefix, waypointIdx + 1, n, wp.x, wp.y, wp.z, at.x, at.y, at.z, static_cast<int>(fcFails),
			portal.x, portal.y, portal.z);
		rearm = { waypoints.data(), portal };
		fcFails = WP_FC_FAIL_GUARD - 1;
		s_wpOff60sHopRearm++;
	}
	// startFloorChange keeps a plan that starts on the bot's floor instead of re-deriving it.
	s_plannedFc[bot.guid] = st.hop;
	startFloorChange(bot, st.hop.portal.goesDown, wp);
	st.havePlan = false;
	if (bot.fcState == FloorChangeState::NONE) {
		// The FC machine refused (a level-door gate, or the guard above held): the old skip takes over.
		botlog::debug("[WP_OFFFLOOR] bot='{}' route={} wp {}/{} ({},{},{}) at=({},{},{}) hop refused fcFails={} portal=({},{},{}) fc-start",
			bot.name, config.logPrefix, waypointIdx + 1, n, wp.x, wp.y, wp.z, at.x, at.y, at.z,
			static_cast<int>(s_fcConsecutiveFailures[bot.guid]), portal.x, portal.y, portal.z);
		s_plannedFc.erase(bot.guid);
		st.giveUp = true;
		s_wpOff60sHopFail++;
		s_wpOff60sHopRefused++;
		return OffFloorWp::NONE;
	}
	st.hopFromZ = at.z;
	// The waypoint's clock restarts on the floor the hop lands on: time spent on the stairs is not
	// time stuck at the waypoint.
	s_routeWpTimer.erase(bot.guid);
	return OffFloorWp::HOP;
}

// ============================================================================
// Unified waypoint-following function — used by city routes, travel, leaving, patrol
// ============================================================================

// ============================================================================
// #288: shovel holes on hunt routes.
//
// A `hole` waypoint used to be a plain "stand here" (arrival 0, no action): the bot walked onto
// the stone pile, nothing dug it, and the route fell back to the entry teleport (1381, 1382, and
// every script that digs into a cave). Now, while the pile is there, the bot stands NEXT to it
// and uses a shovel on it -- onUseShovel opens the hole and drops the user a floor, the same
// server path a player's click takes. The importer writes `hole(P)` then `stand(P)`: the stand
// is the player stepping into the opened hole, which the shovel already did, so it is skipped.
// ============================================================================
namespace {
	enum class HoleTile : uint8_t { NONE, PILE, DIG_SAND };

	HoleTile classifyHoleTile(const Position& p) {
		const auto tile = g_game().map.getTile(p);
		if (!tile) {
			return HoleTile::NONE;
		}
		int32_t idx = -1;
		if (botFindShovelPile(tile, idx)) { // #443: incl. the scripted stone pile 1822
			return HoleTile::PILE;
		}
		if (const auto& g = tile->getGround(); g && g->getID() == DIG_SAND_GROUND_ID
		    && g->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID) == DIG_SAND_ACTION_ID) {
			return HoleTile::DIG_SAND;
		}
		return HoleTile::NONE;
	}

	// Per-bot dig attempts on the current hole (journal rate limit) and the one-shot rewind marker.
	struct HoleDigAttempt {
		uint64_t key = 0;
		uint32_t tries = 0;
	};
	std::unordered_map<uint32_t, HoleDigAttempt> s_holeDig;
	std::unordered_map<uint32_t, uint64_t> s_holeRewound;
}

BotEngine::HoleDigStep BotEngine::digHoleWaypoint(BotState& bot, const std::shared_ptr<Player>& player,
                                                  const Waypoint& waypoint) {
	const Position& wp = waypoint.pos;
	const HoleTile kind = classifyHoleTile(wp);
	if (kind == HoleTile::NONE) {
		s_holeDig.erase(bot.guid);
		return HoleDigStep::NOT_DIGGABLE;
	}
	const char* type = kind == HoleTile::PILE ? "shovel" : "dig_sand";
	const uint64_t key = packPosU64(wp);
	auto& att = s_holeDig[bot.guid];
	if (att.key != key) {
		att = { key, 0 };
	}

	// Standing ON the pile: STACKPOS_USETARGET would hand the shovel the bot itself (the top
	// creature). Step off first, as a player does -- the same move the FC machine makes.
	if (bot.currentPos == wp) {
		static const Direction dirs[] = { DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST };
		for (auto dir : dirs) {
			Position adj = wp;
			switch (dir) {
				case DIRECTION_NORTH: adj.y--; break;
				case DIRECTION_EAST: adj.x++; break;
				case DIRECTION_SOUTH: adj.y++; break;
				default: adj.x--; break;
			}
			const auto adjTile = g_game().map.getTile(adj);
			if (adjTile && !adjTile->hasFlag(TILESTATE_FLOORCHANGE)
			    && adjTile->queryAdd(0, player, 1, FLAG_PATHFINDING) == RETURNVALUE_NOERROR) {
				g_game().internalMoveCreature(player, dir, FLAG_NOLIMIT);
				castLog(bot, fmt::format("HOLE: on the {} at ({},{},{}), stepping off to dig it", type, wp.x, wp.y, wp.z));
				return HoleDigStep::PENDING;
			}
		}
		if (++att.tries == 1) {
			noteObstacle(bot, type, wp, "boxed_in");
		}
		return HoleDigStep::PENDING;
	}

	att.tries++;
	uint16_t hit = 0;
	const Position from = player->getPosition();
	const bool used = castToolAt(bot, SHOVEL_ITEM_ID, wp, &hit);
	// #443: same cadence as the [OBSTACLE] line below (first try, every 5th, the fall); piles only,
	// dig sand opens one dig in five and would flood the journal.
	if (kind == HoleTile::PILE && (att.tries == 1 || att.tries % 5 == 0 || player->getPosition().z != wp.z)) {
		noteShovelUse(bot, "hole", wp, hit, used, from);
	}
	if (player->getPosition().z != wp.z) {
		noteObstacle(bot, type, wp, "ok", hit != 0 ? hit : DIG_SAND_GROUND_ID);
		s_holeDig.erase(bot.guid);
		s_holeRewound.erase(bot.guid);
		return HoleDigStep::FELL;
	}
	// Not through. Dig sand opens one dig in five (hole 615, walk-on: the next call classifies it
	// NONE and the walker steps in). A pile that did not drop us: pz-locked, or a creature stands on
	// it and took the use. Either way hold the waypoint; the 30s per-waypoint timer still bounds it.
	if (att.tries == 1 || att.tries % 5 == 0) {
		const bool opened = classifyHoleTile(wp) == HoleTile::NONE;
		noteObstacle(bot, type, wp, opened ? "opened" : (kind == HoleTile::DIG_SAND ? "dig" : "fail"), hit);
	}
	return HoleDigStep::PENDING;
}

// #288: `hole(P)` is followed by `stand(P)` in most imported scripts -- the player stepping into
// the hole it just opened. The bot is already a floor down, so that stand is satisfied.
void BotEngine::skipHoleDupStand(BotState& bot, const std::vector<Waypoint>& waypoints, size_t& waypointIdx,
                                 const Position& holePos, WaypointFollowResult& result, const std::string& prefix) {
	if (waypointIdx >= waypoints.size()) {
		return;
	}
	const auto& next = waypoints[waypointIdx];
	if (next.pos != holePos || (next.type != WaypointType::STAND && next.type != WaypointType::NODE)) {
		return;
	}
	castLog(bot, fmt::format("{}: HOLE: skipped duplicate stand wp {}/{} on the hole tile ({},{},{})",
		prefix, waypointIdx + 1, waypoints.size(), holePos.x, holePos.y, holePos.z));
	result.lastReachedIndex = waypointIdx;
	waypointIdx++;
}

BotEngine::WaypointFollowResult BotEngine::followWaypoints(
	BotState& bot,
	const std::vector<Waypoint>& waypoints,
	size_t& waypointIdx,
	uint32_t& skipCount,
	const WaypointFollowConfig& config)
{
	BotCostScope costScope(BCB_WP); // #395
	WaypointFollowResult result;
	if (waypoints.empty()) { result.inProgress = false; return result; }

	auto player = bot.getPlayer();
	if (!player) { result.inProgress = false; return result; }
	// BOT_TEST_HARNESS: `pathout` only for a route that was still open when this call began, so a
	// caller re-entering a finished route does not re-emit "arrived" every tick.
	const size_t audIdxAtEntry = waypointIdx;

	// #386 GRACE-FC: the walk-on FC arrival seen through the floor-change latch (s_zChangeLatch) rather
	// than the one-run lastPos/currentPos pair: the bot left wp's floor from on/next to wp and is still on
	// the floor it landed on, near the landing. Used only where the pair says "not arrived".
	auto latchedFcArrival = [&](const Position& wpPos) -> const ZChangeLatch* {
		auto it = s_zChangeLatch.find(bot.guid);
		if (it == s_zChangeLatch.end()) return nullptr;
		const ZChangeLatch& l = it->second;
		if (OTSYS_TIME() - l.atMs > ZCHANGE_LATCH_MS) {
			s_zChangeLatch.erase(it);
			return nullptr;
		}
		const auto cheb = [](const Position& a, const Position& b) {
			return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)),
			                std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
		};
		if (l.from.z != wpPos.z || bot.currentPos.z == wpPos.z || bot.currentPos.z != l.to.z) return nullptr;
		if (cheb(l.from, wpPos) > 1 || cheb(bot.currentPos, l.to) > ZCHANGE_LATCH_RADIUS) return nullptr;
		return &l;
	};
	auto noteLateFcArrival = [&](const ZChangeLatch& l, const Position& wpPos, bool inGrace) {
		s_graceFcLateArrivals++;
		botlog::debug("[GRACE_FC] late-arrival bot='{}' route={} wp {}/{} ({},{},{}) left=({},{},{}) landed=({},{},{}) "
			"now=({},{},{}) age={}ms in_grace={} total={}",
			bot.name, config.logPrefix, waypointIdx + 1, waypoints.size(), wpPos.x, wpPos.y, wpPos.z,
			l.from.x, l.from.y, l.from.z, l.to.x, l.to.y, l.to.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
			OTSYS_TIME() - l.atMs, inGrace ? 1 : 0, s_graceFcLateArrivals);
	};

	// Global stuck timeout: if no waypoint progress for globalTimeoutMs, abort
	if (config.globalTimeoutMs > 0) {
		auto& progress = s_routeProgress[bot.guid];
		if (progress.second == 0 || progress.first != waypointIdx) {
			progress = {waypointIdx, OTSYS_TIME()};
		}
		int64_t noProgressDuration = OTSYS_TIME() - progress.second;
		if (noProgressDuration > config.globalTimeoutMs) {
			castLogError(bot, fmt::format("{}: No progress for {:.0f}min (wp {}/{}) — aborting",
				config.logPrefix, noProgressDuration / 60000.0, waypointIdx + 1, waypoints.size()));
			trackNavEvent("route_stuck", bot, bot.huntScriptId, getHuntScriptName(bot, huntScripts_),
				bot.townId, "waypoint",
				fmt::format("wp {}/{} stuck {:.0f}min", waypointIdx + 1, waypoints.size(), noProgressDuration / 60000.0));
			s_routeProgress.erase(bot.guid);
			s_routeWpTimer.erase(bot.guid);
			if (audFor(AUD_PATHOUT, bot.guid)) [[unlikely]] {
				botAudPathout(bot, "stuck", config.logPrefix, waypointIdx, waypoints.size(), "no-progress", noProgressDuration);
			}
			wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::STUCK); // #6
			waypointIdx = waypoints.size();
			result.inProgress = false;
			result.aborted = true;
			return result;
		}
	}

	// Z-change grace: after a recent z-change, suppress navigation/stuck detection.
	// BUT allow walkOnFc arrival detection — the critical evidence (lastPos.z == wp.z)
	// only exists on the FIRST tick after z-change. If we suppress that tick, the arrival
	// can never fire (lastPos gets updated to new z on subsequent ticks).
	if (config.zChangeGraceMs > 0) {
		auto zGraceIt = s_lastZChangeTime.find(bot.guid);
		if (zGraceIt != s_lastZChangeTime.end() &&
			OTSYS_TIME() - zGraceIt->second < config.zChangeGraceMs) {
			// During grace: check walkOnFc arrival for current waypoint
			// #288: a `hole` that was OPEN when the bot reached it (dug a moment ago by someone
			// else, or dig sand that opened) is walk-on now even though it was a pile at load.
			// #299: not a walk-on FC whose floor change leads away from the route (walked to, never onto).
			if (waypointIdx < waypoints.size()
			    && ((waypoints[waypointIdx].isWalkOnFc && !wpFcLeadsAway(waypoints, waypointIdx, config.cyclicRoute, config.continuesAt))
			        || waypoints[waypointIdx].type == WaypointType::HOLE)) {
				auto& graceWp = waypoints[waypointIdx];
				auto& gwp = graceWp.pos;
				int32_t lastDx = std::abs(static_cast<int32_t>(bot.lastPos.x) - static_cast<int32_t>(gwp.x));
				int32_t lastDy = std::abs(static_cast<int32_t>(bot.lastPos.y) - static_cast<int32_t>(gwp.y));
				bool lastTickAtOrNearWp = (lastDx <= 1 && lastDy <= 1 && bot.lastPos.z == gwp.z);
				castLog(bot, fmt::format("{}: GRACE-FC wp {}/{} ({},{},{}) walkOnFc=1 lastPos=({},{},{}) curPos=({},{},{}) nearWp={} zDiff={}",
					config.logPrefix, waypointIdx + 1, waypoints.size(), gwp.x, gwp.y, gwp.z,
					bot.lastPos.x, bot.lastPos.y, bot.lastPos.z,
					bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
					lastTickAtOrNearWp ? 1 : 0, bot.currentPos.z != gwp.z ? 1 : 0));
				const bool pairArrival = lastTickAtOrNearWp && bot.currentPos.z != gwp.z;
				// #386: the pair holds for one processBot only; the latch covers a run that never reached here.
				const ZChangeLatch* lateLatch = pairArrival ? nullptr : latchedFcArrival(gwp);
				if (pairArrival || lateLatch) {
					if (lateLatch) {
						noteLateFcArrival(*lateLatch, gwp, true);
					}
					s_zChangeLatch.erase(bot.guid); // used: never advances a second waypoint
					// Bot just stepped on stair/FC tile — this IS the arrival
					auto gracePlayer = bot.getPlayer();
					if (gracePlayer && !gracePlayer->listWalkDir.empty()) {
						gracePlayer->listWalkDir.clear();
						gracePlayer->stopEventWalk();
					}
					handleActionWaypoint(bot, graceWp);
					if (graceWp.type == WaypointType::LEVITATE_UP || graceWp.type == WaypointType::LEVITATE_DOWN) {
						castLevitateSpell(bot, graceWp);
					}
					castLog(bot, fmt::format("{}: Reached {} wp {}/{} ({},{},{})",
						config.logPrefix, waypointTypeName(graceWp.type), waypointIdx + 1, waypoints.size(),
						gwp.x, gwp.y, gwp.z));
					wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::PASS); // #6
					result.lastReachedIndex = waypointIdx;
					waypointIdx++;
					if (graceWp.type == WaypointType::HOLE) {
						skipHoleDupStand(bot, waypoints, waypointIdx, gwp, result, config.logPrefix);
					}
					skipCount = 0;
					bot.pathFailCount = 0;
					result.advanced = true;
				}
			}
			return result; // grace: suppress navigation/stuck detection
		}
	}

	// Action waypoint pause: 500ms delay after USE/DOOR/LADDER/MACHETE/etc., or the longer
	// greet-and-wait an NPC_INTERACT sets from handleActionWaypoint. Member, not a local static —
	// see bot_engine_impl.hpp.
	{
		auto pauseIt = s_actionWpPauseUntil.find(bot.guid);
		if (pauseIt != s_actionWpPauseUntil.end()) {
			if (OTSYS_TIME() < pauseIt->second) {
				return result; // still pausing after action waypoint
			}
			s_actionWpPauseUntil.erase(pauseIt);
		}
	}

	// Ice-fishing hold. A PURE QUERY on purpose: the session is driven from the per-bot supply
	// slot in bot_tick.cpp, which runs in every awake state, while this gate only stops the bot
	// from walking off the hole it is working. Sits here rather than in doHuntPatrol so the
	// marker holds in patrol, travel_to, travel_from and city routes alike. Every caller treats a
	// default-constructed result (inProgress=true, advanced=false) as "still walking, wait" —
	// see doHuntTravel/doHuntLeaving/followCityRoute.
	if (isIceFishing(bot.guid)) {
		return result;
	}

	// Distance sanity: abort if bot is >200 tiles from current waypoint (wrong city/route).
	// EXEMPT TELEPORT-type waypoints — they are explicit cheat-teleports designed to fire
	// from arbitrary distance (cross-continent NPC teleports the bot cannot replicate on
	// foot). The while-loop below handles them via internalTeleport regardless of distance.
	// #401: nor the row right after an NPC ride: a cursor that passed the ride without riding is put
	// across by the skipped-ride net at the top of the loop below, which this abort would pre-empt.
	if (waypointIdx < waypoints.size() &&
		waypoints[waypointIdx].type != WaypointType::TELEPORT
		&& !(waypointIdx > 0 && botIsNpcTravel(waypoints[waypointIdx - 1]))) {
		auto& sanityWp = waypoints[waypointIdx].pos;
		int32_t sanityDist = std::max(
			std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(sanityWp.x)),
			std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(sanityWp.y)));
		if (sanityDist > 200) {
			// BOT_HUNT_ENTRY_AND_TELEPORT_SAFETY Phase 5. A route can carry its own bridge
			// across the gap that trips this guard: script 1403's travel_to is
			// [0]=node(840 tiles away), [1]=teleport synth_bridge. Aborting throws away the
			// one waypoint designed to fix the problem.
			//
			// Head of route only (waypointIdx == 0). That is the case that actually fires — a
			// bot starting a route in the wrong town — and it makes "skipping past authored
			// content" structurally impossible, because there is no content behind index 0.
			// Lookahead 4: head-of-route bridges sit at seq 1-3 by construction.
			bool skipped = false;
			if (waypointIdx == 0) {
				const size_t lookahead = std::min<size_t>(4, waypoints.size());
				for (size_t i = 1; i < lookahead; i++) {
					if (waypoints[i].type != WaypointType::TELEPORT) continue;
					// Bridge-coherence: the route must genuinely continue from where the
					// teleport lands. A malformed bridge falls through to today's abort.
					if (i + 1 >= waypoints.size()) break;
					int32_t contDist = std::max(
						std::abs(static_cast<int32_t>(waypoints[i + 1].pos.x) - static_cast<int32_t>(waypoints[i].pos.x)),
						std::abs(static_cast<int32_t>(waypoints[i + 1].pos.y) - static_cast<int32_t>(waypoints[i].pos.y)));
					if (contDist > 200) break;
					castLog(bot, fmt::format("{}: SKIP-TO-TP wp {}/{} — {} tiles from wp 1, bridging via ({},{},{})",
						config.logPrefix, i + 1, waypoints.size(), sanityDist,
						waypoints[i].pos.x, waypoints[i].pos.y, waypoints[i].pos.z));
					trackNavEvent("route_skip_to_tp", bot, bot.huntScriptId, getHuntScriptName(bot, huntScripts_),
						bot.townId, config.logPrefix, fmt::format("dist={} tpIdx={}", sanityDist, i));
					waypointIdx = i;
					skipped = true;
					break;
				}
			}
			if (!skipped) {
				castLogError(bot, fmt::format("{}: Aborting route — {} tiles from wp {}/{} at ({},{},{})",
					config.logPrefix, sanityDist, waypointIdx + 1, waypoints.size(),
					sanityWp.x, sanityWp.y, sanityWp.z));
				// #318: always on (rare). A route loaded for the wrong town -- bot.townId behind the bot's
				// position -- ends here on its first tick; Aysa Laswell's three boat routes in 0.4 s were this,
				// after the party election teleported her across the map without updating her town.
				botlog::debug("[ROUTE_TOOFAR] bot='{}' route={} wp {}/{} ({},{},{}) at=({},{},{}) dist={} town={} state={}",
					bot.name, config.logPrefix, waypointIdx + 1, waypoints.size(), sanityWp.x, sanityWp.y, sanityWp.z,
					bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, sanityDist, bot.townId, botStateName(bot.state));
				if (audFor(AUD_PATHOUT, bot.guid)) [[unlikely]] {
					botAudPathout(bot, "abandoned", config.logPrefix, waypointIdx, waypoints.size(), "too-far", sanityDist);
				}
				waypointIdx = waypoints.size();
				result.inProgress = false;
				result.aborted = true;
				return result;
			}
		}
	}

	// NOTE: Do NOT early-return when listWalkDir is non-empty here.
	// We check arrival FIRST so the bot can seamlessly transition between waypoints.

	while (waypointIdx < waypoints.size()) {
		auto& waypoint = waypoints[waypointIdx];
		auto& wp = waypoint.pos;

		// #401: the skipped-ride net. The cursor is just past an NPC ride the bot has not completed: a
		// stuck / z-mismatch / off-floor skip passed it, or the jump detector (processBot) advanced it
		// when the NPC's travel moved the bot a tick late. Late move = the ride's ok line. Still on the
		// near side (by the dock, or far from the row after the ride) = board it now, as the synth_bridge
		// row it replaces did, and say so (fail why=skipped). Otherwise the bot is across already (a wake
		// or a resume placed it there) and the row is simply marked done.
		if (waypointIdx > 0 && botIsNpcTravel(waypoints[waypointIdx - 1])) {
			const Waypoint& rideRow = waypoints[waypointIdx - 1];
			const uint64_t rideKey = packPosU64(rideRow.pos);
			const int64_t nowMs = OTSYS_TIME();
			const auto doneIt = s_npcRideDone.find(bot.guid);
			const bool rideDone = doneIt != s_npcRideDone.end() && doneIt->second.first == rideKey
				&& nowMs - doneIt->second.second < 15 * 60 * 1000LL;
			if (!rideDone) {
				const auto cheb = [](const Position& a, const Position& b) {
					return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)),
						std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
				};
				const auto rideIt = s_npcRide.find(bot.guid);
				const bool saidYes = rideIt != s_npcRide.end() && rideIt->second.key == rideKey && rideIt->second.step >= 3;
				if (saidYes && (rideIt->second.dock.z != bot.currentPos.z || cheb(rideIt->second.dock, bot.currentPos) > 10)) {
					finishNpcRide(bot, player, rideRow, waypointIdx - 1, waypoints.size(), config.logPrefix, nullptr, false);
					resumeAfterNpcRide(bot, waypoints, waypointIdx, config.logPrefix);
					continue;
				}
				const bool byDock = bot.currentPos.z == rideRow.pos.z && cheb(bot.currentPos, rideRow.pos) <= 15;
				const bool farFromNext = bot.currentPos.z != wp.z || cheb(bot.currentPos, wp) > 40;
				if (byDock || farFromNext) {
					finishNpcRide(bot, player, rideRow, waypointIdx - 1, waypoints.size(), config.logPrefix, "skipped", true);
					resumeAfterNpcRide(bot, waypoints, waypointIdx, config.logPrefix);
					skipCount = 0;
					bot.pathFailCount = 0;
					result.advanced = true;
					auto& pauseUntil = s_actionWpPauseUntil[bot.guid];
					pauseUntil = std::max(pauseUntil, nowMs + 2000);
					return result;
				}
				s_npcRideDone[bot.guid] = { rideKey, nowMs };
				s_npcRide.erase(bot.guid);
			}
		}

		// #288: the cursor is on the `stand(P)` that follows a `hole(P)` while the pile at P is still
		// closed and the bot is on its floor -- a wake restored at that index (the virtual twin walks
		// 1 waypoint / 5 s and passes holes abstractly), or a hole skipped by the stuck timer. Standing
		// there would only lead to an off-floor next waypoint: go back one and dig. Once per hole.
		if ((waypoint.type == WaypointType::STAND || waypoint.type == WaypointType::NODE) && waypointIdx > 0
		    && bot.currentPos.z == wp.z && waypoints[waypointIdx - 1].type == WaypointType::HOLE
		    && waypoints[waypointIdx - 1].pos == wp && classifyHoleTile(wp) != HoleTile::NONE) {
			auto& rewound = s_holeRewound[bot.guid];
			if (rewound != packPosU64(wp)) {
				rewound = packPosU64(wp);
				castLog(bot, fmt::format("{}: HOLE: wp {}/{} stands on a closed hole -- back to the dig at ({},{},{})",
					config.logPrefix, waypointIdx + 1, waypoints.size(), wp.x, wp.y, wp.z));
				waypointIdx--;
				continue;
			}
		}

		// Route-declared shrine return town. Stamped as soon as the waypoint becomes current —
		// i.e. BEFORE the bot steps on the flame, which is the only ordering that works, since
		// shrine_exit.lua reads the storage inside the step-on MoveEvent. Idempotent, so this is
		// safe to evaluate every tick, and it deliberately OVERRIDES the home-town fallback the
		// wake/teleport-jump hooks stamp: the route knows the answer, the bot doesn't.
		if (!waypoint.extraData.empty()) {
			botStampShrineReturnMarker(player, waypoint.extraData, "route-marker");
		}

		// TELEPORT waypoints fire immediately — no walking, no arrival check.
		// Used for cross-continent NPC teleports the bot cannot replicate on foot.
		if (waypoint.type == WaypointType::TELEPORT) {
			if (!player->listWalkDir.empty()) {
				player->listWalkDir.clear();
				player->stopEventWalk();
			}
			// route = nullptr on purpose: never rewind at a TELEPORT waypoint. A synth bridge
			// exists precisely because the gap is unwalkable, so rewinding to the near side
			// would leave the index behind the bot and either strand it or loop it back
			// through this same teleport. Spiral-near-destination is the only correct repair,
			// and it is sufficient — wp[i] and wp[i+1] share a position for a synth bridge.
			Position landing = safeTeleportLanding(bot, wp, nullptr, nullptr, "teleportWp");
			const Position tpBefore = player->getPosition(); // #67: where the bot stood when the row ran
			BOT_TELEPORT(player, landing, true);
			if (bot.huntScriptId > 0) {
				seasonHuntNoteTeleportRow(bot, tpBefore, wp); // #67: [MWC_HUNT] enter|exit via=portal|bridge
			}
			bot.currentPos = landing;
			bot.lastPos = landing;
			castLog(bot, fmt::format("{}: TELEPORT wp {}/{} → ({},{},{})",
				config.logPrefix, waypointIdx + 1, waypoints.size(), landing.x, landing.y, landing.z));
			wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::PASS); // #6
			result.lastReachedIndex = waypointIdx;
			waypointIdx++;

			// The importer emits `teleport(P)` followed by `stand(P)` — the same tile — for 196
			// waypoint pairs across 56 scripts. Normally harmless: the bot is already standing
			// there, so the stand arrives instantly and advances.
			//
			// It stops being harmless when P is a FLOOR-CHANGE tile. safeTeleportLanding refuses to
			// drop the bot on one (it would trigger an involuntary z-change) and spirals it a few
			// tiles off — and then this stand, with arrivalDist 0, walks it straight back onto the
			// stair it was just moved off. The bot falls a floor and the route derails.
			//
			// Narrow on purpose: FLOORCHANGE only, NOT every relocation. isUnsafeWakeTile also
			// rejects TILESTATE_TELEPORT and MoveEvent tiles, and those are exactly what a
			// bidirectional mystic-flame hub looks like — a route that teleports to a hub and then
			// steps onto it is doing that deliberately, and skipping the stand there would strand
			// the bot instead of saving it.
			if (landing != wp && waypointIdx < waypoints.size()) {
				const auto& nextWp = waypoints[waypointIdx];
				if (nextWp.pos == wp && nextWp.type == WaypointType::STAND) {
					auto desiredTile = g_game().map.getTile(wp);
					if (desiredTile && desiredTile->hasFlag(TILESTATE_FLOORCHANGE)) {
						castLog(bot, fmt::format(
							"{}: TPSAFE skipped duplicate stand wp {}/{} on floor-change tile ({},{},{}) — landed at ({},{},{})",
							config.logPrefix, waypointIdx + 1, waypoints.size(), wp.x, wp.y, wp.z,
							landing.x, landing.y, landing.z));
						trackNavEvent("tp_dup_stand_skipped", bot, bot.huntScriptId,
							getHuntScriptName(bot, huntScripts_), bot.townId, config.logPrefix,
							fmt::format("wp={} pos={},{},{}", waypointIdx + 1, wp.x, wp.y, wp.z));
						// The skipped stand is deliberately treated as satisfied by the teleport,
						// so record it as reached: the cursor moves past two waypoints here, and
						// a lastReachedIndex left on the teleport would read as "terminal waypoint
						// never reached" (#53) when the stand is the last one.
						wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::PASS); // #6
						result.lastReachedIndex = waypointIdx;
						waypointIdx++;
					}
				}
			}
			skipCount = 0;
			bot.pathFailCount = 0;
			result.advanced = true;
			s_actionWpPauseUntil[bot.guid] = OTSYS_TIME() + 500;
			return result;
		}

		int32_t dist = std::max(
			std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(wp.x)),
			std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(wp.y)));

		bool walkOnFc = waypoint.isWalkOnFc;
		// #299: a walk-on FC waypoint whose floor change leads away from the route is walked TO (arrival
		// 1, like a node), never stepped onto -- see wpFcLeadsAway.
		const bool fcWalkTo = walkOnFc && wpFcLeadsAway(waypoints, waypointIdx, config.cyclicRoute, config.continuesAt);
		if (fcWalkTo) {
			walkOnFc = false;
		}
		// #490: a USE_WITH aimed at a teleport ITEM that only acts on use (Rotten Blood's leave portals,
		// actions_entrances.lua: no walk-on destination, the tile still reads TILESTATE_TELEPORT) is used
		// from next to it like any use target. As a walk-on row it waited for a z change / jump that only
		// the use itself makes, failed to path onto the tile and was skipped ([USE_TELEPORT_TILE]).
		if (walkOnFc && waypoint.type == WaypointType::USE_WITH) {
			const auto useTile = g_game().map.getTile(wp);
			if (useTile && useTile->hasFlag(TILESTATE_TELEPORT) && !useTile->hasFlag(TILESTATE_FLOORCHANGE)) {
				walkOnFc = false;
				if (dist <= 1 && bot.currentPos.z == wp.z) {
					botlog::debug("[USE_TELEPORT_TILE] bot='{}' route={} wp {}/{} ({},{},{}) used from ({},{},{})", bot.name,
						config.logPrefix, waypointIdx + 1, waypoints.size(), wp.x, wp.y, wp.z, bot.currentPos.x,
						bot.currentPos.y, bot.currentPos.z);
				}
			}
		}
		// #288: a closed hole is dug from NEXT to it (see digHoleWaypoint), so it arrives at 1.
		// #24: a use_with shovel row (authored "shovel" steps, z-planner SHOVEL_HOLE legs) on a pile is the
		// same dig. Crystal closes map holes into piles, so routes authored on Canary's open holes now meet
		// a pile, and a bot standing ON it used the shovel on itself (USETARGET = top creature) forever.
		const bool shovelRow = waypoint.type == WaypointType::USE_WITH && waypoint.itemId == SHOVEL_ITEM_ID;
		const bool digHole = (waypoint.type == WaypointType::HOLE || shovelRow) && !walkOnFc && bot.currentPos.z == wp.z
			&& classifyHoleTile(wp) != HoleTile::NONE;

		// Type-based arrival distance
		int32_t arrivalDist;
		if (walkOnFc) {
			arrivalDist = 3;
		} else if (digHole || fcWalkTo) {
			arrivalDist = 1;
		} else if (waypoint.type == WaypointType::USE_WITH || waypoint.type == WaypointType::MACHETE ||
				   waypoint.type == WaypointType::LADDER || waypoint.type == WaypointType::ROPE ||
				   waypoint.type == WaypointType::DOOR) {
			arrivalDist = 1;
		} else if (waypoint.type == WaypointType::STAND || waypoint.type == WaypointType::HOLE ||
				   waypoint.type == WaypointType::STAIRS_UP || waypoint.type == WaypointType::STAIRS_DOWN) {
			arrivalDist = 0;
		} else if (waypoint.type == WaypointType::NPC_INTERACT) {
			// NODE-like: walk up to the NPC, THEN greet. Was 3 (deliberately, since 866ef825c,
			// reasoning from Canary's talk range of 4) — but that disagreed with the navigation
			// target below, which aimed at the exact tile, so the bot routed to the NPC and
			// declared arrival three tiles short. See NPC_APPROACH_GRACE_MS for the fallback that
			// keeps the old <=3 behavior available for waypoints the bot genuinely cannot reach.
			arrivalDist = 1;
		} else {
			arrivalDist = (waypoint.type == WaypointType::NODE) ? 1 : 0;
		}

		// Z-check: walk-on FC arrival requires bot to have just walked onto the FC tile
		// (bot.lastPos was on/adjacent to wp at same z, and now bot.currentPos.z differs).
		// Without this, any STAND/NODE waypoint on a stair tile falsely "arrives" from
		// anywhere on the map whenever bot.z != wp.z.
		bool arrived;
		if (walkOnFc) {
			int32_t lastDx = std::abs(static_cast<int32_t>(bot.lastPos.x) - static_cast<int32_t>(wp.x));
			int32_t lastDy = std::abs(static_cast<int32_t>(bot.lastPos.y) - static_cast<int32_t>(wp.y));
			bool lastTickAtOrNearWp = (lastDx <= 1 && lastDy <= 1 && bot.lastPos.z == wp.z);
			arrived = lastTickAtOrNearWp && (bot.currentPos.z != wp.z);
		} else {
			arrived = (dist <= arrivalDist && bot.currentPos.z == wp.z);
		}
		// #386 GRACE-FC: past the 500 ms grace (a fight on the landing outlasted it) the pair above is long
		// gone; the latch still knows the bot went through this walk-on FC / open hole. Never for an FC that
		// leads away from the route (walked TO, never onto).
		if (!fcWalkTo && (walkOnFc || waypoint.type == WaypointType::HOLE) && bot.currentPos.z != wp.z) {
			if (arrived) {
				s_zChangeLatch.erase(bot.guid);
			} else if (const ZChangeLatch* l = latchedFcArrival(wp)) {
				noteLateFcArrival(*l, wp, false);
				s_zChangeLatch.erase(bot.guid);
				arrived = true;
			}
		}

		// #271: a stand on an elevator platform that another body holds. Pathing at it fails (bodies
		// are walls), and three misses skip the stand -- the bot then pulls the lever from beside the
		// platform. Wait within 3 tiles for it to clear instead (the one on it is about to ride),
		// bounded by ELEVATOR_RIDE_MS; after that the old handling runs.
		if (!arrived && (waypoint.type == WaypointType::STAND || waypoint.type == WaypointType::NODE)
		    && bot.currentPos.z == wp.z && dist <= 3 && isElevatorTile(wp)) {
			bool taken = false;
			if (const auto ptile = g_game().map.getTile(wp); ptile && ptile->getCreatures()) {
				for (const auto& c : *ptile->getCreatures()) {
					if (c && c != player && !c->isInGhostMode()) {
						taken = true;
						break;
					}
				}
			}
			const int64_t nowMs = OTSYS_TIME();
			if (taken) {
				auto [it, fresh] = s_elevatorStandWait.try_emplace(bot.guid, nowMs);
				if (fresh) {
					s_elev5mStandWaits++;
					castLog(bot, fmt::format("{}: ELEVATOR: platform ({},{},{}) taken -- waiting beside it",
						config.logPrefix, wp.x, wp.y, wp.z));
				}
				if (nowMs - it->second < ELEVATOR_RIDE_MS) {
					if (!player->listWalkDir.empty() && dist <= 1) {
						player->listWalkDir.clear();
						player->stopEventWalk();
					}
					auto& pauseUntil = s_actionWpPauseUntil[bot.guid];
					pauseUntil = std::max(pauseUntil, nowMs + uniform_random(400, 700));
					s_routeWpTimer.erase(bot.guid); // waiting is not being stuck
					return result;
				}
			} else {
				s_elevatorStandWait.erase(bot.guid);
			}
		}

		// Lua MoveEvent teleport step-on: bot was exactly on the wp last tick and is now
		// >arrivalDist away. The global posDiff>10 jump detector misses small teleports
		// (e.g. Lion's Rock entrance: 6-tile jump) and Lua MoveEvent tiles lack
		// TILESTATE_TELEPORT, so isWalkOnFcTile returns false. This rule catches both.
		if (!arrived) {
			bool teleportedFromWp = (bot.lastPos.x == wp.x && bot.lastPos.y == wp.y
									&& bot.lastPos.z == wp.z) && (dist > arrivalDist);
			if (teleportedFromWp) arrived = true;
		}

		// NPC_INTERACT approach grace. Tightening arrival to 1 means a waypoint the bot cannot
		// actually stand next to — authored across a wall, or on a non-PZ tile an NPC is standing
		// on, where canWalkthrough(npc) is false — would now burn the 30s per-wp stuck timeout and
		// be SKIPPED, losing the greet entirely. Settle for the old <=3 behavior after a grace
		// period so the worst case is "same as before, 8s later" rather than a lost interaction.
		//
		// The clock is keyed by the waypoint POSITION (see s_npcApproachStart) so it cannot
		// inherit a stale timestamp across a hunt-phase transition and fire before the bot has
		// walked at all.
		if (!arrived && waypoint.type == WaypointType::NPC_INTERACT) {
			const uint64_t wpKey = packPosU64(wp);
			auto& approach = s_npcApproachStart[bot.guid];
			if (approach.first != wpKey) {
				approach = {wpKey, OTSYS_TIME()};
			} else if (dist <= 3 && bot.currentPos.z == wp.z
			           && OTSYS_TIME() - approach.second > NPC_APPROACH_GRACE_MS) {
				castLog(bot, fmt::format(
					"{}: NPC wp {}/{} unreachable after {}s — greeting from {} tiles ({},{},{})",
					config.logPrefix, waypointIdx + 1, waypoints.size(),
					NPC_APPROACH_GRACE_MS / 1000, dist, wp.x, wp.y, wp.z));
				arrived = true;
			}
		}

		// #401: a ride whose talk has begun stays "arrived" while the bot is still within talk range
		// (a nudge, a creature walking through), and once the NPC's travel has moved it (stepNpcRide
		// then closes the ride instead of walking the bot back to the dock across the sea).
		if (!arrived && botIsNpcTravel(waypoint)) {
			if (const auto rideIt = s_npcRide.find(bot.guid);
			    rideIt != s_npcRide.end() && rideIt->second.key == packPosU64(wp) && rideIt->second.step >= 1) {
				const auto& ride = rideIt->second;
				const int32_t fromDock = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(ride.dock.x)),
					std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(ride.dock.y)));
				const bool moved = ride.dock.z != bot.currentPos.z || fromDock > 10;
				arrived = (ride.step >= 3 && moved) || (!moved && fromDock <= 3);
			}
		}

		if (arrived && botIsNpcTravel(waypoint)) {
			if (!player->listWalkDir.empty()) {
				player->listWalkDir.clear();
				player->stopEventWalk();
			}
			if (stepNpcRide(bot, player, waypoint, waypointIdx, waypoints.size(), config.logPrefix) == NpcRideStep::PENDING) {
				s_routeWpTimer.erase(bot.guid); // the talk is bounded by its own steps, not the stuck clock
				return result;
			}
			// Across (by the NPC or boarded). The row after the ride is walked from the landing.
			s_npcApproachStart.erase(bot.guid);
			result.lastReachedIndex = waypointIdx;
			waypointIdx++;
			resumeAfterNpcRide(bot, waypoints, waypointIdx, config.logPrefix);
			skipCount = 0;
			bot.pathFailCount = 0;
			result.advanced = true;
			auto& pauseUntil = s_actionWpPauseUntil[bot.guid];
			pauseUntil = std::max(pauseUntil, OTSYS_TIME() + 2000); // the town travel's pause after landing
			return result;
		}

		if (arrived) {
			// Reached waypoint — clear walk queue for seamless transition
			if (!player->listWalkDir.empty()) {
				player->listWalkDir.clear();
				player->stopEventWalk();
			}

			// A levitate row waits out the spell's cooldown (a levitate chain: the previous row's cast 1-2 s ago).
			if ((waypoint.type == WaypointType::LEVITATE_UP || waypoint.type == WaypointType::LEVITATE_DOWN)
				&& botLevitateHold(bot.guid, player, OTSYS_TIME())) {
				auto& pauseUntil = s_actionWpPauseUntil[bot.guid];
				pauseUntil = std::max(pauseUntil, OTSYS_TIME() + uniform_random(250, 450));
				s_routeWpTimer.erase(bot.guid); // bounded by LEVITATE_HOLD_MAX_MS, not the stuck clock
				return result;
			}

			// #288: dig the hole first. PENDING keeps the cursor here and retries after a beat.
			const HoleDigStep digStep = digHole ? digHoleWaypoint(bot, player, waypoint) : HoleDigStep::NOT_DIGGABLE;
			if (digStep == HoleDigStep::PENDING) {
				auto& pauseUntil = s_actionWpPauseUntil[bot.guid];
				pauseUntil = std::max(pauseUntil, OTSYS_TIME() + uniform_random(700, 1100));
				return result;
			}
			const bool dugShovelRow = shovelRow && digStep == HoleDigStep::FELL; // #24: the dig was the use

			// #271: an elevator lever is pulled from ON the platform, and pulled again when it only
			// reset ("used" lever). PENDING holds this waypoint (walking on / waiting for the one in
			// front / between pulls); RODE and FAILED replace handleActionWaypoint's one pull.
			const ElevatorStep elevStep = rideElevatorLever(bot, player, waypoint);
			if (elevStep == ElevatorStep::PENDING) {
				auto& pauseUntil = s_actionWpPauseUntil[bot.guid];
				pauseUntil = std::max(pauseUntil, OTSYS_TIME() + uniform_random(300, 600));
				s_routeWpTimer.erase(bot.guid); // bounded by ELEVATOR_RIDE_MS, not the stuck clock
				return result;
			}
			s_elevatorStandWait.erase(bot.guid);

			// Handle action waypoints (use_with, machete, npc_interact, ladder, levitate) and the
			// extra_data markers. didAction is load-bearing — see the pause gate below.
			const bool didAction = (elevStep == ElevatorStep::NOT_ELEVATOR && !dugShovelRow) ? handleActionWaypoint(bot, waypoint) : true;

			// Levitate: cast spell on arrival
			if (waypoint.type == WaypointType::LEVITATE_UP || waypoint.type == WaypointType::LEVITATE_DOWN) {
				castLevitateSpell(bot, waypoint);
			}

			castLog(bot, fmt::format("{}: Reached {} wp {}/{} ({},{},{}){}",
				config.logPrefix, waypointTypeName(waypoint.type), waypointIdx + 1, waypoints.size(),
				wp.x, wp.y, wp.z, fcWalkTo ? " -- beside its floor change, which leads away from the route" : ""));
			if (fcWalkTo) {
				s_wpOff60sFcWalkTo++;
			}
			if (waypoint.type == WaypointType::NPC_INTERACT) {
				s_npcApproachStart.erase(bot.guid);
			}
			wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::PASS); // #6
			result.lastReachedIndex = waypointIdx;
			waypointIdx++;
			if (waypoint.type == WaypointType::HOLE) {
				skipHoleDupStand(bot, waypoints, waypointIdx, wp, result, config.logPrefix);
			}
			if (elevStep == ElevatorStep::RODE) {
				// #271: the rows after the pull that belong to the floor the bot just left -- the
				// city routes' second pull, the stand back on the platform -- are already done.
				while (waypointIdx < waypoints.size()) {
					const auto& nw = waypoints[waypointIdx];
					const bool same = nw.pos.z == wp.z
						&& std::max(std::abs(static_cast<int32_t>(nw.pos.x) - static_cast<int32_t>(wp.x)),
						            std::abs(static_cast<int32_t>(nw.pos.y) - static_cast<int32_t>(wp.y))) <= 2
						&& (nw.type == WaypointType::USE_WITH || nw.type == WaypointType::STAND || nw.type == WaypointType::NODE);
					if (!same) {
						break;
					}
					s_elev5mSkipped++;
					wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::PASS); // #6
					result.lastReachedIndex = waypointIdx;
					waypointIdx++;
				}
			}
			skipCount = 0;
			bot.pathFailCount = 0;
			result.advanced = true;

			// ---- BOT_NAV_REALISM Phase 10: human-jitter pack ----
			// Town/travel flavor only — never during hunt-combat, party, PvP or a floor
			// change (same state allowlist as the observed walk-pause). Both behaviors are
			// config-gated and default off; they reuse the action-waypoint pause gate above.
			if ((bot.state == BotAIState::IDLE || bot.state == BotAIState::DWELLING
			     || bot.state == BotAIState::TRAVELING)
			    && bot.attackerId == 0 && bot.huntTargetId == 0
			    && bot.fcState == FloorChangeState::NONE
			    && (waypoint.type == WaypointType::NODE || waypoint.type == WaypointType::STAND)) {

				// (a) U-turn "forgot something": walk back a few waypoints, pause, resume.
				// Guards: per-bot 10-min cooldown (no chain-loops), needs >=8 waypoints of
				// history, and every rewound waypoint must share the bot's current z so the
				// walk-back can never cross a floor-change leg.
				const int32_t uturnPct = g_configManager().getNumber(BOT_JITTER_UTURN_PCT);
				static std::unordered_map<uint32_t, int64_t> s_lastUturnMs;
				if (uturnPct > 0 && waypointIdx >= 8 && uniform_random(1, 100) <= uturnPct) {
					const int64_t nowMs = OTSYS_TIME();
					auto uIt = s_lastUturnMs.find(bot.guid);
					if (uIt == s_lastUturnMs.end() || nowMs - uIt->second > 600000) {
						const size_t back = static_cast<size_t>(uniform_random(3, 8));
						const size_t target = waypointIdx - back;
						bool sameZ = true;
						for (size_t i = target; i < waypointIdx && i < waypoints.size(); i++) {
							if (waypoints[i].pos.z != bot.currentPos.z) { sameZ = false; break; }
						}
						if (sameZ) {
							s_lastUturnMs[bot.guid] = nowMs;
							waypointIdx = target;
							s_actionWpPauseUntil[bot.guid] = nowMs + uniform_random(2000, 5000);
							s_jitterUturnCount++;
							castLog(bot, fmt::format("{}: [JITTER] u-turn — walking back {} wps (forgot something)",
								config.logPrefix, back));
							return result;
						}
					}
				}

				// (c) Mid-route destination change ("changed my mind"). CITY ROUTES ONLY —
				// aborting a travel leg would strand the bot mid-journey, and hunt phases have
				// their own state machine. #233: `followingCityRoute` does NOT say that -- doTraveling's
				// legs (to the boat, and boat -> depot on arrival) are city routes too, and an aborted
				// arrival leg reads as "City route to depot complete" -> IDLE mid-route (soak 2026-11-24:
				// 57 of 107 TRAVELING rerolls ended the journey 200 ms later). So: not while TRAVELING. Fires once per bot per 10 min, and only in the MIDDLE
				// THIRD of the route so it reads as a change of mind rather than a stutter at the
				// start or a failure at the destination. Clearing is delegated to the caller,
				// which already tears the route down on !inProgress; doIdle then picks a fresh POI.
				//
				// The margin is a FRACTION of route length, not a fixed waypoint count: measured
				// against live data, city routes average 12.1 waypoints and only 3 of 1831 have
				// >=40, so an absolute ">=20 from both ends" guard could never fire.
				const int32_t rerollPct = g_configManager().getNumber(BOT_JITTER_REROLL_PCT);
				const size_t routeLen = waypoints.size();
				const size_t rerollMargin = std::max<size_t>(2, routeLen / 3);
				static std::unordered_map<uint32_t, int64_t> s_lastMidRouteRerollMs;
				// #289: and only for a destination the bot picked itself (currentPOI). A walk it was SENT
				// on -- `/cavebot navigate`, a house exit, a depot errand -- has no mind to change.
				if (bot.followingCityRoute && bot.state != BotAIState::TRAVELING && bot.currentPOI != nullptr
				    && rerollPct > 0 && routeLen >= 6
				    && waypointIdx >= rerollMargin && (routeLen - waypointIdx) >= rerollMargin
				    && uniform_random(1, 100) <= rerollPct) {
					const int64_t nowMs = OTSYS_TIME();
					auto rIt = s_lastMidRouteRerollMs.find(bot.guid);
					if (rIt == s_lastMidRouteRerollMs.end() || nowMs - rIt->second > 600000) {
						s_lastMidRouteRerollMs[bot.guid] = nowMs;
						s_jitterRerollCount++;
						// Brief pause before re-deciding, so the bot visibly hesitates instead of
						// pivoting mid-stride.
						bot.nextRerollTime = nowMs + uniform_random(1200, 3000);
						castLog(bot, fmt::format("{}: [JITTER] changed destination mid-route at wp {}/{}",
							config.logPrefix, waypointIdx, routeLen));
						// #233 acceptance: never state=TRAVELING.
						botlog::debug("[JITTER_REROLL] bot='{}' state={} route={} wp {}/{}", bot.name,
							botStateName(bot.state), config.logPrefix, waypointIdx, routeLen);
						if (audFor(AUD_PATHOUT, bot.guid)) [[unlikely]] {
							botAudPathout(bot, "abandoned", config.logPrefix, waypointIdx, routeLen, "jitter-reroll");
						}
						result.inProgress = false;
						result.aborted = true;
						result.rerolled = true;
						return result;
					}
				}

				// (b) Dwell + look around: stop briefly and turn in place, like a player
				// getting their bearings mid-walk.
				const int32_t dwellPct = g_configManager().getNumber(BOT_JITTER_DWELL_PCT);
				if (dwellPct > 0 && uniform_random(1, 100) <= dwellPct) {
					int32_t dMin = g_configManager().getNumber(BOT_JITTER_DWELL_MIN_MS);
					int32_t dMax = g_configManager().getNumber(BOT_JITTER_DWELL_MAX_MS);
					if (dMax < dMin) dMax = dMin;
					const int32_t dwellMs = uniform_random(dMin, dMax);
					auto& dwellUntil = s_actionWpPauseUntil[bot.guid]; // max: never shortens a #430 pretend_delay stop
					dwellUntil = std::max(dwellUntil, OTSYS_TIME() + dwellMs);
					static const Direction kJitterTurnDirs[4] = {
						DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST
					};
					botTurn(player, kJitterTurnDirs[uniform_random(0, 3)]);
					s_jitterDwellCount++;
					castLog(bot, fmt::format("{}: [JITTER] dwell {}ms + look around", config.logPrefix, dwellMs));
					return result;
				}
			}

			// Pause 500ms after action waypoints (server needs time to process).
			//
			// `didAction ||` is NOT cosmetic. NODE/STAND deliberately fall through to the
			// `continue` below, which re-enters the loop with the ALREADY-INCREMENTED index on
			// this same tick and navigates toward the next waypoint. An extra_data marker
			// (`fish:`/`tool:`) can sit on a STAND — script 28's 25 ice-hole stands do — and
			// without this the bot would start walking away on the very tick it began working the
			// tile, then the session's own adjacency guard would tear it down having done nothing.
			if (didAction || (waypoint.type != WaypointType::NODE && waypoint.type != WaypointType::STAND)) {
				// std::max, NOT a plain assign. handleActionWaypoint may have just set a LONGER
				// hold on this same tick — NPC_INTERACT's 3-10s greet-and-wait does exactly that —
				// and overwriting it with 500ms silently reduces that feature to a no-op.
				auto& pauseUntil = s_actionWpPauseUntil[bot.guid];
				pauseUntil = std::max(pauseUntil, OTSYS_TIME() + 500);
				return result;
			}
			if (waypointIdx < waypoints.size() && waypoints[waypointIdx].pos.z != wp.z) {
				return result;
			}
			continue;
		}

		// NOT arrived yet

		// Look-ahead skip (patrol only): if bot drifted past current waypoint during combat
		if (config.enableLookaheadSkip) {
			// The scan (bot_lookaheadcore.hpp, shared with botnavsim lookahead) never skips PAST a floor change or
			// an action row: handleActionWaypoint is only called on arrival, so an NPC greet, a door, a lever
			// (#344) was silently lost. #413: nor an out-and-back spur ahead of the bot; #425: nor the tip of a
			// spur the bot is already inside of.
			const botla::Result la = lookaheadScan(bot.name, config.logPrefix.c_str(), bot.currentPos, waypoints, waypointIdx,
				PATROL_LOOKAHEAD_DIST, PATROL_LOOKAHEAD_MAX);
			if (la.tipRow >= 0
			    && std::exchange(s_lookaheadTipCastKey[bot.guid], (static_cast<uint64_t>(waypoints.size()) << 32) | waypointIdx)
			        != ((static_cast<uint64_t>(waypoints.size()) << 32) | waypointIdx)) {
				castLog(bot, fmt::format("{}: Look-ahead kept wp {}/{}: a skip to {} would cut the spur tip wp {} — bot at ({},{},{})",
					config.logPrefix, waypointIdx + 1, waypoints.size(), la.tipWouldSkipTo + 1, la.tipRow + 1,
					bot.currentPos.x, bot.currentPos.y, bot.currentPos.z));
			}
			const int32_t bestSkipIdx = la.skipTo;
			if (bestSkipIdx >= 0) {
				int32_t skipped = bestSkipIdx - static_cast<int32_t>(waypointIdx);
				castLog(bot, fmt::format("{}: Look-ahead skip {} wp(s) ({}->{}/{}) — bot at ({},{},{})",
					config.logPrefix, skipped, waypointIdx + 1, bestSkipIdx + 1, waypoints.size(),
					bot.currentPos.x, bot.currentPos.y, bot.currentPos.z));
				waypointIdx = static_cast<size_t>(bestSkipIdx);
				skipCount = 0;
				result.advanced = true;
				return result;
			}
		}

		// Z-mismatch handling
		if (bot.currentPos.z != wp.z) {
			// WalkOnFc waypoints at different z: the stair/FC tile exists at (wp.x, wp.y) on
			// the bot's z-level too. Navigate there using goTo (maxDist=0 triggers allowFc),
			// bot steps on the FC tile, server changes z, grace-based walkOnFc arrival fires.
			if (walkOnFc) {
				Position sameZTarget(wp.x, wp.y, bot.currentPos.z);
				auto sameZTile = g_game().map.getTile(sameZTarget);
				bool hasFc = sameZTile && (sameZTile->hasFlag(TILESTATE_FLOORCHANGE) || sameZTile->hasFlag(TILESTATE_TELEPORT));
				// When already walking to the FC tile, return silently — no log spam every tick.
				// Only log on the first attempt (walking=0) when we actually initiate the goTo.
				if (hasFc && !player->listWalkDir.empty()) return result;
				// Pre-check (applies for hasFc=0 too): if the NEXT waypoint's z already matches
				// bot.currentPos.z, the bot has completed this z-transition. Two scenarios:
				//   (a) hasFc=1: bot drifted to destination z via a nearby FC tile during combat —
				//       goTo(sameZTarget) would route through the REVERSE staircase and undo it.
				//   (b) hasFc=0: bot stepped on the hole AT (wp.x,wp.y,wp.z) and landed at
				//       (wp.x,wp.y,wp.z±1); the landing tile has no FC flag. Grace-FC arrival
				//       missed it because lastPos was 2+ tiles back (multi-step walk in one tick).
				// In both cases the transition is done — advance directly.
				// The last waypoint's "next" is where the bot goes on. Two steps in one tick at the end of
				// 2078's travel_to (z4 -> z3) hid the arrival, and the redirect took the stair down and up again.
				size_t nextIdx = waypointIdx + 1;
				const Position* nextPos = nextIdx < waypoints.size() ? &waypoints[nextIdx].pos
					: (config.cyclicRoute ? nullptr : config.continuesAt);
				if (nextPos && nextPos->z == bot.currentPos.z) {
					if (!player->listWalkDir.empty()) {
						player->listWalkDir.clear();
						player->stopEventWalk();
					}
					castLog(bot, fmt::format("{}: Z-REDIRECT wp {}/{}: bot already at destination z={} (next wp z={} matches), advancing",
						config.logPrefix, waypointIdx + 1, waypoints.size(),
						bot.currentPos.z, nextPos->z));
					wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::PASS); // #6
					waypointIdx++;
					skipCount = 0;
					bot.pathFailCount = 0;
					return result;
				}
				// The stair at the waypoint's x,y on THIS floor may lead away from the waypoint's floor.
				// Hunt 2078: patrol wp 1 (33028,31164,3), bot on z4, and (33028,31164,4) is the top of the
				// stair from z5 -- down, up from z5, down again, for the whole hunt (one of
				// 900 such waypoint/floor pairs). Never walked to; the off-floor recovery plans the real way.
				if (hasFc) {
					const int fcDir = fcTileDirection(sameZTarget);
					if (fcDir != 0 && (fcDir > 0) != (wp.z > bot.currentPos.z)) {
						hasFc = false;
						auto& seen = s_wpRedirectAway[bot.guid];
						if (!wpNavFailMatches(seen, waypoints, waypointIdx, wp)) {
							seen = { waypoints.data(), waypointIdx, wp, 0 };
							botlog::debug("[Z_REDIRECT_AWAY] bot='{}' hunt={} route={} wp {}/{} ({},{},{}) at=({},{},{}) stair leads {} -> recovery",
								bot.name, bot.huntScriptId, config.logPrefix, waypointIdx + 1, waypoints.size(), wp.x, wp.y, wp.z,
								bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, fcDir > 0 ? "down" : "up");
						}
					}
				}
				// #248: the FC tile under the waypoint is in another component of this floor: the search below
				// cannot reach it (Bachi Dawnborn, 1388 travel_to wp 16: 10 failed 16-17 ms searches, then
				// the skip). It is handled like a waypoint with no FC tile here -- the off-floor recovery.
				if (hasFc && !config.wideSearchOnFail && zGraphReady_ && bot.fcState == FloorChangeState::NONE
				    && zSameFloorVerdict(bot.currentPos, sameZTarget) == 2
				    && !wpActionNearCursor(waypoints, waypointIdx, config.cyclicRoute)) {
					hasFc = false;
					// #310: once per waypoint (this demotion repeats on every call until the recovery acts).
					auto& dem = s_wpOracleDemoted[bot.guid];
					if (!wpNavFailMatches(dem, waypoints, waypointIdx, wp)) {
						dem = { waypoints.data(), waypointIdx, wp, 0 };
						s_wpNav60sOracle++;
					}
				}
				castLog(bot, fmt::format("{}: Z-REDIRECT wp {}/{} ({},{},{}) -> sameZ ({},{},{}) hasFc={}",
					config.logPrefix, waypointIdx + 1, waypoints.size(), wp.x, wp.y, wp.z,
					sameZTarget.x, sameZTarget.y, sameZTarget.z, hasFc ? 1 : 0));
				if (hasFc) {
					// #228: the same per-waypoint backoff as the same-floor walk below -- a stair the walker
					// cannot reach failed this search on every tick for 50 ticks.
					const bool zAuthored = !config.wideSearchOnFail;
					if (zAuthored) {
						auto nfIt = s_wpNavFail.find(bot.guid);
						if (nfIt != s_wpNavFail.end() && wpNavFailMatches(nfIt->second, waypoints, waypointIdx, wp)
						    && OTSYS_TIME() < nfIt->second.retryAtMs) {
							s_wpNav60sBackoff++;
							return result;
						}
					}
					const uint64_t zSearchT0 = botMonoUs();
					if (goTo(bot, sameZTarget, 0)) {
						if (zAuthored) {
							s_wpNavFail.erase(bot.guid);
						}
						// A planner "wait" is not progress (#116 review). goTo itself never reaches
						// zPlanFullRoute's wait path (only planScopedWalk does), so this is defensive.
						if (!zPlanWaiting(bot.guid)) {
							bot.pathFailCount = 0;
						}
					} else {
						// goTo failed (FC tile unreachable from current position).
						// Count failures so we eventually skip this waypoint and let the
						// teleport-to-start fallback handle the z-transition.
						bot.pathFailCount++;
						if (zAuthored) {
							s_wpNav60sFails++;
							const uint64_t us = botMonoUs() - zSearchT0;
							s_wpNav60sSearchUs += us;
							s_wpNav60sSearchUsMax = std::max(s_wpNav60sSearchUsMax, us);
							const int64_t backoffMs = wpNavBackoffMs(bot.pathFailCount);
							if (backoffMs > 0) {
								s_wpNavFail[bot.guid] = { waypoints.data(), waypointIdx, wp, OTSYS_TIME() + backoffMs };
							}
						}
						if (bot.pathFailCount >= (zAuthored ? WP_PATHFAIL_SKIP_SEARCHES : 50u)) {
							if (zAuthored) {
								s_wpNav60sSkips++;
								s_wpNavFail.erase(bot.guid);
							}
							castLogError(bot, fmt::format("{}: Skipping unreachable wp {}/{} at ({},{},{}) (Z-REDIRECT pathfails={} FC target ({},{},{}) unreachable)",
								config.logPrefix, waypointIdx + 1, waypoints.size(), wp.x, wp.y, wp.z,
								bot.pathFailCount, sameZTarget.x, sameZTarget.y, sameZTarget.z));
							if (audFor(AUD_PATHOUT, bot.guid)) [[unlikely]] {
								botAudPathout(bot, "stuck", config.logPrefix, waypointIdx, waypoints.size(), "wp-skip-fc-unreachable");
							}
							wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::SKIP); // #6
							waypointIdx++;
							skipCount = 0;
							bot.pathFailCount = 0;
						}
					}
					return result;
				}
			}
			// Non-walkOnFc or no FC tile on bot's z: skip after repeated failures
			skipCount++;
			// #238: authored routes (planner legs replan on a floor change themselves) get a way back
			// first: resume on this floor, or a planned hop to the waypoint's floor.
			if (!config.wideSearchOnFail && skipCount >= WP_OFFFLOOR_DEBOUNCE) {
				switch (recoverOffFloorWp(bot, player, waypoints, waypointIdx, config)) {
					case OffFloorWp::RESUMED:
						skipCount = 0;
						bot.pathFailCount = 0;
						result.advanced = true;
						continue; // the new cursor is on this floor: navigate to it this tick
					case OffFloorWp::HOP:
					case OffFloorWp::WAIT:
						skipCount = WP_OFFFLOOR_DEBOUNCE; // the skip below must not fire mid-hop / mid-wait
						return result;
					case OffFloorWp::SKIPRUN:
						skipCount = 0;
						bot.pathFailCount = 0;
						continue; // the loop takes the new cursor: a waypoint here, a teleport, or the route end
					case OffFloorWp::NONE:
						break;
				}
			}
			if (skipCount >= 10) {
				s_wpOff60sSkips++;
				castLogError(bot, fmt::format("{}: Skipping unreachable wp {}/{} at ({},{},{}) (z mismatch: bot z={})",
					config.logPrefix, waypointIdx + 1, waypoints.size(), wp.x, wp.y, wp.z, bot.currentPos.z));
				if (audFor(AUD_PATHOUT, bot.guid)) [[unlikely]] {
					botAudPathout(bot, "stuck", config.logPrefix, waypointIdx, waypoints.size(), "wp-skip-z-mismatch");
				}
				wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::OFFFLOOR); // #6
				waypointIdx++;
				skipCount = 0;
				continue;
			}
			return result;
		}
		// #238: a hop that landed on this waypoint's floor is judged (and its record dropped) here --
		// on the authored route only, once the FC machine is idle again. Its own planned-hop leg (ZLEG,
		// a planner leg) runs through here mid-hop, on the floor it started from.
		if (!s_wpOffFloor.empty() && !config.wideSearchOnFail && bot.fcState == FloorChangeState::NONE) [[unlikely]] {
			wpOffFloorJudge(bot, config.logPrefix, waypointIdx, waypoints.size());
			s_wpOffFloor.erase(bot.guid);
		}

		// If still walking toward this waypoint, wait
		// Planner approaches update their clock while the walk queue is active too.
		// Comparing elapsed-from-start with a distance-based limit that shrinks on
		// every step incorrectly skipped a moving bot's portal approach after 28s.
		if (player->listWalkDir.empty() || config.trackMovementProgress) {
			auto& wpTimer = s_routeWpTimer[bot.guid];
			int32_t distance = Position::getDiagonalDistance(bot.currentPos, wp);
			// #222: progress in walk steps (see RouteWaypointTimer::steps). Outside the field (beyond its
			// 80-tile window, or another floor) the Chebyshev distance is offset past every in-field value,
			// so the metric stays one ordering: entering the field is progress, leaving it is not.
			const bool sameWpTimer = wpTimer.second != 0 && wpTimer.first == waypointIdx && wpTimer.target == wp;
			if (config.trackMovementProgress) {
				if (!sameWpTimer) {
					wpTimer.steps = wp.z == bot.currentPos.z ? zWalkStepsFrom(wp) : nullptr;
				}
				const int32_t st = wpTimer.steps ? wpTimer.steps->stepsTo(bot.currentPos) : -1;
				distance = st >= 0 ? st : 100000 + distance;
			}
			// The target test applies to EVERY route, not only progress-tracking ones (#118).
			// s_routeWpTimer is keyed by guid alone, so a clock left behind by a route that never
			// reached "Completed all waypoints" (a ZLEG handed to the FC machine, a jitter reroll,
			// a too-far abort) used to be inherited by the next route whose current waypoint had
			// the same INDEX -- and a one-waypoint ZLEG is always at index 0. The new route then
			// skipped its first waypoint instantly with the old route's age: the baseline's
			// `pathout stuck reason=wp-skip-timeout val=120849`, logged right before `arrived`.
			if (!sameWpTimer) {
				wpTimer = { static_cast<uint32_t>(waypointIdx), OTSYS_TIME(), wp, distance,
					config.trackMovementProgress ? wpTimer.steps : nullptr, bot.currentPos, 0, 0 };
				castLog(bot, fmt::format("{}: Walking to {} wp {}/{} at ({},{},{})",
					config.logPrefix, waypointTypeName(waypoint.type), waypointIdx + 1, waypoints.size(),
					wp.x, wp.y, wp.z));
			} else if (config.trackMovementProgress && distance < wpTimer.bestDistance) {
				// Keep the best distance so oscillation cannot renew this clock. A replan
				// for the same waypoint retains this bound; a different target resets it.
				wpTimer.bestDistance = distance;
				wpTimer.second = OTSYS_TIME();
				wpTimer.walkNoGain = 0;
			} else if (config.trackMovementProgress && bot.currentPos != wpTimer.lastPos) {
				// #246: the bot walked but is no closer -- the long way out of a pocket, a detour round
				// a creature in a 1-wide passage. That is walking, not being stuck: re-arm the clock
				// while the steps walked without a gain stay within a budget the size of the walk
				// itself. Oscillation spends the budget and then times out as before; a bot that does
				// not move never gets here.
				const int32_t moved = std::max<int32_t>(static_cast<int32_t>(wpTimer.queued),
					Position::getDiagonalDistance(bot.currentPos, wpTimer.lastPos));
				wpTimer.walkNoGain += moved;
				const int32_t budget = std::clamp(wpTimer.bestDistance + WP_WALK_NOGAIN_SLACK, WP_WALK_NOGAIN_MIN, WP_WALK_NOGAIN_MAX);
				if (wpTimer.walkNoGain <= budget) {
					wpTimer.second = OTSYS_TIME();
					s_wpField60sRearm++;
				}
			}
			wpTimer.lastPos = bot.currentPos;
			wpTimer.queued = static_cast<uint32_t>(player->listWalkDir.size());
		}
		if (!player->listWalkDir.empty()) return result;

		// Per-waypoint time-based stuck detection
		auto& wpTimer = s_routeWpTimer[bot.guid];
		int64_t wpElapsed = OTSYS_TIME() - wpTimer.second;

		// PZ-lock awareness: don't count as stuck if waiting for PZ lock to expire
		if (wpElapsed > 5000 && isBotPzLocked(bot)) {
			auto wpTile = g_game().map.getTile(wp);
			if (wpTile && wpTile->hasFlag(TILESTATE_PROTECTIONZONE)) {
				if (config.globalTimeoutMs > 0) {
					auto& progress = s_routeProgress[bot.guid];
					progress.second = OTSYS_TIME();
				}
				return result;
			}
		}

		// Skip waypoint after per-wp stuck timeout
		if (wpElapsed > config.perWpStuckMs) {
			castLogError(bot, fmt::format("{}: Skipping stuck {} wp {}/{} at ({},{},{}) ({}s elapsed, best={} walkNoGain={})",
				config.logPrefix, waypointTypeName(waypoint.type), waypointIdx + 1, waypoints.size(),
				wp.x, wp.y, wp.z, wpElapsed / 1000, wpTimer.bestDistance, wpTimer.walkNoGain));
			if (config.trackMovementProgress) {
				s_wpField60sTimeouts++;
			}
			if (audFor(AUD_PATHOUT, bot.guid)) [[unlikely]] {
				botAudPathout(bot, "stuck", config.logPrefix, waypointIdx, waypoints.size(), "wp-skip-timeout", wpElapsed);
			}
			immuneBoxNoteTry(bot, player, "wp_timeout"); // #8
			wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::SKIP); // #6
			waypointIdx++;
			skipCount = 0;
			bot.pathFailCount = 0;
			continue;
		}

		// #228: authored routes only (planner legs bound their own escalation, see goToWide). A waypoint
		// whose last search failed less than its backoff ago gets no search this tick.
		const bool authoredRoute = !config.wideSearchOnFail;
		if (authoredRoute) {
			auto nfIt = s_wpNavFail.find(bot.guid);
			if (nfIt != s_wpNavFail.end()) {
				if (!wpNavFailMatches(nfIt->second, waypoints, waypointIdx, wp)) {
					s_wpNavFail.erase(nfIt);
				} else if (OTSYS_TIME() < nfIt->second.retryAtMs) {
					s_wpNav60sBackoff++;
					return result;
				}
			}
		}

		// #248: a waypoint on this floor that the component labels put in ANOTHER component cannot be
		// reached by any same-floor search: the old path ran WP_PATHFAIL_SKIP_SEARCHES of them (11-17 ms
		// each: kernel + stock + offset 512-node searches per candidate) before skipping it, and then the
		// next one, standing still. Now, with no search: walk to a later waypoint the bot CAN reach (the
		// #228 field walk), else skip the whole run of such waypoints at once -- the outcome the old skip
		// chain reached 12 s per waypoint later. The run stops at a waypoint the bot may reach, at any
		// action waypoint, at a teleport and at another floor (whose own recovery then runs). No planner
		// call here: a far target's plan is a 15 ms aborted slice per tick (measured, 1388 travel_to).
		// Not trusted right after an action waypoint (a gate the route just opened is not in the static
		// flood). Near waypoints (one unchunked search decides) are audited 1 in WP_ORACLE_AUDIT_EVERY.
		bool oracleAudit = false;
		if (authoredRoute && zGraphReady_ && dist >= 2 && bot.fcState == FloorChangeState::NONE
		    && zSameFloorVerdict(bot.currentPos, wp) == 2) {
			if (wpActionNearCursor(waypoints, waypointIdx, config.cyclicRoute)) {
				s_wpNav60sOracleHeld++;
			} else if (dist <= CHUNK_DIST && ++s_wpOracleAuditSeq % WP_ORACLE_AUDIT_EVERY == 0) {
				oracleAudit = true;
				s_wpNav60sOracleAudit++;
			} else {
				s_wpNav60sOracle++;
				const uint64_t t0 = botMonoUs();
				const bool walked = recoverUnreachableWp(bot, player, waypoints, waypointIdx, config);
				if (walked) {
					s_wpNav60sOracleUsMax = std::max(s_wpNav60sOracleUsMax, botMonoUs() - t0);
					s_wpNavFail.erase(bot.guid);
					bot.pathFailCount = 0;
					skipCount = 0;
					return result;
				}
				const Position at = bot.currentPos;
				size_t to = waypointIdx;
				while (to < waypoints.size() && waypoints[to].pos.z == at.z
				       && (waypoints[to].type == WaypointType::NODE || waypoints[to].type == WaypointType::STAND)
				       && zSameFloorVerdict(at, waypoints[to].pos) == 2) {
					++to;
				}
				if (to == waypointIdx) {
					to = waypointIdx + 1; // the cursor is not a plain node/stand: one skip
				}
				s_wpNav60sOracleUsMax = std::max(s_wpNav60sOracleUsMax, botMonoUs() - t0);
				s_wpNav60sOracleRun++;
				s_wpNav60sOracleRunWps += static_cast<uint32_t>(to - waypointIdx);
				botlog::debug("[WP_ORACLE] bot='{}' route={} wp {}/{} ({},{},{}) at=({},{},{}) another component -> skip {} to wp {}/{}",
					bot.name, config.logPrefix, waypointIdx + 1, waypoints.size(), wp.x, wp.y, wp.z, at.x, at.y, at.z,
					to - waypointIdx, std::min(to + 1, waypoints.size()), waypoints.size());
				if (audFor(AUD_PATHOUT, bot.guid)) [[unlikely]] {
					botAudPathout(bot, "stuck", config.logPrefix, waypointIdx, waypoints.size(), "wp-skip-component",
						static_cast<int64_t>(to - waypointIdx));
				}
				s_wpNavFail.erase(bot.guid);
				s_routeWpTimer.erase(bot.guid);
				wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::SKIP); // #6
				waypointIdx = to;
				skipCount = 0;
				bot.pathFailCount = 0;
				result.advanced = true;
				continue; // the waypoint the run stopped at is handled this tick
			}
		}

		// Navigation: determine maxDist based on waypoint type
		int32_t maxDist;
		if (walkOnFc) {
			maxDist = 0;
		} else if (digHole) {
			maxDist = 1; // #288: stop next to the pile, never on it
		} else if (fcWalkTo) {
			maxDist = 1; // #299: next to the stair, never on it (goTo allows an FC tile only at maxDist 0)
		} else if (waypoint.type == WaypointType::USE_WITH || waypoint.type == WaypointType::MACHETE ||
				   waypoint.type == WaypointType::LADDER || waypoint.type == WaypointType::ROPE ||
				   waypoint.type == WaypointType::DOOR) {
			maxDist = 1;
		} else if (waypoint.type == WaypointType::STAND || waypoint.type == WaypointType::HOLE ||
				   waypoint.type == WaypointType::STAIRS_UP || waypoint.type == WaypointType::STAIRS_DOWN) {
			maxDist = 0;
		} else if (waypoint.type == WaypointType::NPC_INTERACT) {
			// Named explicitly rather than falling into the `else` below, which gave it 0 — the
			// NPC's own tile. These waypoints are routinely authored ON the NPC, and a creature
			// occupies it: outside a protection zone Player::canWalkthrough returns false for an
			// NPC, so maxDist 0 is simply unreachable there. Adjacency always is.
			maxDist = 1;
		} else {
			maxDist = (waypoint.type == WaypointType::NODE) ? 1 : 0;
		}

		// Teleport step: a waypoint ON a teleport tile (TILESTATE_TELEPORT: a Teleport item with a
		// destination -- magic forcefields, mystic flames, portals) is stepped onto from next to it
		// with FLAG_NOLIMIT, the way the floor-change code steps onto stairs.
		//   STAND: only where config.enableTeleportStand (patrols and quest legs), as before. A STAND on
		//          a travel leg reaches the tile through goTo(wp, 0), whose A* ignores BLOCKPATH.
		//   NODE (#402): on every route. Such a row completes only by a z change / jump (isWalkOnFc), and
		//          nothing walked onto it: most teleport items carry the appearance `avoid` flag
		//          (TILESTATE_BLOCKPATH; magic forcefield 1949 does), and the NODE candidate loop below and
		//          its #336 centre fallback both pass over a BLOCKPATH tile, so the bot only ever reached
		//          the ring round it and the row was skipped (2089 travel_to wp 89: "Skipping stuck node
		//          wp 89/89 (pathfails=10 dist=1)"). botnavsim walked it: the dump has no BLOCKPATH bit.
		// The move is synchronous (Tile::postAddNotification -> Teleport::addThing, or the tile's
		// MoveEvent), so the outcome is read straight back and the row is advanced here: a short
		// same-floor jump (1281 travel_from wp 27: 8 tiles) is below the tick's posDiff>10 jump detector,
		// and walk-on arrival needs a z change. [WP_TELEPORT_STEP] per step.
		{
			const bool tpStepRow = config.stepOntoTeleports
				&& (waypoint.type == WaypointType::NODE || (waypoint.type == WaypointType::STAND && config.enableTeleportStand));
			const auto tpTile = tpStepRow ? g_game().map.getTile(wp) : nullptr;
			if (tpTile && tpTile->hasFlag(TILESTATE_TELEPORT) && wp.z == bot.currentPos.z) {
				if (dist <= 1) {
					if (!player->listWalkDir.empty()) {
						player->listWalkDir.clear();
						player->stopEventWalk();
					}
					const Position from = bot.currentPos;
					ReturnValue ret = RETURNVALUE_NOERROR;
					if (dist == 1) {
						castLog(bot, fmt::format("{}: Stepping onto teleport tile wp {}/{} at ({},{},{})",
							config.logPrefix, waypointIdx + 1, waypoints.size(), wp.x, wp.y, wp.z));
						ret = g_game().internalMoveCreature(player, getDirectionTo(from, wp, false), FLAG_NOLIMIT);
					}
					const Position landed = player->getPosition();
					const int32_t landedCheb = std::max(
						std::abs(static_cast<int32_t>(landed.x) - static_cast<int32_t>(wp.x)),
						std::abs(static_cast<int32_t>(landed.y) - static_cast<int32_t>(wp.y)));
					// teleported: off the tile and its ring, or another floor. stayed / on-tile: the bot is ON the
					// tile and nothing moved it (no destination, or a scripted tile that let it stand) -- the row's
					// tile is reached. refused: the move failed. returned: a script put it back where it stood
					// (a vocation / quest forcefield). bounced: next to the tile again, somewhere else.
					const char* why;
					bool reached = true;
					if (landed == wp) {
						why = dist == 1 ? "stayed" : "on-tile";
					} else if (landed.z != wp.z || landedCheb > 1) {
						why = "teleported";
					} else {
						reached = false;
						why = ret != RETURNVALUE_NOERROR ? "refused" : (landed == from ? "returned" : "bounced");
					}
					botlog::debug("[WP_TELEPORT_STEP] bot='{}' hunt={} wp={}/{} at=({},{},{}) -> {} why={} landed=({},{},{}) "
						"route={} type={} from=({},{},{}) ret={}",
						bot.name, bot.huntScriptId, waypointIdx + 1, waypoints.size(), wp.x, wp.y, wp.z,
						reached ? "ok" : "fail", why, landed.x, landed.y, landed.z, config.logPrefix,
						waypointTypeName(waypoint.type), from.x, from.y, from.z, static_cast<int>(ret));
					auto& pauseUntil = s_actionWpPauseUntil[bot.guid];
					if (!reached) {
						// The per-waypoint stuck timer above still bounds the retries; this only spaces them.
						pauseUntil = std::max(pauseUntil, OTSYS_TIME() + uniform_random(2000, 3000));
						return result;
					}
					if (landed != from) {
						// What the tick's jump detector would do for a jump it saw; it will not see this one,
						// because the position is synced here (as the TELEPORT waypoint branch does).
						if (landed.z != from.z) {
							s_lastZChangeTime[bot.guid] = OTSYS_TIME();
						}
						if (bot.fcState != FloorChangeState::NONE) {
							resetFloorChange(bot);
						} else {
							zForgetBotPlanHistory(bot.guid, "teleport");
						}
						bot.currentPos = landed;
						bot.lastPos = landed;
						syncTownIdToPos(bot);
						if (botNearShrineHub(landed)) {
							botStampShrineReturn(player, "teleport-step");
						}
					}
					castLog(bot, fmt::format("{}: Reached {} wp {}/{} ({},{},{}) -- teleport tile, landed ({},{},{})",
						config.logPrefix, waypointTypeName(waypoint.type), waypointIdx + 1, waypoints.size(),
						wp.x, wp.y, wp.z, landed.x, landed.y, landed.z));
					wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::PASS); // #6: teleport-step arrival (#402)
					result.lastReachedIndex = waypointIdx;
					waypointIdx++;
					skipCount = 0;
					bot.pathFailCount = 0;
					result.advanced = true;
					pauseUntil = std::max(pauseUntil, OTSYS_TIME() + 500);
					return result;
				}
				if (waypoint.type == WaypointType::STAND) {
					goToWithDoors(bot, wp, 1, waypoint.type);
					return result;
				}
				// NODE further out: the candidate loop below walks to a tile next to it (it passes over the
				// BLOCKPATH centre), and the step above runs from there.
			}
		}

		// #246: a planner leg lends its step field (armed above for the stuck clock) to every walk this
		// tick toward this waypoint, so goTo chunks along the real route instead of the straight line.
		// Held by value: nothing below may outlive it through s_routeWpTimer.
		ZStepPtr navField;
		if (config.trackMovementProgress && wp.z == bot.currentPos.z) {
			if (auto tIt = s_routeWpTimer.find(bot.guid); tIt != s_routeWpTimer.end() && tIt->second.target == wp) {
				navField = tIt->second.steps;
			}
		}
		GoToStepFieldScope fieldScope(navField.get());

		// NODE waypoints: pick a tile from the 9-sqm area (center + 8 adjacent).
		bool navOk = false;
		const uint64_t searchT0 = botMonoUs(); // #248: a failed attempt's cost, search + recovery
		// A NODE on a stair the route takes completes only by the floor change (walkOnFc), so the tile
		// itself is the target, as for a STAND. The 9-tile pick below took a neighbour (the lane tile, or any of
		// them while the stair tile reads BLOCKPATH) and called that a success on every tick: the bot stood next
		// to the stair until the 30 s timeout (2078 travel_to wp 58), then started its patrol a floor too low.
		// A teleport tile keeps the pick: it is stepped onto above, from next to it.
		const bool nodeOnStair = waypoint.type == WaypointType::NODE && walkOnFc && fcTileDirection(wp) != 0;
		if (waypoint.type == WaypointType::NODE && !nodeOnStair) {
			Position candidates[9];
			int count = 0;
			for (int32_t dx = -1; dx <= 1; dx++) {
				for (int32_t dy = -1; dy <= 1; dy++) {
					Position pos = wp;
					pos.x += dx;
					pos.y += dy;
					candidates[count++] = pos;
				}
			}
			bool laneTileTakeable = false; // hoisted: also drives the [LANE] attribution below
			if (g_configManager().getBoolean(BOT_LANE_ENABLE)) {
				// BOT_NAV_REALISM Phase 7: persistent lane. Order candidates so the bot's held
				// lateral side (perpendicular to travel direction) comes first, then the exact
				// waypoint (center), then the rest. The walkability + goTo checks below then pick
				// the first that works, so narrow streets and occupied tiles auto-fall-back to
				// center — no separate corridor detection needed. Center walkers (side==0) just go
				// to the waypoint tile as before.
				const int8_t side = botRouteLaneSide(bot);
				const int32_t sdx = (wp.x > bot.currentPos.x) - (wp.x < bot.currentPos.x);
				const int32_t sdy = (wp.y > bot.currentPos.y) - (wp.y < bot.currentPos.y);
				const int32_t px = -sdy * side; // perpendicular-of-travel, scaled by lane side
				const int32_t py = sdx * side;
				const int32_t prefX = static_cast<int32_t>(wp.x) + px;
				const int32_t prefY = static_cast<int32_t>(wp.y) + py;

				// Phase 7 crowd safety (Opus #5): a lane tile is only preferred if it is actually
				// takeable RIGHT NOW — not creature-occupied, not a floor-change/teleport tile,
				// not a door, and not already claimed by another bot in this same tick. Otherwise
				// it ranks as an ordinary candidate and the bot falls back to the waypoint centre.
				// Without this, bots on a shared route in a crowd all target one offset tile,
				// collide, and churn pathFailCount — the failure mode lanes are supposed to fix.
				if (side != 0) {
					Position lanePos(static_cast<uint16_t>(prefX), static_cast<uint16_t>(prefY), wp.z);
					if (!s_laneReservedThisTick.count(botTileKey(lanePos))) {
						const auto& laneTile = g_game().map.getTile(lanePos);
						if (laneTile
							&& !laneTile->hasFlag(TILESTATE_BLOCKPATH)
							&& !laneTile->hasFlag(TILESTATE_FLOORCHANGE)
							&& !laneTile->hasFlag(TILESTATE_TELEPORT)
							&& laneTile->getTopVisibleCreature(player) == nullptr
							&& !laneTile->hasFlag(TILESTATE_BLOCKSOLID)) {
							laneTileTakeable = true;
							s_laneReservedThisTick.insert(botTileKey(lanePos)); // claim it
						}
						// #210: a WATCHED bot does not take a lane tile that sits against a wall when
						// the waypoint itself is clear of walls. In a 3-wide street the lane tile IS
						// the wall row, and every NODE leg was walked to it exactly, so the whole
						// route hugged the wall (live: 70.8 % avoidable wall contact on the camera
						// bots' route walks; botnavsim, Thais city-route legs: lane bots 73.7 % ->
						// 59.7 %). A wider street keeps the lane.
						if (laneTileTakeable && s_moveCfg.shapeEnable && botMoveObserved(bot, player)) {
							auto againstWall = [](const Position& p) {
								for (int32_t ddx = -1; ddx <= 1; ddx++) {
									for (int32_t ddy = -1; ddy <= 1; ddy++) {
										if ((ddx != 0 || ddy != 0)
										    && BotTileQueryAdapter::staticBlocked(Position(static_cast<uint16_t>(p.x + ddx), static_cast<uint16_t>(p.y + ddy), p.z))) {
											return true;
										}
									}
								}
								return false;
							};
							if (againstWall(lanePos) && !againstWall(wp)) {
								laneTileTakeable = false;
								s_laneReservedThisTick.erase(botTileKey(lanePos));
								s_move60sLaneWall++;
							}
						}
					} else {
						s_laneReserveClash++;
					}
				}

				auto rank = [&](const Position& c) -> int {
					if (laneTileTakeable && c.x == prefX && c.y == prefY) return 0; // lane tile first
					if (c.x == wp.x && c.y == wp.y) return 1;                        // then exact waypoint
					return 2;                                                        // then the rest
				};
				std::stable_sort(candidates, candidates + count,
					[&](const Position& a, const Position& b) { return rank(a) < rank(b); });
			} else {
				// Legacy: re-randomize the endpoint each waypoint (superseded by lane + A* jitter).
				for (int i = count - 1; i > 0; i--) {
					int j = uniform_random(0, i);
					std::swap(candidates[i], candidates[j]);
				}
			}
			int chosenIdx = -1;
			// #228: beyond the chunk distance every candidate chunks to (nearly) the same straight-line
			// point, so 9 searches answer one question 9 times. Keep the ranked lane tile and the centre.
			const int tries = dist > CHUNK_DIST + 1 ? std::min(count, 2) : count;
			for (int i = 0; i < tries; i++) {
				if (fcWalkTo && candidates[i] == wp) {
					continue; // Walked up to, never onto -- goTo(.., 0) would step on the stair
				}
				auto candidateTile = g_game().map.getTile(candidates[i]);
				if (candidateTile && !candidateTile->hasFlag(TILESTATE_BLOCKPATH)) {
					if (goTo(bot, candidates[i], 0)) {
						navOk = true;
						chosenIdx = i;
						break;
					}
				}
			}
			// #336: the NODE probe runs without #119's direct-first (its candidates rotate per call, and 9
			// of them would each pay a failed direct search), and beyond CHUNK_DIST both of its tries chunk
			// toward the straight-line point. On a dogleg that point is inside the wall: the 70/71/73 z9
			// leg 33007,31643 -> 32994,31625 (cheb 19, north up a 3-wide corridor, then west) failed every
			// lap and WP_RECOVER took the nearest row instead, while botnavsim's walk and `/cavebot route`
			// (both direct-first) walked it in 32 tiles. One direct-first attempt at the centre, in the band
			// only and after the probe failed, is what a STAND waypoint gets; goTo's 3 s per-bot miss
			// limiter bounds the cost.
			if (!navOk && botnav::directFirstBand(dist) && wp.z == bot.currentPos.z) {
				auto centreTile = g_game().map.getTile(wp);
				if (centreTile && !centreTile->hasFlag(TILESTATE_BLOCKPATH)) {
					GoToDirectFirstScope directFirst;
					navOk = goTo(bot, wp, maxDist);
					botlog::debug("[WP_NODE_DIRECT] bot='{}' route={} wp {}/{} at=({},{},{}) to=({},{},{}) cheb={} ok={}",
						bot.name, config.logPrefix, waypointIdx + 1, waypoints.size(), bot.currentPos.x, bot.currentPos.y,
						bot.currentPos.z, wp.x, wp.y, wp.z, dist, navOk ? 1 : 0);
				}
			}
			// Phase 7 telemetry: with the lane sort, index 0 IS the lane tile for an
			// off-centre walker, so a win at 0 means the bot really walked its lane;
			// anything else means it fell back (narrow street / blocked / occupied).
			// Phase 7 telemetry: the lane tile was genuinely walked only if it passed the
			// takeable checks above AND won the candidate loop (rank 0). Anything else — a
			// blocked/occupied/reserved lane tile, or a lane tile the pathfinder couldn't reach —
			// is a centre fallback, which is the designed behavior in narrow or crowded streets.
			if (navOk && g_configManager().getBoolean(BOT_LANE_ENABLE) && botRouteLaneSide(bot) != 0) {
				if (laneTileTakeable && chosenIdx == 0) {
					s_laneOffsetUsed++;
				} else {
					s_laneCenterFallback++;
				}
			}
		} else {
			GoToDirectFirstScope directFirst; // #119: plain waypoint walk -- opt in
			navOk = goTo(bot, wp, maxDist);
		}

		if (!navOk && config.wideSearchOnFail) {
			// Planner legs (PLEG, both ZLEGs). The chunked walker cannot solve a dogleg — it aims
			// at a straight-line point that lands inside the obstacle — and a leg's first waypoint
			// is normally a DOOR, so that is the common case here rather than an edge case. Bounded
			// per bot (cooldown) and per tick (global cap); see goToWide.
			navOk = goToWide(bot, wp, maxDist, config.logPrefix.c_str());
			if (!navOk && lastWideDeferred_) {
				// R2-1 (the #116 lesson: "not yet" is not "unreachable"). The per-tick cap deferred
				// the search, so nothing was learned about this waypoint: do NOT open doors, attack a
				// "blocker", or charge pathFailCount/skipCount -- 3 such strikes would skip or
				// abandon a leg the wide search may well solve next tick. The per-waypoint stuck
				// timer still bounds a waypoint that never gets a search.
				return result;
			}
		}
		if (!navOk) {
			// Try opening a door in the way (once), then retry pathfinding
			if (waypoint.type != WaypointType::NODE) {
				if (tryOpenDoors(bot, player, wp)) {
					GoToDirectFirstScope directFirst; // #119: same plain walk, after a door
					navOk = goTo(bot, wp, maxDist);
				}
				if (!navOk) {
					tryAttackBlockingMonster(bot);
				}
			}
			bot.pathFailCount++;
			skipCount++;
			if (wp.z == bot.currentPos.z) { // #166: a bot/player in the way, or a magic wall
				const BotBlockProbe& wpr = probeBotBlocker(bot, wp, maxDist);
				noteBotBlocked(bot, "wp", wp, wpr);
				if (resolveBotBlock(bot, wpr, "wp") != BotYieldResult::NONE) {
					// Not a miss: the way clears in a moment. Undo this tick's charge.
					bot.pathFailCount--;
					skipCount--;
					return result;
				}
			}

			// #228: the walker cannot find it from here; the step field may. Same floor only (a z-mismatch
			// is handled above), never for a waypoint already in reach.
			if (authoredRoute) {
				s_wpNav60sFails++;
				const bool recovered = dist >= 2 && wp.z == bot.currentPos.z
					&& recoverUnreachableWp(bot, player, waypoints, waypointIdx, config);
				const uint64_t us = botMonoUs() - searchT0;
				s_wpNav60sSearchUs += us;
				s_wpNav60sSearchUsMax = std::max(s_wpNav60sSearchUsMax, us);
				if (recovered) {
					s_wpNavFail.erase(bot.guid);
					bot.pathFailCount = 0;
					skipCount = 0;
					return result;
				}
			}

			// NPC squeeze: A* has already failed to route around (pathFailCount climbing).
			// If a stationary/wandering NPC is the chokepoint in a 1-tile corridor, step
			// past it. Gated at >=3 so it only fires once routing-around has genuinely
			// failed; the helper itself only steps when the blocker is an NPC AND the tile
			// beyond opens progress, so it never plows through players/bots or into a wall.
			if (bot.pathFailCount >= 3 && tryStepPastBlockingNpc(bot, wp)) {
				bot.pathFailCount = 0;
				return result;
			}

			// PZ fallback: in protection zones, try walking onto creature-occupied tiles
			if (waypoint.type == WaypointType::NODE && bot.pathFailCount >= 5) {
				auto myTile = g_game().map.getTile(bot.currentPos);
				if (myTile && myTile->hasFlag(TILESTATE_PROTECTIONZONE)) {
					FindPathParams fpp;
					fpp.fullPathSearch = true;
					fpp.clearSight = false;
					fpp.allowDiagonal = true;
					fpp.keepDistance = false;
					fpp.maxSearchDist = PATH_MAX_DIST;
					fpp.minTargetDist = 0;
					fpp.maxTargetDist = 0;
					std::vector<Direction> dirList;
					if (g_game().map.getPathMatching(player, wp, dirList, FrozenPathingConditionCall(wp), fpp)) {
						botStartAutoWalk(bot, player,dirList);
					}
				}
			}

			if (bot.pathFailCount >= (authoredRoute ? WP_PATHFAIL_SKIP_SEARCHES : 50u)) {
				int32_t pathDist = std::max(
					std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(wp.x)),
					std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(wp.y)));
				castLogError(bot, fmt::format("{}: Skipping stuck {} wp {}/{} at ({},{},{}) (pathfails={} dist={} bot=({},{},{}))",
					config.logPrefix, waypointTypeName(waypoint.type), waypointIdx + 1, waypoints.size(),
					wp.x, wp.y, wp.z, bot.pathFailCount, pathDist,
					bot.currentPos.x, bot.currentPos.y, bot.currentPos.z));
				if (audFor(AUD_PATHOUT, bot.guid)) [[unlikely]] {
					// The route continues past the skipped waypoint, so this is scoped to ONE wp.
					botAudPathout(bot, "stuck", config.logPrefix, waypointIdx, waypoints.size(), "wp-skip-pathfail", pathDist);
				}
				immuneBoxNoteTry(bot, player, "wp_pathfail"); // #8
				if (authoredRoute) {
					// #228 acceptance signal: no bot skips more than WP_SKIP_CHAIN_WARN-1 waypoints in a row
					// standing on one tile.
					s_wpNav60sSkips++;
					s_wpNavFail.erase(bot.guid);
					auto& chain = s_wpSkipChain[bot.guid];
					chain.count = chain.at == bot.currentPos ? chain.count + 1 : 1;
					chain.at = bot.currentPos;
					if (chain.count == WP_SKIP_CHAIN_WARN) {
						s_wpNav60sChains++;
						botlog::debug("[WP_SKIP_CHAIN] bot='{}' route={} skips={} at=({},{},{}) last wp {}/{} ({},{},{}) dist={}",
							bot.name, config.logPrefix, chain.count, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
							waypointIdx + 1, waypoints.size(), wp.x, wp.y, wp.z, pathDist);
					}
				}
				wpRankFollow(bot, config.logPrefix, waypoints, waypointIdx, WpRankEv::SKIP); // #6
				waypointIdx++;
				skipCount = 0;
				bot.pathFailCount = 0;
				continue;
			}
			if (authoredRoute) {
				// #228: one search per backoff window from here on (see wpNavBackoffMs).
				const int64_t backoffMs = wpNavBackoffMs(bot.pathFailCount);
				if (backoffMs > 0) {
					s_wpNavFail[bot.guid] = { waypoints.data(), waypointIdx, wp, OTSYS_TIME() + backoffMs };
				}
			}
		} else {
			bot.pathFailCount = 0;
			if (oracleAudit) [[unlikely]] {
				// #248: the verdict said "another component" and the walker found a way: the map changed
				// under the static flood (or the flood is wrong). The walk simply proceeds.
				s_wpNav60sOracleFalse++;
				botlog::debug("[WP_ORACLE] audit FALSE bot='{}' route={} wp {}/{} ({},{},{}) at=({},{},{}) type={}",
					bot.name, config.logPrefix, waypointIdx + 1, waypoints.size(), wp.x, wp.y, wp.z,
					bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, waypointTypeName(waypoint.type));
			}
			if (authoredRoute) {
				s_wpNavFail.erase(bot.guid);
				if (auto chainIt = s_wpSkipChain.find(bot.guid); chainIt != s_wpSkipChain.end()) {
					s_wpSkipChain.erase(chainIt);
				}
			}
			if (config.trackMovementProgress) {
				// #246: what the next drain tick counts as walked (see RouteWaypointTimer::queued).
				if (auto tIt = s_routeWpTimer.find(bot.guid); tIt != s_routeWpTimer.end() && tIt->second.target == wp) {
					tIt->second.queued = static_cast<uint32_t>(player->listWalkDir.size());
					tIt->second.lastPos = bot.currentPos;
				}
			}
		}
		return result;
	}

	// Completed all waypoints
	result.inProgress = false;
	s_routeWpTimer.erase(bot.guid);
	s_routeProgress.erase(bot.guid);
	// "arrived" is per-route, so NAMED bots only; `watch *` keeps just osc/stuck/abandoned.
	if (audIdxAtEntry < waypoints.size() && audNamed(AUD_PATHOUT, bot.guid)) [[unlikely]] {
		// NB: a route whose remaining waypoints were all SKIPPED on the stuck timer also ends here
		// (see planScopedWalk's comment) — the preceding `stuck reason=wp-skip*` records say so.
		botAudPathout(bot, "arrived", config.logPrefix, waypointIdx, waypoints.size(), nullptr);
	}
	return result;
}

bool BotEngine::followCityRoute(BotState& bot, CityRouteEnd* end) {
	if (!bot.followingCityRoute || bot.cityRouteWps.empty()) return false;
	BotCostScope costScope(BCB_WP); // #395 (followWaypoints inside it is its own BCB_WP scope)

	static std::unordered_map<uint32_t, uint32_t> s_routeSkipCount;
	auto& skipCount = s_routeSkipCount[bot.guid];
	WaypointFollowConfig config;
	config.logPrefix = "ROUTE";
	config.globalTimeoutMs = 300000;
	config.perWpStuckMs = 30000;
	config.zChangeGraceMs = 500;

	auto result = followWaypoints(bot, bot.cityRouteWps, bot.cityRouteIdx, skipCount, config);

	if (!result.inProgress) {
		if (end) {
			end->rerolled = result.rerolled;
			end->aborted = result.aborted;
			end->idx = bot.cityRouteIdx;
			end->size = bot.cityRouteWps.size();
		}
		bot.followingCityRoute = false;
		bot.cityRouteWps.clear();
		bot.cityRouteIdx = 0;
		s_routeSkipCount.erase(bot.guid);
		return false;
	}
	return true;
}

bool BotEngine::tryAttackBlockingMonster(BotState& bot) {
	auto player = bot.getPlayer();
	if (!player) return false;

	// #8: attacking a monster the bot cannot hurt (knight vs Ghost) never clears the way, and with
	// chaseMode the attack is a follow that replaces the walk queue every time the monster moves: the
	// bot stood glued to it. Let go of such an attack and pick only a blocker the bot can damage;
	// none -> false, and the caller's other ways round (re-plan, skip, WP_RECOVER) carry on.
	if (const auto cur = player->getAttackedCreature(); cur && cur->getMonster() && !botCanHurt(bot, player, cur, "attacked")) {
		player->setAttackedCreature(nullptr);
		player->setFollowCreature(nullptr);
	}

	// Scan adjacent tiles for monsters
	auto pos = bot.currentPos;
	auto spectators = Spectators().find<Monster>(pos, false, 1, 1, 1, 1);

	for (const auto& spec : spectators) {
		auto monster = spec->getMonster();
		if (!monster || monster->isRemoved() || monster->getHealth() <= 0) continue;
		if (pos.z != monster->getPosition().z) continue;
		if (!botCanHurt(bot, player, monster, "blocker")) continue;

		// Found a blocking monster — attack it
		int32_t dist = std::max(
			std::abs(static_cast<int32_t>(pos.x) - static_cast<int32_t>(monster->getPosition().x)),
			std::abs(static_cast<int32_t>(pos.y) - static_cast<int32_t>(monster->getPosition().y)));

		if (dist <= 1 && pos.z == monster->getPosition().z) {
			auto creature = monster->getCreature();
			// Set as attacked creature so weapon auto-attacks work
			player->setAttackedCreature(creature);
			castLog(bot, fmt::format("BLOCKED: Attacking {} at ({},{},{})",
				monster->getName(), monster->getPosition().x, monster->getPosition().y, monster->getPosition().z));
			// Quest = blockers only (botQuestFightsBlockersOnly): this is the ONE fight a quest
			// bot takes. Attack in place: chaseMode would otherwise turn setAttackedCreature into
			// a follow, and the bot would leave its route after the monster.
			if (bot.state == BotAIState::HUNTING && bot.huntScriptId > 0) {
				for (const auto& s : huntScripts_) {
					if (s.id != bot.huntScriptId) continue;
					if (botFightsBlockersOnly(bot, &s)) {
						player->setFollowCreature(nullptr);
						botlog::debug("[QUEST_FIGHT] bot={} monster={} reason=blocking script={} phase={} pos={},{},{}",
							bot.name, monster->getName(), s.id, static_cast<int>(bot.huntPhase),
							pos.x, pos.y, pos.z);
					}
					break;
				}
			}
			castSpell(bot, creature);
			return true;
		}
	}

	return false;
}

// Step past an NPC standing in a narrow corridor when A* has found no route around it.
// Engine-local fix for "bot stuck behind an NPC" (e.g. Roshamuul temple). The caller only
// invokes this once normal A* (which still treats creatures as walls outside PZ) has
// repeatedly failed — i.e. there is genuinely no path around. We then force ONE step onto
// the NPC's tile with FLAG_IGNOREBLOCKCREATURE (ignores the NPC but still honours walls,
// solid items and fields — strictly safer than FLAG_NOLIMIT). Next tick, normal A* from the
// NPC tile (start tile is excluded by Map::canWalkTo) routes the bot forward.
//
// Guards (so it never plows through players/bots in open areas and never steps into a dead
// end — this is why broadening A* universally was reverted in b0121c811):
//   1. the blocker tile must contain ONLY NPC creatures (no monster / player / bot);
//   2. wouldChangeZ()==false — never force-step onto a stair/ramp/teleport;
//   3. forward-progress — some neighbour of the NPC tile (other than where we came from)
//      must be walkable, creature-free, and strictly closer to the target. If the real
//      blockage is a wall beyond the NPC, this fails and we do not step.
bool BotEngine::tryStepPastBlockingNpc(BotState& bot, const Position& target) {
	auto player = bot.getPlayer();
	if (!player) return false;

	const Position pos = bot.currentPos;
	if (pos.z != target.z) return false; // z-transitions handled by FC machine / waypoints

	auto chebyshev = [](const Position& a, const Position& b) -> int32_t {
		return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)),
						std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
	};
	const int32_t curDist = chebyshev(pos, target);
	if (curDist == 0) return false;

	// A tile the bot could occupy: walkable ground, no solid/immovable/path block, no
	// z-change from `from`, and not blocked by any non-ghost creature.
	auto isOpenStep = [&](const Position& from, const Position& p) -> bool {
		auto tile = g_game().map.getTile(p);
		if (!tile || !tile->getGround()) return false;
		if (tile->hasFlag(TILESTATE_BLOCKSOLID) || tile->hasFlag(TILESTATE_IMMOVABLEBLOCKSOLID) ||
			tile->hasFlag(TILESTATE_BLOCKPATH)) return false;
		if (wouldChangeZ(from, p)) return false;
		if (auto cs = tile->getCreatures(); cs) {
			for (const auto& c : *cs) {
				if (!c->isInGhostMode()) return false;
			}
		}
		return true;
	};

	// Candidate offsets toward the target — only those that reduce Chebyshev distance.
	const int32_t sx = (target.x > pos.x) - (target.x < pos.x);
	const int32_t sy = (target.y > pos.y) - (target.y < pos.y);
	std::vector<std::pair<int32_t, int32_t>> offsets;
	if (sx != 0 && sy != 0) offsets.emplace_back(sx, sy);
	if (sx != 0) offsets.emplace_back(sx, 0);
	if (sy != 0) offsets.emplace_back(0, sy);

	for (const auto& [ox, oy] : offsets) {
		const Position npcPos(static_cast<uint16_t>(pos.x + ox), static_cast<uint16_t>(pos.y + oy), pos.z);
		auto npcTile = g_game().map.getTile(npcPos);
		if (!npcTile || !npcTile->getGround()) continue;
		if (npcTile->hasFlag(TILESTATE_BLOCKSOLID) || npcTile->hasFlag(TILESTATE_IMMOVABLEBLOCKSOLID)) continue;
		if (wouldChangeZ(pos, npcPos)) continue; // never force-step onto a stair/ramp/teleport

		// Blocker must be exactly NPC(s): at least one NPC and no monster/player/bot.
		auto cs = npcTile->getCreatures();
		if (!cs || cs->empty()) continue;
		bool hasNpc = false, otherBlocker = false;
		for (const auto& c : *cs) {
			if (c->isInGhostMode()) continue;
			if (c->getNpc()) {
				hasNpc = true;
			} else {
				otherBlocker = true; // monster, player, or bot — not our case
				break;
			}
		}
		if (!hasNpc || otherBlocker) continue;

		// Forward-progress: stepping onto the NPC tile must open a route — some neighbour of
		// the NPC tile (other than where we came from) is walkable, creature-free, and
		// strictly closer to the target than we are now.
		bool progresses = false;
		for (int dx = -1; dx <= 1 && !progresses; dx++) {
			for (int dy = -1; dy <= 1; dy++) {
				if (dx == 0 && dy == 0) continue;
				const Position f(static_cast<uint16_t>(npcPos.x + dx), static_cast<uint16_t>(npcPos.y + dy), npcPos.z);
				if (f.x == pos.x && f.y == pos.y) continue;     // not back where we came from
				if (chebyshev(f, target) >= curDist) continue;  // must make progress
				if (isOpenStep(npcPos, f)) { progresses = true; break; }
			}
		}
		if (!progresses) continue;

		const Direction dir = getDirectionTo(pos, npcPos);
		if (dir == DIRECTION_NONE) continue;
		const ReturnValue ret = g_game().internalMoveCreature(player, dir, FLAG_IGNOREBLOCKCREATURE | FLAG_IGNOREFIELDDAMAGE);
		if (ret == RETURNVALUE_NOERROR) {
			castLog(bot, fmt::format("[NPCSTEP] squeezed past NPC at ({},{},{}) toward ({},{},{})",
				npcPos.x, npcPos.y, npcPos.z, target.x, target.y, target.z));
			// Unconditional low-rate telemetry — NPCSTEP is rare by design (only fires at a
			// genuine NPC chokepoint after A* failed). Lets us confirm organic firing without
			// per-bot verbose mode.
			botlog::debug("[NPCSTEP] {} squeezed past NPC at ({},{},{}) toward ({},{},{})",
				player->getName(), npcPos.x, npcPos.y, npcPos.z, target.x, target.y, target.z);
			return true;
		}
	}

	return false;
}

// Wake-from-hibernation safe-position picker. The virtual sim may have advanced
// bot.currentPos to a non-walkable POI tile (depot box, boat NPC tile, adv stone
// tile, FC tile). internalTeleport with FLAG_NOLIMIT would happily place the bot
// on top of that — bot then "arrives" with no walkable adjacent tile and gets
// stuck. This helper validates virtualPos and walks back through the bot's
// route chain until a safe waypoint is found, falling back to town temple.
//
// Per-state route mapping:
//   HUNTING + PATROLLING/LEAVING        → script's waypoint array (patrol/travelFrom)
//   HUNTING + TRAVEL_TO/PREPARING/RESUPPLYING → bot.cityRouteWps
//   TRAVELING (city walk)               → bot.cityRouteWps
//   AdvStone active                     → adventurerStoneRoute_ (engine-shared)
//   PARTY follower                      → leader's currentPos if safe
//   PARTY leader (isPartyHuntLeader)    → same as solo HUNTING
//   IDLE/DWELLING/COMBAT/FLEEING        → no chain → temple
bool BotEngine::wouldBeSeenByAnchor(const Position& p, int margin) const {
	// Exact port of ProtocolGame::canSee (protocolgame.cpp:1921-1944), evaluated per anchor
	// with a symmetric `margin` expansion. An anchor is a real player or a cast-watched bot;
	// for a cast viewer the WATCHED bot's position IS the camera center (the viewer shares
	// the watched Player object), so currentAnchorPts_ (built in refreshAnchorsIfStale, real
	// players + bots with getCastViewerCount()>0) is exactly the right camera set. offsetz
	// MUST be signed (a uint8 z-difference would wrap to 255 and shift the box off-map); the
	// surface (z<=7 can't see z>7) and underground (|dz|<=MAP_LAYER_VIEW_LIMIT) cutoffs and
	// the asymmetric +1 east/south edge all mirror canSee exactly.
	for (const auto& a : currentAnchorPts_) {
		if (a.z <= MAP_INIT_SURFACE_LAYER) {
			if (p.z > MAP_INIT_SURFACE_LAYER) {
				continue;  // surface anchor cannot see underground
			}
		} else if (a.z >= MAP_INIT_SURFACE_LAYER + 1) {
			if (std::abs(static_cast<int>(a.z) - static_cast<int>(p.z)) > MAP_LAYER_VIEW_LIMIT) {
				continue;  // underground anchor sees only +/- MAP_LAYER_VIEW_LIMIT floors
			}
		}
		const int offsetz = static_cast<int>(a.z) - static_cast<int>(p.z);  // signed
		const int px = static_cast<int>(p.x), py = static_cast<int>(p.y);
		const int ax = static_cast<int>(a.x), ay = static_cast<int>(a.y);
		if (px >= ax - MAP_MAX_CLIENT_VIEW_PORT_X + offsetz - margin
			&& px <= ax + (MAP_MAX_CLIENT_VIEW_PORT_X + 1) + offsetz + margin
			&& py >= ay - MAP_MAX_CLIENT_VIEW_PORT_Y + offsetz - margin
			&& py <= ay + (MAP_MAX_CLIENT_VIEW_PORT_Y + 1) + offsetz + margin) {
			return true;
		}
	}
	return false;
}

Position BotEngine::chooseWakePosition(BotState& bot, const Position& virtualPos, bool proximityWake) {
	// BOT_LIVENESS off-screen walk-in tunables (2026-06-13):
	//   WAKE_OFFSCREEN_MARGIN — expand the viewport box so a bot isn't placed one tile past
	//     the edge, where an anchor stepping toward it would reveal a pop-in next tick.
	//   MAX_OFFSCREEN_REWIND_TILES — cap the backward route jump so the bot walks in from
	//     just off-screen (~4-7s) rather than trekking from far away. If the nearest
	//     off-screen NODE exceeds this, fall through to on-screen placement + login sparkle.
	static constexpr int WAKE_OFFSCREEN_MARGIN = 2;
	static constexpr int MAX_OFFSCREEN_REWIND_TILES = 16;

	// Unsafe-tile mask + MoveEvent/aid/pathfinding checks live in isUnsafeWakeTile (shared
	// with chooseSafePartyFollowPos so party placement uses the exact same safety, not a
	// weaker copy).
	// #32: plus the placement guard (boss zone, no-logout, Dawnport above level 8), so the whole repair
	// ladder below (route walk-back, rings, temple, login) steers around those tiles too.
	PlaceTally guard(this, PlacePath::WAKE);
	const uint8_t guardRules = wakePlaceRules(bot);
	auto isUnsafe = [&](const Position& p) -> bool { return isUnsafeWakeTile(bot, p) || guard.refuses(&bot, p, guardRules); };

	// Pack (x, y, z) into uint64_t for hash dedup (file-scope packPosU64).
	auto packPos = [](const Position& p) -> uint64_t { return packPosU64(p); };

	// Tile is occupied if a live creature stands on it OR a prior bot in this wake
	// burst reserved it via chooseWakePosition.
	auto isOccupiedOrReserved = [&](const Position& p) -> bool {
		if (burstReservedTiles_.count(packPos(p))) return true;
		auto tile = g_game().map.getTile(p);
		if (!tile) return false;
		if (auto creatures = tile->getCreatures(); creatures && !creatures->empty()) {
			return true;
		}
		return false;
	};

	// Ring-by-ring spiral outward from center (radius 1..3) for a safe + unoccupied tile.
	// Same z only — we don't want to place the bot on a different floor than its route
	// expects. Returns Position() on failure (caller decides fallback).
	auto spiralFindFree = [&](const Position& center) -> Position {
		for (int r = 1; r <= 3; ++r) {
			for (int dy = -r; dy <= r; ++dy) {
				for (int dx = -r; dx <= r; ++dx) {
					if (std::max(std::abs(dx), std::abs(dy)) != r) continue; // ring r only
					Position p(static_cast<uint16_t>(center.x + dx),
						static_cast<uint16_t>(center.y + dy), center.z);
					if (isUnsafe(p)) continue;
					if (isOccupiedOrReserved(p)) continue;
					return p;
				}
			}
		}
		return Position();
	};

	// Reserve and return a tile so subsequent chooseWakePosition calls in this burst
	// don't pick the same spread tile.
	auto reserveAndReturn = [&](const Position& p) -> Position {
		if (p.x > 0) burstReservedTiles_.insert(packPos(p));
		return p;
	};

	// BOT_LIVENESS (2026-06-13): like the NODE-only walkBack below, but returns the NEAREST
	// upstream NODE that is safe AND outside every anchor's viewport, within
	// MAX_OFFSCREEN_REWIND_TILES of virtualPos. Returns {Position(),0} if the nearest
	// off-screen NODE is farther than the cap (the bot would visibly trek in — caller falls
	// through to on-screen placement + login sparkle) or none exists. NODE-only for the same
	// reason as walkBack: internalTeleport placement doesn't fire onStepIn MoveEvents.
	auto walkBackOffScreen = [&](const std::vector<Waypoint>& wps, size_t idx) -> std::pair<Position, size_t> {
		if (wps.empty()) return {Position(), 0};
		const ssize_t startIdx = static_cast<ssize_t>(std::min(idx, wps.size())) - 1;
		for (ssize_t i = startIdx; i >= 0; --i) {
			if (wps[i].type != WaypointType::NODE) continue;
			const Position& wp = wps[i].pos;
			const int cheb = std::max(std::abs(static_cast<int>(wp.x) - static_cast<int>(virtualPos.x)),
									  std::abs(static_cast<int>(wp.y) - static_cast<int>(virtualPos.y)));
			if (cheb > MAX_OFFSCREEN_REWIND_TILES) return {Position(), 0};  // nearest off-screen NODE too far
			if (isUnsafe(wp)) continue;
			if (wouldBeSeenByAnchor(wp, WAKE_OFFSCREEN_MARGIN)) continue;   // still on-screen → keep walking back
			return {wp, static_cast<size_t>(i)};
		}
		return {Position(), 0};
	};

	// Fast path: virtualPos is safe.
	if (!isUnsafe(virtualPos)) {
		// BOT_LIVENESS (2026-06-13): a proximity wake (walk-by / cast-watch) that would land
		// the bot INSIDE a viewer's screen → relocate UPSTREAM along the bot's route to an
		// off-screen NODE so it walks into view instead of popping in. Only HUNTING
		// patrol/leaving + AdvStone qualify — those routes survive hibernation; cityRouteWps
		// is cleared on hibernate, so TRAVELING / IDLE-route bots have no route to rewind and
		// fall through to on-screen placement + the wakeBot login sparkle. The waypoint index
		// is rewound atomically (same contract as the unsafe-branch walkBack) so live AI's
		// followWaypoints sanity check doesn't trip after wake.
		if (proximityWake && !currentAnchorPts_.empty() && wouldBeSeenByAnchor(virtualPos, WAKE_OFFSCREEN_MARGIN)) {
			std::pair<Position, size_t> wb{Position(), 0};
			bool rewindHunt = false, rewindAdv = false;
			if (bot.state == BotAIState::HUNTING) {
				const HuntScript* script = nullptr;
				for (const auto& s : huntScripts_) {
					if (s.id == bot.huntScriptId) { script = &s; break; }
				}
				if (script) {
					if (bot.huntPhase == HuntPhase::PATROLLING) {
						const size_t startIdx = (bot.huntWaypointIdx == 0 && !script->patrolWaypoints.empty())
							? script->patrolWaypoints.size() : bot.huntWaypointIdx;
						wb = walkBackOffScreen(script->patrolWaypoints, startIdx);
						rewindHunt = true;
					} else if (bot.huntPhase == HuntPhase::LEAVING) {
						if (bot.isRecoveryRoute && !bot.recoveryWaypoints.empty()) {
							wb = walkBackOffScreen(bot.recoveryWaypoints, bot.huntWaypointIdx);
						} else {
							wb = walkBackOffScreen(script->travelFromWaypoints, bot.huntWaypointIdx);
						}
						rewindHunt = true;
					}
					// TRAVEL_TO/PREPARING/RESUPPLYING use cityRouteWps (cleared on hibernate) → no walk-in.
				}
			} else if (bot.advStoneActive) {
				wb = walkBackOffScreen(adventurerStoneRoute_, bot.advStoneRouteIdx);
				rewindAdv = true;
			}
			if (wb.first.x > 0) {
				if (rewindHunt) bot.huntWaypointIdx = wb.second;
				if (rewindAdv) bot.advStoneRouteIdx = static_cast<uint16_t>(wb.second);
				if (isOccupiedOrReserved(wb.first)) {
					Position spread = spiralFindFree(wb.first);
					if (spread.x > 0) return reserveAndReturn(spread);
				}
				return reserveAndReturn(wb.first);
			}
			// No off-screen walk-in available → fall through to on-screen placement;
			// wakeBot emits the login sparkle for this proximity wake.
		}
		// If occupied or already reserved by another bot in this burst, spread to an
		// adjacent free tile. If no free tile within radius 3, fall through to using
		// virtualPos anyway (stacking is preferable to misplacement).
		if (isOccupiedOrReserved(virtualPos)) {
			Position spread = spiralFindFree(virtualPos);
			if (spread.x > 0) return reserveAndReturn(spread);
		}
		return reserveAndReturn(virtualPos);
	}

	// Walk back through a waypoint array starting from idx-1 down to 0. Returns
	// {pos, chosenIdx} on success or {Position(), 0} on no-safe-found. Phase F:
	// caller uses chosenIdx to rewind the corresponding bot index field atomically
	// with the chosen position (so live AI's followWaypoints 200-tile sanity check
	// doesn't trip after wake).
	//
	// Only NODE waypoints are accepted as wake placement targets. STAND and all
	// action-required types (STAIRS_UP/DOWN, LADDER, ROPE, HOLE, LEVITATE_*, DOOR,
	// ACTION, USE_WITH, MACHETE, NPC_INTERACT, TELEPORT) need an explicit step or
	// action to fire their effect. internalTeleport placement during wake doesn't
	// trigger onStepIn MoveEvents, so a bot placed on a step-required tile is
	// stuck — the route advances its waypoint index thinking it's "at" the wp but
	// the floor change / action never fired. STAND in particular is often used to
	// mark the action position itself (top of stairs, on the rope spot, etc.), so
	// it's also excluded — the upstream NODE is always the correct wake target.
	auto walkBack = [&](const std::vector<Waypoint>& wps, size_t idx) -> std::pair<Position, size_t> {
		if (wps.empty()) return {Position(), 0};
		const ssize_t startIdx = static_cast<ssize_t>(std::min(idx, wps.size())) - 1;
		for (ssize_t i = startIdx; i >= 0; --i) {
			if (wps[i].type != WaypointType::NODE) continue;
			if (isUnsafe(wps[i].pos)) continue;
			return {wps[i].pos, static_cast<size_t>(i)};
		}
		return {Position(), 0};
	};

	Position candidate;

	if (bot.state == BotAIState::HUNTING) {
		const HuntScript* script = nullptr;
		for (const auto& s : huntScripts_) {
			if (s.id == bot.huntScriptId) { script = &s; break; }
		}
		if (script) {
			switch (bot.huntPhase) {
				case HuntPhase::PATROLLING: {
					// Wrap-around: idx=0 means we just wrapped, so check wps[size-1] first
					std::pair<Position, size_t> wb;
					if (bot.huntWaypointIdx == 0 && !script->patrolWaypoints.empty()) {
						wb = walkBack(script->patrolWaypoints, script->patrolWaypoints.size());
					} else {
						wb = walkBack(script->patrolWaypoints, bot.huntWaypointIdx);
					}
					candidate = wb.first;
					if (candidate.x > 0) bot.huntWaypointIdx = wb.second;
					break;
				}
				case HuntPhase::LEAVING: {
					// LEAVING uses recoveryWaypoints if isRecoveryRoute, else travelFrom
					std::pair<Position, size_t> wb;
					if (bot.isRecoveryRoute && !bot.recoveryWaypoints.empty()) {
						wb = walkBack(bot.recoveryWaypoints, bot.huntWaypointIdx);
					} else {
						wb = walkBack(script->travelFromWaypoints, bot.huntWaypointIdx);
					}
					candidate = wb.first;
					if (candidate.x > 0) bot.huntWaypointIdx = wb.second;
					break;
				}
				case HuntPhase::TRAVEL_TO:
				case HuntPhase::PREPARING:
				case HuntPhase::RESUPPLYING: {
					// These phases use cityRouteWps (city navigation), NOT the script's
					// hunt waypoints. The hunt waypoints kick in only at PATROLLING.
					auto wb = walkBack(bot.cityRouteWps, bot.cityRouteIdx);
					candidate = wb.first;
					if (candidate.x > 0) bot.cityRouteIdx = wb.second;
					break;
				}
			}
		}
	} else if (bot.state == BotAIState::TRAVELING) {
		auto wb = walkBack(bot.cityRouteWps, bot.cityRouteIdx);
		candidate = wb.first;
		if (candidate.x > 0) bot.cityRouteIdx = wb.second;
	} else if (bot.state == BotAIState::IDLE && bot.followingCityRoute && !bot.cityRouteWps.empty()) {
		// Phase D: IDLE bots may now have a loaded city route (POI walks, depot walks,
		// navigate). Mirror the TRAVELING branch so wakes mid-route don't fall back to
		// temple — walk back through the route to the nearest safe upstream waypoint.
		auto wb = walkBack(bot.cityRouteWps, bot.cityRouteIdx);
		candidate = wb.first;
		if (candidate.x > 0) bot.cityRouteIdx = wb.second;
	} else if (bot.advStoneActive) {
		auto wb = walkBack(adventurerStoneRoute_, bot.advStoneRouteIdx);
		candidate = wb.first;
		if (candidate.x > 0) bot.advStoneRouteIdx = static_cast<uint16_t>(wb.second);
	} else if (bot.partyLeaderGuid != 0 && !bot.isPartyHuntLeader) {
		// Party follower: next to the leader. #217: this used to accept only the leader's own tile,
		// which isUnsafe() refuses whenever the leader stands on it (queryAdd blocks on the
		// creature), so an awake leader sent every such follower to the temple below.
		// chooseSafePartyFollowPos spirals around him and never falls back to temple.
		auto lit = guidToIndex_.find(bot.partyLeaderGuid);
		if (lit != guidToIndex_.end() && bots_[lit->second].currentPos.x > 0) {
			// #277: unset = nothing near him: the own virtual position (next to the leader in the
			// sim) is tried below before any temple.
			candidate = choosePartyPlacement(bot, bots_[lit->second].currentPos, burstReservedTiles_, "wake", false);
			if (candidate.x > 0) return candidate; // already reserved
		}
	}

	if (candidate.x > 0) {
		// #171: a route waypoint is vetted for safety only (isUnsafe no longer sees creatures), so
		// spread off one that is occupied, as the fast path does.
		if (isOccupiedOrReserved(candidate)) {
			Position spread = spiralFindFree(candidate);
			if (spread.x > 0) return reserveAndReturn(spread);
		}
		return reserveAndReturn(candidate);
	}

	// #171: no route to rewind (DWELLING / IDLE-not-on-route / a party member without a leader):
	// look for a safe free tile NEXT TO where the bot is before giving up on the place entirely.
	// This used to jump straight to the temple below, which is how a dweller woken in a spawn
	// was moved 90 tiles in one wake with no log line. Rings 1-3, then 4-5 without the temple leg.
	if (virtualPos.x > 0 && g_game().map.getTile(virtualPos)) {
		Position nearby = spiralFindFree(virtualPos);
		if (nearby.x == 0) {
			nearby = safePlacementTail(bot, virtualPos, burstReservedTiles_,
				/*allowWideRings=*/true, /*allowTempleFallback=*/false, "wakeNear");
			// #32: the shared tail knows nothing of the guard; a ring-4/5 tile of a boss room is
			// still in the room. Refused -> the temple below.
			if (nearby.x > 0 && guard.refuses(&bot, nearby, guardRules)) nearby = Position();
		}
		if (nearby.x > 0) {
			botlog::debug("[WAKE_NEAR_UNSAFE] bot='{}' state={} from=({},{},{}) to=({},{},{})",
				bot.name, botStateName(bot.state), virtualPos.x, virtualPos.y, virtualPos.z,
				nearby.x, nearby.y, nearby.z);
			return reserveAndReturn(nearby);
		}
	}

	// Final fallback: town temple — always known-walkable. Spread here too because
	// many bots may fall back to the same temple simultaneously (mass-wake or stale
	// virtualPos wave) → pile on the exact same tile without the spiral.
	// #171: a data-less townId (Cobra Bastion's "temple" is a non-PZ tile in a cobra spawn) falls
	// back to the bot's DB home town, which is always serviceable.
	auto town = g_game().map.towns.getTown(bot.townId);
	if (!isServiceableTown(bot.townId)) {
		if (auto pl = bot.getPlayer(); pl && pl->getTown()) town = pl->getTown();
	}
	if (town) {
		Position templePos = town->getTemplePosition();
		if (templePos.x > 0) {
			botlog::debug("[WAKE_TEMPLE_FALLBACK] bot='{}' state={} from=({},{},{}) to=({},{},{}) town={}",
				bot.name, botStateName(bot.state), virtualPos.x, virtualPos.y, virtualPos.z,
				templePos.x, templePos.y, templePos.z, town->getID());
			if (isOccupiedOrReserved(templePos)) {
				Position spread = spiralFindFree(templePos);
				if (spread.x > 0) return reserveAndReturn(spread);
			}
			return reserveAndReturn(templePos);
		}
	}

	// Widened last resort before conceding. This used to `return virtualPos;` — the very tile
	// the mask had already rejected — on the theory that the caller's own ladder would cope.
	// It doesn't: wakeBot teleports to whatever this returns. Rings 4-5 + temple + login run
	// only here, so the common wake path keeps its rings-1-3 cost (the awake-bot cap exists
	// for exactly that reason).
	{
		Position widened = safePlacementTail(bot, virtualPos, burstReservedTiles_,
			/*allowWideRings=*/true, /*allowTempleFallback=*/true, "wake");
		if (widened.x > 0) {
			s_tpSafeWakeRepairs++;
			return widened;
		}
	}

	// Absolute last resort: return the original (unsafe) virtualPos so the bot is placed
	// somewhere rather than nowhere. safePlacementTail has already warn-logged this.
	return virtualPos;
}

bool BotEngine::isUnsafeWakeTile(BotState& bot, const Position& p) {
	// Tile flags that indicate "do not place a bot here" — wall, blocking item,
	// any FC direction (would trigger involuntary z-change), teleport tile (would
	// auto-warp), depot box (non-walkable item), magic field (damage on step).
	constexpr uint32_t kUnsafeWakeMask =
		TILESTATE_BLOCKSOLID | TILESTATE_BLOCKPATH |
		TILESTATE_IMMOVABLEBLOCKSOLID | TILESTATE_IMMOVABLEBLOCKPATH |
		TILESTATE_FLOORCHANGE | TILESTATE_TELEPORT |
		TILESTATE_DEPOT | TILESTATE_MAGICFIELD;

	if (p.x == 0) return true; // unset position
	auto tile = g_game().map.getTile(p);
	if (!tile) return true; // void / no tile
	if (tile->hasFlag(kUnsafeWakeMask)) return true;
	// Reject tiles with custom teleport-style step scripts (adv stone forcefield aid:4253,
	// quest-gated teleports like sorcerer guild Thais aid:5555, schrodingers island
	// aid:15998/15999, etc.). Two registration patterns we care about:
	//   1. Position-based: some quest teleports register the exact xyz
	//   2. ActionId-based: most teleport scripts register an aid and items carry that aid
	// We deliberately do NOT check hasItemId/hasUniqueId — those would catch innocent
	// step handlers (depot floor message tiles, etc.) that bots must legitimately walk on.
	if (g_moveEvents().hasPosition(p)) return true;
	// Check ground item (e.g. magic forcefield aid:4253 is set on the tile's ground)
	if (auto ground = tile->getGround()) {
		int32_t aid = static_cast<int32_t>(ground->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID));
		if (aid > 0 && g_moveEvents().hasActionId(aid)) return true;
	}
	if (auto items = tile->getItemList()) {
		for (const auto& item : *items) {
			int32_t aid = static_cast<int32_t>(item->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID));
			if (aid > 0 && g_moveEvents().hasActionId(aid)) return true;
		}
	}
	// Catch-all for door / lever / use_with item targets that aren't tile-flagged
	// but reject pathfinding via blocking items in their stack.
	// #171: FLAG_IGNOREBLOCKCREATURE -- a creature on the tile makes it OCCUPIED, not unsafe.
	// For a player, queryAdd refuses any tile holding a creature it cannot walk through (every
	// monster), so a Vexclaw standing on a dweller's tile at wake time sent the bot 90 tiles to
	// a temple. Occupancy is the callers' job (isOccupiedOrReserved + the ring spiral).
	auto pl = bot.getPlayer();
	if (pl) {
		if (tile->queryAdd(0, pl, 1, FLAG_PATHFINDING | FLAG_IGNOREBLOCKCREATURE) != RETURNVALUE_NOERROR) return true;
	}
	return false;
}

Position BotEngine::chooseSafePartyFollowPos(BotState& bot, const Position& center,
	std::unordered_set<uint64_t>& reservedThisTick) {
	if (s_partyPosForceUntilMs != 0 && OTSYS_TIME() < s_partyPosForceUntilMs) [[unlikely]] {
		return Position(); // test hook: every candidate fails
	}
	auto occupiedOrReserved = [&](const Position& p) -> bool {
		if (reservedThisTick.count(packPosU64(p))) return true;
		auto tile = g_game().map.getTile(p);
		if (!tile) return false;
		if (auto cs = tile->getCreatures(); cs && !cs->empty()) return true;
		return false;
	};
	auto take = [&](const Position& p) -> Position {
		if (p.x > 0) reservedThisTick.insert(packPosU64(p));
		return p;
	};

	// #32: no member placed into a boss zone / no-logout tile / Dawnport (above level 8) next to a
	// leader standing OUTSIDE it. A leader already inside (a quest or hunt that goes there) exempts
	// the whole placement: the members belong with it.
	PlaceTally guard(this, PlacePath::PARTY);
	const uint8_t guardRules = placementRefusal(&bot, center, PG_AMBIENT) == PlaceWhy::NONE ? PG_AMBIENT : 0;

	// Prefer the leader's exact tile when it is FC-safe and free.
	if (!isUnsafeWakeTile(bot, center) && !occupiedOrReserved(center)) {
		return take(center);
	}
	// Spiral rings 1-3 (same z) for the nearest FC-safe, unoccupied, unreserved tile so a
	// support never lands on the leader's ladder/hole/teleport tile nor stacks on the leader.
	for (int r = 1; r <= 3; ++r) {
		for (int dy = -r; dy <= r; ++dy) {
			for (int dx = -r; dx <= r; ++dx) {
				if (std::max(std::abs(dx), std::abs(dy)) != r) continue; // ring r only
				Position p(static_cast<uint16_t>(center.x + dx),
					static_cast<uint16_t>(center.y + dy), center.z);
				if (isUnsafeWakeTile(bot, p)) continue;
				if (guard.refuses(&bot, p, guardRules)) continue;
				if (occupiedOrReserved(p)) continue;
				return take(p);
			}
		}
	}
	// Rings 1-3 exhausted. Widen to 4-5 before conceding, but WITHOUT the temple/login leg:
	// a follower belongs near its leader, and flinging it to temple is what the party-hunt
	// supports-inert fix was written to stop.
	{
		Position widened = safePlacementTail(bot, center, reservedThisTick,
			/*allowWideRings=*/true, /*allowTempleFallback=*/false, "partyFollow");
		if (widened.x > 0 && !guard.refuses(&bot, widened, guardRules)) {
			s_tpSafeFormationRepairs++;
			return widened;
		}
	}

	// #277: no safe free tile within radius 5. Say so: `center` failed the safety test (or is taken), and
	// returning it put members on stairs, teleports and void tiles. The caller decides.
	return Position();
}

Position BotEngine::choosePartyPlacement(BotState& bot, const Position& leaderPos,
	std::unordered_set<uint64_t>& reserved, const char* site, bool paced) {
	const int64_t now = OTSYS_TIME();
	auto wIt = s_partyPosWait.find(bot.guid);
	if (wIt != s_partyPosWait.end() && now - wIt->second.lastMs > PARTY_POS_EPISODE_GAP_MS) {
		partyPosDone(bot.guid, "walked");
		wIt = s_partyPosWait.end();
	}
	if (paced && wIt != s_partyPosWait.end() && now < wIt->second.nextTryMs) {
		return Position();
	}
	auto done = [&](const Position& p) -> Position {
		reserved.insert(packPosU64(p));
		partyPosDone(bot.guid, "placed");
		return p;
	};
	if (const Position p = chooseSafePartyFollowPos(bot, leaderPos, reserved); p.x > 0) {
		return done(p);
	}
	const bool forced = s_partyPosForceUntilMs != 0 && now < s_partyPosForceUntilMs;
	auto ringPos = [&](int32_t dx, int32_t dy) {
		return Position(static_cast<uint16_t>(static_cast<int32_t>(leaderPos.x) + dx),
			static_cast<uint16_t>(static_cast<int32_t>(leaderPos.y) + dy), leaderPos.z);
	};
	if (!forced) {
		// A safe tile held only by its own party (leader included): mates walk through each other, so
		// sharing it is legal and still next to the leader.
		const auto me = bot.getPlayer();
		const auto leadIt = s_partyLeaderId.find(bot.guid);
		auto mate = [&](const std::shared_ptr<Creature>& c) {
			const auto pl = c ? c->getPlayer() : nullptr;
			if (!pl) return false;
			if (bot.partyLeaderGuid != 0 && pl->getGUID() == bot.partyLeaderGuid) return true;
			if (bot.partyHuntId != 0) {
				auto it = s_botToPartyHunt.find(pl->getGUID());
				if (it != s_botToPartyHunt.end() && it->second == bot.partyHuntId) return true;
			}
			if (leadIt != s_partyLeaderId.end() && pl->getID() == leadIt->second) return true;
			return me && me->getParty() && pl->getParty() == me->getParty();
		};
		for (int32_t r = 0; r <= 5; ++r) {
			for (int32_t dy = -r; dy <= r; ++dy) {
				for (int32_t dx = -r; dx <= r; ++dx) {
					if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
					const Position p = ringPos(dx, dy);
					const auto tile = g_game().map.getTile(p);
					const auto cs = tile ? tile->getCreatures() : nullptr;
					if (!cs || cs->empty() || isUnsafeWakeTile(bot, p)) continue;
					if (!std::all_of(cs->begin(), cs->end(), mate)) continue;
					botlog::debug("[PARTY_POS] stacked bot='{}' site={} leader=({},{},{}) at=({},{},{})",
						bot.name, site, leaderPos.x, leaderPos.y, leaderPos.z, p.x, p.y, p.z);
					return done(p);
				}
			}
		}
		const bool waitedLong = wIt != s_partyPosWait.end() && now - wIt->second.sinceMs >= PARTY_POS_WIDE_AFTER_MS;
		if (!paced || waitedLong) {
			int32_t checks = 0;
			for (int32_t r = 6; r <= 10 && checks < 6; ++r) {
				for (int32_t dy = -r; dy <= r && checks < 6; ++dy) {
					for (int32_t dx = -r; dx <= r && checks < 6; ++dx) {
						if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
						const Position p = ringPos(dx, dy);
						if (reserved.count(packPosU64(p)) || isUnsafeWakeTile(bot, p)) continue;
						const auto tile = g_game().map.getTile(p);
						if (const auto cs = tile->getCreatures(); cs && !cs->empty()) continue;
						checks++;
						if (assemblyPathLen(bot, p, leaderPos) < 0) continue;
						botlog::debug("[PARTY_POS] wide bot='{}' site={} leader=({},{},{}) at=({},{},{})",
							bot.name, site, leaderPos.x, leaderPos.y, leaderPos.z, p.x, p.y, p.z);
						return done(p);
					}
				}
			}
		}
	}
	auto& w = s_partyPosWait[bot.guid];
	if (w.sinceMs == 0) {
		w.sinceMs = now;
	}
	w.lastMs = now;
	w.nextTryMs = now + PARTY_POS_RETRY_MS;
	w.tries++;
	w.site = site;
	if (now >= w.nextLogMs) {
		w.nextLogMs = now + 5000;
		botlog::debug("[PARTY_POS] wait bot='{}' guid={} site={} at=({},{},{}) leader=({},{},{}) waitedMs={} tries={} forced={}",
			bot.name, bot.guid, site, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, leaderPos.x, leaderPos.y,
			leaderPos.z, now - w.sinceMs, w.tries, forced ? 1 : 0);
	}
	return Position();
}

void BotEngine::partyPosDone(uint32_t guid, const char* how) {
	auto it = s_partyPosWait.find(guid);
	if (it == s_partyPosWait.end()) return;
	const int64_t now = OTSYS_TIME();
	// A long gap since the last search = the member was not waiting any more (walked back, left, slept).
	const bool gap = now - it->second.lastMs > PARTY_POS_EPISODE_GAP_MS;
	botlog::debug("[PARTY_POS] resolved guid={} how={} site={} waitedMs={} tries={}", guid, gap ? "walked" : how,
		it->second.site, (gap ? it->second.lastMs : now) - it->second.sinceMs, it->second.tries);
	s_partyPosWait.erase(it);
}

// ============================================================================
// BOT_HUNT_ENTRY_AND_TELEPORT_SAFETY Phase 3/4 — shared safe-placement tail.
//
// Game::internalTeleport calls map.moveCreature directly and never queryDestination, so a
// bot dropped on a TILESTATE_FLOORCHANGE tile just STANDS there while the waypoint follower
// believes it arrived. Every raw BOT_TELEPORT destination therefore has to be vetted.
//
// One helper, three callers with genuinely different reservation scopes, so the set is
// passed by reference rather than assumed:
//   chooseWakePosition        -> the engine member burstReservedTiles_ (whole wake burst)
//   chooseSafePartyFollowPos  -> the caller's per-tick set
//   safeTeleportLanding       -> a per-call temporary
//
// allowTempleFallback is likewise not cosmetic. chooseSafePartyFollowPos deliberately does
// NOT send a follower to temple ("stacking near the leader is preferable"), and routing it
// through a tail that ends in temple -> login would reverse that shipped decision.
// ============================================================================
Position BotEngine::safePlacementTail(BotState& bot, const Position& center,
	std::unordered_set<uint64_t>& reserved, bool allowWideRings, bool allowTempleFallback,
	const char* site) {
	auto occupiedOrReserved = [&](const Position& p) -> bool {
		if (reserved.count(packPosU64(p))) return true;
		auto tile = g_game().map.getTile(p);
		if (!tile) return false;
		if (auto cs = tile->getCreatures(); cs && !cs->empty()) return true;
		return false;
	};
	auto take = [&](const Position& p) -> Position {
		if (p.x > 0) reserved.insert(packPosU64(p));
		return p;
	};
	// Rings 1-3 is the primary spiral and keeps its existing per-wake cost. Rings 4-5 only
	// run on the last-resort path (allowWideRings), which by construction is rare — the
	// project has a documented hard cap on simultaneous awake bots for exactly this reason.
	const int maxRing = allowWideRings ? 5 : 3;
	for (int r = 1; r <= maxRing; ++r) {
		for (int dy = -r; dy <= r; ++dy) {
			for (int dx = -r; dx <= r; ++dx) {
				if (std::max(std::abs(dx), std::abs(dy)) != r) continue; // ring r only
				Position p(static_cast<uint16_t>(static_cast<int32_t>(center.x) + dx),
					static_cast<uint16_t>(static_cast<int32_t>(center.y) + dy), center.z);
				if (isUnsafeWakeTile(bot, p)) continue;
				if (occupiedOrReserved(p)) continue;
				return take(p);
			}
		}
	}
	if (allowTempleFallback) {
		if (auto town = g_game().map.towns.getTown(bot.townId)) {
			Position templePos = town->getTemplePosition();
			if (templePos.x > 0 && !isUnsafeWakeTile(bot, templePos)) {
				if (!occupiedOrReserved(templePos)) return take(templePos);
				for (int r = 1; r <= 3; ++r) {
					for (int dy = -r; dy <= r; ++dy) {
						for (int dx = -r; dx <= r; ++dx) {
							if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
							Position p(static_cast<uint16_t>(static_cast<int32_t>(templePos.x) + dx),
								static_cast<uint16_t>(static_cast<int32_t>(templePos.y) + dy), templePos.z);
							if (isUnsafeWakeTile(bot, p)) continue;
							if (occupiedOrReserved(p)) continue;
							return take(p);
						}
					}
				}
			}
		}
		if (auto pl = bot.getPlayer()) {
			Position loginPos = pl->getLoginPosition();
			if (loginPos.x > 0 && !isUnsafeWakeTile(bot, loginPos) && !occupiedOrReserved(loginPos)) {
				return take(loginPos);
			}
		}
	}
	// Nothing worked. Return an unset position so the caller decides — and make the residual
	// case visible instead of silent.
	s_tpSafeLastResort++;
	// #251: rate-limited per bot. A caller retrying every tick (a deferred rescue's staging search,
	// up to 10 candidate centers per attempt) produced 8,770 of these in 90 s for one bot.
	{
		const int64_t nowMs = OTSYS_TIME();
		auto& th = s_tpSafeWarnThrottle[bot.guid];
		if (nowMs < th.nextMs) {
			th.suppressed++;
		} else {
			const uint32_t folded = th.suppressed;
			th.suppressed = 0;
			th.nextMs = nowMs + TPSAFE_WARN_EVERY_MS;
			botlog::debug("[TPSAFE] {} could not place bot '{}' safely near ({},{},{}) — caller falls back "
				"(+{} more for this bot in the last {}s, rate-limited)",
				site, bot.name, center.x, center.y, center.z, folded, TPSAFE_WARN_EVERY_MS / 1000);
		}
	}
	return Position();
}

// Vet a teleport destination, and if it is unsafe find something better.
//
//  1. destination already safe -> use it
//  2. route rewind: walk backward to the nearest safe plain NODE, rewinding *idx with it
//  3. spiral rings 1-3, then (last resort) 4-5 -> temple -> login
//  4. nothing worked -> return `desired` and warn, so the bot is never left unplaced
Position BotEngine::safeTeleportLanding(BotState& bot, const Position& desired,
	const std::vector<Waypoint>* route, size_t* idx, const char* site) {
	if (!isUnsafeWakeTile(bot, desired) && !isTakenSingleTile(desired, bot.getPlayer())) {
		return desired;
	}

	// --- 2. backward rewind ---------------------------------------------------------
	// Only when the caller supplied a route. Sites that teleport ONTO a TELEPORT waypoint
	// pass nullptr on purpose: a synth bridge exists precisely because the migration tool
	// found the gap unwalkable, so rewinding to the near side would strand the bot or loop
	// it back through the same teleport forever.
	if (route && idx && !route->empty() && *idx > 0 && *idx <= route->size()) {
		auto& budget = s_tpRewindBudget[bot.guid];
		if (budget > 0) {
			constexpr size_t kMaxRewindWps = 12;
			constexpr int32_t kMaxRewindTiles = 30;
			const size_t startIdx = *idx - 1;
			const size_t floorIdx = startIdx >= kMaxRewindWps ? startIdx - kMaxRewindWps + 1 : 0;
			for (size_t i = startIdx + 1; i-- > floorIdx; ) {
				const auto& wpt = (*route)[i];
				if (wpt.type != WaypointType::NODE || wpt.isWalkOnFc) continue;
				int32_t d = std::max(
					std::abs(static_cast<int32_t>(wpt.pos.x) - static_cast<int32_t>(desired.x)),
					std::abs(static_cast<int32_t>(wpt.pos.y) - static_cast<int32_t>(desired.y)));
				if (d > kMaxRewindTiles) break; // monotonically further the more we rewind
				if (isUnsafeWakeTile(bot, wpt.pos)) continue;
				// Refuse to rewind ACROSS an action waypoint. followWaypoints processes every
				// index in order on the way forward and handleActionWaypoint has no
				// already-visited memory, so a span containing one of these would fire it a
				// second time — burning a charge, re-taking a ladder, or re-casting levitate.
				// DOOR is genuinely idempotent (tryOpenDoorAt on an open door is a no-op).
				bool spanSafe = true;
				for (size_t j = i; j < *idx; j++) {
					switch ((*route)[j].type) {
						case WaypointType::USE_WITH:
						case WaypointType::LADDER:
						case WaypointType::ROPE:
						case WaypointType::MACHETE:
						case WaypointType::NPC_INTERACT:
						case WaypointType::TELEPORT:
						case WaypointType::LEVITATE_UP:
						case WaypointType::LEVITATE_DOWN:
							spanSafe = false;
							break;
						default:
							break;
					}
					if (!spanSafe) break;
				}
				if (!spanSafe) break;
				budget--;
				s_tpSafeRewinds++;
				// Index and position are written together — no caller can take one without
				// the other.
				*idx = i;
				castLog(bot, fmt::format("TPSAFE: {} unsafe landing ({},{},{}) — rewound to wp {} ({},{},{})",
					site, desired.x, desired.y, desired.z, i + 1, wpt.pos.x, wpt.pos.y, wpt.pos.z));
				return wpt.pos;
			}
			s_tpSafeRefused++;
		} else {
			s_tpSafeRefused++;
		}
	}

	// --- 3. spiral / temple / login -------------------------------------------------
	std::unordered_set<uint64_t> localReserved;
	Position tail = safePlacementTail(bot, desired, localReserved, /*allowWideRings=*/true,
		/*allowTempleFallback=*/true, site);
	if (tail.x > 0) {
		s_tpSafeRepairs++;
		castLog(bot, fmt::format("TPSAFE: {} unsafe landing ({},{},{}) — placed at ({},{},{})",
			site, desired.x, desired.y, desired.z, tail.x, tail.y, tail.z));
		return tail;
	}

	// --- 4. give up, visibly --------------------------------------------------------
	return desired;
}

Position BotEngine::findReachableDepotLocker(BotState& bot) {
	auto player = bot.getPlayer();
	if (!player) return {};

	struct LockerInfo {
		Position pos;
		int32_t dist;
		bool occupied;
		bool crossZ;
		bool hasFreeNonFcAdj;
	};
	std::vector<LockerInfo> lockers;

	// Cross-z distance penalty: must exceed the maximum Manhattan distance reachable within
	// the ±MAP_MAX_VIEW_PORT_X scan area (= 2*MAP_MAX_VIEW_PORT_X) so ANY same-z locker
	// STRICTLY outranks ANY cross-z locker on the distance axis. Off-floor lockers stay in
	// the list (Darashia-style z7-POI/z8-locker depots must remain reachable) but are only
	// chosen when no same-z locker exists — this stops the cross-z FC up/down churn.
	static constexpr int32_t kCrossZDistPenalty = 2 * MAP_MAX_VIEW_PORT_X + 1;

	// Scan server viewport area (±11 tiles, 23x23) for depot lockers using TILESTATE_DEPOT flag
	// Uses MAP_MAX_VIEW_PORT_X/Y — same range as Creature::canSee() and spectator system
	// Prefer same-z lockers; fall back to z±1 if none found at current z
	std::vector<uint8_t> zLevels = { bot.currentPos.z };
	if (bot.currentPos.z < 15) zLevels.push_back(bot.currentPos.z + 1);
	if (bot.currentPos.z > 0) zLevels.push_back(bot.currentPos.z - 1);

	for (uint8_t scanZ : zLevels) {
		for (int dx = -MAP_MAX_VIEW_PORT_X; dx <= MAP_MAX_VIEW_PORT_X; dx++) {
			for (int dy = -MAP_MAX_VIEW_PORT_Y; dy <= MAP_MAX_VIEW_PORT_Y; dy++) {
				Position checkPos(
					static_cast<uint16_t>(static_cast<int32_t>(bot.currentPos.x) + dx),
					static_cast<uint16_t>(static_cast<int32_t>(bot.currentPos.y) + dy),
					scanZ);

				auto tile = g_game().map.getTile(checkPos);
				if (!tile) continue;

				// Use TILESTATE_DEPOT flag — catches all depot locker types
				if (!tile->hasFlag(TILESTATE_DEPOT)) continue;

				bool occupied = false;
				auto topCreature = tile->getTopCreature();
				if (topCreature && topCreature->getID() != player->getID()) {
					occupied = true;
				}
				const bool crossZ = (scanZ != bot.currentPos.z);
				int32_t d = std::abs(dx) + std::abs(dy);
				// Prefer same-z lockers (strict penalty so same-z always wins on distance)
				if (crossZ) d += kCrossZDistPenalty;
				lockers.push_back({ checkPos, d, occupied, crossZ, false });
			}
		}
		// Always scan all z-levels — z+20 distance penalty already prefers same-z.
		// This ensures lockers on other floors are found when same-z ones are blacklisted.
	}

	if (lockers.empty()) {
		castLog(bot, fmt::format("DEPOT: No lockers found in 23x23 area at z={} (checked ±1 z)", bot.currentPos.z));
		return {};
	}

	// Filter out blacklisted lockers (ones the bot previously failed to reach)
	auto blIt = s_depotBlacklist.find(bot.guid);
	if (blIt != s_depotBlacklist.end() && !blIt->second.empty()) {
		auto& bl = blIt->second;
		lockers.erase(std::remove_if(lockers.begin(), lockers.end(),
			[&bl](const LockerInfo& l) {
				for (const auto& p : bl) {
					if (p.x == l.pos.x && p.y == l.pos.y && p.z == l.pos.z) return true;
				}
				return false;
			}), lockers.end());
		if (lockers.empty()) {
			castLog(bot, fmt::format("DEPOT: All lockers blacklisted ({} tried), none available",
				bl.size()));
			return {};
		}
	}

	static const std::vector<std::pair<int, int>> adjacentOffsets = {
		{0, -1}, {0, 1}, {-1, 0}, {1, 0}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}
	};

	// Compute, per locker, whether it has a "clean" approach tile: an adjacent tile with
	// ground, no BLOCKSOLID, no creature, AND no FLOORCHANGE. The FLOORCHANGE exclusion is
	// the fix for "circles the stairs as if it had no STAND waypoint" — goTo(locker,1) uses
	// A* which rejects FLOORCHANGE tiles, so a locker whose only free neighbour is a stair
	// tile can never be settled adjacent. Such lockers are DEMOTED, not excluded (a depot
	// with only a stair-flanked locker still hands one back via the sort fallthrough).
	for (auto& locker : lockers) {
		for (const auto& [ox, oy] : adjacentOffsets) {
			Position adjPos(
				static_cast<uint16_t>(static_cast<int32_t>(locker.pos.x) + ox),
				static_cast<uint16_t>(static_cast<int32_t>(locker.pos.y) + oy),
				locker.pos.z);
			auto adjTile = g_game().map.getTile(adjPos);
			if (!adjTile || !adjTile->getGround()) continue;
			if (adjTile->hasFlag(TILESTATE_BLOCKSOLID)) continue;
			if (adjTile->hasFlag(TILESTATE_FLOORCHANGE)) continue; // A* won't path onto a stair tile
			if (adjTile->getTopCreature()) continue;
			locker.hasFreeNonFcAdj = true;
			break;
		}
	}

	// Score: clean non-FC reachable adjacency first (kills the stair-circling), then
	// unoccupied, then closest (cross-z already penalised into dist → same-z preferred,
	// killing the up/down churn). Demotions, not exclusions — a locker is always returned.
	std::sort(lockers.begin(), lockers.end(), [](const LockerInfo& a, const LockerInfo& b) {
		if (a.hasFreeNonFcAdj != b.hasFreeNonFcAdj) return a.hasFreeNonFcAdj; // clean adj first
		if (a.occupied != b.occupied) return !a.occupied;                    // unoccupied first
		return a.dist < b.dist;                                              // then closest
	});

	const auto& best = lockers.front();
	castLog(bot, fmt::format("DEPOT: Selected locker ({},{},{}) of {} — freeNonFcAdj={} crossZ={} dist={}",
		best.pos.x, best.pos.y, best.pos.z, lockers.size(),
		best.hasFreeNonFcAdj ? "Y" : "N", best.crossZ ? "Y" : "N", best.dist));
	return best.pos;
}


// BOT_SHRINE_IDLE: find the nearest reward shrine and imbuing shrine around `from`.
//
// This is findReachableDepotLocker with one predicate swapped, and the structure is copied rather
// than generalised on purpose — the two differ in three small ways that a shared helper would have
// to carry as flags anyway (item-list predicate vs TILESTATE, cardinal-only vs any adjacency, and
// a wider radius with a rescaled cross-z penalty), and the locker version is load-bearing enough
// that refactoring it underneath a new caller is the riskier edit.
//
// What is inherited, and why each matters here too:
//   * z-1..z+1 with SHRINE_CROSS_Z_PENALTY folded into the distance, so ANY same-z candidate
//     strictly outranks ANY cross-z one. Shrines live inside depot and temple buildings, which
//     routinely span a floor — a measured 10 of 17 towns have their nearest shrine off the town's
//     walk z — so the band is required, and the penalty is what stops the up/down FC churn.
//   * "free non-FC adjacency": the stand tile must not be a floor-change tile, because A* refuses
//     to path onto one and the bot would circle the stairs forever. Same fix, same reason.
//   * demote, don't exclude — a shrine with only an awkward stand tile still gets returned.
//
// Cardinal-only adjacency is the one deliberate divergence: a locker is OPENED, which works from a
// diagonal, but a shrine is FACED, and internalCreatureTurn is 4-directional. A diagonal stand
// tile cannot look at the shrine, which is the entire point of the feature.
//
// Cost is ~31x31x3 getTile calls per anchor. getTile materializes from the BasicTile cache, so
// this is NOT something to call per bot per tick — callers go through shrineMemoForTown, which
// runs it at most once per town for the life of the engine.
bool BotEngine::findNearbyShrines(const Position& from, int32_t radius, ShrineScanResult& out) const {
	struct Cand {
		Position shrine;
		Position stand;
		int32_t  dist = 0;
		bool     hasStand = false;
		bool     occupied = false;
		uint32_t houseId = 0;   // 0 = not on a house tile
	};
	// [0] reward, [1] imbuing — index is kind-1 throughout.
	std::vector<Cand> cands[2];
	bool any = false;

	auto shrineKindAt = [](const std::shared_ptr<Tile>& tile) -> uint8_t {
		const auto* items = tile->getItemList();
		if (!items) return 0;
		for (const auto& item : *items) {
			const uint16_t id = item->getID();
			for (const uint16_t r : kRewardShrineIds) {
				if (id == r) return SHRINE_KIND_REWARD;
			}
			for (const uint16_t i : kImbuingShrineIds) {
				if (id == i) return SHRINE_KIND_IMBUING;
			}
		}
		return 0;
	};

	// Cardinals only, and in a fixed order so the pick is deterministic for a given map.
	static const std::pair<int32_t, int32_t> kCardinals[4] = { {0, -1}, {0, 1}, {-1, 0}, {1, 0} };

	std::vector<uint8_t> zLevels = { from.z };
	if (from.z < MAP_MAX_LAYERS - 1) zLevels.push_back(static_cast<uint8_t>(from.z + 1));
	if (from.z > 0) zLevels.push_back(static_cast<uint8_t>(from.z - 1));

	for (uint8_t scanZ : zLevels) {
		for (int32_t dx = -radius; dx <= radius; dx++) {
			for (int32_t dy = -radius; dy <= radius; dy++) {
				Position checkPos(
					static_cast<uint16_t>(static_cast<int32_t>(from.x) + dx),
					static_cast<uint16_t>(static_cast<int32_t>(from.y) + dy),
					scanZ);
				auto tile = g_game().map.getTile(checkPos);
				if (!tile) continue;
				const uint8_t kind = shrineKindAt(tile);
				if (kind == 0) continue;
				// House hits are TAGGED, not dropped. A shrine inside a house still cannot be a
				// shrine-POI destination — that walk owns none of the door handling, tile claim,
				// botHouseMaxOccupants or, the one that actually strands a bot,
				// s_houseExitPlanner, which only endHouseVisit grants — but the CALLER needs to
				// know one is there. The forced command uses that to delegate into a house visit
				// instead of silently walking 22 tiles past a shrine 2 tiles away, which is
				// exactly what it did when this was a filter.
				const auto& house = tile->getHouse();
				const uint32_t hid = house ? house->getId() : 0;

				Cand c;
				c.houseId = hid;
				c.shrine = checkPos;
				c.dist = std::abs(dx) + std::abs(dy);
				if (scanZ != from.z) c.dist += SHRINE_CROSS_Z_PENALTY;

				for (const auto& [ox, oy] : kCardinals) {
					Position adjPos(
						static_cast<uint16_t>(static_cast<int32_t>(checkPos.x) + ox),
						static_cast<uint16_t>(static_cast<int32_t>(checkPos.y) + oy),
						checkPos.z);
					auto adjTile = g_game().map.getTile(adjPos);
					if (!adjTile || !adjTile->getGround()) continue;
					if (adjTile->hasFlag(TILESTATE_BLOCKSOLID)) continue;
					// NOT BLOCKPATH. An earlier version rejected it, reasoning that A* refuses such
					// tiles -- wrong, and measurably so. TILESTATE_BLOCKPATH is the protobuf `avoid`
					// flag (a routing preference), and `/cavebot route` proves our own pathfinder
					// walks ONTO a comfy chair and a side table and crosses other furniture on the
					// way. Rejecting them reported a shrine ringed by chairs as "boxed in" when a
					// bot could have reached it perfectly well.
					if (adjTile->hasFlag(TILESTATE_FLOORCHANGE)) continue; // A* won't path onto a stair
					if (adjTile->hasFlag(TILESTATE_TELEPORT)) continue;
					c.stand = adjPos;
					c.hasStand = true;
					// An occupied stand tile is a DEMOTION, not a rejection: the occupant may well
					// have moved on by the time this bot arrives, and rejecting here would make a
					// one-approach shrine permanently invisible the moment anyone stood on it.
					c.occupied = adjTile->getTopCreature() != nullptr;
					if (!c.occupied) break; // prefer a free cardinal; keep looking if this one is taken
				}
				if (!c.hasStand) {
					// A HOUSE shrine is NOT judged here. This function's stand test is cardinal-only
					// and knows nothing about house membership, while the house path resolves stands
					// with houseStandsAround/houseTileStandable — all eight sides, live, the same
					// predicates the dummy and locker modes use, and it accepts a diagonal. Rejecting
					// a house shrine on this weaker test meant the house code never got asked, so a
					// shrine it could actually have reached was reported "boxed in". Tag it and let
					// the owner of that question answer it.
					if (hid != 0) {
						if (!out.houseFound[kind - 1]) {
							out.houseSpot[kind - 1].shrine = checkPos;
							out.houseSpot[kind - 1].stand = checkPos; // resolved by the house path
							out.houseId[kind - 1] = hid;
							out.houseFound[kind - 1] = true;
							any = true;
						}
						continue;
					}
					// Non-house shrine with no usable side: genuinely unreachable, and worth saying
					// so rather than walking silently past it.
					if (!out.blockedFound[kind - 1]) {
						out.blockedPos[kind - 1] = checkPos;
						out.blockedFound[kind - 1] = true;
					}
					continue;
				}
				cands[kind - 1].push_back(c);
			}
		}
	}

	auto rank = [](std::vector<Cand>& v) {
		std::sort(v.begin(), v.end(), [](const Cand& a, const Cand& b) {
			if (a.occupied != b.occupied) return !a.occupied; // unoccupied first
			return a.dist < b.dist;                           // then closest (cross-z penalised)
		});
	};
	for (int32_t k = 0; k < 2; k++) {
		// Partition rather than filter. Both halves are ranked by the same penalised distance, so
		// a caller that wants "nearest of either" can compare them directly.
		std::vector<Cand> plain, inHouse;
		for (const auto& c : cands[k]) {
			(c.houseId != 0 ? inHouse : plain).push_back(c);
		}
		if (!plain.empty()) {
			rank(plain);
			out.spot[k].shrine = plain.front().shrine;
			out.spot[k].stand = plain.front().stand;
			out.found[k] = true;
			any = true;
		}
		if (!inHouse.empty()) {
			rank(inHouse);
			out.houseSpot[k].shrine = inHouse.front().shrine;
			out.houseSpot[k].stand = inHouse.front().stand;
			out.houseId[k] = inHouse.front().houseId;
			out.houseFound[k] = true;
			any = true;
		}
	}
	return any;
}

// ============================================================================
// #401: NPC rides inside hunt legs (`npc_travel` rows; see botIsNpcTravel in bot_engine_impl.hpp)
// ============================================================================

namespace {
	int32_t npcRideCheb(const Position& a, const Position& b) {
		return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)),
			std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
	}
	// The town travel's npcMoved test (bot_travel.cpp [TRAVEL_TALK]): another floor or more than 10 tiles.
	bool npcRideMoved(const Position& dock, const Position& now) {
		return dock.z != now.z || npcRideCheb(dock, now) > 10;
	}
	bool npcRideNameMatches(const std::string& npcName, const std::string& want) {
		// Prefix, case-insensitive: "Captain Haba" also names an NPC registered as "Captain Haba (Open Sea)".
		if (want.empty() || npcName.size() < want.size()) {
			return false;
		}
		for (size_t i = 0; i < want.size(); ++i) {
			if (std::tolower(static_cast<unsigned char>(npcName[i])) != std::tolower(static_cast<unsigned char>(want[i]))) {
				return false;
			}
		}
		return true;
	}
}

BotEngine::NpcRideStep BotEngine::stepNpcRide(BotState& bot, const std::shared_ptr<Player>& player, const Waypoint& row,
	size_t idx, size_t n, const std::string& logPrefix) {
	NpcTravelSpec spec;
	if (!botParseNpcTravel(row.extraData, spec)) {
		// The loader refuses a malformed row, so this is a row built at runtime. No target: walk on.
		finishNpcRide(bot, player, row, idx, n, logPrefix, "bad_row", false);
		return NpcRideStep::DONE;
	}
	const int64_t now = OTSYS_TIME();
	const uint64_t key = packPosU64(row.pos);
	auto& r = s_npcRide[bot.guid];
	if (r.key != key || (r.step > 0 && now - r.lastMs > NPC_RIDE_STALE_MS)) {
		r = NpcRide {}; // another ride, or a talk a fight or a wake interrupted: start over from "hi"
		r.key = key;
	}
	const Position at = player->getPosition();
	if (r.step >= 3 && npcRideMoved(r.dock, at)) {
		finishNpcRide(bot, player, row, idx, n, logPrefix, nullptr, false); // the NPC's travel moved it
		return NpcRideStep::DONE;
	}
	auto hold = [&](int64_t until) {
		auto& pauseUntil = s_actionWpPauseUntil[bot.guid];
		pauseUntil = std::max(pauseUntil, until);
	};
	if (now < r.nextMs) {
		hold(r.nextMs);
		return NpcRideStep::PENDING;
	}
	switch (r.step) {
		case 0: {
			r.dock = at;
			r.startMs = now;
			r.npcSeen = false;
			for (const auto& cr : Spectators().find<Npc>(at, false, 4, 4, 4, 4)) {
				if (cr && cr->getPosition().z == at.z && npcRideNameMatches(cr->getName(), spec.npc)) {
					r.npcSeen = true;
					break;
				}
			}
			botMoveFaceNpc(bot, player); // #198
			botSayLocal(player, "hi");
			r.step = 1;
			r.nextMs = now + uniform_random(3, 10) * 1000LL; // bot_travel.cpp at_boat: the greeting's read
			castLog(bot, fmt::format("{}: NPC ride wp {}/{}: said 'hi' to {} ({}), waiting {}s", logPrefix, idx + 1, n,
				spec.npc, r.npcSeen ? "here" : "NOT within 4 tiles", (r.nextMs - now) / 1000));
			break;
		}
		case 1: {
			std::string dest = spec.say;
			std::transform(dest.begin(), dest.end(), dest.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			botMoveFaceNpc(bot, player);
			botSayToNpc(player, dest); // NPC channel (botSayToNpc)
			r.step = 2;
			r.nextMs = now + uniform_random(2, 4) * 1000LL;
			castLog(bot, fmt::format("{}: NPC ride wp {}/{}: told {} '{}'", logPrefix, idx + 1, n, spec.npc, dest));
			break;
		}
		case 2: {
			botSayToNpc(player, "yes"); // NPC channel (botSayToNpc)
			r.step = 3;
			r.lastMs = now;
			// The NPC's travel (StdModule.travel, or a captain's own teleportTo) runs inside the say.
			if (npcRideMoved(r.dock, player->getPosition())) {
				finishNpcRide(bot, player, row, idx, n, logPrefix, nullptr, false);
				return NpcRideStep::DONE;
			}
			r.nextMs = now + uniform_random(1, 2) * 1000LL;
			castLog(bot, fmt::format("{}: NPC ride wp {}/{}: said 'yes' to {}", logPrefix, idx + 1, n, spec.npc));
			break;
		}
		default: {
			// The wait after "yes" is over and the bot is still at the dock: the NPC did not take it (the fare,
			// a PZ lock, a quest gate no storage grant covers) or is not there. Board it, as town travel does.
			const char* why = !r.npcSeen ? "npc_absent" : (player->isPzLocked() ? "pz_locked" : "no_move");
			finishNpcRide(bot, player, row, idx, n, logPrefix, why, true);
			return NpcRideStep::DONE;
		}
	}
	r.lastMs = now;
	hold(r.nextMs);
	return NpcRideStep::PENDING;
}

void BotEngine::finishNpcRide(BotState& bot, const std::shared_ptr<Player>& player, const Waypoint& row, size_t idx,
	size_t n, const std::string& logPrefix, const char* why, bool board) {
	NpcTravelSpec spec;
	const bool parsed = botParseNpcTravel(row.extraData, spec);
	const int64_t now = OTSYS_TIME();
	const uint64_t key = packPosU64(row.pos);
	int64_t startMs = now;
	bool npcSeen = false;
	if (const auto it = s_npcRide.find(bot.guid); it != s_npcRide.end() && it->second.key == key) {
		startMs = it->second.startMs > 0 ? it->second.startMs : now;
		npcSeen = it->second.npcSeen;
	}
	bool boarded = false;
	if (why != nullptr && board && parsed) {
		// The town travel's board (bot_travel.cpp at_boat): a safe landing at the destination, with the NPC
		// travel effect at both ends when it moves the bot out of sight (#275).
		const Position from = player->getPosition();
		const Position landing = safeTeleportLanding(bot, spec.to, nullptr, nullptr, "npcRide");
		const bool moves = from.z != landing.z || npcRideCheb(from, landing) > 10;
		if (s_inViewGuardOn && moves) {
			g_game().addMagicEffect(from, CONST_ME_TELEPORT);
		}
		BOT_TELEPORT(player, landing, true);
		if (s_inViewGuardOn && moves) {
			g_game().addMagicEffect(landing, CONST_ME_TELEPORT);
			s_inView60s.boardFx++;
		}
		boarded = player->getPosition() == landing;
	}
	if (!player->listWalkDir.empty()) {
		player->listWalkDir.clear();
		player->stopEventWalk();
	}
	// The jump is the route's own: keep processBot's teleport detector out of it (as the TELEPORT row does).
	const Position at = player->getPosition();
	bot.currentPos = at;
	bot.lastPos = at;
	// The talk is part of the passage, not of the walk: it does not count against the leg's budget.
	if (now > startMs) {
		if (bot.huntPhase == HuntPhase::TRAVEL_TO) {
			if (auto t = s_huntTravelStart.find(bot.guid); t != s_huntTravelStart.end()) {
				t->second = std::min(now, t->second + (now - startMs));
			}
		} else if (bot.huntPhase == HuntPhase::LEAVING) {
			if (auto t = s_leavingPhaseStart.find(bot.guid); t != s_leavingPhaseStart.end()) {
				t->second = std::min(now, t->second + (now - startMs));
			}
		}
	}
	(why == nullptr ? npcRideOk_ : npcRideFail_)++;
	const uint64_t gold = player->getMoney() + player->getBankBalance();
	const std::string outcome = why == nullptr
		? std::string("ok")
		: fmt::format("fail why={} then={}", why, boarded ? "board" : (board && parsed ? "board_failed" : "none"));
	botlog::debug("[HUNT_NPC_TRAVEL] bot='{}' hunt={} leg={} wp={}/{} npc='{}' dest='{}' -> {} secs={} at=({},{},{}) "
		"npc_seen={} gold={} pz={} total ok={} fail={}",
		bot.name, bot.huntScriptId, logPrefix, idx + 1, n, parsed ? spec.npc : std::string("?"), parsed ? spec.say : std::string("?"),
		outcome, (now - startMs) / 1000, at.x, at.y, at.z, npcSeen ? 1 : 0, gold, player->isPzLocked() ? 1 : 0, npcRideOk_, npcRideFail_);
	castLog(bot, fmt::format("{}: NPC ride wp {}/{} -> {} at ({},{},{})", logPrefix, idx + 1, n, outcome, at.x, at.y, at.z));
	s_npcRide.erase(bot.guid);
	s_npcRideDone[bot.guid] = { key, now };
}

void BotEngine::resumeAfterNpcRide(BotState& bot, const std::vector<Waypoint>& waypoints, size_t& waypointIdx,
	const std::string& logPrefix) {
	if (waypointIdx >= waypoints.size()) {
		return;
	}
	const Position at = bot.currentPos;
	if (waypoints[waypointIdx].pos.z == at.z) {
		return; // the ordinary case: the next row is on the landing floor
	}
	// The landing floor can depend on the bot (Farmine's steamship lands on the stage the quest reached).
	const ZStepPtr field = zWalkStepsFrom(at);
	const size_t from = waypointIdx;
	const size_t limit = std::min(waypoints.size(), waypointIdx + NPC_RIDE_RESUME_ROWS);
	for (size_t i = waypointIdx + 1; field && i < limit; ++i) {
		const Waypoint& w = waypoints[i];
		if (w.type == WaypointType::TELEPORT || botIsNpcTravel(w)) {
			break;
		}
		if (w.pos.z != at.z || field->stepsTo(w.pos) < 0) {
			continue;
		}
		waypointIdx = i;
		s_routeWpTimer.erase(bot.guid);
		botlog::debug("[HUNT_NPC_TRAVEL] bot='{}' hunt={} leg={} resume wp {}/{} -> {}/{} ({},{},{}): landed on z{}, wp {} is on z{}",
			bot.name, bot.huntScriptId, logPrefix, from + 1, waypoints.size(), i + 1, waypoints.size(), w.pos.x, w.pos.y, w.pos.z,
			at.z, from + 1, waypoints[from].pos.z);
		return;
	}
	botlog::debug("[HUNT_NPC_TRAVEL] bot='{}' hunt={} leg={} resume none: landed at ({},{},{}), wp {}/{} is on z{} and no row "
		"on this floor within {} is walkable (the off-floor follower takes it)",
		bot.name, bot.huntScriptId, logPrefix, at.x, at.y, at.z, from + 1, waypoints.size(), waypoints[from].pos.z, NPC_RIDE_RESUME_ROWS);
}
