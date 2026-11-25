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
	bot.travelSrcBoatPos = srcPos;
	s_travelSrcPOI[bot.guid] = srcPOI;
	if (bot.travelSrcBoatPos.x > 0) {
		// No teleporting — bot will walk via city route
		bot.travelPhase = "walk_to_boat";
		castLog(bot, fmt::format("TRAVEL: Walking to {} at ({},{},{}) to travel to town {} (dest={})",
			srcPOI, bot.travelSrcBoatPos.x, bot.travelSrcBoatPos.y, bot.travelSrcBoatPos.z, destTownId, destPOI));
	} else {
		// No source boat — try recovery route to navigate back to a known town first
		if (findNearestRecoveryRoute(bot)) {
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
			action = bot.travelPhase == "at_boat" ? "no_src_dock" : "recovery";
		} else {
			action = "idle";
		}
	}
	if (bot.state == BotAIState::TRAVELING) {
		s_travelRestored[bot.guid] = action;
	}
	g_logger().info("[TRAVEL_RESTORE] bot='{}' from={} to={} at=({},{},{}) dock=({},{},{}) dockDist={} dz={} action={}",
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
	g_logger().warn("[TRAVEL_NO_LANDING] bot='{}' {} town={} -> {} at=({},{},{}) landing={} ({},{},{})", bot.name, side,
		bot.townId, bot.travelDestTownId, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, how,
		bot.travelBoatPos.x, bot.travelBoatPos.y, bot.travelBoatPos.z);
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
	g_logger().info("[TRAVEL_RESTORE] bot='{}' result={} {} action={} town={} dest={} at=({},{},{})", bot.name, result,
		side, it->second, bot.townId, bot.travelDestTownId, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	if (sailed) {
		it->second += "+sailed";
	} else {
		s_travelRestored.erase(it);
	}
}

void BotEngine::doTraveling(BotState& bot) {
	auto player = bot.getPlayer();
	if (!player) return;

	// PZ-blocked: a pz-locked bot cannot board a boat (boat tile is a PZ). Abort travel and go
	// IDLE so the pz-aware reroll keeps it roaming non-PZ space until the 60s lock clears, rather
	// than hanging at the boat-NPC PZ until the 5-min timeout teleports it. No temple teleport
	// here — we just stop and let PZROAM take over.
	if (player->isPzLocked()) {
		castLog(bot, "PZROAM: pz-locked mid-travel — aborting travel, going IDLE");
		noteTravelRestoreResult(bot, "pz_abort", "live");
		s_travelStartTime.erase(bot.guid); s_travelDestPOI.erase(bot.guid); s_travelSrcPOI.erase(bot.guid); s_travelArriveTarget.erase(bot.guid);
		s_lastRouteEndPos.erase(bot.guid); s_routeProgress.erase(bot.guid); s_travelFcRecoveryCount.erase(bot.guid);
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

	// Global travel timeout: 15 minutes max in TRAVELING state
	static constexpr int64_t TRAVEL_TIMEOUT_MS = 300000;  // 5 min
	auto& travelStart = s_travelStartTime[bot.guid];
	if (travelStart == 0) travelStart = OTSYS_TIME();
	if (OTSYS_TIME() - travelStart > TRAVEL_TIMEOUT_MS) {
		castLogError(bot, fmt::format("TRAVEL: Global timeout ({}min), teleporting to temple and going IDLE",
			TRAVEL_TIMEOUT_MS / 60000));
		noteTravelRestoreResult(bot, "timeout", "live");
		trackNavEvent("travel_timeout", bot, 0, "", bot.townId, "travel",
			fmt::format("dest_town={} phase={}", bot.travelDestTownId, bot.travelPhase));
		s_travelStartTime.erase(bot.guid); s_travelDestPOI.erase(bot.guid); s_travelSrcPOI.erase(bot.guid); s_lastRouteEndPos.erase(bot.guid);
		s_travelArriveTarget.erase(bot.guid);
		s_routeProgress.erase(bot.guid);
		s_travelFcRecoveryCount.erase(bot.guid);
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

	// Phase 1: Walk to source boat NPC via city route
	if (bot.travelPhase == "walk_to_boat") {
		if (bot.travelSrcBoatPos.x == 0) {
			bot.travelPhase = "at_boat";
			bot.travelWaitUntil = OTSYS_TIME() + uniform_random(3, 10) * 1000LL;
			return;
		}

		// Follow city route FIRST — must complete ALL waypoints before boat check
		if (bot.followingCityRoute) {
			// Save last waypoint before followCityRoute clears them on completion
			Position lastRouteWp = bot.cityRouteWps.empty() ? Position() : bot.cityRouteWps.back().pos;
			bool following = followCityRoute(bot);
			if (following) return;
			castLog(bot, "TRAVEL: City route to boat complete");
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
			botMoveFaceNpc(bot, player); // #198
			g_game().internalCreatureSay(player, TALKTYPE_SAY, "hi", false);
			s_travelTalkStep[bot.guid] = 1; // #227: destination, then yes, then board
			bot.travelPhase = "at_boat";
			bot.travelWaitUntil = OTSYS_TIME() + uniform_random(3, 10) * 1000LL;
			castLog(bot, fmt::format("TRAVEL: At boat NPC, saying hi, waiting {}s",
				(bot.travelWaitUntil - OTSYS_TIME()) / 1000));
			return;
		}

		// Try to start city route to "boat" — retry every 5s if failed
		if (!bot.followingCityRoute) {
			// 5-minute stuck safety valve
			auto& walkToBoatProgress = s_routeProgress[bot.guid];
			if (walkToBoatProgress.second == 0) {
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
				if (!dest.empty()) {
					botMoveFaceNpc(bot, player);
					g_game().internalCreatureSay(player, TALKTYPE_SAY, dest, false);
				}
				talkIt->second = 2;
				bot.travelWaitUntil = OTSYS_TIME() + uniform_random(2, 4) * 1000LL;
				castLog(bot, fmt::format("TRAVEL: told the captain '{}'", dest));
				return;
			}
			g_game().internalCreatureSay(player, TALKTYPE_SAY, "yes", false);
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
			g_logger().info("[TRAVEL_TALK] {} hi/destination/yes town {} -> {} npcMoved={} ({} tiles from the dock)",
				player->getName(), bot.townId, bot.travelDestTownId, moved > 10 ? 1 : 0, moved);
			s_travelTalkStep.erase(talkIt);
		}

		// Teleport to destination boat position. #270: never board without a landing -- the town
		// switch below would otherwise move the bot's town and not the bot.
		ensureTravelLanding(bot, "live");
		if (bot.travelBoatPos.x > 0) {
			// Spiral only (route = nullptr): the boat position is DB-sourced with no route
			// context to rewind through, and docks are legitimately PZ.
			Position landing = safeTeleportLanding(bot, bot.travelBoatPos, nullptr, nullptr, "boatDock");
			BOT_TELEPORT(player, landing, true);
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
		if (travelProgress.second == 0) {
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

