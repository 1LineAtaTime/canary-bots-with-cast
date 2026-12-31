/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_stranded.cpp — #171 stranded bots.
//
// The observed failure (2026-11-20, re-observed 2026-11-25): a virtual party hunt dissolves in a
// Ferumbras-seal spawn (z13/z14 east of Darashia) and its supports go IDLE where they stand. The
// nearest map temple there is Cobra Bastion (town 24), a town with no bot data: no POI, no route,
// no boat. Every reroll bin then fails (poi_none / travel_none / no free hunt for a lv 900+ bot),
// so the bot dwells inside the spawn for hours, and a wake places it there among the monsters,
// where it heals and never fights back. Population report on the #238 build: 25 active bots
// assigned to data-less towns (Cobra Bastion 13, Candia 4, Gray Beach 3, Rookgaard 3, ...).
//
// Pieces (findNearestTown's serviceable-town filter lives in bot_tick.cpp):
//   recoverStrandedBot — at the start of every reroll (live AND virtual twin), a bot far from every
//       serviceable temple is brought home: a recovery-route walk when awake, else a rescue
//       teleport; a hibernated bot snaps to its temple (invisible, like the virtual safety timeout).
//   dwellSpotThreat / avoidUnsafeDwell — a dwell (chosen or fallback) never parks a bot outside PZ
//       with a hostile monster in view; it walks to a POI instead.
//   tickIdleDefense — an awake IDLE/DWELLING/TRAVELING bot fights a monster that attacks it, with the fishing
//       defense's leash / time cap / retreat HP, instead of healing forever.
//
// Telemetry: [STRANDED] recover|loop, [DWELL_UNSAFE], [IDLE_DEFEND] engage|kill|leave|drop|spare.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

namespace {
	// A legitimate idle spot is a POI, a route end, an NPC approach tile (<= 150 from the bot that
	// chose it), a fishing shore (<= 20) or a house (exempt below). Measured against the authored
	// data: every POI and boat/carpet position is <= 164 from its nearest serviceable temple, and
	// city-route waypoints <= 177 (the Adventurer's Stone route, which is guarded separately).
	constexpr int32_t STRANDED_TEMPLE_DIST = 200;
	constexpr int64_t STRANDED_LOOP_WINDOW_MS = 30 * 60 * 1000;
	constexpr int64_t IDLE_DEFEND_COOLDOWN_MS = 30000;
	constexpr int64_t IDLE_DEFEND_SCAN_TICKS = 5; // look for an attacker every ~500 ms when not engaged
	constexpr int64_t IDLE_DEFEND_SPARE_COOLDOWN_MS = 10000; // after walking off a spared monster (eventSparesMonster)

	struct IdleDefense {
		uint32_t targetId = 0;
		int64_t sinceMs = 0;
		Position anchor;
		int64_t cooldownUntil = 0;
		uint32_t kills = 0;
	};
	// Read and written only in this TU (the teardown sites call the member functions below).
	std::unordered_map<uint32_t, IdleDefense> s_idleDefend;

	struct StrandedLoop {
		int64_t firstMs = 0;
		uint32_t count = 0;
	};
	std::unordered_map<uint32_t, StrandedLoop> s_strandedLoop;
	uint64_t s_strandedTotal = 0;

	int32_t cheb(const Position& a, const Position& b) {
		return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)),
		                std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
	}
}

