/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_travel.cpp — boat/carpet travel system (Phase 5)
//
// BOT_NAV_REALISM Phase 11 module split. Compiles into the SAME libbot_engine.so
// as bot_engine.cpp, so /cavebot reload is unchanged. Shared includes, engine-local
// types and the BotEngine class declaration all live in bot_engine_impl.hpp.
//
// Carved out only after tools/botnavsim/module_promote.py reported zero external
// dependencies for this range.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

// ============================================================================
// Travel system (Phase 5)
// ============================================================================

// #314 telemetry. The journey valves in walk_to_boat / walk_from_boat reset an s_routeProgress entry
// that is not their own. `age_s` is how stale the entry was. Before the fix, an age over 300 s
// meant an instant "STUCK: No route to boat". After it, the line shows the stale stamps that
// startTravel's erase does not cover.
// #318: only a stamp older than 30 s is worth a line. The young ones (0-2 s: a route a teleport wiped, a
// route that ended on its first waypoint) are harmless and were all the line ever showed after #314.
// A route that ENDS on its first waypoint has its own always-on line now ([ROUTE_TOOFAR], bot_waypoint.cpp).
static void noteTravelValveReset(const BotState& bot, const char* phase, const std::pair<size_t, int64_t>& entry) {
	if (entry.second == 0) {
		return; // no entry at all: the ordinary first tick
	}
	const int64_t ageS = (OTSYS_TIME() - entry.second) / 1000;
	if (ageS <= 30) {
		return;
	}
	botlog::debug("[TRAVEL_VALVE] bot='{}' phase={} foreign wp_idx={} age_s={} -> own clock", bot.name, phase,
		entry.first == SIZE_MAX ? -1 : static_cast<int64_t>(entry.first), ageS);
}

namespace {
	uint64_t s_feyristLevelRefusals = 0; // #336 [FEYRIST_LEVEL_GATE] running total (this TU only)

	// #420: what the town-travel dialogue asked, for its [TRAVEL_TALK] line: the town it left (bot.townId
	// already reads the destination once the captain has moved the bot, which printed `town D -> D`), the
	// NPC, the word said, and whether that NPC serves it. Keyed by guid; matched on destination and age so a
	// talk cut short never labels a later one.
	struct TravelTalkInfo {
		uint32_t fromTown = 0;
		uint32_t destTown = 0;
		int64_t atMs = 0;
		std::string npc;
		std::string said;
		bool served = false;
	};
	std::unordered_map<uint32_t, TravelTalkInfo> s_travelTalkInfo;
	uint32_t s_travelTalkServedTotal = 0, s_travelTalkUnservedTotal = 0; // (running totals, printed per line)

	// #383: walk_to_boat city routes that end SHORT of their last waypoint. Before, such an end fell
	// through to the dock check, failed it, and asked for a new route on the same tick, with no
	// backoff and with the no-route valve's clock reset by every route load. A bot more than 200
	// tiles from its town's routes ([ROUTE_TOOFAR]: the route aborts on its first call) or on a floor
	// the route cannot be reached from did that every walk tick until the 5-min journey timeout sent
	// it to the temple and dropped its hunt: Arator Ravenbreaker, 1,496 "Following" / "complete city
	// route to boat" lines from (32944,32483,9) -- hunt 1261's hydra cave, synced to Darashia (the
	// nearest temple in a straight line, across the sea). Now each short end is one step of a
	// bounded ladder: retry (the route moved the bot), walk (bridge to the route's first waypoint,
	// planner across floors), rescue (the source town's temple, hidden from watchers), fail (board
	// where it stands, the no-dock fallback). At most TRAVEL_LOOP_MAX_TRIES short ends per journey,
	// so a journey keeps its pending hunt. Read and written only in this TU, keyed per journey
	// (s_travelStartTime) so a stale entry never leaks into the next one.
	struct TravelLoop {
		int64_t journeyMs = 0; // s_travelStartTime of the journey this entry belongs to
		uint8_t tries = 0;     // short route ends this journey
		bool walked = false;   // the bridge walk was used
		bool rescued = false;  // the rescue jump was used
		// The route in flight, recorded when walk_to_boat starts it.
		Position routeStartAt;
		Position routeHead;
		std::string routeSrc;
		std::string routeDst;
		// The bridge walk to routeHead; active while bridgeSinceMs != 0.
		int64_t bridgeSinceMs = 0;
		uint8_t bridgeFails = 0;
		bool bridgeCrossFloor = false;
	};
	std::unordered_map<uint32_t, TravelLoop> s_travelLoop;
	uint64_t s_travelLoopTotal = 0; // short ends, all bots, since load ([TRAVEL_LOOP] total=)
	constexpr uint8_t TRAVEL_LOOP_MAX_TRIES = 3;    // the 3rd short end boards in place
	constexpr int64_t TRAVEL_BRIDGE_MAX_MS = 60000; // the bridge walk's budget
	constexpr int32_t TRAVEL_BRIDGE_MAX_GAP = 100;  // Chebyshev to the route head; farther = rescue
	constexpr int32_t TRAVEL_BRIDGE_MAX_DZ = 6;     // floors to the route head
	constexpr uint8_t TRAVEL_BRIDGE_MAX_FAILS = 6;  // consecutive walks that did not start

	TravelLoop& travelLoopFor(uint32_t guid, int64_t journeyMs) {
		auto& t = s_travelLoop[guid];
		if (t.journeyMs != journeyMs) {
			t = TravelLoop {};
			t.journeyMs = journeyMs;
		}
		return t;
	}

	int32_t travelCheb(const Position& a, const Position& b) {
		return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)),
			std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
	}

	// #427: how close to the destination's temple a journey that has not left yet counts as arrived. A
	// death respawns the bot ON the temple; no town's dock, carpet or shrine stand is within 30 tiles of
	// ANOTHER town's temple (travel_positions.csv vs the city_pois.csv temples), so this never ends a
	// journey that is still in its source town.
	constexpr int32_t JOURNEY_AT_DEST_RADIUS = 30;
	constexpr int32_t JOURNEY_AT_DEST_MAX_DZ = 2;
	uint64_t s_journeyAtDestTotal = 0;    // [TRAVEL_AT_DEST] running total (both sides)
	uint64_t s_shrineEarlyCarryTotal = 0; // [SHRINE_CROSS] early_carry running total

	// #428: walk_to_shrine's bounded ladder when neither a route nor a walk reaches the portal's stand.
	// Before, it retried every 5 s for the whole 5-min journey timeout ("No way to the shrine portal
	// yet" x60), which then dropped the journey and its hunt. Now: replan (the bot is in another town
	// than the crossing starts from: a respawn, a carry), rescue (back to the crossing town's temple,
	// whose route reaches the stand), cross (the crossing's own fallback: land where it lands). One
	// [SHRINE_STALL] line per rung, with the reason. Keyed per journey like TravelLoop.
	struct ShrineStall {
		int64_t journeyMs = 0;
		uint8_t fails = 0;
		bool rescued = false;
		bool replanned = false;
	};
	std::unordered_map<uint32_t, ShrineStall> s_shrineStall;
	uint64_t s_shrineStallTotal = 0;
	constexpr uint8_t SHRINE_STALL_MAX_FAILS = 3; // the 3rd failed walk crosses in place (~10-15 s)
}

