/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019-2024 OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

// #275 in-view guard: in normal operation no bot materialises on, or vanishes from, the screen of a
// real player or cast viewer. The rule set and the switch are documented at s_inViewGuardOn
// (bot_engine_impl.hpp); this TU holds the helpers. The call sites are wakeBot / hibernateBot /
// deactivateBot / the population scheduler (bot_engine.cpp), doIdle (bot_tick.cpp, walk-in arrival),
// the boat board (bot_travel.cpp) and refreshAnchorsIfStale (anchor freshness).
//
// Virtual twin: none needed, and that is deliberate. The guard acts only at the two transitions
// between the live and the virtual world (wake, hibernate). A bot that hibernates in the middle of
// a walk-in drops it (s_inViewWalkIn is erased in hibernateBot) and its virtual twin carries on from
// where it stands like any IDLE bot without a target.

#include "creatures/players/bot/bot_engine_impl.hpp"

BotEngine::InViewHit BotEngine::inViewOf(const Position& p, int margin) const {
	InViewHit hit;
	for (size_t i = 0; i < currentAnchorPts_.size(); ++i) {
		const Position& a = currentAnchorPts_[i];
		if (!botVisibleFrom(a, p, margin)) continue;
		const bool fresh = i < s_inViewAnchorFresh.size() && s_inViewAnchorFresh[i] != 0;
		if (!hit.any) hit.who = a;
		hit.any = true;
		if (!fresh) {
			if (!hit.stale) hit.who = a; // prefer naming the anchor the guard is about
			hit.stale = true;
		}
	}
	return hit;
}

void BotEngine::inViewTrackAnchors(const std::vector<std::pair<uint32_t, Position>>& anchors) {
	const int64_t now = OTSYS_TIME();
	std::unordered_map<uint32_t, InViewAnchorTrack> next;
	next.reserve(anchors.size());
	s_inViewAnchorFresh.assign(anchors.size(), 0);
	for (size_t i = 0; i < anchors.size(); ++i) {
		const auto& [id, pos] = anchors[i];
		if (id == 0) continue; // the roam debug anchor: never fresh
		InViewAnchorTrack t;
		if (auto it = s_inViewAnchorTrack.find(id); it != s_inViewAnchorTrack.end()) {
			t = it->second;
			// Walking moves a fast character ~1.5 tiles per 100 ms; anything beyond what it could
			// have walked since the last refresh is a teleport, a floor change or a death.
			const int64_t elapsed = std::max<int64_t>(0, now - t.seenAtMs);
			const int32_t walkable = INVIEW_FRESH_JUMP_TILES + static_cast<int32_t>(elapsed / 66);
			const int32_t moved = std::max(std::abs(static_cast<int32_t>(pos.x) - static_cast<int32_t>(t.lastPos.x)),
				std::abs(static_cast<int32_t>(pos.y) - static_cast<int32_t>(t.lastPos.y)));
			if (pos.z != t.lastPos.z || moved > walkable) {
				t.freshUntilMs = now + INVIEW_FRESH_MS;
			}
		} else {
			t.freshUntilMs = now + INVIEW_FRESH_MS; // logged in / camera started / engine (re)loaded
		}
		t.lastPos = pos;
		t.seenAtMs = now;
		if (t.freshUntilMs > now) s_inViewAnchorFresh[i] = 1;
		next[id] = t;
	}
	s_inViewAnchorTrack = std::move(next); // anchors that left are forgotten: back = fresh again
}