bool BotEngine::recoverStrandedBot(BotState& bot, const char* why) {
	if (bot.advStoneActive || bot.resident || cityPOIs_.empty()) return false;
	if (pendingRescues_.count(bot.guid) > 0) return true; // a rescue jump is already in flight
	BotCostScope costScope(BCB_RECOVER); // #395
	auto player = bot.getPlayer();
	const bool live = player && !bot.hibernated && !player->isRemoved();
	const Position pos = live ? player->getPosition() : bot.currentPos;
	if (pos.x == 0 || isOnAdvStoneIsland(pos)) return false;
	// A house interior is a legitimate destination at any distance (house visits pick by distance
	// from the bot, and the house index spans whole regions).
	if (auto tile = g_game().map.getTile(pos); tile && tile->getHouse()) return false;

	const int32_t dist = distToNearestServiceableTemple(pos);
	if (dist == INT32_MAX) return false;
	const uint32_t oldTown = bot.townId;
	const bool townOk = isServiceableTown(bot.townId);
	if (townOk && dist <= STRANDED_TEMPLE_DIST) return false;

	if (dist <= STRANDED_TEMPLE_DIST) {
		// Near a serviceable town but holding a data-less townId (assigned before the
		// findNearestTown filter, or by a stale path): a resync is all it needs.
		syncTownIdToPos(bot);
		botlog::debug("[STRANDED] recover bot='{}' guid={} how=resync why={} pos=({},{},{}) town={}->{} dist={} hib={}",
			bot.name, bot.guid, why, pos.x, pos.y, pos.z, oldTown, bot.townId, dist, bot.hibernated ? 1 : 0);
		return false;
	}

	// Home: the DB town (always serviceable for the seeded population), else the nearest one.
	uint32_t home = 0;
	if (player) {
		if (auto t = player->getTown(); t && isServiceableTown(t->getID())) home = t->getID();
	}
	if (home == 0) home = findNearestTown(pos);
	auto homeTown = home > 0 ? g_game().map.towns.getTown(home) : nullptr;
	if (!homeTown) return false;
	const Position temple = homeTown->getTemplePosition();

	s_strandedTotal++;
	{
		const int64_t now = OTSYS_TIME();
		auto& lp = s_strandedLoop[bot.guid];
		if (lp.firstMs == 0 || now - lp.firstMs > STRANDED_LOOP_WINDOW_MS) lp = { now, 0 };
		if (++lp.count >= 3) {
			botlog::debug("[STRANDED] loop bot='{}' guid={} recoveries={} in {}s pos=({},{},{})",
				bot.name, bot.guid, lp.count, (now - lp.firstMs) / 1000, pos.x, pos.y, pos.z);
		}
	}

	const char* how = "snap";
	bool tookTick = false;
	if (live) {
		// Walk out along the nearest hunt script's way home when one starts within reach
		// (PATH_MAX_DIST of a waypoint on this floor, unreserved); else a rescue teleport, which
		// #104 hides from watchers (cast-watched: the "teleport scroll" look).
		if (findNearestRecoveryRoute(bot)) {
			how = "route";
		} else {
			teleportToTemple(bot, /*rescue=*/true);
			bot.state = BotAIState::IDLE;
			how = "teleport";
		}
		tookTick = true;
	} else {
		// Hibernated: nobody can see it. Same outcome the virtual safety timeout uses.
		bot.currentPos = temple;
		bot.lastPos = temple;
		bot.townId = home;
		auto nameIt = travelTownNames_.find(home);
		bot.townName = nameIt != travelTownNames_.end() ? nameIt->second : homeTown->getName();
		bot.state = BotAIState::IDLE;
		bot.dwellUntil = 0;
	}
	botlog::debug("[STRANDED] recover bot='{}' guid={} how={} why={} from=({},{},{}) to=({},{},{}) "
		"town={}->{} dataless={} dist={} state={} hib={} total={}",
		bot.name, bot.guid, how, why, pos.x, pos.y, pos.z, temple.x, temple.y, temple.z,
		oldTown, bot.townId, townOk ? 0 : 1, dist, botStateName(bot.state), bot.hibernated ? 1 : 0,
		s_strandedTotal);
	castLog(bot, fmt::format("STRANDED: {} from ({},{},{}), {} tiles from any serviceable town -> {}",
		how, pos.x, pos.y, pos.z, dist, homeTown->getName()));
	return tookTick;
}

// #29 (crystal): recoverStrandedBot's stranded test for a bare tile. bootWarmStart reads it so a bot whose DB
// row puts it far from every serviceable temple starts mid-activity instead of being recovered on its first reroll.
bool BotEngine::isStrandedStart(const Position& pos) const {
	if (cityPOIs_.empty() || pos.x == 0 || isOnAdvStoneIsland(pos)) return false;
	if (auto tile = g_game().map.getTile(pos); tile && tile->getHouse()) return false;
	const int32_t dist = distToNearestServiceableTemple(pos);
	return dist != INT32_MAX && dist > STRANDED_TEMPLE_DIST;
}