void BotEngine::startTravel(BotState& bot, uint32_t destTownId) {
	// 2026-06-10 drift cleanup: reset hunt-phase scratch state BEFORE the early-return
	// guard, so a pre-existing state=TRAVELING + huntPhase=RESUPPLYING strand (observed
	// for Freya guid=65106 overnight: 2/69 wake events showed this pattern) gets cleaned
	// up on ANY startTravel call — including no-op same-town calls. Safe because at every
	// startTravel callsite either (a) the bot is about to enter a fresh PREPARING phase
	// on arrival (cross-town hunt + return-home), or (b) no hunt is active (random travel
	// reroll). These four fields aren't read during TRAVELING state, so the reset is inert
	// in the normal path and only matters when cleaning up a stale strand.
	bot.huntPhase = HuntPhase::PREPARING;
	bot.huntResupplyStart = 0;
	bot.prepareStep = 0;
	bot.prepareWaitUntil = 0;

	// #336 (owner): bots bypass quest/access requirements, never level ones. Feyrist's gem takes a bot
	// only with Threatened Dreams done, which bot_storages.csv grants from FEYRIST_MIN_LEVEL, so a lower
	// bot never journeys there. Every journey starts here (random trips, hunt / party / rendezvous
	// travel, the restore, both two-leg chains, `/cavebot travel`), live and virtual, so this is the
	// one gate. Refused = the same no-op as "already in town". The random roll filters Feyrist out
	// before it gets here (#282), so [FEYRIST_LEVEL_GATE] should stay at 0 apart from admin commands.
	if (destTownId == FEYRIST_TOWN_ID && bot.townId != FEYRIST_TOWN_ID && bot.cachedLevel < FEYRIST_MIN_LEVEL) {
		s_feyristLevelRefusals++;
		botlog::debug("[FEYRIST_LEVEL_GATE] bot='{}' guid={} lvl={} min={} from={} at=({},{},{}) state={} hunt={} "
			"pendingHunt={} party={} hib={} -> refused total={}",
			bot.name, bot.guid, bot.cachedLevel, FEYRIST_MIN_LEVEL, bot.townId, bot.currentPos.x, bot.currentPos.y,
			bot.currentPos.z, botStateName(bot.state), bot.huntScriptId, bot.pendingHuntAfterTravel ? 1 : 0,
			bot.partyHuntId, bot.hibernated ? 1 : 0, s_feyristLevelRefusals);
		bot.pendingHuntAfterTravel = false;
		return;
	}

	// #282: a fresh journey drops any second leg a previous one queued (the chain pops its own entry
	// before calling here). Then, if Feyrist is one end and the other end has no shrine portal, this
	// journey becomes two legs through the portal town nearest that end.
	s_travelThenDest.erase(bot.guid);
	s_shrineCross.erase(bot.guid);
	if (s_roshTrip.count(bot.guid)) {
		closeRoshamuulTrip(bot, "replaced", bot.hibernated ? "virtual" : "live"); // a journey cut short by a new one
	}
	// #291: Roshamuul is served from Thais only (Bluebear there, Chelop and the temple carpet here), so a
	// journey between Roshamuul and any other town is two legs through Thais. Checked before the Feyrist
	// rule so that Roshamuul <-> Feyrist also runs via Thais, which has a shrine portal.
	if (destTownId != bot.townId && (destTownId == ROSHAMUUL_TOWN_ID || bot.townId == ROSHAMUUL_TOWN_ID)) {
		const uint32_t other = destTownId == ROSHAMUUL_TOWN_ID ? bot.townId : destTownId;
		if (other != THAIS_TOWN_ID && hasTravelAccess(THAIS_TOWN_ID)) {
			botlog::debug("[ROSH_VIA] bot='{}' from={} to={} via={}", bot.name, bot.townId, destTownId, THAIS_TOWN_ID);
			const uint32_t finalDest = destTownId;
			startTravel(bot, THAIS_TOWN_ID);
			if (bot.state == BotAIState::TRAVELING && bot.travelDestTownId == THAIS_TOWN_ID) {
				s_travelThenDest[bot.guid] = finalDest;
			}
			return;
		}
	}
	if (destTownId != bot.townId && (destTownId == FEYRIST_TOWN_ID || bot.townId == FEYRIST_TOWN_ID)) {
		const bool inbound = destTownId == FEYRIST_TOWN_ID;
		const uint32_t mainland = inbound ? bot.townId : destTownId;
		if (shrineStand(mainland).x == 0 && shrineStand(FEYRIST_TOWN_ID).x > 0) {
			Position ref = bot.currentPos;
			if (!inbound) {
				if (auto t = g_game().map.towns.getTown(destTownId)) {
					ref = t->getTemplePosition();
				}
			}
			const uint32_t via = nearestPortalTown(ref);
			if (via != 0 && via != bot.townId && via != destTownId) {
				botlog::debug("[SHRINE_VIA] bot='{}' from={} to={} via={} legs={}", bot.name, bot.townId, destTownId,
					via, inbound ? "boat+shrine" : "shrine+boat");
				const uint32_t finalDest = destTownId;
				startTravel(bot, via);
				if (bot.state == BotAIState::TRAVELING && bot.travelDestTownId == via) {
					s_travelThenDest[bot.guid] = finalDest;
				}
				return;
			}
		}
	}
	if (destTownId == bot.townId) {
		castLog(bot, fmt::format("TRAVEL: Already in town {}, skipping", bot.townName));
		return;
	}
	bot.travelDestTownId = destTownId;
	bot.state = BotAIState::TRAVELING;
	bot.travelWaitUntil = 0;
	bot.pathFailCount = 0;
	bot.followingCityRoute = false;
	bot.cityRouteWps.clear();
	bot.cityRouteIdx = 0;
	bot.travelDestVerified = false;
	bot.triedRouteSources.clear();
	bot.lastRouteDestination.clear();
	bot.travelSpreadTarget = Position(); // BOT_LIVENESS_PACK Phase C.6: fresh spread pick per trip
	s_travelFcRecoveryCount.erase(bot.guid);
	s_travelTalkStep.erase(bot.guid);
	s_travelRestored.erase(bot.guid); // #270: a fresh journey (restoreTravelJourney re-marks its own)
	s_travelStartTime[bot.guid] = OTSYS_TIME();
	// #314: a fresh journey also gets a fresh no-route clock and no previous route end. Both maps
	// outlive the journey. s_routeProgress is also followWaypoints' no-progress timer. A planner
	// leg that ends by falling through a hole never reaches "Completed all waypoints", so its entry
	// stays behind. Grizzle Alyronia's stayed 6 min. The walk_to_boat valve then read it on its
	// first tick and suspended the bot ("STUCK: No route to boat in Venore for 7min", 50 s into
	// the journey) before it ever asked for a route. A stale s_lastRouteEndPos would make the
	// boarding check measure against the previous journey's dock.
	s_routeProgress.erase(bot.guid);
	s_lastRouteEndPos.erase(bot.guid);
	s_travelLoop.erase(bot.guid); // #383: a fresh journey, a fresh short-end ladder

	// #282: Feyrist is reached through the elemental shrines, not by boat. Both ends have a shrine
	// stand here (a portal-less end was turned into two legs above): walk to this town's stand, cross,
	// land at the far side (the gem's drop in Feyrist, or the portal town's exit flame landing).
	if ((destTownId == FEYRIST_TOWN_ID || bot.townId == FEYRIST_TOWN_ID)
		&& shrineStand(bot.townId).x > 0 && shrineStand(destTownId).x > 0) {
		const bool inbound = destTownId == FEYRIST_TOWN_ID;
		int32_t exitIdx = -1;
		for (size_t i = 0; i < std::size(kShrineTownOrder); ++i) {
			if (kShrineTownOrder[i] == (inbound ? bot.townId : destTownId)) {
				exitIdx = static_cast<int32_t>(i);
			}
		}
		if (exitIdx >= 0) {
			bot.travelSrcBoatPos = shrineStand(bot.townId);
			bot.travelBoatPos = inbound ? kFeyristShrineLanding : kShrineExitLanding[exitIdx];
			s_travelSrcPOI[bot.guid] = "shrine";
			s_travelDestPOI[bot.guid] = "shrine";
			s_travelArriveTarget[bot.guid] = pickTravelArrivalTarget(bot, destTownId);
			s_shrineCross[bot.guid] = { bot.townId, destTownId, 0 };
			bot.travelPhase = "walk_to_shrine";
			castLog(bot, fmt::format("TRAVEL: Walking to the shrine portal at ({},{},{}) to cross to town {}",
				bot.travelSrcBoatPos.x, bot.travelSrcBoatPos.y, bot.travelSrcBoatPos.z, destTownId));
			return;
		}
	}

	// Get destination travel position from MySQL table (randomly picks boat or carpet)
	auto [destPos, destPOI] = getTravelPosition(destTownId);
	bot.travelBoatPos = destPos;
	s_travelDestPOI[bot.guid] = destPOI;
	// BOT_TRAVEL_ARRIVE_MIX: decide NOW where this journey ends, not on arrival. Unconditional
	// and eager on purpose -- see s_travelArriveTarget in bot_engine_impl.hpp for why a lazy or
	// conditional write would leak a stale target into the NEXT journey.
	s_travelArriveTarget[bot.guid] = pickTravelArrivalTarget(bot, destTownId);

	// Get source city travel position (walk to this via city route)
	auto [srcPos, srcPOI] = getTravelPosition(bot.townId);
	// #420: of this town's docks (boat, carpet), prefer one whose NPC serves the destination: the random pick
	// sent most trips to a captain who does not sail there, so the dialogue never moved the bot and the
	// board carried it (round 9: 28 of 33 npcMoved=0). No serving dock = the random pick, served=0, board.
	std::string srcKw;
	if (srcPos.x > 0) {
		travelDockNpc(srcPos, destTownId, srcKw);
	}
	if (srcPos.x > 0 && srcKw.empty()) {
		if (auto tp = travelPositions_.find(bot.townId); tp != travelPositions_.end()) {
			for (const auto& [pos, poi] : tp->second) {
				if (pos == srcPos || poi == "shrine" || poi == "carpet_exit") {
					continue;
				}
				std::string altKw;
				if (const auto npc = travelDockNpc(pos, destTownId, altKw); npc && !altKw.empty()) {
					botlog::debug("[TRAVEL_DOCK] bot='{}' town {} -> {} dock ({},{},{}) {} -> ({},{},{}) {} npc='{}' say='{}'",
						bot.name, bot.townId, destTownId, srcPos.x, srcPos.y, srcPos.z, srcPOI, pos.x, pos.y, pos.z, poi,
						npc->getName(), altKw);
					srcPos = pos;
					srcPOI = poi;
					break;
				}
			}
		}
	}
	bot.travelSrcBoatPos = srcPos;
	s_travelSrcPOI[bot.guid] = srcPOI;
	// #291: Thais <-> Roshamuul picks its mode here (it may land on the temple, or leave by the carpet).
	if (planRoshamuulJourney(bot, destTownId)) {
		return; // a carpet crossing (walk_to_shrine), set up like Feyrist's
	}
	if (bot.travelSrcBoatPos.x > 0) {
		// No teleporting — bot will walk via city route
		bot.travelPhase = "walk_to_boat";
		castLog(bot, fmt::format("TRAVEL: Walking to {} at ({},{},{}) to travel to town {} (dest={})",
			srcPOI, bot.travelSrcBoatPos.x, bot.travelSrcBoatPos.y, bot.travelSrcBoatPos.z, destTownId, destPOI));
	} else {
		// No source boat — try recovery route to navigate back to a known town first
		const uint32_t fromTown = bot.townId;
		if (findNearestRecoveryRoute(bot)) {
			// #54: remember the journey; resumeTravelAfterRecovery picks it up where the route ends.
			auto& rec = s_travelAfterRecovery[bot.guid];
			const int64_t now = OTSYS_TIME();
			if (rec.dest != destTownId || now - rec.since > 30 * 60 * 1000LL) {
				rec.resumes = 0;
			}
			rec.dest = destTownId;
			rec.since = now;
			botlog::debug("[TRAVEL_RECOVERY] bot='{}' guid={} from_town={} dest={} script={} via_town={} resumes={} hib={} at=({},{},{})",
				bot.name, bot.guid, fromTown, destTownId, bot.huntScriptId, bot.townId, rec.resumes,
				bot.hibernated ? 1 : 0, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
			return; // navigating via recovery route, will re-evaluate after
		}
		// Recovery failed — skip walking, go directly to NPC interaction phase (teleport)
		bot.travelSrcBoatPos = Position();
		bot.travelPhase = "at_boat";
		bot.travelWaitUntil = OTSYS_TIME() + uniform_random(3, 10) * 1000LL;
		castLog(bot, fmt::format("TRAVEL: No boat position for town {}, waiting to teleport to town {}",
			bot.townId, destTownId));
	}
}

// #54: the recovery route a dockless startTravel fell back to has ended. The journey (still in
// travelDestTownId) is started again from the town the route reached, up to
// TRAVEL_RECOVERY_MAX_RESUMES times; a journey that has arrived or cannot go on is cleared.
bool BotEngine::resumeTravelAfterRecovery(BotState& bot, const char* side) {
	auto it = s_travelAfterRecovery.find(bot.guid);
	if (it == s_travelAfterRecovery.end()) {
		return false;
	}
	TravelAfterRecovery rec = it->second;
	const uint32_t dest = bot.travelDestTownId != 0 ? bot.travelDestTownId : rec.dest;
	std::string action;
	if (dest == 0 || dest == bot.townId) {
		action = "arrived";
	} else if (rec.resumes >= TRAVEL_RECOVERY_MAX_RESUMES) {
		action = "gave_up";
	} else if (!hasTravelAccess(bot.townId)) {
		action = "no_dock";
	} else {
		action = "resumed";
	}
	s_travelResumeAfterRecoveryTotal++;
	botlog::debug("[TRAVEL_RESUME] bot='{}' after=recovery side={} town={} dest={} resumes={} action={} total={} at=({},{},{})",
		bot.name, side, bot.townId, dest, rec.resumes, action, s_travelResumeAfterRecoveryTotal,
		bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	if (action != "resumed") {
		s_travelAfterRecovery.erase(it);
		bot.travelDestTownId = 0;
		bot.travelPhase.clear();
		return false; // the caller's normal "back in town" path runs
	}
	it->second.resumes = static_cast<uint8_t>(rec.resumes + 1);
	it->second.since = OTSYS_TIME();
	bot.state = BotAIState::IDLE;
	bot.hasWalkTarget = false;
	bot.pendingNavDest.clear();
	startTravel(bot, dest);
	if (bot.state != BotAIState::TRAVELING && !bot.isRecoveryRoute) {
		// refused (e.g. the Feyrist level gate): no journey any more
		bot.travelDestTownId = 0;
		bot.travelPhase.clear();
		s_travelAfterRecovery.erase(bot.guid);
		return false;
	}
	return true;
}

void BotEngine::checkTravelStall(BotState& bot) {
	const bool idle = bot.state == BotAIState::IDLE || bot.state == BotAIState::DWELLING;
	if (bot.travelDestTownId == 0 || !idle || s_fightJourney.count(bot.guid)) {
		if (!s_travelStallSince.empty()) {
			s_travelStallSince.erase(bot.guid);
		}
		if (bot.travelDestTownId == 0 && !s_travelStallFires.empty()) {
			s_travelStallFires.erase(bot.guid); // journey over: the per-journey cap starts again
		}
		return;
	}
	const int64_t now = OTSYS_TIME();
	auto [it, fresh] = s_travelStallSince.try_emplace(bot.guid, now);
	if (fresh || now - it->second < TRAVEL_STALL_MS) {
		return;
	}
	const int64_t idleS = (now - it->second) / 1000;
	s_travelStallSince.erase(it);
	const uint32_t dest = bot.travelDestTownId;
	uint8_t& fires = s_travelStallFires[bot.guid];
	fires++;
	std::string action;
	if (dest == bot.townId || fires > TRAVEL_RECOVERY_MAX_RESUMES || !hasTravelAccess(bot.townId)) {
		action = "clear";
	} else {
		action = "resume";
	}
	s_travelStallTotal++;
	botlog::debug("[TRAVEL_STALL] bot='{}' guid={} state={} town={} dest={} phase={} idle_s={} fires={} action={} total={} at=({},{},{})",
		bot.name, bot.guid, botStateName(bot.state), bot.townId, dest,
		bot.travelPhase.empty() ? std::string("-") : bot.travelPhase, idleS, fires, action, s_travelStallTotal,
		bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	if (action == "resume") {
		bot.state = BotAIState::IDLE;
		bot.hasWalkTarget = false;
		bot.pendingNavDest.clear();
		startTravel(bot, dest);
		return;
	}
	s_travelStallFires.erase(bot.guid);
	s_travelAfterRecovery.erase(bot.guid);
	bot.travelDestTownId = 0;
	bot.travelPhase.clear();
}

// #270. bot_state_persistence keeps a journey as ai_state=TRAVELING + travel_dest_town_id and
// nothing else: not the phase, not either dock, not the arrival POI (those are startTravel's and
// live in process memory). The restore used to set walk_to_boat with both docks unset, so the next
// tick "boarded" wherever the bot stood (walk_to_boat with no source dock -> at_boat), did not move
// it (no landing), and switched its town to the destination: 127 of 134 restored journeys at one
// boot were more than 30 tiles or a floor from the dock they then inferred. The journey is
// therefore rebuilt from the one thing the restart does keep, the position.
void BotEngine::restoreTravelJourney(BotState& bot, uint32_t destTownId) {
	const int64_t now = OTSYS_TIME();
	const Position at = bot.currentPos;
	s_travelRestored.erase(bot.guid);
	// #296: at the earth hub the journey is mid-crossing. The hub is in no town: syncTownIdToPos called it
	// Venore, and the journey started again from Venore (walk_to_shrine to Venore's portal, from the hub).
	// Go on with the crossing instead: the gem in, the flame out.
	const char* hubSrc = nullptr;
	if (restoreHubCrossing(bot, destTownId, hubSrc)) {
		s_travelRestored[bot.guid] = "cross_at_hub";
		botlog::debug("[TRAVEL_RESTORE] bot='{}' from={} to={} at=({},{},{}) dock=(0,0,0) dockDist=-1 dz=-1 action=cross_at_hub src={}",
			bot.name, bot.townId, destTownId, at.x, at.y, at.z, hubSrc ? hubSrc : "-");
		return;
	}
	syncTownIdToPos(bot); // the origin is where it stands, not its DB home
	const uint32_t fromTown = bot.townId;
	const TravelDockHit destDock = nearestTravelDock(destTownId, at);

	std::string action;
	TravelDockHit dock; // the dock the journey continues from (log only)
	if (destDock.found && destDock.floors == 0 && destDock.cheb <= 10) {
		// The restart caught it on the destination's dock: it has sailed. Resume where the live at_boat
		// leaves a journey -- landed, town switched, walking into town. (Feyrist's travel position is
		// the Thais dock, so a Thais -> Feyrist journey saved at that dock also lands here, which is
		// what boarding would do.)
		bot.state = BotAIState::TRAVELING;
		bot.travelDestTownId = destTownId;
		bot.travelBoatPos = destDock.pos;
		bot.travelSrcBoatPos = Position();
		bot.travelDestVerified = false;
		bot.pendingHuntAfterTravel = false;
		bot.followingCityRoute = false;
		bot.cityRouteWps.clear();
		bot.cityRouteIdx = 0;
		bot.pathFailCount = 0;
		bot.triedRouteSources.clear();
		bot.lastRouteDestination.clear();
		bot.travelSpreadTarget = Position();
		s_travelDestPOI[bot.guid] = destDock.poi;
		s_travelSrcPOI.erase(bot.guid);
		s_travelArriveTarget[bot.guid] = pickTravelArrivalTarget(bot, destTownId);
		s_travelStartTime[bot.guid] = now;
		s_travelTalkStep.erase(bot.guid);
		s_lastRouteEndPos.erase(bot.guid);
		s_routeProgress.erase(bot.guid);
		s_travelFcRecoveryCount.erase(bot.guid);
		if (auto town = g_game().map.towns.getTown(destTownId)) {
			bot.townId = destTownId;
			auto nameIt = travelTownNames_.find(destTownId);
			bot.townName = nameIt != travelTownNames_.end() ? nameIt->second : town->getName();
		}
		bot.travelPhase = "walk_from_boat";
		bot.travelWaitUntil = now + 2000;
		action = "walk_from_dock";
		dock = destDock;
	} else if (fromTown == destTownId) {
		// Already in the destination, past its dock: the journey is over. activateBot left it IDLE.
		action = "arrived";
	} else {
		// Anywhere else (its origin, usually): the journey again from here, exactly as a fresh one.
		startTravel(bot, destTownId);
		if (bot.state == BotAIState::TRAVELING && bot.travelPhase == "walk_to_boat") {
			// startTravel picks boat or carpet at random; a restored bot was walking to one of them,
			// and the nearer is the better guess.
			const TravelDockHit src = nearestTravelDock(bot.townId, at);
			if (src.found) {
				bot.travelSrcBoatPos = src.pos;
				s_travelSrcPOI[bot.guid] = src.poi;
				dock = src;
			}
			action = "walk_to_dock";
		} else if (bot.state == BotAIState::TRAVELING) {
			action = bot.travelPhase == "walk_to_shrine" ? "walk_to_shrine"
				: bot.travelPhase == "at_boat" ? "no_src_dock" : "recovery";
		} else {
			action = "idle";
		}
	}
	if (bot.state == BotAIState::TRAVELING) {
		s_travelRestored[bot.guid] = action;
	}
	botlog::debug("[TRAVEL_RESTORE] bot='{}' from={} to={} at=({},{},{}) dock=({},{},{}) dockDist={} dz={} action={}",
		bot.name, fromTown, destTownId, at.x, at.y, at.z, dock.pos.x, dock.pos.y, dock.pos.z,
		dock.found ? dock.cheb : -1, dock.found ? dock.floors : -1, action);
}

void BotEngine::ensureTravelLanding(BotState& bot, const char* side) {
	if (bot.travelBoatPos.x > 0 || bot.travelDestTownId == 0) {
		return;
	}
	auto [pos, poi] = getTravelPosition(bot.travelDestTownId);
	const char* how = "dock";
	if (pos.x > 0) {
		bot.travelBoatPos = pos;
		s_travelDestPOI[bot.guid] = poi;
	} else if (auto town = g_game().map.towns.getTown(bot.travelDestTownId)) {
		bot.travelBoatPos = town->getTemplePosition();
		how = "temple";
	} else {
		how = "none";
	}
	botlog::debug("[TRAVEL_NO_LANDING] bot='{}' {} town={} -> {} at=({},{},{}) landing={} ({},{},{})", bot.name, side,
		bot.townId, bot.travelDestTownId, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, how,
		bot.travelBoatPos.x, bot.travelBoatPos.y, bot.travelBoatPos.z);
}

// #392: the virtual twin has no short-end ladder (its route walker cannot end short, see
// virtualTickTraveling), so a journey that hibernates mid-ladder -- typically right after a rescue to
// the temple -- used to end with no [TRAVEL_LOOP] result line at all (Reina Axeljink). The hand-off is
// its result: logged here, and the entry dropped (a woken bot starts a fresh ladder; the journey's
// global timeout still bounds the whole journey). Called by hibernateBot.
void BotEngine::travelLoopHandOffToVirtual(BotState& bot) {
	const auto tl = s_travelLoop.find(bot.guid);
	if (tl == s_travelLoop.end()) {
		return;
	}
	if (tl->second.tries > 0 || tl->second.bridgeSinceMs != 0) {
		botlog::debug("[TRAVEL_LOOP] bot='{}' step={} result=hibernated tries={} walked={} rescued={} bridge={} journey_s={} "
			"town={} dest={} at=({},{},{})",
			bot.name, bot.travelPhase.empty() ? std::string("-") : bot.travelPhase, tl->second.tries,
			tl->second.walked ? 1 : 0, tl->second.rescued ? 1 : 0, tl->second.bridgeSinceMs != 0 ? 1 : 0,
			tl->second.journeyMs > 0 ? (OTSYS_TIME() - tl->second.journeyMs) / 1000 : -1, bot.townId,
			bot.travelDestTownId, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	}
	if (tl->second.bridgeSinceMs != 0 && tl->second.bridgeCrossFloor) {
		clearPlannerWalk(bot.guid); // the bridge's planner legs (hibernateBot clears them too; harmless twice)
	}
	s_travelLoop.erase(tl);
}

void BotEngine::noteTravelRestoreResult(BotState& bot, const char* result, const char* side) {
	auto it = s_travelRestored.find(bot.guid);
	if (it == s_travelRestored.end()) {
		return;
	}
	const bool sailed = std::string_view(result) == "sailed";
	if (sailed && it->second.ends_with("+sailed")) {
		return;
	}
	botlog::debug("[TRAVEL_RESTORE] bot='{}' result={} {} action={} town={} dest={} at=({},{},{})", bot.name, result,
		side, it->second, bot.townId, bot.travelDestTownId, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	if (sailed) {
		it->second += "+sailed";
	} else {
		s_travelRestored.erase(it);
	}
}

// #301. A PvP fight (doSelfDefense: COMBAT/FLEEING) interrupts a journey; its travel state stays where
// startTravel put it (the COMBAT status text used to erase it). The journey goes on from where the
// fight left the bot: the walk phases re-plan their route from here (exitCombat dropped the flee
// route), and at_boat, whose talk and boarding happen on the dock, walks back to the dock first when
// the fight moved it away. A bot that hit back is PZ-locked; doTraveling holds it until the lock
// clears (s_journeyPzHold) rather than taking the pz_abort a fresh journey gets. The journey clock
// keeps running: the timeout still bounds the whole journey, fight included.
bool BotEngine::resumeJourneyAfterFight(BotState& bot, const char* side) {
	const auto f = s_fightJourney.find(bot.guid);
	if (f == s_fightJourney.end()) {
		return false;
	}
	const int64_t now = OTSYS_TIME();
	const int64_t fightMs = now - f->second;
	s_fightJourney.erase(f);
	if (bot.travelDestTownId == 0 || bot.travelPhase.empty()) {
		return false;
	}
	const std::string phaseBefore = bot.travelPhase;
	if (bot.travelPhase == "at_boat" && bot.travelSrcBoatPos.x > 0) {
		const auto end = s_lastRouteEndPos.find(bot.guid);
		const Position dock = end != s_lastRouteEndPos.end() ? end->second : bot.travelSrcBoatPos;
		const int32_t dist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(dock.x)),
			std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(dock.y)));
		if (dist > 3 || bot.currentPos.z != dock.z) {
			bot.travelPhase = "walk_to_boat";
			s_travelTalkStep.erase(bot.guid);
			s_lastRouteEndPos.erase(bot.guid);
			bot.travelSpreadTarget = Position();
		}
	}
	bot.state = BotAIState::TRAVELING;
	bot.hasWalkTarget = false;
	bot.currentPOI = nullptr;
	bot.followingCityRoute = false;
	bot.cityRouteWps.clear();
	bot.cityRouteIdx = 0;
	bot.triedRouteSources.clear();
	if (bot.travelPhase != "at_boat" && bot.travelPhase != "teleported") {
		bot.travelWaitUntil = 0;
	}
	s_routeProgress.erase(bot.guid); // a fight is not a stuck walk
	bool pzHold = false;
	if (std::string_view(side) == "live") {
		if (auto player = bot.getPlayer(); player && player->isPzLocked()) {
			s_journeyPzHold[bot.guid] = now;
			pzHold = true;
		}
	}
	const auto at = s_travelArriveTarget.find(bot.guid);
	const auto dp = s_travelDestPOI.find(bot.guid);
	const auto sp = s_travelSrcPOI.find(bot.guid);
	const auto ts = s_travelStartTime.find(bot.guid);
	botlog::debug("[TRAVEL_RESUME] bot='{}' after=fight side={} fight_s={} town={} dest={} phase={}->{} arrive={} dest_poi={} src_poi={} journey_s={} pz_hold={} at=({},{},{})",
		bot.name, side, fightMs / 1000, bot.townId, bot.travelDestTownId, phaseBefore, bot.travelPhase,
		at != s_travelArriveTarget.end() ? at->second : std::string("LOST"),
		dp != s_travelDestPOI.end() ? dp->second : std::string("LOST"),
		sp != s_travelSrcPOI.end() ? sp->second : std::string("-"),
		ts != s_travelStartTime.end() ? (now - ts->second) / 1000 : -1, pzHold ? 1 : 0,
		bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	castLog(bot, fmt::format("TRAVEL: fight over, resuming the journey to town {} ({}){}", bot.travelDestTownId,
		bot.travelPhase, pzHold ? " -- waiting out the PZ lock first" : ""));
	return true;
}

// #301. Every way into TRAVELING writes the journey clock (startTravel, restoreTravelJourney, the wake
// fix in bot_engine.cpp) and only a journey's ends erase it (arrival, timeout, pz_abort, deactivation).
// A travelling bot reaching its handler without one had its journey erased by someone else, which is
// what the COMBAT status text did. Rate-limited, with a running total.
void BotEngine::noteJourneyStateLost(BotState& bot, const char* side) {
	++s_travelStateLostCount;
	const int64_t now = OTSYS_TIME();
	if (now - s_travelStateLostLastLogMs < 10000) {
		return;
	}
	s_travelStateLostLastLogMs = now;
	botlog::debug("[TRAVEL_STATE_LOST] bot='{}' side={} town={} dest={} phase={} missing={}{}{} at=({},{},{}) total={}",
		bot.name, side, bot.townId, bot.travelDestTownId, bot.travelPhase,
		"clock", s_travelDestPOI.contains(bot.guid) ? "" : ",dest_poi", s_travelArriveTarget.contains(bot.guid) ? "" : ",arrive",
		bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, s_travelStateLostCount);
}

bool BotEngine::settleJourneyAtDestination(BotState& bot, const char* side, const char* why) {
	if (bot.state != BotAIState::TRAVELING || bot.travelDestTownId == 0) {
		return false;
	}
	const std::string& phase = bot.travelPhase;
	if (phase != "walk_to_boat" && phase != "at_boat" && phase != "walk_to_shrine") {
		return false; // it has left (or is crossing): the landing, not the town, decides from here
	}
	auto stopWalk = [&]() {
		if (bot.hibernated) {
			return;
		}
		if (auto player = bot.getPlayer(); player && !player->listWalkDir.empty()) {
			player->listWalkDir.clear();
			player->stopEventWalk();
		}
	};
	// #428: on the crossing's landing while still walking to its portal. Roshamuul's `*~carpet:` routes end
	// on the stand beside the carpet; the live walker's last step to it went orthogonally ACROSS the
	// carpet (Kador Bombstrider, round 11), whose MoveEvent dropped it on the Thais temple. The journey
	// went on walking to a stand 1,145 tiles away. The carpet did exactly what the crossing is for.
	if (phase == "walk_to_shrine") {
		const auto c = s_shrineCross.find(bot.guid);
		const Position landing = bot.travelBoatPos;
		if (c != s_shrineCross.end() && landing.x > 0 && bot.currentPos.z == landing.z && travelCheb(bot.currentPos, landing) <= 5
			&& (bot.travelSrcBoatPos.x == 0 || bot.travelSrcBoatPos.z != bot.currentPos.z
				|| travelCheb(bot.currentPos, bot.travelSrcBoatPos) > 10)) {
			s_shrineEarlyCarryTotal++;
			botlog::debug("[SHRINE_CROSS] bot='{}' from={} to={} early_carry side={} why={} at=({},{},{}) landing=({},{},{}) stand=({},{},{}) total={}",
				bot.name, c->second.fromTown, c->second.toTown, side, why, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
				landing.x, landing.y, landing.z, bot.travelSrcBoatPos.x, bot.travelSrcBoatPos.y, bot.travelSrcBoatPos.z,
				s_shrineEarlyCarryTotal);
			stopWalk();
			s_shrineStall.erase(bot.guid);
			finishShrineCrossing(bot, side); // result=crossed; walk_from_boat walks into town from here
			return true;
		}
	}
	// #427: already in the destination. Anastasia Beats (round 11) died walking to Krailos' boat for Thais,
	// respawned on the Thais temple, and the resumed walk_to_boat sailed `town 8 -> 8`.
	const auto town = g_game().map.towns.getTown(bot.travelDestTownId);
	if (!town) {
		return false;
	}
	const Position temple = town->getTemplePosition();
	const int32_t dist = travelCheb(bot.currentPos, temple);
	const int32_t dz = std::abs(static_cast<int32_t>(bot.currentPos.z) - static_cast<int32_t>(temple.z));
	if (dist > JOURNEY_AT_DEST_RADIUS || dz > JOURNEY_AT_DEST_MAX_DZ) {
		return false;
	}
	s_journeyAtDestTotal++;
	const auto then = s_travelThenDest.find(bot.guid);
	botlog::debug("[TRAVEL_AT_DEST] bot='{}' side={} why={} phase={} town={} dest={} then={} at=({},{},{}) temple_dist={} dz={} hunt={} "
		"pending={} -> arrived total={}",
		bot.name, side, why, phase, bot.townId, bot.travelDestTownId, then != s_travelThenDest.end() ? then->second : 0,
		bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, dist, dz, bot.huntScriptId, bot.pendingHuntAfterTravel ? 1 : 0,
		s_journeyAtDestTotal);
	castLog(bot, fmt::format("TRAVEL: already in town {} ({}), journey over", bot.travelDestTownId, why));
	stopWalk();
	closeRoshamuulTrip(bot, "at_dest", side);
	s_shrineCross.erase(bot.guid); // not clearShrineTravel: a second leg (s_travelThenDest) still starts from here
	s_shrineStall.erase(bot.guid);
	s_travelTalkStep.erase(bot.guid);
	s_travelLoop.erase(bot.guid);
	bot.followingCityRoute = false;
	bot.cityRouteWps.clear();
	bot.cityRouteIdx = 0;
	bot.travelWaitUntil = 0;
	bot.townId = bot.travelDestTownId;
	auto nameIt = travelTownNames_.find(bot.travelDestTownId);
	bot.townName = nameIt != travelTownNames_.end() ? nameIt->second : town->getName();
	bot.travelPhase = "arrived"; // the live and virtual "arrived" run the second leg / the pending hunt / IDLE
	return true;
}

void BotEngine::resumeJourneyAfterDeath(BotState& bot) {
	if (bot.state != BotAIState::TRAVELING || bot.travelDestTownId == 0) {
		return;
	}
	const std::string phaseBefore = bot.travelPhase;
	const uint32_t legDest = bot.travelDestTownId;
	const auto thenIt = s_travelThenDest.find(bot.guid);
	const uint32_t finalDest = thenIt != s_travelThenDest.end() ? thenIt->second : legDest;
	// The two-leg journey's FINAL town is where it respawned (a Roshamuul resident on a Venore -> Thais ->
	// Roshamuul trip): the first leg is moot, so the journey ends here too.
	if (finalDest != legDest) {
		if (const auto ft = g_game().map.towns.getTown(finalDest)) {
			const Position temple = ft->getTemplePosition();
			if (travelCheb(bot.currentPos, temple) <= JOURNEY_AT_DEST_RADIUS
				&& std::abs(static_cast<int32_t>(bot.currentPos.z) - static_cast<int32_t>(temple.z)) <= JOURNEY_AT_DEST_MAX_DZ) {
				s_travelThenDest.erase(bot.guid);
				bot.travelDestTownId = finalDest;
			}
		}
	}
	const char* action = "continue";
	if (settleJourneyAtDestination(bot, "live", "death")) {
		action = "arrived";
	} else if (phaseBefore == "walk_to_boat" || phaseBefore == "at_boat" || phaseBefore == "walk_to_shrine") {
		// The journey's source town is the one whose dock / stand it was walking to. Respawned in another
		// town, that walk is 100s of tiles (or a sea) away: plan the journey again from here.
		uint32_t srcTown = 0;
		if (const auto c = s_shrineCross.find(bot.guid); c != s_shrineCross.end()) {
			srcTown = c->second.fromTown;
		} else if (bot.travelSrcBoatPos.x > 0) {
			for (const auto& [tid, list] : travelPositions_) {
				for (const auto& [pos, poi] : list) {
					if (pos == bot.travelSrcBoatPos) {
						srcTown = tid;
						break;
					}
				}
				if (srcTown != 0) {
					break;
				}
			}
		}
		if (srcTown != 0 && bot.townId != 0 && srcTown != bot.townId) {
			s_shrineStall.erase(bot.guid);
			if (finalDest == bot.townId) {
				// Respawned in the final town but off its temple (a far temple POI): the journey is over all
				// the same. startTravel would only say "already in town" and leave the old phase running.
				action = "arrived_town";
				s_travelThenDest.erase(bot.guid);
				closeRoshamuulTrip(bot, "at_dest", "live");
				s_shrineCross.erase(bot.guid);
				bot.followingCityRoute = false;
				bot.cityRouteWps.clear();
				bot.cityRouteIdx = 0;
				bot.travelDestTownId = finalDest;
				bot.travelPhase = "arrived";
			} else {
				// startTravel keeps the hunt (huntScriptId / pendingHuntAfterTravel) and plans the legs again
				// from this town (Roshamuul / Feyrist two-leg rules included).
				action = "replanned";
				startTravel(bot, finalDest);
			}
		}
	}
	botlog::debug("[TRAVEL_RESUME] bot='{}' after=death town={} dest={} final={} phase={}->{} action={} hunt={} at=({},{},{})",
		bot.name, bot.townId, legDest, finalDest, phaseBefore, bot.travelPhase.empty() ? std::string("-") : bot.travelPhase,
		action, bot.huntScriptId, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
}

void BotEngine::doTraveling(BotState& bot) {
	auto player = bot.getPlayer();
	if (!player) return;

	// PZ-blocked: a pz-locked bot cannot board a boat (boat tile is a PZ). Abort travel and go
	// IDLE so the pz-aware reroll keeps it roaming non-PZ space until the 60s lock clears, rather
	// than hanging at the boat-NPC PZ until the 5-min timeout teleports it. No temple teleport
	// here — we just stop and let PZROAM take over.
	if (player->isPzLocked()) {
		// #301: a journey resumed after a fight (the bot hit back, so it is locked) waits the lock out
		// where it stands instead of dropping the journey. Bounded; past it the abort below runs.
		if (auto hold = s_journeyPzHold.find(bot.guid); hold != s_journeyPzHold.end()) {
			if (OTSYS_TIME() - hold->second < g_configManager().getNumber(PZ_LOCKED) + 30000) {
				return;
			}
			botlog::debug("[TRAVEL_RESUME] bot='{}' pz_hold=expired secs={} phase={} dest={} -- pz_abort",
				bot.name, (OTSYS_TIME() - hold->second) / 1000, bot.travelPhase, bot.travelDestTownId);
			s_journeyPzHold.erase(hold);
		}
		castLog(bot, "PZROAM: pz-locked mid-travel — aborting travel, going IDLE");
		noteTravelRestoreResult(bot, "pz_abort", "live");
		closeRoshamuulTrip(bot, "pz_abort", "live");
		clearShrineTravel(bot.guid);
		s_travelStartTime.erase(bot.guid); s_travelDestPOI.erase(bot.guid); s_travelSrcPOI.erase(bot.guid); s_travelArriveTarget.erase(bot.guid);
		s_lastRouteEndPos.erase(bot.guid); s_routeProgress.erase(bot.guid); s_travelFcRecoveryCount.erase(bot.guid);
		s_journeyPzHold.erase(bot.guid); // #301
		if (auto tl = s_travelLoop.find(bot.guid); tl != s_travelLoop.end()) { // #383
			if (tl->second.bridgeSinceMs != 0 && tl->second.bridgeCrossFloor) {
				clearPlannerWalk(bot.guid);
			}
			s_travelLoop.erase(tl);
		}
		if (bot.huntScriptId > 0) { // owner-checked, like the timeout below (#121 review)
			if (auto h = activeHunts_.find(bot.huntScriptId); h != activeHunts_.end() && h->second == bot.guid) {
				activeHunts_.erase(h);
			}
			for (auto& s : huntScripts_) {
				if (s.id == bot.huntScriptId && !s.spawnGroup.empty()) {
					if (auto g = activeSpawnGroups_.find(s.spawnGroup); g != activeSpawnGroups_.end() && g->second == bot.guid) {
						activeSpawnGroups_.erase(g);
					}
					break;
				}
			}
			bot.huntScriptId = 0;
			bot.pendingHuntAfterTravel = false;
		}
		bot.travelDestTownId = 0;
		bot.travelPhase.clear();
		bot.followingCityRoute = false;
		bot.cityRouteWps.clear();
		bot.cityRouteIdx = 0;
		bot.state = BotAIState::IDLE;
		bot.hasWalkTarget = false;
		bot.nextRerollTime = OTSYS_TIME() + uniform_random(5, 15) * 1000;
		return;
	}

	if (!s_journeyPzHold.empty()) {
		if (auto hold = s_journeyPzHold.find(bot.guid); hold != s_journeyPzHold.end()) {
			botlog::debug("[TRAVEL_RESUME] bot='{}' pz_hold=done secs={} phase={} dest={}", bot.name,
				(OTSYS_TIME() - hold->second) / 1000, bot.travelPhase, bot.travelDestTownId);
			s_journeyPzHold.erase(hold);
		}
	}

	// Global travel timeout: 15 minutes max in TRAVELING state
	static constexpr int64_t TRAVEL_TIMEOUT_MS = 300000;  // 5 min
	// #291: a Roshamuul mode-2 leg walks ~410-500 tiles between Chelop's dock and the town, through
	// hunting grounds that keep a bot fighting on the way (live test: one third of depot~boat in 4 min).
	// It gets three times the budget: out = the trip is still open, in = landed on the dock (boat POI).
	int64_t timeoutMs = TRAVEL_TIMEOUT_MS;
	if (const auto r = s_roshTrip.find(bot.guid); r != s_roshTrip.end() ? r->second.mode == 2
		: bot.townId == ROSHAMUUL_TOWN_ID && s_travelDestPOI.count(bot.guid) && s_travelDestPOI[bot.guid] == "boat") {
		timeoutMs = 3 * TRAVEL_TIMEOUT_MS;
	}
	if (!s_travelStartTime.contains(bot.guid)) {
		noteJourneyStateLost(bot, "live"); // #301
	}
	auto& travelStart = s_travelStartTime[bot.guid];
	if (travelStart == 0) travelStart = OTSYS_TIME();
	if (OTSYS_TIME() - travelStart > timeoutMs) {
		castLogError(bot, fmt::format("TRAVEL: Global timeout ({}min), teleporting to temple and going IDLE",
			timeoutMs / 60000));
		noteTravelRestoreResult(bot, "timeout", "live");
		closeRoshamuulTrip(bot, "timeout", "live");
		if (auto c = s_shrineCross.find(bot.guid); c != s_shrineCross.end()) {
			botlog::debug("[SHRINE_CROSS] bot='{}' from={} to={} result=timeout side=live phase={} at=({},{},{})", bot.name,
				c->second.fromTown, c->second.toTown, bot.travelPhase, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		}
		clearShrineTravel(bot.guid);
		trackNavEvent("travel_timeout", bot, 0, "", bot.townId, "travel",
			fmt::format("dest_town={} phase={}", bot.travelDestTownId, bot.travelPhase));
		s_travelStartTime.erase(bot.guid); s_travelDestPOI.erase(bot.guid); s_travelSrcPOI.erase(bot.guid); s_lastRouteEndPos.erase(bot.guid);
		s_travelArriveTarget.erase(bot.guid);
		s_routeProgress.erase(bot.guid);
		s_travelFcRecoveryCount.erase(bot.guid);
		if (auto tl = s_travelLoop.find(bot.guid); tl != s_travelLoop.end()) { // #383
			if (tl->second.tries > 0 || tl->second.bridgeSinceMs != 0) {
				botlog::debug("[TRAVEL_LOOP] bot='{}' step={} result=timeout tries={} walked={} rescued={} at=({},{},{})",
					bot.name, bot.travelPhase, tl->second.tries, tl->second.walked ? 1 : 0, tl->second.rescued ? 1 : 0,
					bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
			}
			if (tl->second.bridgeSinceMs != 0 && tl->second.bridgeCrossFloor) {
				clearPlannerWalk(bot.guid);
			}
			s_travelLoop.erase(tl);
		}
		// Release hunt reservation if this travel was for a pending hunt -- only if THIS bot holds
		// it (#121 review): another bot may have been granted the script or spawn group since.
		if (bot.huntScriptId > 0) {
			if (auto h = activeHunts_.find(bot.huntScriptId); h != activeHunts_.end() && h->second == bot.guid) {
				activeHunts_.erase(h);
			}
			for (auto& s : huntScripts_) {
				if (s.id == bot.huntScriptId && !s.spawnGroup.empty()) {
					if (auto g = activeSpawnGroups_.find(s.spawnGroup); g != activeSpawnGroups_.end() && g->second == bot.guid) {
						activeSpawnGroups_.erase(g);
					}
					break;
				}
			}
			bot.huntScriptId = 0;
			bot.pendingHuntAfterTravel = false;
		}
		teleportToTemple(bot);
		bot.travelDestTownId = 0;
		bot.travelPhase.clear();
		bot.followingCityRoute = false;
		bot.cityRouteWps.clear();
		bot.cityRouteIdx = 0;
		bot.state = BotAIState::IDLE;
		bot.hasWalkTarget = false;
		bot.nextRerollTime = OTSYS_TIME() + uniform_random(10, 30) * 1000;
		return;
	}

	// #287: an in-view travel walk-in first walks the bot back to where it woke (off-screen staging
	// tile -> its virtual position); the phase below then resumes from that tile.
	if (!s_inViewWalkIn.empty() && tickInViewPhaseWalkIn(bot)) {
		return;
	}

	// #427/#428: a journey that has not left re-checks where the bot is (a death, wake, restore or carpet
	// may have put it in the destination already). The phase becomes "arrived" / walk_from_boat.
	if (settleJourneyAtDestination(bot, "live", "tick")) {
		return;
	}

	// #282: Feyrist's shrine crossing (walk_to_shrine, cross_shrine); it ends in walk_from_boat below.
	if (doShrineTravelPhase(bot)) {
		return;
	}

	// Phase 1: Walk to source boat NPC via city route
	if (bot.travelPhase == "walk_to_boat") {
		if (bot.travelSrcBoatPos.x == 0) {
			bot.travelPhase = "at_boat";
			bot.travelWaitUntil = OTSYS_TIME() + uniform_random(3, 10) * 1000LL;
			return;
		}

		// #383: the short-end ladder (see TravelLoop). Its state belongs to THIS journey.
		const int64_t journeyMs = s_travelStartTime[bot.guid];
		auto noteRouteStart = [&]() {
			auto& tl = travelLoopFor(bot.guid, journeyMs);
			tl.routeStartAt = bot.currentPos;
			tl.routeHead = bot.cityRouteIdx < bot.cityRouteWps.size() ? bot.cityRouteWps[bot.cityRouteIdx].pos : Position();
			const auto src = s_lastRouteSource.find(bot.guid);
			tl.routeSrc = src != s_lastRouteSource.end() ? src->second : std::string();
			tl.routeDst = bot.lastRouteDestination;
		};
		auto stopWalk = [&]() {
			if (!player->listWalkDir.empty()) {
				player->listWalkDir.clear();
				player->stopEventWalk();
			}
		};
		auto endBridge = [&](TravelLoop& tl, const char* how, const char* next) {
			botlog::debug("[TRAVEL_LOOP] bot='{}' step=walk_to_boat bridge={} after={}s tries={} at=({},{},{}) head=({},{},{}) -> {}",
				bot.name, how, (OTSYS_TIME() - tl.bridgeSinceMs) / 1000, tl.tries, bot.currentPos.x, bot.currentPos.y,
				bot.currentPos.z, tl.routeHead.x, tl.routeHead.y, tl.routeHead.z, next);
			if (tl.bridgeCrossFloor) {
				clearPlannerWalk(bot.guid); // the planner's legs and hops for this walk
			}
			tl.bridgeSinceMs = 0;
			tl.bridgeFails = 0;
		};
		// The source town's temple (the routes' own POI), through the watcher-hidden rescue jump. The town
		// stays the journey's source: travelSrcBoatPos and the routes are its own, so nothing else changes.
		auto rescueToTemple = [&](TravelLoop& tl, const char* why) -> bool {
			auto town = g_game().map.towns.getTown(bot.townId);
			if (!town || tl.rescued) {
				return false;
			}
			const Position from = bot.currentPos;
			const Position temple = town->getTemplePosition();
			tl.rescued = true;
			tl.routeDst.clear();
			stopWalk();
			bot.followingCityRoute = false;
			bot.cityRouteWps.clear();
			bot.cityRouteIdx = 0;
			bot.triedRouteSources.clear(); // the temple source was tried from out there; from here it is new
			bot.lastRouteDestination.clear();
			bot.travelWaitUntil = 0;
			s_lastRouteEndPos.erase(bot.guid);
			s_routeProgress.erase(bot.guid);
			BOT_RESCUE_TELEPORT(bot, player, temple, true); // may defer while watched; the tick loop holds the bot
			wpRankRoutePos(bot, tl.routeHead, WpRankEv::TELEPORT); // #6: the route head it could not get onto
			bot.currentPos = temple;
			botlog::debug("[TRAVEL_LOOP] bot='{}' step=walk_to_boat rescue why={} from=({},{},{}) temple=({},{},{}) town={} dest={} tries={}",
				bot.name, why, from.x, from.y, from.z, temple.x, temple.y, temple.z, bot.townId, bot.travelDestTownId, tl.tries);
			castLog(bot, fmt::format("TRAVEL: no way to the {} town's routes from ({},{},{}) ({}) -- back to the temple to walk to the boat",
				bot.townName, from.x, from.y, from.z, why));
			return true;
		};
		// Last resort: board from here -- the no-dock fallback (at_boat with no greeting). The journey, and
		// any hunt waiting on it, goes on.
		auto boardInPlace = [&](TravelLoop& tl, const char* why) {
			botlog::debug("[TRAVEL_LOOP] bot='{}' step=walk_to_boat fail why={} tries={} walked={} rescued={} at=({},{},{}) town={} dest={} -> board_in_place",
				bot.name, why, tl.tries, tl.walked ? 1 : 0, tl.rescued ? 1 : 0, bot.currentPos.x, bot.currentPos.y,
				bot.currentPos.z, bot.townId, bot.travelDestTownId);
			castLogError(bot, fmt::format("TRAVEL: cannot reach the boat in {} ({}) -- boarding from here", bot.townName, why));
			stopWalk();
			bot.followingCityRoute = false;
			bot.cityRouteWps.clear();
			bot.cityRouteIdx = 0;
			s_lastRouteEndPos.erase(bot.guid);
			s_travelTalkStep.erase(bot.guid);
			s_travelFcRecoveryCount.erase(bot.guid);
			s_travelLoop.erase(bot.guid);
			bot.travelPhase = "at_boat";
			bot.travelWaitUntil = OTSYS_TIME() + uniform_random(3, 10) * 1000LL;
		};

		// Follow city route FIRST — must complete ALL waypoints before boat check
		if (bot.followingCityRoute) {
			// #383: a route took over (a wake loaded one, or the bridge's replan did): no bridge walk under it.
			if (!s_travelLoop.empty()) {
				if (auto tl = s_travelLoop.find(bot.guid); tl != s_travelLoop.end() && tl->second.bridgeSinceMs != 0) {
					endBridge(tl->second, "superseded", "route");
				}
			}
			// Save last waypoint before followCityRoute clears them on completion
			Position lastRouteWp = bot.cityRouteWps.empty() ? Position() : bot.cityRouteWps.back().pos;
			// #383: and the waypoint it is heading for, the route's head when it has not moved yet.
			const Position headSnapshot = bot.cityRouteIdx < bot.cityRouteWps.size() ? bot.cityRouteWps[bot.cityRouteIdx].pos : Position();
			CityRouteEnd routeEnd;
			bool following = followCityRoute(bot, &routeEnd);
			if (following) return;
			castLog(bot, "TRAVEL: City route to boat complete");
			// #383: ended short of its last waypoint (aborted [ROUTE_TOOFAR], no-progress, or every remaining
			// waypoint skipped): the dock check below cannot pass, and asking for a route again from the same
			// tile is the loop. One rung of the ladder instead.
			const bool reachedEnd = lastRouteWp.x == 0
				|| (bot.currentPos.z == lastRouteWp.z && travelCheb(bot.currentPos, lastRouteWp) <= 3);
			if (!reachedEnd) {
				auto& tl = travelLoopFor(bot.guid, journeyMs);
				tl.tries++;
				s_travelLoopTotal++;
				const bool haveRec = !tl.routeDst.empty();
				const Position head = haveRec ? tl.routeHead : headSnapshot;
				// No record = a route this handler did not start (a wake's): it walked part of the way.
				const bool moved = !haveRec || tl.routeStartAt.z != bot.currentPos.z || travelCheb(tl.routeStartAt, bot.currentPos) > 3;
				const int32_t gap = head.x > 0 ? travelCheb(bot.currentPos, head) : -1;
				const int32_t dz = head.x > 0 ? std::abs(static_cast<int32_t>(bot.currentPos.z) - static_cast<int32_t>(head.z)) : -1;
				const char* why = routeEnd.aborted ? (gap > 200 ? "too_far" : "aborted") : (dz > 0 ? "off_floor" : "skipped");
				const bool bridgeOk = head.x > 0 && gap <= TRAVEL_BRIDGE_MAX_GAP && dz <= TRAVEL_BRIDGE_MAX_DZ
					&& (dz == 0 || zGraphReady_);
				const char* action;
				if (tl.tries >= TRAVEL_LOOP_MAX_TRIES || (tl.tries >= 2 && tl.rescued)) {
					action = "fail";
				} else if (tl.tries == 1 && moved) {
					action = "retry";
				} else if (tl.tries == 1 && !tl.walked && bridgeOk) {
					action = "walk";
				} else if (!tl.rescued) {
					action = "rescue";
				} else {
					action = "fail";
				}
				botlog::debug("[TRAVEL_LOOP] bot='{}' step=walk_to_boat tries={} at=({},{},{}) head=({},{},{}) gap={} dz={} moved={} route={}>{} town={} dest={} -> {} why={} total={}",
					bot.name, tl.tries, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, head.x, head.y, head.z, gap, dz,
					moved ? 1 : 0, haveRec ? tl.routeSrc : std::string("?"), haveRec ? tl.routeDst : bot.lastRouteDestination,
					bot.townId, bot.travelDestTownId, action, why, s_travelLoopTotal);
				const std::string_view act(action);
				if (act == "walk") {
					stopWalk();
					s_lastRouteSource.erase(bot.guid); // the replan names its source itself
					tl.walked = true;
					tl.routeHead = head;
					tl.bridgeSinceMs = OTSYS_TIME();
					tl.bridgeFails = 0;
					tl.bridgeCrossFloor = dz > 0;
					castLog(bot, fmt::format("TRAVEL: walking to the start of the route at ({},{},{}) first ({} tiles, {} floor(s))",
						head.x, head.y, head.z, gap, dz));
					return;
				}
				if (act == "rescue") {
					if (rescueToTemple(tl, why)) {
						return;
					}
					boardInPlace(tl, why); // no temple to go to
					return;
				}
				if (act == "fail") {
					boardInPlace(tl, why);
					return;
				}
				tl.routeDst.clear(); // retry: the next route start records itself; falls through as before
			}
			// Store last waypoint for proximity check (route wps were cleared by followCityRoute)
			if (lastRouteWp.x > 0) {
				s_lastRouteEndPos[bot.guid] = lastRouteWp;
			}
			bot.followingCityRoute = false;
			// Mark this route's source as tried (for smart fallback to next POI)
			auto srcIt = s_lastRouteSource.find(bot.guid);
			if (srcIt != s_lastRouteSource.end() && !srcIt->second.empty()) {
				bot.triedRouteSources.insert(srcIt->second);
				s_lastRouteSource.erase(srcIt);
			} else {
				// Fallback: guess source from current position
				std::string usedSrc = detectNearestPOI(bot.townId, bot.currentPos);
				if (!usedSrc.empty()) {
					bot.triedRouteSources.insert(usedSrc);
				}
			}
			// Fall through to proximity check
		}

		// Use last route waypoint for proximity check (route may end at different z than travelSrcBoatPos)
		Position boatTarget = bot.travelSrcBoatPos;
		auto endPosIt = s_lastRouteEndPos.find(bot.guid);
		if (endPosIt != s_lastRouteEndPos.end()) {
			boatTarget = endPosIt->second;
		} else if (!bot.cityRouteWps.empty()) {
			boatTarget = bot.cityRouteWps.back().pos;
		}

		// Check if arrived near boat NPC (only after route is done or no route active)
		int32_t dist = std::max(
			std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(boatTarget.x)),
			std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(boatTarget.y)));

		if (dist <= 3 && bot.currentPos.z == boatTarget.z) {
			// BOT_LIVENESS_PACK Phase C.6: walk_to_boat tile spread. If another
			// creature is already standing on the exact boat NPC tile, walk one
			// extra step to a nearby safe + unoccupied tile (radius=1 ring) before
			// saying "hi". Captain NPC isInTalkRange default is 4 tiles, so
			// radius=1 is well within range — "hi" still reaches the captain from
			// the spread tile. Reuses the kUnsafeWakeMask filter logic so we
			// reject FC / TELEPORT / DEPOT / MAGICFIELD / move-event tiles.
			// Only fires if bot is exactly on boatTarget (route stopped on the
			// STAND waypoint per commit 99863bf7c). Idempotent — once
			// travelSpreadTarget is set, subsequent ticks skip the scan and use
			// the already-picked tile.
			if (bot.travelSpreadTarget.x == 0 && bot.currentPos == boatTarget) {
				auto isBoatSpreadOccupied = [&](const Position& p) -> bool {
					auto t = g_game().map.getTile(p);
					if (!t) return true;
					if (t->hasFlag(TILESTATE_BLOCKSOLID)) return true;
					if (t->hasFlag(TILESTATE_FLOORCHANGE)) return true;
					if (t->hasFlag(TILESTATE_TELEPORT)) return true;
					if (t->hasFlag(TILESTATE_DEPOT)) return true;
					if (t->hasFlag(TILESTATE_MAGICFIELD)) return true;
					if (g_moveEvents().hasPosition(p)) return true;
					if (auto cs = t->getCreatures(); cs && !cs->empty()) return true;
					return false;
				};
				if (isBoatSpreadOccupied(boatTarget)) {
					// boatTarget itself crowded — scan 8 neighbors at radius 1.
					static const std::pair<int, int> kRing1[] = {
						{-1,-1}, {0,-1}, {1,-1},
						{-1, 0},         {1, 0},
						{-1, 1}, {0, 1}, {1, 1},
					};
					std::vector<Position> picks;
					for (const auto& [dx, dy] : kRing1) {
						Position p(
							static_cast<uint16_t>(static_cast<int32_t>(boatTarget.x) + dx),
							static_cast<uint16_t>(static_cast<int32_t>(boatTarget.y) + dy),
							boatTarget.z);
						if (!isBoatSpreadOccupied(p)) picks.push_back(p);
					}
					if (!picks.empty()) {
						bot.travelSpreadTarget = picks[uniform_random(0, static_cast<int32_t>(picks.size()) - 1)];
						castLog(bot, fmt::format("TRAVEL: Boat tile crowded, spread to ({},{},{})",
							bot.travelSpreadTarget.x, bot.travelSpreadTarget.y, bot.travelSpreadTarget.z));
					}
					// If picks empty: every adjacent tile is also occupied/unsafe.
					// Fall through and stack on boatTarget — Tibia allows stacking
					// in PZ via FLAG_IGNOREBLOCKCREATURE.
				}
			}

			// If we picked a spread target and haven't walked to it yet, walk to it now.
			if (bot.travelSpreadTarget.x != 0 && bot.currentPos != bot.travelSpreadTarget) {
				if (goTo(bot, bot.travelSpreadTarget, 0)) return; // still walking
				// Path failed — accept stacking and fall through.
				bot.travelSpreadTarget = Position();
			}

			// Clear any leftover route/recovery state
			s_travelFcRecoveryCount.erase(bot.guid);
			bot.followingCityRoute = false;
			bot.cityRouteWps.clear();
			bot.cityRouteIdx = 0;
			if (auto tl = s_travelLoop.find(bot.guid); tl != s_travelLoop.end()) { // #383: the ladder's outcome
				if (tl->second.tries > 0) {
					botlog::debug("[TRAVEL_LOOP] bot='{}' step=walk_to_boat result=at_dock tries={} walked={} rescued={} journey_s={}",
						bot.name, tl->second.tries, tl->second.walked ? 1 : 0, tl->second.rescued ? 1 : 0,
						(OTSYS_TIME() - journeyMs) / 1000);
				}
				if (tl->second.bridgeSinceMs != 0 && tl->second.bridgeCrossFloor) {
					clearPlannerWalk(bot.guid);
				}
				s_travelLoop.erase(tl);
			}
			botMoveFaceNpc(bot, player); // #198
			botSayLocal(player, "hi");
			// #227: destination, then yes, then board. #291: Roshamuul mode 1 only greets Bluebear; the
			// teleport to the Roshamuul temple follows the same pause (3 = next boards).
			const auto rosh = s_roshTrip.find(bot.guid);
			const bool hiOnly = rosh != s_roshTrip.end() && rosh->second.inbound && rosh->second.mode == 1;
			s_travelTalkStep[bot.guid] = hiOnly ? 3 : 1;
			bot.travelPhase = "at_boat";
			bot.travelWaitUntil = OTSYS_TIME() + uniform_random(3, 10) * 1000LL;
			castLog(bot, fmt::format("TRAVEL: At boat NPC, saying hi, waiting {}s",
				(bot.travelWaitUntil - OTSYS_TIME()) / 1000));
			return;
		}

		// #383: the bridge walk to the head of a route the bot could not start from where it stood. Same
		// walkers as the in-view travel walk-in (#287): doors on this floor, the scoped planner across floors.
		// Arrived = the same route again from its head; no path / out of time = the rescue.
		if (!bot.followingCityRoute && !s_travelLoop.empty()) {
			if (auto it = s_travelLoop.find(bot.guid); it != s_travelLoop.end() && it->second.bridgeSinceMs != 0) {
				auto& tl = it->second;
				if (tl.journeyMs != journeyMs) { // left over from an earlier journey (or one the wake restarted)
					endBridge(tl, "stale", "route");
					s_travelLoop.erase(it);
					return;
				}
				const Position tgt = tl.routeHead;
				if (bot.currentPos.z == tgt.z && travelCheb(bot.currentPos, tgt) <= 1) {
					stopWalk();
					endBridge(tl, "arrived", "replan");
					// The route that could not be started from out there, from its head. A source that is
					// unknown (or gone) is auto-detected, which from the head is that same POI.
					bool routeFound = !tl.routeDst.empty() && startCityRoute(bot, tl.routeSrc, tl.routeDst);
					if (!routeFound && !tl.routeDst.empty()) {
						routeFound = startCityRoute(bot, "", tl.routeDst);
					}
					if (routeFound) {
						noteRouteStart();
						castLog(bot, fmt::format("TRAVEL: Following city route to {} from its start", bot.lastRouteDestination));
						bot.travelWaitUntil = 0;
						s_routeProgress.erase(bot.guid);
					}
					return; // no route: the start block below asks again next tick, as before
				}
				if (OTSYS_TIME() - tl.bridgeSinceMs > TRAVEL_BRIDGE_MAX_MS) {
					stopWalk();
					endBridge(tl, "timeout", tl.rescued ? "fail" : "rescue");
					if (!rescueToTemple(tl, "bridge_timeout")) {
						boardInPlace(tl, "bridge_timeout");
					}
					return;
				}
				if (!player->listWalkDir.empty()) {
					return; // walking
				}
				const bool started = tl.bridgeCrossFloor && bot.currentPos.z != tgt.z
					? planScopedWalk(bot, tgt, 1)
					: goToWithDoors(bot, tgt, 1);
				if (started) {
					tl.bridgeFails = 0;
					return;
				}
				if (++tl.bridgeFails >= TRAVEL_BRIDGE_MAX_FAILS) {
					endBridge(tl, "nopath", tl.rescued ? "fail" : "rescue");
					if (!rescueToTemple(tl, "bridge_nopath")) {
						boardInPlace(tl, "bridge_nopath");
					}
				}
				return;
			}
		}

		// Try to start city route to "boat" — retry every 5s if failed
		if (!bot.followingCityRoute) {
			// 5-minute stuck safety valve
			auto& walkToBoatProgress = s_routeProgress[bot.guid];
			if (walkToBoatProgress.second == 0 || walkToBoatProgress.first != SIZE_MAX) {
				// #314: the valve only reads its own clock ({SIZE_MAX, t}). Any other entry is a
				// waypoint walker's progress stamp (first = its waypoint index) that a route left
				// behind. It says nothing about how long this bot has gone without a route.
				noteTravelValveReset(bot, "walk_to_boat", walkToBoatProgress);
				walkToBoatProgress = {SIZE_MAX, OTSYS_TIME()};
			}
			int64_t walkToBoatStuck = OTSYS_TIME() - walkToBoatProgress.second;
			if (walkToBoatStuck > 300000) {  // 5 minutes
				if ((bot.tickCounter % 600) == 0) {
					castLogError(bot, fmt::format("STUCK: No route to boat in {} for {:.0f}min — bot suspended",
						bot.townName, walkToBoatStuck / 60000.0));
					trackNavEvent("travel_no_route_boat", bot, 0, "", bot.townId, "travel_to_boat",
						fmt::format("stuck {:.0f}min", walkToBoatStuck / 60000.0));
				}
				return;
			}

			// PZ-locked: reset stuck timer — can't approach boat NPC in PZ
			if (isBotPzLocked(bot)) {
				walkToBoatProgress.second = OTSYS_TIME();
				if ((bot.tickCounter % 600) == 0) {
					castLog(bot, fmt::format("TRAVEL: PZ-locked, waiting for lock to expire before approaching boat ({:.0f}s left)",
						(PZ_LOCK_DURATION * 1000 - (OTSYS_TIME() - bot.lastPvpAttackTime)) / 1000.0));
				}
			}

			if (bot.travelWaitUntil == 0 || OTSYS_TIME() >= bot.travelWaitUntil) {
				// Use the source POI type chosen at travel start (boat or carpet)
				// Auto-detect source (picks closest POI — temple if at temple, depot if at depot)
				std::string srcPOI = s_travelSrcPOI.count(bot.guid) ? s_travelSrcPOI[bot.guid] : "boat";
				bool routeFound = startCityRoute(bot, "", srcPOI);
				if (!routeFound) routeFound = startCityRoute(bot, "", "temple");
				if (routeFound) {
					noteRouteStart(); // #383
					castLog(bot, fmt::format("TRAVEL: Following city route to {}", srcPOI));
					bot.travelWaitUntil = 0;
					s_routeProgress.erase(bot.guid);
				} else {
					if (bot.travelWaitUntil == 0) {
						castLog(bot, "TRAVEL: No city route to boat/carpet/temple, retrying in 5s");
					}
					bot.travelWaitUntil = OTSYS_TIME() + 5000;
				}
			}
		}
		return;
	}

	// Phase 2: At boat NPC, waiting before teleport
	if (bot.travelPhase == "at_boat") {
		if (OTSYS_TIME() < bot.travelWaitUntil) return;

		// #227: the rest of the captain dialogue, the way a player books a passage -- "hi" (said on
		// arrival), then the destination, then "yes" -- each after a reading pause. The captain may
		// well act on the "yes" itself (charge the fare and move the bot); the board below still
		// runs and lands on the travel position, so the journey's outcome never depends on whether
		// the NPC knows that destination, the bot can pay, or the NPC answers bots at all.
		if (auto talkIt = s_travelTalkStep.find(bot.guid); talkIt != s_travelTalkStep.end() && talkIt->second < 3) {
			if (talkIt->second == 1) {
				std::string dest;
				if (auto destTown = g_game().map.towns.getTown(bot.travelDestTownId)) {
					dest = destTown->getName();
				}
				std::transform(dest.begin(), dest.end(), dest.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				// #420: the keyword the captain here actually serves for this town (npc_travel_keywords.csv):
				// Rathleton is `oramond` to every captain. None = the town name, as before (served=0, board).
				std::string served;
				const auto npc = travelDockNpc(player->getPosition(), bot.travelDestTownId, served);
				if (!served.empty()) {
					dest = served;
				}
				s_travelTalkInfo[bot.guid] = { bot.townId, bot.travelDestTownId, OTSYS_TIME(), npc ? npc->getName() : std::string(),
					dest, !served.empty() };
				if (!dest.empty()) {
					botMoveFaceNpc(bot, player);
					botSayToNpc(player, dest); // NPC channel (botSayToNpc)
				}
				talkIt->second = 2;
				bot.travelWaitUntil = OTSYS_TIME() + uniform_random(2, 4) * 1000LL;
				castLog(bot, fmt::format("TRAVEL: told the captain '{}' (served={})", dest, served.empty() ? 0 : 1));
				return;
			}
			botSayToNpc(player, "yes"); // NPC channel (botSayToNpc)
			talkIt->second = 3;
			bot.travelWaitUntil = OTSYS_TIME() + uniform_random(1, 2) * 1000LL;
			castLog(bot, "TRAVEL: said 'yes' to the captain");
			return;
		}
		if (auto talkIt = s_travelTalkStep.find(bot.guid); talkIt != s_travelTalkStep.end()) {
			// Closed-loop signal: did the captain move the bot before the board? (>10 tiles from the
			// dock it greeted at = the NPC's own travel fired.)
			const Position dockAt = s_lastRouteEndPos.count(bot.guid) ? s_lastRouteEndPos[bot.guid] : bot.travelSrcBoatPos;
			const int32_t moved = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(dockAt.x)),
				std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(dockAt.y)));
			const auto rosh = s_roshTrip.find(bot.guid);
			const bool hiOnly = rosh != s_roshTrip.end() && rosh->second.inbound && rosh->second.mode == 1;
			// #420: from = the town the talk started in; npc / say / served = what was asked and whether that
			// NPC serves it (served=0 trips board by design; served=1 with npcMoved=0 is the regression).
			uint32_t fromTown = bot.townId;
			std::string npcName = "-", said = "-";
			int servedFlag = -1; // -1: no destination line (a hi-only leg)
			if (auto ti = s_travelTalkInfo.find(bot.guid); ti != s_travelTalkInfo.end()) {
				if (ti->second.destTown == bot.travelDestTownId && OTSYS_TIME() - ti->second.atMs < 120000) {
					fromTown = ti->second.fromTown;
					npcName = ti->second.npc.empty() ? "-" : ti->second.npc;
					said = ti->second.said;
					servedFlag = ti->second.served ? 1 : 0;
					(ti->second.served ? s_travelTalkServedTotal : s_travelTalkUnservedTotal)++;
				}
				s_travelTalkInfo.erase(ti);
			}
			botlog::debug("[TRAVEL_TALK] {} {} town {} -> {} npc='{}' say='{}' served={} npcMoved={} ({} tiles from the dock) servedTotal={} unservedTotal={}",
				player->getName(), hiOnly ? "hi" : "hi/destination/yes", fromTown, bot.travelDestTownId, npcName, said,
				servedFlag, moved > 10 ? 1 : 0, moved, s_travelTalkServedTotal, s_travelTalkUnservedTotal);
			s_travelTalkStep.erase(talkIt);
		}

		// Teleport to destination boat position. #270: never board without a landing -- the town
		// switch below would otherwise move the bot's town and not the bot.
		ensureTravelLanding(bot, "live");
		if (bot.travelBoatPos.x > 0) {
			// Spiral only (route = nullptr): the boat position is DB-sourced with no route
			// context to rewind through, and docks are legitimately PZ.
			Position landing = safeTeleportLanding(bot, bot.travelBoatPos, nullptr, nullptr, "boatDock");
			// #275: a passage the captain did not already run (he moves the passenger himself and
			// sends the effects, modules.lua) must look like one: the NPC travel teleport effect at
			// both ends, not a silent vanish from the dock and a silent pop-in at the far one.
			const Position boardFrom = player->getPosition();
			const bool boardMoves = boardFrom.z != landing.z
				|| std::max(std::abs(static_cast<int32_t>(boardFrom.x) - static_cast<int32_t>(landing.x)),
				            std::abs(static_cast<int32_t>(boardFrom.y) - static_cast<int32_t>(landing.y))) > 10;
			if (s_inViewGuardOn && boardMoves) {
				g_game().addMagicEffect(boardFrom, CONST_ME_TELEPORT);
			}
			BOT_TELEPORT(player, landing, true);
			if (s_inViewGuardOn && boardMoves) {
				g_game().addMagicEffect(landing, CONST_ME_TELEPORT);
				s_inView60s.boardFx++;
			}
			bot.currentPos = landing;
			castLog(bot, fmt::format("TRAVEL: Teleported to destination boat at ({},{},{})",
				landing.x, landing.y, landing.z));
			noteTravelRestoreResult(bot, "sailed", "live");
		}

		// Update bot's current town for navigation (do NOT change player->town — preserve DB town for death)
		auto town = g_game().map.towns.getTown(bot.travelDestTownId);
		if (town) {
			bot.townId = bot.travelDestTownId;
			auto nameIt = travelTownNames_.find(bot.travelDestTownId);
			bot.townName = nameIt != travelTownNames_.end() ? nameIt->second : town->getName();
		}

		closeRoshamuulTrip(bot, "landed", "live"); // #291

		// Clear any stale city route state from walk_to_boat
		bot.followingCityRoute = false;
		bot.cityRouteWps.clear();
		bot.cityRouteIdx = 0;
		bot.pathFailCount = 0;

		bot.travelDestVerified = false;
		bot.travelPhase = "walk_from_boat";
		bot.travelWaitUntil = OTSYS_TIME() + 2000; // brief pause after teleport
		return;
	}

	// Phase 2.5: Bot woke up at the destination boat tile with travelPhase="teleported".
	// This phase only exists in the virtual simulator (virtualAdvanceTraveling line 2987-2993)
	// — live at_boat skips it and goes straight to walk_from_boat after the teleport. When a
	// hibernated bot's virtual sim has advanced at_boat → teleported and the player approaches
	// within the 2-5s "settling" window, the pre-wake hook materializes the bot here with
	// no live-AI handler. Bridge to walk_from_boat so the depot route can start.
	if (bot.travelPhase == "teleported") {
		if (OTSYS_TIME() < bot.travelWaitUntil) return;
		bot.travelDestVerified = false;
		bot.travelPhase = "walk_from_boat";
		bot.travelWaitUntil = OTSYS_TIME() + 2000;
		return;
	}

	// Phase 3: Walk from destination boat to depot via city route (no fallbacks)
	if (bot.travelPhase == "walk_from_boat") {
		if (OTSYS_TIME() < bot.travelWaitUntil) return;

		// STEP 1: Verify destination ONCE (before starting any route)
		if (!bot.travelDestVerified) {
			// Use the position we actually teleported to — don't re-randomize
		Position destBoat = bot.travelBoatPos;
			if (destBoat.x > 0) {
				int32_t distToDestBoat = std::max(
					std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(destBoat.x)),
					std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(destBoat.y)));
				if (distToDestBoat > 10 || bot.currentPos.z != destBoat.z) {
					// NOT at destination — retry full origin city route
					castLog(bot, fmt::format(
						"TRAVEL: Not at destination boat (dist={}, z={}/{}), retrying origin route",
						distToDestBoat, bot.currentPos.z, destBoat.z));
					bot.followingCityRoute = false;
					bot.cityRouteWps.clear();
					bot.cityRouteIdx = 0;
					bot.travelPhase = "walk_to_boat";
					bot.travelWaitUntil = OTSYS_TIME() + 5000;
					return;
				}
			}
			bot.travelDestVerified = true;
			castLog(bot, "TRAVEL: Destination verified, starting boat->depot route");
		}

		// STEP 2: Follow city route boat->depot
		if (bot.followingCityRoute) {
			bool following = followCityRoute(bot);
			if (following) return;
			castLog(bot, "TRAVEL: City route to depot complete");
			bot.followingCityRoute = false;
			bot.travelPhase = "arrived";
			return;
		}

		// STEP 3: Try starting city route boat->depot (retry every 5s)
		// 5-minute stuck safety valve: if no route found after 5min, suspend pathfinding
		auto& travelProgress = s_routeProgress[bot.guid];
		if (travelProgress.second == 0 || travelProgress.first != SIZE_MAX) {
			noteTravelValveReset(bot, "walk_from_boat", travelProgress); // #314, as walk_to_boat
			travelProgress = {SIZE_MAX, OTSYS_TIME()};
		}
		int64_t travelStuckDuration = OTSYS_TIME() - travelProgress.second;
		if (travelStuckDuration > 300000) {  // 5 minutes
			if ((bot.tickCounter % 600) == 0) {
				castLogError(bot, fmt::format("STUCK: No route boat->depot in {} for {:.0f}min — bot suspended",
					bot.townName, travelStuckDuration / 60000.0));
			}
			return;  // Don't retry pathfinding
		}

		// PZ-locked: reset stuck timer — can't reach depot in PZ
		if (isBotPzLocked(bot)) {
			travelProgress.second = OTSYS_TIME();
			if ((bot.tickCounter % 600) == 0) {
				castLog(bot, fmt::format("TRAVEL: PZ-locked, waiting for lock to expire before depot ({:.0f}s left)",
					(PZ_LOCK_DURATION * 1000 - (OTSYS_TIME() - bot.lastPvpAttackTime)) / 1000.0));
			}
		}

		if (bot.travelWaitUntil == 0 || OTSYS_TIME() >= bot.travelWaitUntil) {
			// Use the POI type that was chosen when the travel was initiated (boat or carpet)
			std::string arrivalPOI = travelArrivalPOI(bot, "live"); // #244: inferred, not "boat", after a restore
			// BOT_TRAVEL_ARRIVE_MIX. The rolled destination is tried FIRST; everything below it is
			// the pre-existing chain, unchanged. That ordering is what makes this safe: the new
			// attempt is strictly prepended, and depot resolves in all 18 towns, so "a bot always
			// arrives somewhere" still holds by construction.
			const std::string target = s_travelArriveTarget.count(bot.guid)
				? s_travelArriveTarget[bot.guid] : std::string("depot");
			bool routeFound = false;
			if (target != "depot") {
				routeFound = startCityRoute(bot, arrivalPOI, target);
				if (!routeFound) {
					routeFound = startCityRoute(bot, "", target);
				}
				if (routeFound) {
					noteTravelArrivalClass(target);
					castLog(bot, fmt::format("TRAVEL: arriving at '{}' (rolled) via {}", target, arrivalPOI));
				} else {
					// Nothing to resolve to — the 9 shop-less towns land here. Fall through to the
					// depot chain and count it, so the telemetry can show how much of the
					// configured split the authored data is actually able to honour.
					s_arriveFallbackCount++;
					castLog(bot, fmt::format("TRAVEL: no route to rolled '{}' — falling back to depot", target));
				}
			}
			if (!routeFound) routeFound = startCityRoute(bot, arrivalPOI, "depot");
			if (!routeFound) routeFound = startCityRoute(bot, arrivalPOI, "temple");
			if (!routeFound) routeFound = startCityRoute(bot, "", "depot");
			if (!routeFound) routeFound = startCityRoute(bot, "", "temple");
			if (routeFound) {
				if (target == "depot") {
					noteTravelArrivalClass(target);
				}
				castLog(bot, fmt::format("TRAVEL: Following {} route to depot/temple", arrivalPOI));
				bot.travelWaitUntil = 0;
				s_routeProgress.erase(bot.guid);
			} else {
				if (bot.travelWaitUntil == 0) {
					castLog(bot, "TRAVEL: No city route to depot/temple, retrying in 5s");
				}
				bot.travelWaitUntil = OTSYS_TIME() + 5000;
			}
		}
		return;
	}

	// Phase 4: Arrived at destination
	if (bot.travelPhase == "arrived") {
		s_routeProgress.erase(bot.guid);
		// Captured BEFORE the erases below — the depot-locker block at the end of this handler
		// needs to know what this journey was heading for, and by then the entry is gone.
		const bool arrivedAtDepot = !s_travelArriveTarget.count(bot.guid)
			|| s_travelArriveTarget[bot.guid] == "depot";
		s_travelStartTime.erase(bot.guid); s_travelDestPOI.erase(bot.guid); s_travelSrcPOI.erase(bot.guid); s_lastRouteEndPos.erase(bot.guid);
		s_travelArriveTarget.erase(bot.guid);
		s_travelFcRecoveryCount.erase(bot.guid);
		castLog(bot, fmt::format("TRAVEL: Arrived at town {}", bot.townId));
		noteTravelRestoreResult(bot, "arrived", "live");

		// #282: the first leg of a two-leg Feyrist journey; the second starts from here. Before the
		// hunt hand-off: a hunt this journey was made for begins at the final destination.
		if (auto then = s_travelThenDest.find(bot.guid); then != s_travelThenDest.end()) {
			const uint32_t next = then->second;
			s_travelThenDest.erase(then);
			if (next != bot.townId) {
				botlog::debug("[SHRINE_VIA] bot='{}' leg2 from={} to={} side=live", bot.name, bot.townId, next);
				startTravel(bot, next);
				if (bot.state == BotAIState::TRAVELING) {
					return;
				}
			}
		}

		// If pending hunt, start it
		if (bot.pendingHuntAfterTravel && bot.huntScriptId > 0) {
			bot.pendingHuntAfterTravel = false;
			bot.travelPhase.clear();
			bot.travelDestTownId = 0;
			beginHuntPhase(bot, HuntPhase::PREPARING);
			return;
		}

		// Clear travel state — transition to IDLE (no dwell)
		bot.travelPhase.clear();
		bot.travelDestTownId = 0;
		bot.hasWalkTarget = false;
		bot.currentPOI = nullptr;

		// Clear stale depot state from previous town
		s_depotLockerRerollTime.erase(bot.guid);
		s_depotDwellWalkTarget.erase(bot.guid);
		s_depotDwellWalkFails.erase(bot.guid);
		bot.hasDepotTarget = false;
		clearDepotBlacklist(bot.guid);

		// Find depot locker to walk to (handled by doIdle depot-walk logic).
		// BOT_TRAVEL_ARRIVE_MIX: only when this journey was actually heading for the depot.
		// findReachableDepotLocker scans +-11 tiles, so after a temple or shop arrival it usually
		// finds nothing and degrades to plain IDLE anyway — but banks and shops frequently sit
		// within 11 tiles of a depot, and without this guard those arrivals would immediately
		// beeline to the locker, silently cancelling the roll that sent them there.
		Position lockerPos = arrivedAtDepot ? findReachableDepotLocker(bot) : Position();
		if (lockerPos.x > 0) {
			bot.hasDepotTarget = true;
			bot.idleDepotTarget = lockerPos;
			s_depotWalkRetries[bot.guid] = 0;
			castLog(bot, fmt::format("TRAVEL: Walking to depot locker at ({},{},{})",
				lockerPos.x, lockerPos.y, lockerPos.z));
		}
		bot.state = BotAIState::IDLE;
		bot.nextRerollTime = OTSYS_TIME() + g_configManager().getNumber(BOT_DWELL_POST_TRAVEL_SEC) * 1000;
	}
}