BotEngine::InViewPlan BotEngine::planInViewWalkIn(BotState& bot, const Position& vpos, bool cascade) {
	InViewPlan plan;
	// Nearest upstream NODE that is safe and off every anchor's screen, within INVIEW_REWIND_TILES.
	// NODE-only for the reason chooseWakePosition's walkBack gives: placement fires no onStepIn.
	auto nodeBack = [&](const std::vector<Waypoint>& wps, size_t idx, bool sameZ) -> std::pair<Position, size_t> {
		if (wps.empty()) return { Position(), 0 };
		const ssize_t start = static_cast<ssize_t>(std::min(idx, wps.size())) - 1;
		for (ssize_t i = start; i >= 0; --i) {
			if (wps[i].type != WaypointType::NODE) continue;
			const Position& wp = wps[i].pos;
			const int32_t cheb = std::max(std::abs(static_cast<int32_t>(wp.x) - static_cast<int32_t>(vpos.x)),
				std::abs(static_cast<int32_t>(wp.y) - static_cast<int32_t>(vpos.y)));
			if (cheb > INVIEW_REWIND_TILES) break;
			if (sameZ && wp.z != vpos.z) continue;
			if (isUnsafeWakeTile(bot, wp)) continue;
			if (wouldBeSeenByAnchor(wp, WAKE_VISIBLE_MARGIN + 1)) continue;
			return { wp, static_cast<size_t>(i) };
		}
		return { Position(), 0 };
	};
	auto take = [&](std::pair<Position, size_t> r, const char* kind, uint8_t rewind) {
		if (r.first.x == 0) return false;
		plan.at = r.first;
		plan.kind = kind;
		plan.rewind = rewind;
		plan.idx = r.second;
		return true;
	};

	// 1. Route walk-in.
	if (bot.state == BotAIState::HUNTING) {
		const HuntScript* script = nullptr;
		for (const auto& s : huntScripts_) {
			if (s.id == bot.huntScriptId) { script = &s; break; }
		}
		if (script) {
			switch (bot.huntPhase) {
				case HuntPhase::PATROLLING: {
					const size_t idx = (bot.huntWaypointIdx == 0 && !script->patrolWaypoints.empty())
						? script->patrolWaypoints.size() : bot.huntWaypointIdx;
					if (take(nodeBack(script->patrolWaypoints, idx, false), "route-hunt", 1)) return plan;
					break;
				}
				case HuntPhase::LEAVING: {
					const auto& wps = (bot.isRecoveryRoute && !bot.recoveryWaypoints.empty())
						? bot.recoveryWaypoints : script->travelFromWaypoints;
					if (take(nodeBack(wps, bot.huntWaypointIdx, false), "route-hunt", 1)) return plan;
					break;
				}
				case HuntPhase::TRAVEL_TO:
					// The virtual twin sets currentPos = travelToWaypoints[huntWaypointIdx].
					if (take(nodeBack(script->travelToWaypoints, bot.huntWaypointIdx + 1, false), "route-hunt", 1)) return plan;
					break;
				default:
					break;
			}
		}
	}
	if (bot.advStoneActive) {
		if (take(nodeBack(adventurerStoneRoute_, bot.advStoneRouteIdx, false), "route-adv", 2)) return plan;
	}
	// A hibernated bot walking a city route keeps it in the virtual sim (virtualTickCityRoute sets
	// currentPos = cityRouteWps[cityRouteIdx]). The wake clears the route and the live AI re-plans
	// from where it stands (#229), so the rewound node only has to be on the same floor.
	if (bot.followingCityRoute && !bot.cityRouteWps.empty()) {
		if (take(nodeBack(bot.cityRouteWps, bot.cityRouteIdx + 1, true), "route-city", 3)) return plan;
	}

	// 2. Staged walk-in. Only where the live AI picks up cleanly from a tile next to where the bot
	// was: IDLE, plain DWELLING, and hunt phases that follow their waypoints by index. Anything
	// with its own sub-state machine (travel, prepare/resupply, house/shrine/fishing/spar/bed,
	// party assembly, gang staging) is held instead.
	const uint32_t guid = bot.guid;
	const bool busy = isHouseVisiting(guid) || isShrineVisiting(guid) || isFishing(guid) || isSparring(guid)
		|| bedSleepers_.count(guid) > 0 || s_rvMember.count(guid) > 0 || s_gangByGuid.count(guid) > 0;
	bool allowStage = cascade;
	if (!allowStage && !busy) {
		if (bot.state == BotAIState::IDLE) {
			allowStage = !bot.advStoneActive;
		} else if (bot.state == BotAIState::DWELLING) {
			allowStage = !bot.advStoneActive;
		} else if (bot.state == BotAIState::HUNTING) {
			allowStage = bot.huntPhase == HuntPhase::PATROLLING || bot.huntPhase == HuntPhase::LEAVING
				|| bot.huntPhase == HuntPhase::TRAVEL_TO;
		}
	}
	if (allowStage) {
		s_inView60s.stageSearches++;
		const Position st = findInViewStagingTile(bot, vpos, INVIEW_STAGE_RADIUS, INVIEW_STAGE_BUDGET, WAKE_VISIBLE_MARGIN + 1);
		if (st.x != 0) {
			plan.at = st;
			plan.kind = "stage";
			return plan;
		}
		s_inView60s.stageFails++;
	}
	return plan;
}