// #250: a member that leaves an autonomous party goes home if it is standing outside every town.
// Before, every exit path set it IDLE where it stood (dissolveVirtualPartyHunt, dissolvePartyHunt via
// exitPartyMode, a support's own exitPartyHuntMode) and only recoverStrandedBot's 200-tile test at
// the next reroll brought it back -- and not at all from a spawn within 200 tiles of a temple. The
// dominant case is a server restart: party state lives in memory only, so every support came back
// IDLE at the spawn (71 of 73 [STRANDED] recoveries 2026-11-23..25, all after a restart).
//
// "In town" is the PZ test plus the #228 in-town test (abortHunt): within HUNT_ABORT_IN_TOWN_DIST of a
// serviceable temple and at most one floor off. A team that disbanded at the depot is in town, so
// the normal end of a party hunt (party_return_depot) changes nothing.
void BotEngine::sendExPartyMemberHome(BotState& m, uint32_t partyHuntId, const char* reason) {
	if (m.advStoneActive || cityPOIs_.empty()) return;
	auto player = m.getPlayer();
	const bool live = player && !m.hibernated && !player->isRemoved();
	const Position pos = live ? player->getPosition() : m.currentPos;
	if (pos.x == 0 || isOnAdvStoneIsland(pos)) return;
	auto tile = g_game().map.getTile(pos);
	if (tile && (tile->hasFlag(TILESTATE_PROTECTIONZONE) || tile->getHouse())) return;
	int32_t best = INT32_MAX;
	for (const auto& [id, town] : g_game().map.towns.getTowns()) {
		if (id == 0 || !town || !isServiceableTown(id)) continue;
		const Position tp = town->getTemplePosition();
		if (std::abs(static_cast<int32_t>(pos.z) - static_cast<int32_t>(tp.z)) > 1) continue;
		best = std::min(best, cheb(pos, tp));
	}
	if (best <= HUNT_ABORT_IN_TOWN_DIST) return;

	// Home: the DB town (always serviceable for the seeded population), else the bot's own town,
	// else the nearest serviceable one -- recoverStrandedBot's choice.
	uint32_t home = 0;
	if (player) {
		if (auto t = player->getTown(); t && isServiceableTown(t->getID())) home = t->getID();
	}
	if (home == 0 && isServiceableTown(m.townId)) home = m.townId;
	if (home == 0) home = findNearestTown(pos);
	auto homeTown = home > 0 ? g_game().map.towns.getTown(home) : nullptr;
	if (!homeTown) return;
	const Position temple = homeTown->getTemplePosition();

	const char* how = "snap";
	if (live) {
		// Hidden from watchers like every engine "teleport home" (#104): a cast viewer sees the
		// teleport-scroll look, or the jump waits until nobody is looking.
		teleportToTemple(m, /*rescue=*/true);
		how = "teleport";
	} else {
		m.currentPos = temple;
		m.lastPos = temple;
		m.townId = home;
		auto nameIt = travelTownNames_.find(home);
		m.townName = nameIt != travelTownNames_.end() ? nameIt->second : homeTown->getName();
	}
	m.state = BotAIState::IDLE;
	m.hasWalkTarget = false;
	m.currentPOI = nullptr;
	m.dwellUntil = 0;
	botlog::debug("[PARTY_HOME] party=#{} bot='{}' guid={} how={} reason={} from=({},{},{}) to=({},{},{}) townDist={} hib={}",
		partyHuntId, m.name, m.guid, how, reason, pos.x, pos.y, pos.z, temple.x, temple.y, temple.z,
		best == INT32_MAX ? -1 : best, m.hibernated ? 1 : 0);
	castLog(m, fmt::format("PARTY_HOME: party over ({}), going home to {}", reason, homeTown->getName()));
}