// ============================================================================
// #282: Feyrist's elemental-shrine crossing
// ----------------------------------------------------------------------------
// Feyrist has no harbour. A player enters an elemental portal in a mainland temple (shrine_entrance
// .lua: 13 towns x 4 elements, each lands at that element's hub and stamps ShrineEntrance = the
// town's index), uses the element's gem on the hub shrine (gems.lua) and lands in Feyrist. Back:
// Feyrist's exit shrine (feyrist_exit.lua) returns to the hub, whose flames drop the player in the
// ShrineEntrance town (shrine_exit.lua). travel_positions.csv used to list Feyrist at the Thais BOAT
// dock, so bots sailed Thais -> Thais and the town auto-detect left them standing in Thais (#282).
//
// A journey with Feyrist at one end now runs: walk_to_shrine (the town's `*~shrine:` route to its
// "<Town> Shrine" stand) -> cross_shrine (the list below, walked by followCityRoute live and by
// virtualTickCityRoute in the twin) -> walk_from_boat (`shrine~depot|temple:` from the landing).
// The server scripts do the moving, exactly as for a player; if they do not (a script refused, the
// bot was pushed off a tile), the crossing still ends on the landing, as boarding a boat always does.
// ============================================================================

uint32_t BotEngine::nearestPortalTown(const Position& p) const {
	uint32_t best = 0;
	int32_t bestD = INT32_MAX;
	for (const uint32_t id : kShrineTownOrder) {
		if (shrineStand(id).x == 0 || getTravelPosition(id).first.x == 0) {
			continue; // no portal data, or no dock to boat to/from
		}
		auto t = g_game().map.towns.getTown(id);
		if (!t) {
			continue;
		}
		const Position tp = t->getTemplePosition();
		const int32_t d = std::max(std::abs(static_cast<int32_t>(p.x) - static_cast<int32_t>(tp.x)),
			std::abs(static_cast<int32_t>(p.y) - static_cast<int32_t>(tp.y)));
		if (d < bestD) {
			bestD = d;
			best = id;
		}
	}
	return best;
}