void BotEngine::beginInViewWalkIn(BotState& bot, InViewWalkIn pre) {
	pre.sinceMs = OTSYS_TIME();
	// doIdle's depot-locker wait and depot dwell walk run ahead of the walk-in and would hold the bot
	// on its staging tile; the locker wait is resumed on arrival instead.
	s_depotLockerRerollTime.erase(bot.guid);
	s_depotDwellWalkTarget.erase(bot.guid);
	s_depotDwellWalkFails.erase(bot.guid);
	bot.state = BotAIState::IDLE;
	bot.dwellUntil = 0;
	bot.currentPOI = nullptr;
	bot.pendingNavDest.clear();
	bot.walkTarget = pre.target;
	bot.hasWalkTarget = true;
	bot.pathFailCount = 0;
	// The scoped planner: doors, floor hops and its stall detector, and the generic "arrived at
	// goto target" handling that tryInViewWalkInArrival runs ahead of.
	s_plannerWalk[bot.guid] = pre.target;
	s_inViewWalkIn[bot.guid] = std::move(pre);
}

bool BotEngine::tryInViewWalkInArrival(BotState& bot) {
	auto it = s_inViewWalkIn.find(bot.guid);
	if (it == s_inViewWalkIn.end()) return false;
	InViewWalkIn& w = it->second;
	const int64_t now = OTSYS_TIME();
	// Overridden (combat, a command, a new activity) or abandoned: the walk-in is simply over.
	if (!bot.hasWalkTarget || bot.walkTarget != w.target || now - w.sinceMs > 180000) {
		s_inViewWalkIn.erase(it);
		return false;
	}
	if (bot.currentPos.z != w.target.z || !isAtPosition(bot.currentPos, w.target, POI_ARRIVAL_DIST)) {
		return false;
	}
	clearPlannerWalk(bot.guid);
	bot.hasWalkTarget = false;
	bot.pathFailCount = 0;
	s_walkTargetTimer.erase(bot.guid);
	const char* how = "idle";
	if (w.lockerUntil > 0) {
		s_depotLockerRerollTime[bot.guid] = std::max<int64_t>(w.lockerUntil, now + 5000);
		how = "locker";
	}
	if (w.wasDwelling) {
		bot.state = BotAIState::DWELLING;
		bot.dwellUntil = std::max<int64_t>(w.dwellUntil, now + uniform_random(10, 30) * 1000LL);
		how = "dwell";
	} else if (w.hadWalk && w.walkTarget.x != 0) {
		bot.walkTarget = w.walkTarget;
		bot.hasWalkTarget = true;
		bot.currentPOI = w.poi;
		bot.pendingNavDest = w.pendingNavDest;
		how = "carry-on";
	}
	castLog(bot, fmt::format("INVIEW: walked in to ({},{},{}) after {}s, resuming {}", w.target.x, w.target.y,
		w.target.z, (now - w.sinceMs) / 1000, how));
	s_inViewWalkIn.erase(it);
	return true;
}

bool BotEngine::inViewRefusesHibernate(BotState& bot, const char* path) {
	if (!s_inViewGuardOn) return false;
	const auto pl = bot.getPlayer();
	if (!pl || pl->isRemoved()) return false;
	refreshAnchorsIfStale(100);
	if (currentAnchorPts_.empty()) return false;
	const int64_t now = OTSYS_TIME();
	static std::unordered_map<uint32_t, int64_t> s_logNext;
	auto logRefusal = [&](const char* why, const Position& at, const std::string& who) {
		int64_t& next = s_logNext[bot.guid];
		if (now < next) return;
		next = now + 60000;
		const InViewHit hit = inViewOf(at, WAKE_VISIBLE_MARGIN);
		g_logger().info("[INVIEW] hibernate refused path={} why={} bot='{}'{} at=({},{},{}) anchor=({},{},{})", path, why,
			bot.name, who, at.x, at.y, at.z, hit.who.x, hit.who.y, hit.who.z);
	};
	const Position at = pl->getPosition();
	if (wouldBeSeenByAnchor(at, WAKE_VISIBLE_MARGIN)) {
		s_inView60s.hibRefused++;
		logRefusal("on_screen", at, "");
		return true;
	}
	// A party leader's cascade hibernates its members wherever they stand: a support that drifted
	// towards a player would vanish in front of them. Keep the whole party awake instead.
	if (bot.isPartyHuntLeader && bot.partyHuntId > 0) {
		if (auto mit = s_partyHuntMembers.find(bot.partyHuntId); mit != s_partyHuntMembers.end()) {
			for (uint32_t m : mit->second) {
				if (m == bot.guid) continue;
				auto idx = guidToIndex_.find(m);
				if (idx == guidToIndex_.end() || bots_[idx->second].hibernated) continue;
				const auto mp = bots_[idx->second].getPlayer();
				if (!mp || mp->isRemoved()) continue;
				if (wouldBeSeenByAnchor(mp->getPosition(), WAKE_VISIBLE_MARGIN)) {
					s_inView60s.cascadeRefused++;
					logRefusal("member_on_screen", mp->getPosition(), fmt::format(" member='{}'", bots_[idx->second].name));
					return true;
				}
			}
		}
	}
	return false;
}