std::shared_ptr<Monster> BotEngine::dwellSpotThreat(const BotState& bot) const {
	auto player = bot.getPlayer();
	const Position pos = (player && !bot.hibernated && !player->isRemoved()) ? player->getPosition() : bot.currentPos;
	if (pos.x == 0) return nullptr;
	auto tile = g_game().map.getTile(pos);
	if (!tile || tile->hasFlag(TILESTATE_PROTECTIONZONE)) return nullptr;
	std::shared_ptr<Monster> best;
	int32_t bestDist = INT32_MAX;
	for (const auto& spec : Spectators().find<Monster>(pos, false,
	         MONSTER_SCAN_RADIUS_X, MONSTER_SCAN_RADIUS_X, MONSTER_SCAN_RADIUS_Y, MONSTER_SCAN_RADIUS_Y)) {
		auto m = spec->getMonster();
		if (!m || m->isRemoved() || m->getHealth() <= 0 || !m->isHostile()) continue;
		if (m->getPosition().z != pos.z) continue;
		if (auto master = m->getMaster(); master && master->getPlayer()) continue; // a player's summon
		const int32_t d = cheb(m->getPosition(), pos);
		if (d < bestDist) {
			bestDist = d;
			best = m;
		}
	}
	return best;
}

bool BotEngine::avoidUnsafeDwell(BotState& bot, const char* reason) {
	auto threat = dwellSpotThreat(bot);
	if (!threat) return false;
	const Position at = bot.currentPos;
	const BotPOI* poi = selectNextPOI(bot);
	if (!poi) {
		botlog::debug("[DWELL_UNSAFE] bot='{}' guid={} reason={} pos=({},{},{}) monster='{}' dist={} action=dwell(no_poi) hib={}",
			bot.name, bot.guid, reason, at.x, at.y, at.z, threat->getName(), cheb(threat->getPosition(), at),
			bot.hibernated ? 1 : 0);
		return false;
	}
	beginPoiWalk(bot, poi);
	// #492: a hibernated house winner arrived at once and is DWELLING in the house: leave it there.
	if (!(bot.hibernated && isVirtualHouseRun(bot.guid))) bot.state = BotAIState::IDLE;
	botlog::debug("[DWELL_UNSAFE] bot='{}' guid={} reason={} pos=({},{},{}) monster='{}' dist={} action=poi_walk poi='{}' hib={}",
		bot.name, bot.guid, reason, at.x, at.y, at.z, threat->getName(), cheb(threat->getPosition(), at),
		poi->name, bot.hibernated ? 1 : 0);
	castLog(bot, fmt::format("DWELL_UNSAFE: {} in view outside PZ -- walking to {} instead of dwelling",
		threat->getName(), poi->name));
	return true;
}

void BotEngine::clearIdleDefense(BotState& bot, const char* reason) {
	auto it = s_idleDefend.find(bot.guid);
	if (it == s_idleDefend.end()) return;
	const uint32_t tid = it->second.targetId;
	if (tid != 0) {
		botlog::debug("[IDLE_DEFEND] drop bot='{}' guid={} reason={} state={} fightMs={}", bot.name, bot.guid, reason,
			botStateName(bot.state), OTSYS_TIME() - it->second.sinceMs);
		if (auto player = bot.getPlayer()) {
			if (auto attacked = player->getAttackedCreature(); attacked && attacked->getID() == tid) {
				player->setAttackedCreature(nullptr);
			}
			player->setFollowCreature(nullptr);
		}
		if (bot.huntTargetId == tid) bot.huntTargetId = 0;
	}
	s_idleDefend.erase(it);
}

void BotEngine::dropIdleDefense(uint32_t guid) {
	s_idleDefend.erase(guid);
	s_strandedLoop.erase(guid);
}