std::vector<Waypoint> BotEngine::buildShrineCrossing(uint32_t fromTown, uint32_t toTown) const {
	std::vector<Waypoint> out;
	auto add = [&](WaypointType type, const Position& pos, uint16_t itemId = 0, std::string extra = {}) {
		Waypoint w;
		w.type = type;
		w.pos = pos;
		w.itemId = itemId;
		w.extraData = std::move(extra);
		w.isWalkOnFc = isWalkOnFcTile(pos);
		out.push_back(std::move(w));
	};
	if (fromTown == ROSHAMUUL_TOWN_ID) {
		// #291: Roshamuul's temple carpet (roshamuul_carpet.lua aid 4256) drops the passenger on the Thais
		// temple. The `*~carpet:` routes end on the stand beside it, so the crossing is one step.
		if (auto thais = g_game().map.towns.getTown(THAIS_TOWN_ID)) {
			add(WaypointType::STAND, kRoshamuulCarpet);
			add(WaypointType::NODE, thais->getTemplePosition());
		}
		return out;
	}
	const bool inbound = toTown == FEYRIST_TOWN_ID;
	const uint32_t mainland = inbound ? fromTown : toTown;
	int32_t idx = -1;
	for (size_t i = 0; i < std::size(kShrineTownOrder); ++i) {
		if (kShrineTownOrder[i] == mainland) {
			idx = static_cast<int32_t>(i);
		}
	}
	if (idx < 0) {
		return out;
	}
	// The same shapes as the authored Feyrist routes PR #234 verified live (town_26.csv before #282).
	if (inbound) {
		add(WaypointType::STAND, kShrineEarthEntrance[idx]); // shrine_entrance.lua -> earth hub
		add(WaypointType::STAND, kEarthHubStand);
		add(WaypointType::USE_WITH, kEarthShrineUse, EARTH_GEM_ITEM_ID); // gems.lua -> Feyrist
		add(WaypointType::NODE, kFeyristShrineLanding);
	} else {
		add(WaypointType::USE_WITH, kFeyristExitShrine); // feyrist_exit.lua -> earth hub
		add(WaypointType::NODE, kFeyristShrineLanding);
		// shrine_return:<n> stamps ShrineEntrance before the flame is stepped on (followWaypoints).
		add(WaypointType::STAND, kEarthHubExitFlame, 0, fmt::format("shrine_return:{}", idx + 1));
		add(WaypointType::STAND, kShrineExitLanding[idx]);
	}
	return out;
}