std::string BotEngine::inViewReport(const InViewStats& s, const char* window) const {
	const int64_t sinceS = s_inViewSinceMs > 0 ? (OTSYS_TIME() - s_inViewSinceMs) / 1000 : -1;
	return fmt::format("[INVIEW] guard={} window={} sinceSwitch={}s anchors={} wake popin={} popinExplicit={} fresh={} "
		"boat={} walkin route={} stage={} cascade={} held={}(bots={} episodes={}) stageSearch={}(fail={}) | "
		"hibernate vanish={} vanishExplicit={} refused={} cascadeRefused={} | deactivateSkipped={} boardFx={} "
		"walkinsInFlight={}",
		s_inViewGuardOn ? "on" : "off", window, sinceS, currentAnchorPts_.size(),
		s.popin, s.popinExplicit, s.fresh, s.boat, s.walkinRoute, s.walkinStage, s.walkinCascade,
		s.held, s.heldBots.size(), s.holdStarts, s.stageSearches, s.stageFails,
		s.vanish, s.vanishExplicit, s.hibRefused, s.cascadeRefused, s.deactSkipped, s.boardFx,
		s_inViewWalkIn.size());
}

void BotEngine::inViewRollAndLog(int64_t nowMs) {
	static int64_t s_next = 0;
	if (nowMs < s_next) return;
	s_next = nowMs + 60000;
	const InViewStats& s = s_inView60s;
	const bool anything = s.popin || s.popinExplicit || s.fresh || s.boat || s.walkinRoute || s.walkinStage
		|| s.walkinCascade || s.held || s.vanish || s.vanishExplicit || s.hibRefused || s.cascadeRefused
		|| s.deactSkipped || s.boardFx;
	if (anything || !currentAnchorPts_.empty()) {
		g_logger().info("{}", inViewReport(s, "60s"));
	}
	inViewAdd(s_inViewTotal, s_inView60s);
	s_inView60s = InViewStats {};
	// Housekeeping: expired holds and abandoned walk-ins.
	std::erase_if(s_inViewHoldUntil, [&](const auto& kv) { return kv.second + 60000 < nowMs; });
	std::erase_if(s_inViewHoldLogNext, [&](const auto& kv) { return kv.second < nowMs; });
	std::erase_if(s_inViewWalkIn, [&](const auto& kv) { return nowMs - kv.second.sinceMs > 300000; });
}

std::string BotEngine::inViewCommand(const std::string& args) {
	std::string verb = args;
	while (!verb.empty() && verb.front() == ' ') verb.erase(verb.begin());
	while (!verb.empty() && verb.back() == ' ') verb.pop_back();
	if (verb.empty()) verb = "status";
	if (verb != "on" && verb != "off" && verb != "status") {
		return "usage: inview on | off | status";
	}
	InViewStats shown = s_inViewTotal;
	inViewAdd(shown, s_inView60s);
	if (verb == "status") {
		return inViewReport(shown, "since-switch");
	}
	const bool on = verb == "on";
	if (on == s_inViewGuardOn) {
		return fmt::format("inview already {} | {}", verb, inViewReport(shown, "since-switch"));
	}
	// Close the period the A/B compares: one summary line per arm, then the counters restart.
	const std::string closing = inViewReport(shown, "period");
	g_logger().info("{}", closing);
	s_inViewTotal = InViewStats {};
	s_inView60s = InViewStats {};
	s_inViewHoldUntil.clear();
	s_inViewHoldLogNext.clear();
	s_inViewGuardOn = on;
	s_inViewSinceMs = OTSYS_TIME();
	g_logger().info("[INVIEW] switch {} -> {}", on ? "off" : "on", verb);
	return fmt::format("inview {} (closed period: {})", verb, closing);
}
