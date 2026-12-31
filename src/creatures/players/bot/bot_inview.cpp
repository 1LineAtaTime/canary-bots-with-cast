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
// where it stands like any IDLE bot without a target -- or, for a #287 travel walk-in, like any
// TRAVELING bot in that phase with no route loaded (the twin's NotActive branch loads one).
// #312 adds nothing the twin must mirror either: the phase walk-in is the same live-only bridge for a
// HUNTING bot (its twin resumes the phase from where it stands), the landing re-check and the party
// hold act before the bot leaves the pool, and an off-world rescue only sets bot.currentPos -- exactly
// the tile the flushed rescue left the twin on before.
// #315 likewise: a teleport arrival is a wake placement (the restarted Adventurer's Stone trip is the
// state the live trip has right after its own stone teleport, which the twin already mirrors), the
// party-own plan and the counters act at the wake only, and the test hooks drive the real wake.

#include "creatures/players/bot/bot_engine_impl.hpp"

BotEngine::InViewHit BotEngine::inViewOf(const Position& p, int margin, uint32_t excludeId) const {
	InViewHit hit;
	for (size_t i = 0; i < currentAnchorPts_.size(); ++i) {
		if (excludeId != 0 && i < s_inViewAnchorIds.size() && s_inViewAnchorIds[i] == excludeId) continue;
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
	s_inViewAnchorIds.assign(anchors.size(), 0);
	for (size_t i = 0; i < anchors.size(); ++i) {
		const auto& [id, pos] = anchors[i];
		s_inViewAnchorIds[i] = id;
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

BotEngine::InViewPlan BotEngine::planInViewWalkIn(BotState& bot, const Position& vpos, bool cascade, bool allowTp) {
	InViewPlan plan;
	PlaceTally guard(this, PlacePath::INVIEW); // #32
	const uint8_t guardRules = wakePlaceRules(bot);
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
			if (isUnsafeWakeTile(bot, wp) || guard.refuses(&bot, wp, guardRules)) continue;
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
	const bool busy = isHouseVisiting(guid) || isShrineVisiting(guid) || isFishing(guid) || isSparring(guid) || ownedByRun(guid)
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
	// 3. Travel walk-in (#287). A TRAVELING bot at either end of a city route that is on screen (the
	// Thais depot <-> boat legs) has no off-screen node behind it. It is staged on the same kind of
	// tile as above but stays TRAVELING: doTraveling walks it back to vpos first and resumes its phase
	// from there (tickInViewPhaseWalkIn), so the phase machine never replans from a tile it did not
	// choose. "teleported" is the boat-arrival case of wakeBot and never gets here.
	const bool travelStage = !cascade && !busy && s_inViewTravelWalkIn && bot.state == BotAIState::TRAVELING
		&& bot.travelPhase != "teleported";
	// 4. Phase walk-in (#312). A HUNTING bot preparing or resupplying (depot, shops: the Thais and
	// Kazordoon depot storeys) is driven by doHuntPrepare's step machine, which must not replan from a
	// tile it did not choose -- the #287 reason, so the same answer: stage it, keep its phase, and let
	// doHunting walk it back to vpos first (tickInViewPhaseWalkIn).
	const bool phaseStage = !cascade && !busy && bot.state == BotAIState::HUNTING
		&& (bot.huntPhase == HuntPhase::PREPARING || bot.huntPhase == HuntPhase::RESUPPLYING);
	// #315 (1): an Adventurer's Stone trip with no off-screen route node behind it (the whole guild near
	// it is on screen): it arrives the way the trip began, on the stone's landing with the teleport
	// effect, and walks its route again from the entry (wakeBot restarts the trip state on arrival).
	// The landing is the route's own first node, so no flood is needed to know it can walk from there.
	// (processBot runs doAdventurerStone ahead of the state dispatch, whatever the state.)
	if (allowTp && !cascade && !busy && bot.advStoneActive && isOnAdvStoneIsland(vpos)) {
		plan.searched = true;
		s_inView60s.stagePlans++;
		const int64_t now = OTSYS_TIME();
		const auto cd = s_inViewTpArriveNext.find(packPosU64(kAdventurerStoneDest));
		if (cd != s_inViewTpArriveNext.end() && now < cd->second) {
			plan.tpCooling = true;
			s_inView60s.stagePlanFails++;
			return plan;
		}
		Position at;
		auto placeable = [&](const Position& p) {
			if (burstReservedTiles_.count(packPosU64(p)) || isUnsafeWakeTile(bot, p)) return false;
			if (guard.refuses(&bot, p, guardRules)) return false;
			const auto tile = g_game().map.getTile(p);
			if (!tile) return false;
			const auto cs = tile->getCreatures();
			return !cs || cs->empty();
		};
		if (placeable(kAdventurerStoneDest)) {
			at = kAdventurerStoneDest;
		} else {
			for (int32_t dy = -1; dy <= 1 && at.x == 0; ++dy) {
				for (int32_t dx = -1; dx <= 1; ++dx) {
					if (dx == 0 && dy == 0) continue;
					const Position n(static_cast<uint16_t>(kAdventurerStoneDest.x + dx), static_cast<uint16_t>(kAdventurerStoneDest.y + dy),
						kAdventurerStoneDest.z);
					if (placeable(n)) {
						at = n;
						break;
					}
				}
			}
		}
		if (at.x == 0) {
			s_inView60s.stagePlanFails++;
			return plan;
		}
		plan.at = at;
		plan.kind = "tparrive-adv";
		plan.tpArrival = true;
		plan.tpLanding = kAdventurerStoneDest;
		plan.tpVia = "adventurers-stone";
		return plan;
	}
	if (allowStage || travelStage || phaseStage) {
		// #315 (4): the per-PLAN count (old stageSearch semantics); wakeBot counts real walk-ins.
		s_inView60s.stagePlans++;
		plan.searched = true;
		Position st = findInViewStagingTile(bot, vpos, INVIEW_STAGE_RADIUS, INVIEW_STAGE_BUDGET, WAKE_VISIBLE_MARGIN + 1);
		// #312 (2): the bot's whole floor is on screen (a pier, a depot storey, a temple hall with its
		// stairs): go on across walk-on floor changes, for every staged kind, not only TRAVELING.
		bool crossFloor = false;
		if (st.x == 0) {
			st = findInViewStagingTileZ(bot, vpos, INVIEW_STAGE_RADIUS, INVIEW_STAGE_BUDGET, WAKE_VISIBLE_MARGIN + 1);
			crossFloor = st.x != 0;
		}
		// #315 (1): no walk leaves this room off screen. If a teleport lands in it (a map teleport whose
		// source no anchor sees, or a script teleport such as the Adventurer's Stone), arrive on that
		// landing with the teleport effect -- the way a player gets there -- and walk back from it.
		bool tp = false;
		InViewTpArrival tpa;
		if (st.x == 0 && allowTp && !cascade) {
			tpa = findInViewTeleportArrival(bot, vpos, INVIEW_TPARRIVE_RADIUS, INVIEW_TPARRIVE_BUDGET);
			if (tpa.at.x != 0) {
				st = tpa.at;
				tp = true;
				crossFloor = tpa.at.z != vpos.z;
			} else {
				plan.tpCooling = tpa.cooling;
			}
		}
		if (st.x != 0) {
			plan.at = st;
			plan.crossFloor = crossFloor;
			if (crossFloor) s_inView60s.stagePlanZ++;
			if (tp) {
				plan.tpArrival = true;
				plan.tpLanding = tpa.landing;
				plan.tpVia = tpa.via;
			}
			if (travelStage) {
				plan.kind = "travel";
			} else if (phaseStage || (crossFloor && !cascade && bot.state == BotAIState::HUNTING)) {
				// A patrol/leaving/travel-to bot staged on ANOTHER floor would resume its waypoints from
				// the wrong floor; walk it back to vpos first, like a preparing one.
				plan.kind = "phase";
			} else {
				plan.kind = "stage";
			}
			return plan;
		}
		s_inView60s.stagePlanFails++;
	}
	return plan;
}

bool BotEngine::inViewReplanLanding(BotState& bot, Position& placeAt, InViewPlan& plan, InViewWalkIn& pre, bool cascade) {
	// The walk-back target: where the bot would have stood (the plan's own target when there was a plan,
	// else the safe tile chooseWakePosition picked -- the virtual tile itself was unsafe or occupied).
	const bool hadPlan = plan.at.x != 0;
	const Position landing = placeAt;
	InViewPlan p2 = planInViewWalkIn(bot, landing, cascade);
	if (p2.at.x == 0) {
		// #315 (4): after the gate, so this is a real wake's failed search (wakeBot holds it, or a cascade
		// member lands where chooseWakePosition put it).
		if (p2.searched) s_inView60s.stageFails++;
		return false;
	}
	burstReservedTiles_.erase(packPosU64(landing));
	// The route kinds rewind an index (applied here: the gate has already granted this wake).
	if (p2.rewind == 1) bot.huntWaypointIdx = p2.idx;
	if (p2.rewind == 2) bot.advStoneRouteIdx = static_cast<uint16_t>(p2.idx);
	if (p2.rewind == 3) bot.cityRouteIdx = p2.idx;
	const Position at2 = chooseWakePosition(bot, p2.at, false);
	if (inViewOf(at2, WAKE_VISIBLE_MARGIN).stale) {
		burstReservedTiles_.erase(packPosU64(at2));
		return false;
	}
	if (!hadPlan) {
		pre.target = landing;
		pre.wasDwelling = bot.state == BotAIState::DWELLING;
		pre.dwellUntil = bot.dwellUntil;
		pre.hadWalk = bot.state == BotAIState::IDLE && bot.hasWalkTarget;
		pre.walkTarget = bot.walkTarget;
		pre.poi = bot.currentPOI;
		pre.pendingNavDest = bot.pendingNavDest;
		if (auto lk = s_depotLockerRerollTime.find(bot.guid); lk != s_depotLockerRerollTime.end()) {
			pre.lockerUntil = lk->second;
		}
	}
	plan = p2;
	placeAt = at2;
	return true;
}

const BotState* BotEngine::inViewCascadeBlocker(uint32_t initiatorGuid) {
	const auto ph = s_botToPartyHunt.find(initiatorGuid);
	if (ph == s_botToPartyHunt.end()) return nullptr;
	const auto mit = s_partyHuntMembers.find(ph->second);
	if (mit == s_partyHuntMembers.end()) return nullptr;
	for (uint32_t m : mit->second) {
		if (m == initiatorGuid) continue;
		const auto idx = guidToIndex_.find(m);
		if (idx == guidToIndex_.end()) continue;
		BotState& mb = bots_[idx->second];
		if (!mb.hibernated) continue;
		if (!inViewOf(mb.currentPos, WAKE_VISIBLE_MARGIN).stale) continue;
		if (mb.state == BotAIState::TRAVELING && mb.travelPhase == "teleported") continue; // the dock arrival
		// The plan the cascade would make for it (pure; only the per-plan stagePlan counters move). A member that can walk in
		// is fine; one that cannot would pop in, and a party is never split, so the whole wake waits.
		if (planInViewWalkIn(mb, mb.currentPos, true).at.x == 0) return &mb;
	}
	return nullptr;
}

bool BotEngine::tickInViewPhaseWalkIn(BotState& bot) {
	auto it = s_inViewWalkIn.find(bot.guid);
	if (it == s_inViewWalkIn.end() || !it->second.travel) return false;
	InViewWalkIn& w = it->second;
	const int64_t now = OTSYS_TIME();
	auto player = bot.getPlayer();
	auto end = [&](const char* how, bool arrived) {
		if (w.hunt) {
			if (arrived) s_inView60s.phaseArrived++;
			else s_inView60s.phaseAbandoned++;
			botlog::debug("[INVIEW] phase walkin {} bot='{}' huntPhase={} staged=({},{},{}) target=({},{},{}) at=({},{},{}) after={}s",
				how, bot.name, static_cast<int>(w.huntPhase), w.stagedAt.x, w.stagedAt.y, w.stagedAt.z, w.target.x, w.target.y,
				w.target.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, (now - w.sinceMs) / 1000);
		} else {
			if (arrived) s_inView60s.travelArrived++;
			else s_inView60s.travelAbandoned++;
			botlog::debug("[INVIEW] travel walkin {} bot='{}' phase={} staged=({},{},{}) target=({},{},{}) at=({},{},{}) after={}s",
				how, bot.name, bot.travelPhase, w.stagedAt.x, w.stagedAt.y, w.stagedAt.z, w.target.x, w.target.y, w.target.z,
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, (now - w.sinceMs) / 1000);
		}
		bot.pathFailCount = 0;
		// Whatever route the phase machine loads next resumes where the bot now stands (#229), not at
		// the start of the leg: the wake's own stamp may be older than its 60 s window by now.
		s_routeResumeAfterWake[bot.guid] = now;
		s_routeProgress.erase(bot.guid);
		if (w.stagedAt.z != w.target.z) clearPlannerWalk(bot.guid); // the cross-floor walk's legs and hops
		s_inViewWalkIn.erase(it);
	};
	// #312: a hunt walk-in runs from doHunting, a travel one from doTraveling. The phase moved on without
	// it (a command, a timeout, an abort): nothing to walk back to.
	const bool stillInPhase = w.hunt ? (bot.state == BotAIState::HUNTING && bot.huntPhase == w.huntPhase)
	                                 : (bot.state == BotAIState::TRAVELING && bot.travelPhase == w.travelPhase);
	if (!player || !stillInPhase) {
		end("dropped", false);
		return false;
	}
	if (bot.currentPos.z == w.target.z && isAtPosition(bot.currentPos, w.target, 1)) {
		if (!player->listWalkDir.empty() && bot.currentPos != w.target) {
			return true; // the last step is still queued
		}
		if (!player->listWalkDir.empty()) {
			player->listWalkDir.clear();
			player->stopEventWalk();
		}
		if (w.hunt) {
			// The phase clocks do not count the walk-in (the wake restarted them, as for travel below).
			const int64_t walked = now - w.sinceMs;
			if (w.huntPhase == HuntPhase::PREPARING) bot.prepareStartTime += walked;
			if (w.huntPhase == HuntPhase::RESUPPLYING) bot.huntResupplyStart += walked;
			if (w.huntPhase == HuntPhase::TRAVEL_TO) s_huntTravelStart[bot.guid] = now;
			end("arrived", true);
			return false;
		}
		if (bot.travelPhase == "at_boat") {
			// Back at the dock it was waiting on: book the passage again, the way walk_to_boat's arrival
			// does (#227), rather than boarding without a word right after walking up.
			botMoveFaceNpc(bot, player);
			botSayLocal(player, "hi");
			const auto rosh = s_roshTrip.find(bot.guid);
			const bool hiOnly = rosh != s_roshTrip.end() && rosh->second.inbound && rosh->second.mode == 1;
			s_travelTalkStep[bot.guid] = hiOnly ? 3 : 1;
			bot.travelWaitUntil = now + uniform_random(3, 10) * 1000LL;
		}
		// The journey clock restarts here, as it does at the wake (bot_engine.cpp): the walk-in is not
		// time the journey spent stuck.
		s_travelStartTime[bot.guid] = now;
		end("arrived", true);
		return false;
	}
	if (now - w.sinceMs > INVIEW_TRAVEL_WALKIN_MAX_MS) {
		end("timeout", false); // resume from here: the route resume picks the waypoint it can walk to
		return false;
	}
	if (!player->listWalkDir.empty()) return true; // walking
	// Reachable by construction (the staging BFS). On the same floor a plain walk with the door helpers
	// is enough; from another floor the scoped planner plans the floor hop. A few failed starts in a row
	// (a creature parked in a corridor) end it.
	const bool started = w.stagedAt.z != w.target.z ? planScopedWalk(bot, w.target, 1) : goToWithDoors(bot, w.target, 1);
	if (started) {
		bot.pathFailCount = 0;
		return true;
	}
	if (++bot.pathFailCount >= 6) {
		end("nopath", false);
		return false;
	}
	return true;
}

void BotEngine::inViewSampleVisible(int64_t nowMs) {
	static int64_t s_next = 0;
	if (nowMs < s_next) return;
	s_next = nowMs + INVIEW_VISIBLE_SAMPLE_MS;
	if (currentAnchorPts_.empty()) return;
	uint32_t n = 0;
	for (const auto& b : bots_) {
		if (b.hibernated || !b.active) continue;
		const auto pl = b.getPlayer();
		if (!pl || pl->isRemoved() || pl->getCastViewerCount() > 0) continue; // a camera sees itself
		if (wouldBeSeenByAnchor(pl->getPosition(), 0)) ++n;
	}
	s_inView60s.visSamples++;
	s_inView60s.visSum += n;
	s_inView60s.visMax = std::max(s_inView60s.visMax, n);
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
	if (w.travel) { // #287: a travel walk-in whose journey ended first (doTraveling never consumed it)
		s_inViewWalkIn.erase(it);
		return false;
	}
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
		const InViewHit hit = inViewOf(at, WAKE_VISIBLE_MARGIN, pl->getID());
		botlog::debug("[INVIEW] hibernate refused path={} why={} bot='{}'{} at=({},{},{}) anchor=({},{},{})", path, why,
			bot.name, who, at.x, at.y, at.z, hit.who.x, hit.who.y, hit.who.z);
	};
	const Position at = pl->getPosition();
	// #312 (3): not by itself. A camera bot stays in the anchor list until the next refresh after its
	// viewer leaves; nobody is looking through it any more.
	if (inViewOf(at, WAKE_VISIBLE_MARGIN, pl->getID()).any) {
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
	const double visAvg = s.visSamples > 0 ? static_cast<double>(s.visSum) / s.visSamples : 0.0;
	return fmt::format("[INVIEW] guard={} travelWalkin={} window={} sinceSwitch={}s anchors={} wake popin={} popinExplicit={} "
		"fresh={} boat={} walkin route={} stage={} cascade={} travel={}(arrived={} abandoned={}) held={}(bots={} episodes={}) "
		"stageSearch={}(fail={}) | hibernate vanish={} vanishExplicit={} refused={} cascadeRefused={} | "
		"deactivateSkipped={} boardFx={} walkinsInFlight={} | visible avg={:.1f} max={} samples={} | "
		"landing={}(held={}) stageZ={} phase={}(arrived={} abandoned={}) cascadeHeld={} rescueOffWorld={} | "
		"tparrive={}(cool={}) partyOwn={} test={} stagePlan={}(fail={}) stagePlanZ={}",
		s_inViewGuardOn ? "on" : "off", s_inViewTravelWalkIn ? "on" : "off", window, sinceS, currentAnchorPts_.size(),
		s.popin, s.popinExplicit, s.fresh, s.boat, s.walkinRoute, s.walkinStage, s.walkinCascade,
		s.walkinTravel, s.travelArrived, s.travelAbandoned,
		s.held, s.heldBots.size(), s.holdStarts, s.stageSearches, s.stageFails,
		s.vanish, s.vanishExplicit, s.hibRefused, s.cascadeRefused, s.deactSkipped, s.boardFx,
		s_inViewWalkIn.size(), visAvg, s.visMax, s.visSamples,
		s.landingReplan, s.landingHeld, s.stageZ, s.walkinPhase, s.phaseArrived, s.phaseAbandoned, s.cascadeHeld,
		s.rescueOffWorld, s.tpArrive, s.tpArriveCool, s.partyOwn, s.testWakes, s.stagePlans, s.stagePlanFails, s.stagePlanZ);
}

void BotEngine::inViewRollAndLog(int64_t nowMs) {
	inViewSampleVisible(nowMs);
	static int64_t s_next = 0;
	if (nowMs < s_next) return;
	s_next = nowMs + 60000;
	const InViewStats& s = s_inView60s;
	const bool anything = s.popin || s.popinExplicit || s.fresh || s.boat || s.walkinRoute || s.walkinStage
		|| s.walkinCascade || s.walkinTravel || s.travelArrived || s.travelAbandoned || s.held || s.vanish || s.vanishExplicit || s.hibRefused || s.cascadeRefused
		|| s.deactSkipped || s.boardFx || s.landingReplan || s.landingHeld || s.walkinPhase || s.phaseArrived
		|| s.phaseAbandoned || s.cascadeHeld || s.rescueOffWorld || s.tpArrive || s.tpArriveCool || s.partyOwn || s.testWakes;
	if (anything || !currentAnchorPts_.empty()) {
		botlog::debug("{}", inViewReport(s, "60s"));
	}
	inViewAdd(s_inViewTotal, s_inView60s);
	s_inView60s = InViewStats {};
	// Housekeeping: expired holds and abandoned walk-ins.
	std::erase_if(s_inViewHoldUntil, [&](const auto& kv) { return kv.second + 60000 < nowMs; });
	std::erase_if(s_inViewHoldLogNext, [&](const auto& kv) { return kv.second < nowMs; });
	std::erase_if(s_inViewHoldOtherUntil, [&](const auto& kv) { return kv.second + 60000 < nowMs; });
	std::erase_if(s_inViewWalkIn, [&](const auto& kv) { return nowMs - kv.second.sinceMs > 300000; });
	std::erase_if(s_inViewTpArriveNext, [&](const auto& kv) { return kv.second < nowMs; });
}

std::string BotEngine::inViewCommand(const std::string& args) {
	std::string verb = args;
	while (!verb.empty() && verb.front() == ' ') verb.erase(verb.begin());
	while (!verb.empty() && verb.back() == ' ') verb.pop_back();
	if (verb.empty()) verb = "status";
	// #315: `inview test phase|landing|at ...` (forced ambient wakes) and `inview tpscan [x,y,z [r]]`.
	if (verb.rfind("test", 0) == 0 && (verb.size() == 4 || verb[4] == ' ')) {
		return inViewTestCommand(verb.substr(4));
	}
	if (verb.rfind("tpscan", 0) == 0 && (verb.size() == 6 || verb[6] == ' ')) {
		return inViewTpScan(verb.substr(6));
	}
	// #287: `inview travel on|off` -- the TRAVELING walk-in sub-switch (off = held, the #275 model).
	bool travelVerb = false;
	if (verb.rfind("travel", 0) == 0) {
		travelVerb = true;
		verb.erase(0, std::string_view("travel").size());
		while (!verb.empty() && verb.front() == ' ') verb.erase(verb.begin());
		if (verb.empty()) verb = "status";
	}
	if (verb != "on" && verb != "off" && verb != "status") {
		return "usage: inview on | off | status | travel on|off | tpscan [x,y,z [radius]] | "
		       "test phase [resupply] <x,y,z> <bot>[;<bot>...] | test landing <x,y,z> <bot>[;...] | test at <x,y,z> <bot>[;...]";
	}
	InViewStats shown = s_inViewTotal;
	inViewAdd(shown, s_inView60s);
	if (verb == "status") {
		return inViewReport(shown, "since-switch");
	}
	const bool on = verb == "on";
	bool& sw = travelVerb ? s_inViewTravelWalkIn : s_inViewGuardOn;
	if (on == sw) {
		return fmt::format("inview {}already {} | {}", travelVerb ? "travel " : "", verb, inViewReport(shown, "since-switch"));
	}
	// Close the period the A/B compares: one summary line per arm, then the counters restart.
	const std::string closing = inViewReport(shown, "period");
	botlog::debug("{}", closing);
	s_inViewTotal = InViewStats {};
	s_inView60s = InViewStats {};
	s_inViewHoldUntil.clear();
	s_inViewHoldLogNext.clear();
	s_inViewHoldOtherUntil.clear();
	sw = on;
	s_inViewSinceMs = OTSYS_TIME();
	botlog::debug("[INVIEW] switch {}{} -> {}", travelVerb ? "travel " : "", on ? "off" : "on", verb);
	return fmt::format("inview {}{} (closed period: {})", travelVerb ? "travel " : "", verb, closing);
}

// ============================================================================
// #315 (3/5): forced test hooks. `/cavebot inview test <mode> ...`, names split on ';' (or '|'):
//   phase [resupply] <x,y,z> <bot>[;...]  a HUNTING bot (run `/cavebot <bot> hunt <id>` first, which puts
//       it in PREPARING) is hibernated if awake, its virtual tile set to a free safe tile at/near x,y,z
//       (e.g. on the Kazordoon depot storey, on the operator's screen), its phase set to PREPARING (or
//       RESUPPLYING), and offered an AMBIENT wake: the guard's phase walk-in (#312) is what runs.
//   landing <x,y,z> <bot>[;...]  case 1 (#312): an IDLE/DWELLING bot's virtual tile is set to an UNSAFE
//       tile off every screen near x,y,z whose safe replacement (a dry run of chooseWakePosition) IS on
//       screen, then offered an ambient wake: expect `[INVIEW] wake landing replan` or `held reason=landing`.
//   at <x,y,z> <bot>[;...]  the bot's virtual tile only (state kept), then an ambient wake: e.g. an
//       Adventurer's Stone dweller in the guild while an anchor stands there (expect `wake tparrive`).
// The wake is ambient to the guard even for a pinned bot (s_inViewTestWakeGuid) and passes the test
// scope, the density backoff and the cap. Every bot logs one `[INVIEW] test ...` line.
// ============================================================================
namespace {
std::vector<std::string> inViewSplitNames(const std::string& args) {
	std::vector<std::string> names;
	size_t st = 0;
	while (st <= args.size()) {
		size_t e = args.find_first_of(";|", st);
		if (e == std::string::npos) e = args.size();
		std::string n = botCsvTrim(args.substr(st, e - st));
		if (!n.empty()) names.push_back(n);
		st = e + 1;
	}
	return names;
}
} // namespace

std::string BotEngine::inViewTestCommand(const std::string& rawArgs) {
	static constexpr const char* kUsage = "usage: inview test phase [resupply] <x,y,z> <bot>[;<bot>...] | "
	                                      "inview test landing <x,y,z> <bot>[;...] | inview test at <x,y,z> <bot>[;...]";
	std::string args = botCsvTrim(rawArgs);
	auto takeToken = [&]() {
		const size_t sp = args.find(' ');
		std::string t = args.substr(0, sp);
		args = sp == std::string::npos ? std::string() : botCsvTrim(args.substr(sp + 1));
		return t;
	};
	const std::string mode = takeToken();
	if (mode != "phase" && mode != "landing" && mode != "at") return kUsage;
	bool resupply = false;
	std::string posTok = takeToken();
	if (mode == "phase" && (posTok == "resupply" || posTok == "prepare")) {
		resupply = posTok == "resupply";
		posTok = takeToken();
	}
	int32_t x = 0, y = 0, z = 0;
	if (std::sscanf(posTok.c_str(), "%d,%d,%d", &x, &y, &z) != 3 || x <= 0 || y <= 0 || z < 0 || z > 15) return kUsage;
	const Position centre(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
	const auto names = inViewSplitNames(args);
	if (names.empty()) return kUsage;
	if (!s_inViewGuardOn) return "inview test: the guard is off (`/cavebot inview on` first)";

	refreshAnchorsIfStale(0);
	std::unordered_set<uint64_t> used;
	auto freeSafe = [&](BotState& bot, const Position& p) {
		if (used.count(packPosU64(p)) || burstReservedTiles_.count(packPosU64(p)) || isUnsafeWakeTile(bot, p)) return false;
		const auto tile = g_game().map.getTile(p);
		if (!tile) return false;
		const auto cs = tile->getCreatures();
		return !cs || cs->empty();
	};
	auto nearFree = [&](BotState& bot, const Position& c) -> Position {
		for (int32_t r = 0; r <= 3; ++r) {
			for (int32_t dy = -r; dy <= r; ++dy) {
				for (int32_t dx = -r; dx <= r; ++dx) {
					if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
					const Position p(static_cast<uint16_t>(c.x + dx), static_cast<uint16_t>(c.y + dy), c.z);
					if (freeSafe(bot, p)) return p;
				}
			}
		}
		return Position();
	};
	// Case 1's trigger: an unsafe tile T no anchor sees whose chooseWakePosition landing an anchor DOES see.
	// Dry run: the reservation and the route indices it may move are put back.
	auto landingTile = [&](BotState& bot) -> std::pair<Position, Position> {
		uint32_t tries = 0;
		for (int32_t r = 6; r <= 20; ++r) {
			for (int32_t dy = -r; dy <= r; ++dy) {
				for (int32_t dx = -r; dx <= r; ++dx) {
					if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
					const Position t(static_cast<uint16_t>(centre.x + dx), static_cast<uint16_t>(centre.y + dy), centre.z);
					if (used.count(packPosU64(t)) || !g_game().map.getTile(t)) continue;
					if (inViewOf(t, WAKE_VISIBLE_MARGIN).any || !isUnsafeWakeTile(bot, t)) continue;
					if (++tries > 400) return {};
					const auto hIdx = bot.huntWaypointIdx;
					const auto aIdx = bot.advStoneRouteIdx;
					const auto cIdx = bot.cityRouteIdx;
					const Position land = chooseWakePosition(bot, t, true);
					if (land.x != 0) burstReservedTiles_.erase(packPosU64(land));
					bot.huntWaypointIdx = hIdx;
					bot.advStoneRouteIdx = aIdx;
					bot.cityRouteIdx = cIdx;
					if (land.x != 0 && inViewOf(land, WAKE_VISIBLE_MARGIN).stale) return { t, land };
				}
			}
		}
		return {};
	};

	std::string out = fmt::format("inview test {}{} at ({},{},{}) anchors={}:", mode, resupply ? " resupply" : "", centre.x,
		centre.y, centre.z, currentAnchorPts_.size());
	for (const auto& name : names) {
		BotState* bp = nullptr;
		for (auto& b : bots_) {
			if (strcasecmp(b.name.c_str(), name.c_str()) == 0) { bp = &b; break; }
		}
		auto fail = [&](const std::string& why) {
			out += fmt::format("\n  '{}': {}", name, why);
			botlog::debug("[INVIEW] test mode={} bot='{}' refused: {}", mode, name, why);
		};
		if (!bp) { fail("not a registered bot"); continue; }
		BotState& bot = *bp;
		if (!bot.active) { fail("not active"); continue; }
		if (bot.partyHuntId > 0 || s_botToPartyHunt.count(bot.guid) > 0) { fail("in a party hunt (use a solo bot: the cascade would wake the party)"); continue; }
		if (mode == "phase" && (bot.state != BotAIState::HUNTING || bot.huntScriptId == 0)) {
			fail(fmt::format("state={} script={}: run `/cavebot {} hunt <id>` first", static_cast<int>(bot.state), bot.huntScriptId, bot.name));
			continue;
		}
		if (mode == "landing" && ((bot.state != BotAIState::IDLE && bot.state != BotAIState::DWELLING) || bot.advStoneActive)) {
			fail(fmt::format("state={} adv={}: needs a plain IDLE/DWELLING bot", static_cast<int>(bot.state), bot.advStoneActive ? 1 : 0));
			continue;
		}
		if (!bot.hibernated) {
			s_hibernatePath = "admin";
			if (!hibernateBot(bot.guid)) { fail("awake and could not be hibernated"); continue; }
		}
		Position vpos;
		Position expectLanding;
		if (mode == "landing") {
			const auto lt = landingTile(bot);
			vpos = lt.first;
			expectLanding = lt.second;
			if (vpos.x == 0) { fail("no unsafe off-screen tile within 20 whose landing is on screen (stand nearer walls/stairs)"); continue; }
		} else {
			vpos = nearFree(bot, centre);
			if (vpos.x == 0) { fail("no free safe tile within 3 of the position"); continue; }
		}
		used.insert(packPosU64(vpos));
		bot.currentPos = vpos;
		bot.lastPos = vpos;
		const int64_t now = OTSYS_TIME();
		if (mode == "phase") {
			bot.huntPhase = resupply ? HuntPhase::RESUPPLYING : HuntPhase::PREPARING;
			bot.prepareStartTime = now;
			bot.prepareStep = 0;
			bot.prepareWaitUntil = 0;
			bot.prepareHasTarget = false;
			bot.followingCityRoute = false;
			bot.cityRouteWps.clear();
			bot.cityRouteIdx = 0;
			if (resupply) {
				bot.huntResupplyStart = now;
				bot.huntResupplyPhase = 0;
				bot.resupplyRerolled = false;
			}
		}
		s_inViewHoldUntil.erase(bot.guid);
		s_inViewHoldOtherUntil.erase(bot.guid);
		s_wakeZLandingHoldUntil.erase(bot.guid);
		const InViewHit hit = inViewOf(vpos, WAKE_VISIBLE_MARGIN);
		s_inViewTestWakeGuid = bot.guid;
		s_proximityWake = true;
		const bool woke = wakeBot(bot.guid);
		s_inViewTestWakeGuid = 0;
		std::string walkin = "none";
		if (auto w = s_inViewWalkIn.find(bot.guid); w != s_inViewWalkIn.end()) {
			walkin = w->second.hunt ? "phase" : (w->second.travel ? "travel" : "stage");
		}
		const Position now3 = bot.currentPos;
		botlog::debug("[INVIEW] test mode={} bot='{}' virtual=({},{},{}) seen={} stale={} expectLanding=({},{},{}) woke={} "
			"now=({},{},{}) state={} huntPhase={} walkin={} adv={}",
			mode, bot.name, vpos.x, vpos.y, vpos.z, hit.any ? 1 : 0, hit.stale ? 1 : 0, expectLanding.x, expectLanding.y,
			expectLanding.z, woke ? 1 : 0, now3.x, now3.y, now3.z, static_cast<int>(bot.state), static_cast<int>(bot.huntPhase),
			walkin, bot.advStoneActive ? 1 : 0);
		out += fmt::format("\n  '{}': virtual=({},{},{}) seen={} woke={} now=({},{},{}) walkin={}{}", bot.name, vpos.x, vpos.y,
			vpos.z, hit.stale ? 1 : 0, woke ? 1 : 0, now3.x, now3.y, now3.z, walkin,
			mode == "landing" ? fmt::format(" expectLanding=({},{},{})", expectLanding.x, expectLanding.y, expectLanding.z) : "");
	}
	return out + "\n  (the [INVIEW] wake ... lines in the journal say what the guard did)";
}