void BotEngine::clearShrineTravel(uint32_t guid) {
	s_shrineCross.erase(guid);
	s_shrineStall.erase(guid);
	s_travelThenDest.erase(guid);
}

// #334: a crossing waypoint that is a portal (a stand whose next waypoint is the portal's far side) only
// carries a player who STEPS ON it. A bot can be placed on the tile without stepping: a restart restores
// it on the tile the virtual twin snapped it to (the twin walks one crossing waypoint per 5 s), and a wake
// materialises it there. Standing on it, the stand "arrives" at once, the next waypoint is the far side
// (Kazordoon's earth portal -> the earth hub is 324 tiles), followWaypoints aborts the route as too far
// ([ROUTE_TOOFAR]), and after three resumes the crossing ended in the fallback teleport. Every live
// result=fallback in the 3 days before the fix was this (4 restored bots on Carlin, Kazordoon, Svargrond
// entrances). So step off to a free neighbour first; the route's stand then walks back on, and the
// portal's MoveEvent carries the bot as it carries a player. The virtual twin needs nothing: it snaps
// positions and never runs a MoveEvent.
static bool stepOffCrossingPortal(BotState& bot, const std::vector<Waypoint>& wps, size_t idx, const char* side) {
	if (bot.hibernated || idx >= wps.size() || wps[idx].type != WaypointType::STAND || bot.currentPos != wps[idx].pos) {
		return false;
	}
	if (idx + 1 < wps.size()) {
		const Position& next = wps[idx + 1].pos;
		const int32_t legLen = std::max(std::abs(static_cast<int32_t>(next.x) - static_cast<int32_t>(wps[idx].pos.x)),
			std::abs(static_cast<int32_t>(next.y) - static_cast<int32_t>(wps[idx].pos.y)));
		if (next.z == wps[idx].pos.z && legLen <= 10) {
			return false; // the next waypoint is a walk, not the portal's far side
		}
	}
	auto player = bot.getPlayer();
	if (!player) {
		return false;
	}
	static constexpr Direction kDirs[] = { DIRECTION_SOUTH, DIRECTION_EAST, DIRECTION_WEST, DIRECTION_NORTH,
		DIRECTION_SOUTHEAST, DIRECTION_SOUTHWEST, DIRECTION_NORTHEAST, DIRECTION_NORTHWEST };
	const Position from = player->getPosition();
	for (const Direction dir : kDirs) {
		const Position to = getNextPosition(dir, from);
		const auto tile = g_game().map.getTile(to);
		if (!tile || tile->hasFlag(TILESTATE_FLOORCHANGE) || tile->hasFlag(TILESTATE_TELEPORT)) {
			continue;
		}
		if (g_game().internalMoveCreature(player, dir, 0) == RETURNVALUE_NOERROR && player->getPosition() != from) {
			bot.currentPos = player->getPosition();
			bot.lastPos = bot.currentPos;
			botlog::debug("[SHRINE_CROSS] bot='{}' step_off wp {}/{} ({},{},{}) -> ({},{},{}) side={}", bot.name, idx + 1,
				wps.size(), from.x, from.y, from.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, side);
			return true;
		}
	}
	botlog::debug("[SHRINE_CROSS] bot='{}' step_off wp {}/{} ({},{},{}) blocked side={}", bot.name, idx + 1, wps.size(),
		from.x, from.y, from.z, side);
	return false;
}