bool BotEngine::tickIdleDefense(BotState& bot) {
	auto it = s_idleDefend.find(bot.guid);
	const bool engaged = it != s_idleDefend.end() && it->second.targetId != 0;
	auto player = bot.getPlayer();
	const bool eligible = player && !bot.hibernated
		&& (bot.state == BotAIState::IDLE || bot.state == BotAIState::DWELLING
		    || bot.state == BotAIState::TRAVELING)
		&& bot.huntScriptId == 0 && !bot.advStoneActive
		&& !isFishing(bot.guid) && !isRoamingActive(bot.guid) && !isSparring(bot.guid)
		&& s_gangByGuid.count(bot.guid) == 0 && s_rvMember.count(bot.guid) == 0
		&& s_debugPinned.count(bot.guid) == 0 && pendingRescues_.count(bot.guid) == 0
		&& !isEventPerforming(bot.guid); // an event strategy picks its own targets (bot_event.cpp)
	if (!eligible) {
		if (engaged) clearIdleDefense(bot, "ineligible");
		return false;
	}
	// Never fight out of a protection zone (castSpell refuses there; chaseTarget would walk out).
	if (auto selfTile = g_game().map.getTile(bot.currentPos); selfTile && selfTile->hasFlag(TILESTATE_PROTECTIONZONE)) {
		if (engaged) clearIdleDefense(bot, "pz");
		return false;
	}

	const int64_t now = OTSYS_TIME();
	std::shared_ptr<Creature> target;
	if (engaged) {
		auto& d = it->second;
		target = g_game().getCreatureByID(d.targetId);
		if (!target || target->isRemoved() || target->getHealth() <= 0) {
			d.kills++;
			botlog::debug("[IDLE_DEFEND] kill bot='{}' guid={} kills={} fightMs={} pos=({},{},{})",
				bot.name, bot.guid, d.kills, now - d.sinceMs, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
			castLog(bot, fmt::format("DEFEND: killed attacker #{}", d.kills));
			if (bot.huntTargetId == d.targetId) bot.huntTargetId = 0;
			d.targetId = 0;
			target = nullptr;
			// A stranded bot does not stay to farm the spawn: once the attacker is dead it goes home
			// (recovery route or rescue teleport) instead of picking the next monster.
			// crystal #73: not a bot on an event run. Its site is far from every serviceable temple on
			// purpose (Percht Island, the Yalahar basins, the Stampede strip), and the run drives it again
			// as soon as this fight is over (tickEventRun runs after this function, from where the bot
			// stands). The scale wave 2026-12-15 sent 560 such bots home mid-run (464 Lightbearer, 54
			// Stampede, 42 Winterlight). The hibernated twin has no idle defense, and its reroll already
			// returns on isEventRunning before recoverStrandedBot (doActivityReroll).
			if (bot.state != BotAIState::TRAVELING) {
				if (isRaidMember(bot.guid)) {
					// It walks on to the raid's entrance pad
				} else if (isEventRunning(bot.guid)) {
					noteEventDefendResume(bot);
				} else if (recoverStrandedBot(bot, "defend_kill")) {
					s_idleDefend.erase(bot.guid);
					return true;
				}
			}
		} else if (target->getPosition().z != bot.currentPos.z) {
			clearIdleDefense(bot, "floor");
			return false;
		}
	} else if (it != s_idleDefend.end() && now < it->second.cooldownUntil) {
		return false; // just disengaged: let the walk away happen
	}

	if (!target) {
		if ((bot.tickCounter % IDLE_DEFEND_SCAN_TICKS) != 0 && !engaged) return false;
		target = pickFishingThreat(bot); // nearest monster attacking THIS bot, same floor, in view
		if (!target) {
			if (it != s_idleDefend.end() && now >= it->second.cooldownUntil) s_idleDefend.erase(it);
			return false;
		}
		// A seasonal event may keep a monster for its players (bot_event.cpp eventSparesMonster: cake
		// stage 1 golems are the lurers' supply). Walk off instead of fighting; a walking bot keeps
		// walking (golems are slow), a standing one takes a POI walk (avoidUnsafeDwell).
		if (eventSparesMonster(bot, target)) {
			auto& sp = s_idleDefend[bot.guid];
			sp.targetId = 0;
			sp.cooldownUntil = now + IDLE_DEFEND_SPARE_COOLDOWN_MS;
			const bool standing = bot.state == BotAIState::DWELLING || (bot.state == BotAIState::IDLE && !bot.hasWalkTarget);
			const bool walked = standing && !ownedByRun(bot.guid) && avoidUnsafeDwell(bot, "spare");
			botlog::debug("[IDLE_DEFEND] spare bot='{}' guid={} state={} target='{}' id={} dist={} pos=({},{},{}) action={}",
				bot.name, bot.guid, botStateName(bot.state), target->getName(), target->getID(),
				cheb(target->getPosition(), bot.currentPos), bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
				walked ? "poi_walk" : (standing ? "stay" : "keep_walking"));
			return false;
		}
		auto& d = s_idleDefend[bot.guid];
		d.targetId = target->getID();
		d.sinceMs = now;
		d.anchor = bot.currentPos;
		const int32_t maxHp = player->getMaxHealth();
		botlog::debug("[IDLE_DEFEND] engage bot='{}' guid={} lvl={} state={} target='{}' id={} dist={} pos=({},{},{}) hp={}% town={}",
			bot.name, bot.guid, player->getLevel(), botStateName(bot.state), target->getName(), d.targetId,
			cheb(target->getPosition(), bot.currentPos), bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
			maxHp > 0 ? player->getHealth() * 100 / maxHp : 0, bot.townId);
		castLog(bot, fmt::format("DEFEND: {} is attacking -- fighting back", target->getName()));
		it = s_idleDefend.find(bot.guid);
	}
	auto& d = it->second;

	// Leave rather than weld: a fight the bot cannot finish in time, or one it is losing.
	const int32_t maxHp = player->getMaxHealth();
	const bool lowHp = maxHp > 0 && player->getHealth() * 100 / maxHp <= FISH_DEFEND_RETREAT_HP_PCT;
	if (lowHp || now - d.sinceMs > FISH_DEFEND_MAX_MS) {
		const char* why = lowHp ? "low_hp" : "timeout";
		botlog::debug("[IDLE_DEFEND] leave bot='{}' guid={} reason={} target='{}' fightMs={} kills={} pos=({},{},{})",
			bot.name, bot.guid, why, target->getName(), now - d.sinceMs, d.kills,
			bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		castLogError(bot, fmt::format("DEFEND: leaving the fight with {} ({})", target->getName(), why));
		const uint32_t kills = d.kills;
		clearIdleDefense(bot, why);
		auto& cd = s_idleDefend[bot.guid];
		cd.cooldownUntil = now + IDLE_DEFEND_COOLDOWN_MS;
		cd.kills = kills;
		// Hand the bot to the reroll now: recoverStrandedBot takes a stranded one home, and a dwell
		// pick in view of the monster becomes a POI walk (avoidUnsafeDwell). A walking bot keeps walking.
		if (bot.state == BotAIState::DWELLING || (bot.state == BotAIState::IDLE && !bot.hasWalkTarget)) {
			bot.state = BotAIState::IDLE;
			bot.hasWalkTarget = false;
			bot.currentPOI = nullptr;
			bot.dwellUntil = 0;
			bot.nextRerollTime = now;
		}
		return false;
	}

	// Keep a dweller's timer ahead of the fight so the dwell tail does not end it mid-swing.
	if (bot.state == BotAIState::DWELLING) bot.dwellUntil = std::max(bot.dwellUntil, now + 10000);
	bot.huntTargetId = d.targetId; // the "busy with a monster" contract every busy-gate reads
	{
		auto zIt = s_lastZChangeTime.find(bot.guid);
		const bool inZGrace = zIt != s_lastZChangeTime.end() && now - zIt->second < Z_CHANGE_GRACE_MS;
		if (!inZGrace && player->getAttackedCreature() != target) player->setAttackedCreature(target);
	}
	castSpell(bot, target);
	if (cheb(d.anchor, target->getPosition()) <= FISH_DEFEND_LEASH) {
		chaseTarget(bot, target);
	} else {
		player->setFollowCreature(nullptr);
	}
	return true;
}