// #296: a crossing's USE_WITH (the small emerald on the earth shrine, the Feyrist exit shrine) aims at the
// shrine ITEM, but the server resolves a use target to the tile's top creature first (STACKPOS_USETARGET),
// so a body standing ON the shrine tile turns the gem into a use on that body: gems.lua finds no aid 15003
// and nothing happens. The route then stands on the landing waypoint 566 tiles away ([ROUTE_TOOFAR]), the
// resume re-loads the hub stand, the same use fails again, and after three resumes the crossing ended in
// the fallback teleport. Every live result=fallback of 2026-12-02/03 (Kihra Arrington, Gin Darkgrove; Kaan
// Bloodoath crossed on his third try) was this: a bot loaded at boot ON (32973,32226,7), where the virtual
// twin used to park a bot on a USE_WITH waypoint (virtualTickCityRoute now rests it beside the target),
// still standing there as the restored crosser arrived. A bot body is moved to a free neighbour; anything
// else (a real player, a monster) is waited for, as a player would. Returns false only for that wait.
static bool clearCrossingUseTile(BotState& bot, const std::vector<Waypoint>& wps, size_t idx, ShrineCrossing& cross,
	const char* side) {
	if (bot.hibernated) {
		return true; // the twin never runs the use
	}
	const Waypoint* use = nullptr;
	for (size_t i = idx; i < wps.size() && i <= idx + 1; ++i) {
		if (wps[i].type == WaypointType::USE_WITH) {
			use = &wps[i];
			break;
		}
	}
	if (!use) {
		return true;
	}
	const auto tile = g_game().map.getTile(use->pos);
	if (!tile || !tile->getCreatures()) {
		return true;
	}
	std::vector<std::shared_ptr<Creature>> bodies;
	for (const auto& c : *tile->getCreatures()) {
		if (c && !c->isRemoved() && c != bot.getPlayer()) {
			bodies.push_back(c);
		}
	}
	bool clear = true;
	static constexpr Direction kDirs[] = { DIRECTION_NORTH, DIRECTION_WEST, DIRECTION_EAST, DIRECTION_NORTHWEST,
		DIRECTION_NORTHEAST, DIRECTION_SOUTHWEST, DIRECTION_SOUTHEAST, DIRECTION_SOUTH };
	for (const auto& c : bodies) {
		const auto other = c->getPlayer();
		bool moved = false;
		if (other && other->isBotPlayer()) {
			const Position from = other->getPosition();
			for (const Direction dir : kDirs) {
				const Position to = getNextPosition(dir, from);
				if (to == bot.currentPos) {
					continue;
				}
				const auto t = g_game().map.getTile(to);
				if (!t || t->hasFlag(TILESTATE_FLOORCHANGE) || t->hasFlag(TILESTATE_TELEPORT)) {
					continue;
				}
				bool isRouteTile = false;
				for (const auto& w : wps) {
					if (w.pos == to) {
						isRouteTile = true;
						break;
					}
				}
				if (isRouteTile) {
					continue; // never onto the stand, the flame or a portal of this crossing
				}
				if (g_game().internalMoveCreature(other, dir, 0) == RETURNVALUE_NOERROR && other->getPosition() != from) {
					moved = true;
					botlog::debug("[SHRINE_CROSS] bot='{}' from={} to={} use_tile_cleared mover='{}' ({},{},{}) -> ({},{},{}) side={}",
						bot.name, cross.fromTown, cross.toTown, other->getName(), from.x, from.y, from.z, other->getPosition().x,
						other->getPosition().y, other->getPosition().z, side);
					break;
				}
			}
		}
		if (!moved) {
			clear = false;
			if (!cross.useBlockedLogged) {
				cross.useBlockedLogged = true;
				botlog::debug("[SHRINE_CROSS] bot='{}' from={} to={} use_blocked by='{}' bot={} at=({},{},{}) side={} -> waiting",
					bot.name, cross.fromTown, cross.toTown, c->getName(), other && other->isBotPlayer() ? 1 : 0, use->pos.x,
					use->pos.y, use->pos.z, side);
			}
		}
	}
	return clear;
}

void BotEngine::beginShrineCrossing(BotState& bot, const char* side) {
	auto it = s_shrineCross.find(bot.guid);
	if (it == s_shrineCross.end()) {
		// Lost its crossing record (e.g. woken from a state this process never planned): no crossing
		// to walk, so finish on the landing.
		finishShrineCrossing(bot, side);
		return;
	}
	s_shrineStall.erase(bot.guid); // #428: at the stand; the walk ladder is done
	bot.cityRouteWps = buildShrineCrossing(it->second.fromTown, it->second.toTown);
	bot.cityRouteIdx = 0;
	bot.followingCityRoute = !bot.cityRouteWps.empty();
	bot.lastRouteDestination = "shrine.crossing";
	s_lastRouteSource[bot.guid] = "shrine";
	s_routeWpTimer.erase(bot.guid);
	s_routeProgress.erase(bot.guid);
	resetTpRewindBudget(bot.guid);
	it->second.startedAt = OTSYS_TIME();
	bot.travelPhase = "cross_shrine";
	stepOffCrossingPortal(bot, bot.cityRouteWps, 0, side); // #334: restored standing on the portal
	castLog(bot, fmt::format("TRAVEL: crossing ({}) {} -> {} ({} waypoints, {})", crossingRoutePOI(it->second), it->second.fromTown,
		it->second.toTown, bot.cityRouteWps.size(), side));
}

void BotEngine::finishShrineCrossing(BotState& bot, const char* side) {
	const int64_t now = OTSYS_TIME();
	ShrineCrossing c;
	s_shrineStall.erase(bot.guid); // #428
	if (auto it = s_shrineCross.find(bot.guid); it != s_shrineCross.end()) {
		c = it->second;
		s_shrineCross.erase(it);
	} else {
		c.fromTown = bot.townId;
		c.toTown = bot.travelDestTownId;
	}
	const Position landing = bot.travelBoatPos;
	const Position at = bot.currentPos;
	const int32_t dist = std::max(std::abs(static_cast<int32_t>(at.x) - static_cast<int32_t>(landing.x)),
		std::abs(static_cast<int32_t>(at.y) - static_cast<int32_t>(landing.y)));
	const bool crossed = landing.x > 0 && at.z == landing.z && dist <= 5;
	const char* result = crossed ? "crossed" : landing.x > 0 ? "fallback" : "no_landing";
	if (!crossed && landing.x > 0) {
		// The scripts did not carry it (or it was knocked off the crossing): end where the crossing
		// ends, as boarding a boat does, with the shrine's teleport effect at both ends when awake.
		if (auto player = bot.getPlayer(); player && !bot.hibernated) {
			const Position from = player->getPosition();
			const Position dst = safeTeleportLanding(bot, landing, nullptr, nullptr, "shrineLanding");
			g_game().addMagicEffect(from, CONST_ME_TELEPORT);
			BOT_TELEPORT(player, dst, true);
			g_game().addMagicEffect(dst, CONST_ME_TELEPORT);
			bot.currentPos = dst;
		} else {
			bot.currentPos = landing;
		}
	}
	if (auto town = g_game().map.towns.getTown(c.toTown)) {
		bot.townId = c.toTown;
		auto nameIt = travelTownNames_.find(c.toTown);
		bot.townName = nameIt != travelTownNames_.end() ? nameIt->second : town->getName();
	}
	bot.followingCityRoute = false;
	bot.cityRouteWps.clear();
	bot.cityRouteIdx = 0;
	bot.pathFailCount = 0;
	bot.triedRouteSources.clear();
	bot.lastRouteDestination.clear();
	s_routeProgress.erase(bot.guid);
	bot.travelDestVerified = true; // landed where the crossing lands; walk_from_boat walks in from here
	bot.travelPhase = "walk_from_boat";
	bot.travelWaitUntil = now + 2000;
	if (c.fromTown == ROSHAMUUL_TOWN_ID) { // #291: the carpet out of Roshamuul, not a shrine
		closeRoshamuulTrip(bot, result, side);
		noteTravelRestoreResult(bot, "sailed", side);
		return;
	}
	botlog::debug("[SHRINE_CROSS] bot='{}' from={} to={} dir={} result={} side={} secs={} at=({},{},{}) landing=({},{},{}) lvl={}",
		bot.name, c.fromTown, c.toTown, c.toTown == FEYRIST_TOWN_ID ? "in" : "out", result, side,
		c.startedAt > 0 ? (now - c.startedAt) / 1000 : -1, at.x, at.y, at.z, bot.currentPos.x, bot.currentPos.y,
		bot.currentPos.z, bot.cachedLevel);
	noteTravelRestoreResult(bot, "sailed", side);
}

bool BotEngine::resumeShrineCrossing(BotState& bot, const char* side) {
	auto it = s_shrineCross.find(bot.guid);
	if (it == s_shrineCross.end() || it->second.resumes >= 3) {
		return false;
	}
	const Position at = bot.currentPos;
	auto cheb = [&](const Position& p) {
		return std::max(std::abs(static_cast<int32_t>(at.x) - static_cast<int32_t>(p.x)),
			std::abs(static_cast<int32_t>(at.y) - static_cast<int32_t>(p.y)));
	};
	const Position landing = bot.travelBoatPos;
	if (landing.x > 0 && at.z == landing.z && cheb(landing) <= 5) {
		return false; // landed: nothing left to cross
	}
	auto wps = buildShrineCrossing(it->second.fromTown, it->second.toTown);
	// The FIRST waypoint the bot stands by: woken on Feyrist's landing after the twin passed the exit
	// shrine's use (the twin only snaps positions), the use is what is still to do, not the hub flame.
	for (size_t i = 0; i < wps.size(); ++i) {
		if (wps[i].pos.z == at.z && cheb(wps[i].pos) <= 3) {
			// #296: a body on the shrine tile makes the use miss; a wait for it is not a failed try (the live
			// crossing stays bounded by cross_shrine's 90 s), and the re-try waits 2 s instead of spinning.
			if (clearCrossingUseTile(bot, wps, i, it->second, side)) {
				it->second.resumes++;
			} else {
				auto& pauseUntil = s_actionWpPauseUntil[bot.guid];
				pauseUntil = std::max(pauseUntil, OTSYS_TIME() + 2000);
			}
			bot.cityRouteWps = std::move(wps);
			bot.cityRouteIdx = i;
			bot.followingCityRoute = true;
			bot.lastRouteDestination = "shrine.crossing";
			s_routeWpTimer.erase(bot.guid);
			s_routeProgress.erase(bot.guid);
			botlog::debug("[SHRINE_CROSS] bot='{}' from={} to={} resume wp {}/{} side={} at=({},{},{})", bot.name,
				it->second.fromTown, it->second.toTown, i + 1, bot.cityRouteWps.size(), side, at.x, at.y, at.z);
			stepOffCrossingPortal(bot, bot.cityRouteWps, i, side); // #334: woken / restored on the portal
			return true;
		}
	}
	return false;
}

bool BotEngine::feyristEntryRefused(const BotState& bot, const Position& dest, const char* site) {
	if (bot.cachedLevel >= FEYRIST_MIN_LEVEL || findNearestTown(dest) != FEYRIST_TOWN_ID
		|| findNearestTown(bot.currentPos) == FEYRIST_TOWN_ID) {
		return false;
	}
	s_feyristLevelRefusals++;
	botlog::debug("[FEYRIST_LEVEL_GATE] bot='{}' guid={} lvl={} min={} site={} from={} at=({},{},{}) dest=({},{},{}) state={} "
		"hib={} -> refused total={}",
		bot.name, bot.guid, bot.cachedLevel, FEYRIST_MIN_LEVEL, site, bot.townId, bot.currentPos.x, bot.currentPos.y,
		bot.currentPos.z, dest.x, dest.y, dest.z, botStateName(bot.state), bot.hibernated ? 1 : 0, s_feyristLevelRefusals);
	return true;
}

bool BotEngine::restoreHubCrossing(BotState& bot, uint32_t destTownId, const char*& srcHow) {
	const Position at = bot.currentPos;
	if (at.z != kEarthHubStand.z || travelCheb(at, kEarthHubStand) > 3 || destTownId == 0) {
		return false;
	}
	const bool inbound = destTownId == FEYRIST_TOWN_ID;
	if (inbound && bot.cachedLevel < FEYRIST_MIN_LEVEL) {
		return false; // the gem would refuse it; the old re-plan (and its [FEYRIST_LEVEL_GATE]) applies
	}
	// The crossing's origin. Out: Feyrist. In: the portal the bot stepped on, which shrine_entrance.lua
	// stamped as ShrineEntrance (an index into kShrineTownOrder); else the portal town nearest the hub.
	uint32_t src = FEYRIST_TOWN_ID;
	srcHow = "feyrist";
	if (inbound) {
		int32_t stored = -1;
		if (auto player = bot.getPlayer()) {
			stored = player->getStorageValue(STORAGE_SHRINE_ENTRANCE);
		}
		if (stored >= 1 && stored <= static_cast<int32_t>(std::size(kShrineTownOrder))) {
			src = kShrineTownOrder[stored - 1];
			srcHow = "storage";
		} else {
			src = nearestPortalTown(at);
			srcHow = "nearest";
		}
	}
	if (src == 0 || src == destTownId || shrineStand(src).x == 0) {
		return false;
	}
	const uint32_t keepTown = bot.townId;
	const std::string keepName = bot.townName;
	if (auto town = g_game().map.towns.getTown(src)) {
		bot.townId = src;
		auto nameIt = travelTownNames_.find(src);
		bot.townName = nameIt != travelTownNames_.end() ? nameIt->second : town->getName();
	}
	// The journey as it was planned from the origin: the crossing record, its landing, a second leg
	// (Feyrist -> a portal-less town crosses to the portal town nearest it, then boats on).
	startTravel(bot, destTownId);
	auto undo = [&]() {
		// Not a crossing from here after all: back to where restoreTravelJourney found it; it re-plans.
		bot.townId = keepTown;
		bot.townName = keepName;
		clearShrineTravel(bot.guid);
		bot.state = BotAIState::IDLE;
		bot.travelPhase.clear();
		bot.travelDestTownId = 0;
		bot.followingCityRoute = false;
		bot.cityRouteWps.clear();
		bot.cityRouteIdx = 0;
		return false;
	};
	auto c = s_shrineCross.find(bot.guid);
	if (bot.state != BotAIState::TRAVELING || bot.travelPhase != "walk_to_shrine" || c == s_shrineCross.end()
		|| c->second.fromTown != src) {
		return undo();
	}
	c->second.startedAt = OTSYS_TIME();
	bot.travelPhase = "cross_shrine";
	// The first crossing waypoint it stands by: the hub stand in (then the gem), the flame out.
	if (!resumeShrineCrossing(bot, "restore")) {
		return undo();
	}
	return true;
}

bool BotEngine::doShrineTravelPhase(BotState& bot) {
	if (bot.travelPhase == "walk_to_shrine") {
		const Position stand = bot.travelSrcBoatPos;
		if (bot.followingCityRoute) {
			if (followCityRoute(bot)) {
				return true;
			}
			bot.followingCityRoute = false;
			if (auto src = s_lastRouteSource.find(bot.guid); src != s_lastRouteSource.end() && !src->second.empty()) {
				bot.triedRouteSources.insert(src->second);
			}
		}
		const int32_t dist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(stand.x)),
			std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(stand.y)));
		if (stand.x == 0 || (dist <= 3 && bot.currentPos.z == stand.z)) {
			beginShrineCrossing(bot, "live");
			return true;
		}
		if (bot.travelWaitUntil != 0 && OTSYS_TIME() < bot.travelWaitUntil) {
			return true;
		}
		const auto cross = s_shrineCross.find(bot.guid);
		const char* standPOI = cross != s_shrineCross.end() ? crossingRoutePOI(cross->second) : "shrine";
		if (startCityRoute(bot, "", standPOI)) {
			castLog(bot, fmt::format("TRAVEL: Following city route to the {} stand", standPOI));
			bot.travelWaitUntil = 0;
			return true;
		}
		// Every route to the stand tried (or none from here): walk at it.
		if (goTo(bot, stand, 1)) {
			return true;
		}
		// #428: no way to the stand. A bounded ladder, not 5 min of 5-s retries (see ShrineStall).
		const int64_t journeyMs = s_travelStartTime.count(bot.guid) ? s_travelStartTime[bot.guid] : 0;
		auto& st = s_shrineStall[bot.guid];
		if (st.journeyMs != journeyMs) {
			st = ShrineStall {};
			st.journeyMs = journeyMs;
		}
		st.fails++;
		s_shrineStallTotal++;
		const uint32_t fromTown = cross != s_shrineCross.end() ? cross->second.fromTown : 0;
		const uint32_t toTown = cross != s_shrineCross.end() ? cross->second.toTown : bot.travelDestTownId;
		const int32_t dz = std::abs(static_cast<int32_t>(bot.currentPos.z) - static_cast<int32_t>(stand.z));
		// Why the walk failed: in another town than the crossing's (a respawn, a carry), out of goTo's
		// same-floor reach, or no path on the stand's own floor and range.
		const char* why = fromTown != 0 && bot.townId != fromTown ? "wrong_town"
			: dist > 100 ? "too_far"
			: dz != 0    ? "off_floor"
			             : "no_path";
		const char* action = "retry";
		const Position from = bot.currentPos;
		if (!std::strcmp(why, "wrong_town") && !st.replanned) {
			action = "replan";
		} else if (std::strcmp(why, "no_path") != 0 && !st.rescued && fromTown != 0 && bot.townId == fromTown) {
			action = "rescue";
		} else if (st.fails >= SHRINE_STALL_MAX_FAILS) {
			action = "cross_in_place";
		}
		botlog::debug("[SHRINE_STALL] bot='{}' from={} to={} why={} fails={} action={} town={} at=({},{},{}) stand=({},{},{}) dist={} dz={} "
			"routes_tried={} total={}",
			bot.name, fromTown, toTown, why, st.fails, action, bot.townId, from.x, from.y, from.z, stand.x, stand.y, stand.z, dist, dz,
			bot.triedRouteSources.size(), s_shrineStallTotal);
		bot.triedRouteSources.clear();
		if (!std::strcmp(action, "replan")) {
			// The crossing starts in a town the bot is not in: the journey again from here (startTravel picks
			// this town's dock, shrine or carpet, and the Roshamuul / Feyrist legs).
			st.replanned = true;
			const auto then = s_travelThenDest.find(bot.guid);
			const uint32_t finalDest = then != s_travelThenDest.end() ? then->second : bot.travelDestTownId;
			if (bot.townId == bot.travelDestTownId || bot.townId == finalDest) {
				// Already in the town this leg (or the journey) is for, off its temple: over, as #427's check.
				castLog(bot, fmt::format("TRAVEL: no way to the {} portal, and already in town {} -- journey over", standPOI, bot.townId));
				if (bot.townId == finalDest) {
					s_travelThenDest.erase(bot.guid);
					bot.travelDestTownId = finalDest;
				}
				closeRoshamuulTrip(bot, "at_dest", "live");
				s_shrineCross.erase(bot.guid);
				s_shrineStall.erase(bot.guid);
				bot.followingCityRoute = false;
				bot.cityRouteWps.clear();
				bot.cityRouteIdx = 0;
				bot.travelPhase = "arrived";
				return true;
			}
			castLog(bot, fmt::format("TRAVEL: no way to the {} portal from town {} ({}) -- planning the journey to town {} from here",
				standPOI, bot.townId, why, finalDest));
			const ShrineStall keep = st; // startTravel starts a new journey clock; the ladder stays this one's
			startTravel(bot, finalDest);
			if (bot.state == BotAIState::TRAVELING) {
				auto& again = s_shrineStall[bot.guid];
				again = keep;
				again.journeyMs = s_travelStartTime.count(bot.guid) ? s_travelStartTime[bot.guid] : 0;
			}
			return true;
		}
		if (!std::strcmp(action, "rescue")) {
			// Back to the crossing town's temple, whose `*~shrine:` / `*~carpet:` route reaches the stand.
			auto player = bot.getPlayer();
			auto town = g_game().map.towns.getTown(fromTown);
			if (player && town) {
				st.rescued = true;
				const Position temple = town->getTemplePosition();
				if (!player->listWalkDir.empty()) {
					player->listWalkDir.clear();
					player->stopEventWalk();
				}
				bot.followingCityRoute = false;
				bot.cityRouteWps.clear();
				bot.cityRouteIdx = 0;
				bot.lastRouteDestination.clear();
				s_routeProgress.erase(bot.guid);
				BOT_RESCUE_TELEPORT(bot, player, temple, true); // may defer while watched; the tick loop holds the bot
				bot.currentPos = temple;
				bot.travelWaitUntil = 0;
				castLog(bot, fmt::format("TRAVEL: no way to the {} portal from ({},{},{}) ({}) -- back to the temple to walk to it",
					standPOI, from.x, from.y, from.z, why));
				return true;
			}
			action = "retry";
		}
		if (!std::strcmp(action, "cross_in_place")) {
			// Last resort, as walk_to_boat's board_in_place: the crossing's own fallback lands the bot where
			// the crossing lands ([SHRINE_CROSS] / [ROSH_TRAVEL] result=fallback). The journey and its hunt go on.
			castLogError(bot, fmt::format("TRAVEL: cannot reach the {} portal ({}) -- crossing from here", standPOI, why));
			if (auto player = bot.getPlayer(); player && !player->listWalkDir.empty()) {
				player->listWalkDir.clear();
				player->stopEventWalk();
			}
			s_shrineStall.erase(bot.guid);
			finishShrineCrossing(bot, "live");
			return true;
		}
		castLog(bot, fmt::format("TRAVEL: No way to the shrine portal yet ({}), retrying in 5s", why));
		bot.travelWaitUntil = OTSYS_TIME() + 5000;
		return true;
	}
	if (bot.travelPhase == "cross_shrine") {
		static constexpr int64_t CROSS_MAX_MS = 90000;
		auto it = s_shrineCross.find(bot.guid);
		const bool overdue = it != s_shrineCross.end() && it->second.startedAt > 0
			&& OTSYS_TIME() - it->second.startedAt > CROSS_MAX_MS;
		if (bot.followingCityRoute && !overdue && followCityRoute(bot)) {
			return true;
		}
		if (!overdue && resumeShrineCrossing(bot, "live")) {
			return true;
		}
		finishShrineCrossing(bot, "live");
		return true;
	}
	return false;
}

// ============================================================================
// #291: Roshamuul's two travel modes
// ----------------------------------------------------------------------------
// Only Thais serves Roshamuul (Captain Bluebear; Captain Chelop sails back to Thais only), so startTravel
// turns any other pairing into two legs via Thais. The Thais <-> Roshamuul leg runs one of two modes,
// picked from where the journey is going (owner's rule, #291):
//   mode 1 -- the temple, depot, shops or a prison hunt. In: walk to the Thais boat, greet Bluebear, and
//             after the usual pause teleport to the Roshamuul temple (a deliberate cheat: the town is
//             reached by teleport, not by the ~490-tile walk up from the harbour). Out: the temple's flying
//             carpet, which roshamuul_carpet.lua sends to the Thais temple. It runs as a crossing, like
//             Feyrist's shrines (walk_to_shrine on `*~carpet:` -> cross_shrine -> walk_from_boat).
//   mode 2 -- anywhere else. hi / roshamuul / yes to Bluebear, sail to Chelop's dock, walk `boat~*`.
//             Out: `*~boat` to Chelop, hi / thais / yes, sail to the Thais dock.
// A bot leaves the way it came in (s_roshArriveMode); without that memory (a restart), by the nearer
// exit. Live and virtual share every decision here; the phases only differ in how they walk.
// ============================================================================

const char* BotEngine::crossingRoutePOI(const ShrineCrossing& c) {
	return c.fromTown == ROSHAMUUL_TOWN_ID ? "carpet" : "shrine";
}

uint8_t BotEngine::pickRoshamuulMode(const BotState& bot, bool inbound, std::string& why) const {
	if (!inbound) {
		if (auto it = s_roshArriveMode.find(bot.guid); it != s_roshArriveMode.end()) {
			why = fmt::format("came_in_mode{}", it->second);
			return it->second;
		}
		const Position stand = exitStand(ROSHAMUUL_TOWN_ID);
		const TravelDockHit boat = nearestTravelDock(ROSHAMUUL_TOWN_ID, bot.currentPos);
		const int32_t dStand = stand.x == 0 ? INT32_MAX
			: std::max(std::abs(static_cast<int32_t>(stand.x) - static_cast<int32_t>(bot.currentPos.x)),
				std::abs(static_cast<int32_t>(stand.y) - static_cast<int32_t>(bot.currentPos.y)))
				+ 50 * std::abs(static_cast<int32_t>(stand.z) - static_cast<int32_t>(bot.currentPos.z));
		const int32_t dBoat = boat.found ? boat.cheb + 50 * boat.floors : INT32_MAX;
		why = "nearest_exit";
		return stand.x > 0 && dStand <= dBoat ? 1 : 2;
	}
	if (bot.pendingHuntAfterTravel && bot.huntScriptId > 0) {
		std::string name;
		for (const auto& s : huntScripts_) {
			if (s.id == bot.huntScriptId) {
				name = s.name;
				break;
			}
		}
		std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
		const bool prison = name.find("prison") != std::string::npos;
		why = fmt::format("{}:{}", prison ? "prison_hunt" : "hunt", bot.huntScriptId);
		return prison ? 1 : 2;
	}
	// An errand: where the arrival roll sends it (pickTravelArrivalTarget ran just before this).
	const auto at = s_travelArriveTarget.find(bot.guid);
	const std::string target = at != s_travelArriveTarget.end() ? at->second : std::string("depot");
	bool cityErrand = target == "temple" || target.rfind("depot", 0) == 0;
	if (!cityErrand) {
		if (auto t = travelArriveTargets_.find(ROSHAMUUL_TOWN_ID); t != travelArriveTargets_.end()) {
			cityErrand = std::find(t->second.shops.begin(), t->second.shops.end(), target) != t->second.shops.end();
		}
	}
	why = fmt::format("{}:{}", cityErrand ? "errand" : "poi", target);
	return cityErrand ? 1 : 2;
}

bool BotEngine::planRoshamuulJourney(BotState& bot, uint32_t destTownId) {
	const bool inbound = destTownId == ROSHAMUUL_TOWN_ID;
	if (!inbound && bot.townId != ROSHAMUUL_TOWN_ID) {
		return false;
	}
	RoshamuulTrip trip;
	trip.inbound = inbound;
	trip.startedAt = OTSYS_TIME();
	trip.mode = pickRoshamuulMode(bot, inbound, trip.why);
	bool crossing = false;
	if (inbound && trip.mode == 1) {
		if (auto town = g_game().map.towns.getTown(ROSHAMUUL_TOWN_ID)) {
			bot.travelBoatPos = town->getTemplePosition(); // the board lands here; temple~* walks in
			s_travelDestPOI[bot.guid] = "temple";
		} else {
			trip.mode = 2;
		}
	} else if (!inbound && trip.mode == 1) {
		const Position stand = exitStand(ROSHAMUUL_TOWN_ID);
		auto thais = g_game().map.towns.getTown(destTownId);
		if (stand.x > 0 && thais) {
			bot.travelSrcBoatPos = stand;
			bot.travelBoatPos = thais->getTemplePosition(); // where the carpet drops the passenger
			s_travelSrcPOI[bot.guid] = "carpet";
			s_travelDestPOI[bot.guid] = "temple";
			s_shrineCross[bot.guid] = { ROSHAMUUL_TOWN_ID, destTownId, 0 };
			bot.travelPhase = "walk_to_shrine";
			crossing = true;
		} else {
			trip.mode = 2; // no carpet data: Chelop (the generic dock choice) takes it
		}
	}
	castLog(bot, fmt::format("TRAVEL: Roshamuul {} mode {} ({}) via {}", inbound ? "in" : "out", trip.mode, trip.why,
		inbound ? (trip.mode == 1 ? "Bluebear + temple teleport" : "Bluebear's boat")
		        : (trip.mode == 1 ? "the temple carpet" : "Chelop's boat")));
	s_roshTrip[bot.guid] = std::move(trip);
	return crossing;
}

void BotEngine::closeRoshamuulTrip(BotState& bot, const char* result, const char* side) {
	auto it = s_roshTrip.find(bot.guid);
	if (it == s_roshTrip.end()) {
		return;
	}
	const RoshamuulTrip t = std::move(it->second);
	s_roshTrip.erase(it);
	const std::string_view r(result);
	if (r == "landed" || r == "crossed" || r == "fallback") {
		if (t.inbound) {
			s_roshArriveMode[bot.guid] = t.mode; // it leaves the way it came
		} else {
			s_roshArriveMode.erase(bot.guid);
		}
	}
	const char* via = t.inbound ? (t.mode == 1 ? "teleport" : "boat") : (t.mode == 1 ? "carpet" : "boat");
	botlog::debug("[ROSH_TRAVEL] bot='{}' dir={} mode={} via={} result={} side={} secs={} why={} town={} at=({},{},{}) lvl={}",
		bot.name, t.inbound ? "in" : "out", t.mode, via, result, side, (OTSYS_TIME() - t.startedAt) / 1000, t.why, bot.townId,
		bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, bot.cachedLevel);
}
