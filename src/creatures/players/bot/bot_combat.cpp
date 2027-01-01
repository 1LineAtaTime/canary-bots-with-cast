/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_combat.cpp — combat, spells/AoE/runes, PvP realism, gang-PK, random PK
//
// BOT_NAV_REALISM Phase 12 module split. Compiles into the SAME libbot_engine.so
// as bot_engine.cpp, so /cavebot reload is unchanged. Shared includes, engine-local
// types and the BotEngine class declaration all live in bot_engine_impl.hpp.
//
// Assembled from several disjoint ranges of bot_engine.cpp, kept in their original
// top-to-bottom order. Every range reported zero inbound AND zero outbound symbols
// from tools/botnavsim/module_promote.py before any of them was carved.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"
#include "creatures/players/bot/bot_gangcore.hpp"
#include "creatures/conditions/condition.hpp" // Condition::getTicks for the [DIVINE_EMP] serverCdMs field (#378)

// ============================================================================
// Gang-PK alpha-strike (Feature 1) — file-scope shared state (no ABI change).
// Wiped on reload; per-guid entries cleared at every member-teardown path via leaveGang().
// ============================================================================
// GangTileClaim / GangMember / GangSession and the s_gang* maps are hoisted to
// bot_engine_impl.hpp — the virtual simulator in bot_tick.cpp reads them too.

// Whether the attacker still fights this victim. An attack on a war enemy gives no PZ lock under Expert PvP, so there
// the attacker's target tells it.
static bool stillFights(const std::shared_ptr<Player>& attacker, const std::shared_ptr<Player>& victim) {
	if (!attacker) return false;
	return attacker->isPzLocked()
		|| (ExpertPvp::isEnabled() && attacker->hasCondition(CONDITION_INFIGHT) && attacker->getAttackedCreature() == victim && attacker->isInWar(victim));
}

// Bot guid -> when it took up a fight with a guild-war attacker it has not hit yet ([GUILD_WAR]).
static std::unordered_map<uint32_t, int64_t> s_warFightSince;

// True if any tile-occupant creature (incl. clientless bots — getCreatureCount sees them, unlike
// getTopVisibleCreature) stands on the tile.
static inline bool gangTileOccupied(const Position& p) {
	auto t = g_game().map.getTile(p);
	return t && t->getCreatureCount() > 0;
}









// ============================================================================
// Vocation helpers
// ============================================================================

uint8_t BotEngine::getBaseVocation(uint8_t vocId) const {
	// One mapping for the whole engine (bot_engine_impl.hpp botBaseVocOf): promoted
	// 5-8 -> 1-4, monk 9 / exalted monk 10 -> 9, unknown -> knight.
	return botBaseVocOf(vocId);
}

int32_t BotEngine::getAttackRange(uint8_t baseVoc) const {
	switch (baseVoc) {
		case 1: return 3; // sorcerer
		case 2: return 3; // druid
		case 3: return 5; // paladin
		case 4: return 1; // knight
		default: return 1;
	}
}

// #352: the vocation's range, shortened by the weapon in hand (Weapon::playerWeaponCheck's range).
int32_t BotEngine::getHitReach(const BotState& bot, const std::shared_ptr<Player>& player) const {
	int32_t weaponRange = 0;
	if (const auto weapon = player ? player->getWeapon(true) : nullptr) {
		const auto type = weapon->getWeaponType();
		if (type == WEAPON_WAND || type == WEAPON_DISTANCE || type == WEAPON_MISSILE) {
			weaponRange = static_cast<int32_t>(weapon->getShootRange())
				+ static_cast<int32_t>(botcompat::weaponProficiencyAttackRange(player));
		}
	}
	return botnav::hitReach(getAttackRange(getBaseVocation(bot.vocationId)), weaponRange);
}

botnav::HoldBand BotEngine::getHoldBand(const BotState& bot, int32_t keepDist) const {
	return botnav::holdBand(keepDist, getHitReach(bot, bot.getPlayer()));
}

// ============================================================================
// Keep-distance helpers
// ============================================================================

int32_t BotEngine::getEffectiveKeepDistance(const BotState& bot) const {
	if (bot.huntScriptId == 0) return 0;
	for (const auto& s : huntScripts_) {
		if (s.id == bot.huntScriptId) {
			switch (getBaseVocation(bot.vocationId)) {
				case 1: return static_cast<int32_t>(s.keepDistanceMS);
				case 2: return static_cast<int32_t>(s.keepDistanceED);
				case 3: return static_cast<int32_t>(s.keepDistanceRP);
				case 4: return static_cast<int32_t>(s.keepDistanceEK);
				case BOT_BASE_VOC_MONK: return static_cast<int32_t>(s.keepDistanceEK); // #197: melee, EK column
				default: return 0;
			}
		}
	}
	return 0;
}

bool BotEngine::findThreatCentroid(BotState& bot, int32_t keepDist, Position& outThreatPos, int32_t& outNearestDist) {
	auto player = bot.getPlayer();
	if (!player) return false;

	const HuntScript* script = nullptr;
	for (const auto& s : huntScripts_) {
		if (s.id == bot.huntScriptId) { script = &s; break; }
	}
	if (!script) return false;
	// Quest = blockers only (botQuestFightsBlockersOnly): nothing is a keep-distance threat, or a
	// mage would back away from every wolf that merely chases it instead of walking the route.
	if (botFightsBlockersOnly(bot, script)) return false;

	// Uses cached spectators (target selection cadence, 600ms TTL).
	refreshSpectatorCacheIfStale(bot);

	int32_t nearestDist = 999;
	Position nearestPos;

	for (uint32_t mid : bot.cachedMonsterIds) {
		auto creature = g_game().getCreatureByID(mid);
		if (!creature || creature->isRemoved() || creature->getHealth() <= 0) continue;
		auto cpos = creature->getPosition();
		if (cpos.z != bot.currentPos.z) continue;

		// Name match against hunt targets.
		// Empty targetNames means "attack all monsters" — only honored during PATROLLING,
		// not for quests, and not for traveling-category scripts (City Walks etc. — they
		// have empty targetNames + empty patrolWaypoints, so falling through to "attack
		// all" would farm wildlife indefinitely on the road — Fix #7).
		std::string monsterName = creature->getName();
		std::transform(monsterName.begin(), monsterName.end(), monsterName.begin(), ::tolower);
		bool match = false;
		if (script->targetNames.empty()) {
			match = (bot.huntPhase == HuntPhase::PATROLLING && !script->isQuest
			         && script->scriptCategory != "traveling");
		} else {
			for (const auto& t : script->targetNames) {
				if (monsterName == t) { match = true; break; }
			}
		}
		if (!match) continue;

		int32_t dist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(cpos.x)),
								std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(cpos.y)));
		if (dist < keepDist && dist < nearestDist) {
			nearestDist = dist;
			nearestPos = cpos;
		}
	}

	if (nearestDist >= keepDist) return false;
	outThreatPos = nearestPos;
	outNearestDist = nearestDist;
	return true;
}

// #256: the first `steps` steps of a raid member's path, stopped before the first floor change or PZ
// tile. A walk list is stored LAST step first (the server pops the back), so "the first steps" are at
// its end. False = nothing left to walk.
static bool gangFirstSteps(const Position& from, std::vector<Direction>& dirs, size_t steps) {
	botnav::keepFirstSteps(dirs, steps, from, [](const Position& p) { return isWalkOnFcTile(p) || botTileInPz(p); });
	return !dirs.empty();
}

bool BotEngine::getRetreatStep(BotState& bot, const Position& threatPos, Direction& outDir) {
	auto player = bot.getPlayer();
	if (!player) return false;

	const Position& pos = bot.currentPos;
	int32_t ox = static_cast<int32_t>(pos.x) - static_cast<int32_t>(threatPos.x);
	int32_t oy = static_cast<int32_t>(pos.y) - static_cast<int32_t>(threatPos.y);

	// Build candidate directions that move AWAY from the threat
	std::vector<Direction> candidates;

	// Primary directions: move in the direction of the offset (away from threat)
	if (ox > 0) candidates.push_back(DIRECTION_EAST);
	else if (ox < 0) candidates.push_back(DIRECTION_WEST);
	if (oy > 0) candidates.push_back(DIRECTION_SOUTH);
	else if (oy < 0) candidates.push_back(DIRECTION_NORTH);

	// Diagonals that move away
	if (ox >= 0 && oy >= 0) candidates.push_back(DIRECTION_SOUTHEAST);
	if (ox >= 0 && oy <= 0) candidates.push_back(DIRECTION_NORTHEAST);
	if (ox <= 0 && oy >= 0) candidates.push_back(DIRECTION_SOUTHWEST);
	if (ox <= 0 && oy <= 0) candidates.push_back(DIRECTION_NORTHWEST);

	// On top of threat — try all
	if (ox == 0 && oy == 0) {
		candidates = {DIRECTION_NORTH, DIRECTION_SOUTH, DIRECTION_EAST, DIRECTION_WEST,
					  DIRECTION_NORTHEAST, DIRECTION_NORTHWEST, DIRECTION_SOUTHEAST, DIRECTION_SOUTHWEST};
	}

	// Shuffle for variety
	auto rng = std::mt19937(std::random_device{}());
	std::shuffle(candidates.begin(), candidates.end(), rng);

	for (auto dir : candidates) {
		Position newPos = pos;
		switch (dir) {
			case DIRECTION_NORTH: newPos.y--; break;
			case DIRECTION_SOUTH: newPos.y++; break;
			case DIRECTION_EAST: newPos.x++; break;
			case DIRECTION_WEST: newPos.x--; break;
			case DIRECTION_NORTHEAST: newPos.x++; newPos.y--; break;
			case DIRECTION_NORTHWEST: newPos.x--; newPos.y--; break;
			case DIRECTION_SOUTHEAST: newPos.x++; newPos.y++; break;
			case DIRECTION_SOUTHWEST: newPos.x--; newPos.y++; break;
			default: continue;
		}
		// Use same walkability check as A* pathfinding
		auto tile = g_game().map.canWalkTo(player, newPos);
		if (tile) {
			// Reject any step that would change z (FC tiles, teleports, AND height-based ramps)
			if (wouldChangeZ(pos, newPos)) continue;
			// #420: nor a step-in MoveEvent cell (a scripted teleport carries no TILESTATE_TELEPORT).
			if (botIsStepTriggerCell(newPos)) {
				s_chase60sHazard++;
				continue;
			}
			// #256: a raid member outside a PZ never steps back into one (it could not attack from there).
			if (s_gangByGuid.count(bot.guid) > 0 && botTileInPz(newPos)) continue;
			outDir = dir;
			return true;
		}
	}
	return false;
}


// ============================================================================
// Self-defense scan (Phase 3)
// ============================================================================

// The "ignore" decision's one hit-back (#123). An outlevelled attacker (bot >= 2x its level) gets
// a slap, not an execution:
//   damage = attacker's CURRENT hp * clamp(attackerLevel / botLevel, 3%, 50%) * U(0.75, 1.25),
//   capped at (hp - 1) / 2, at least 1.
// So a level-8 poking a level-500 bot loses ~3% of its health (a visible token), a level-200 poking a
// level-400 loses up to half -- and nobody ever dies of it: the cap keeps the target alive even if a
// damage modifier doubled the value, and the hit happens once per engagement (ignoredHitBack).
// Applied with combatChangeHealth(nullptr, ...), the same no-PvP-check route the engine uses for
// bot damage (see luaCreatureAddHealth): the bot is the defender here, so no skull is owed, and a
// non-lethal hit needs no kill attribution. Same PZ / floor / LOS / range gates as castSpell.
void BotEngine::ignoreHitBack(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Creature>& attacker) {
	if (!player || !attacker) return;
	// An ignored attack must not cause anonymous damage outside the Expert PvP ledger.
	if (botcompat::expertPvpOn()) return;
	// What Combat::canDoCombat would refuse anyway (#123 review): a raw combatChangeHealth skips
	// those checks, so never touch staff, a ghost, or anyone flagged unattackable.
	if (attacker->isInGhostMode()) return;
	if (auto atkPlayer = attacker->getPlayer()) {
		if ((atkPlayer->getGroup() && atkPlayer->getGroup()->access)
		    || atkPlayer->hasFlag(PlayerFlags_t::CannotBeAttacked)) {
			return;
		}
	}
	const Position from = player->getPosition();
	const Position to = attacker->getPosition();
	if (from.z != to.z) return;
	{
		auto selfTile = g_game().map.getTile(from);
		auto tgtTile = g_game().map.getTile(to);
		if ((selfTile && selfTile->hasFlag(TILESTATE_PROTECTIONZONE))
		    || (tgtTile && tgtTile->hasFlag(TILESTATE_PROTECTIONZONE))) {
			return;
		}
	}
	const int32_t dist = std::max(std::abs(static_cast<int32_t>(from.x) - static_cast<int32_t>(to.x)),
	                              std::abs(static_cast<int32_t>(from.y) - static_cast<int32_t>(to.y)));
	if (dist > RUNE_RANGE || !g_game().map.isSightClear(from, to, true)) return;

	const int32_t hp = attacker->getHealth();
	if (hp <= 2) return; // nothing non-lethal left to take
	const int32_t botLevel = std::max<int32_t>(1, player->getLevel());
	auto ap = attacker->getPlayer();
	const int32_t atkLevel = ap ? std::max<int32_t>(1, ap->getLevel()) : botLevel / 2;
	double frac = std::clamp(static_cast<double>(atkLevel) / static_cast<double>(botLevel), 0.03, 0.5);
	frac *= static_cast<double>(uniform_random(75, 125)) / 100.0;
	const int32_t cap = (hp - 1) / 2;
	const int32_t dmg = std::clamp(static_cast<int32_t>(static_cast<double>(hp) * frac), 1, std::max(1, cap));

	// Look like the vocation's ordinary attack: a bolt from a mage, an arrow from a paladin, a plain
	// hit from a knight (who only lands it from melee range).
	const uint8_t baseVoc = getBaseVocation(bot.vocationId);
	CombatType_t type = COMBAT_PHYSICALDAMAGE;
	if (baseVoc == 4 || baseVoc == BOT_BASE_VOC_MONK) { // #197: a monk punches, from melee only
		if (dist > 1) return;
	} else if (baseVoc == 3) {
		g_game().addDistanceEffect(from, to, CONST_ANI_ARROW);
	} else {
		g_game().addDistanceEffect(from, to, CONST_ANI_ENERGY);
		type = COMBAT_ENERGYDAMAGE;
	}
	botTurn(player, getDirectionTo(from, to));

	CombatDamage damage;
	damage.primary.type = type;
	damage.primary.value = -dmg;
	g_game().combatChangeHealth(nullptr, attacker, damage);
	bot.lastAttackTime = OTSYS_TIME();
	castLog(bot, fmt::format("IGNORE: hit back {} for {} ({}% of {} hp, lv{} vs lv{})",
		attacker->getName(), dmg, static_cast<int>(frac * 100.0), hp, botLevel, atkLevel));
	botlog::debug("[PVP_IGNORE_HITBACK] bot='{}' lv{} -> '{}' lv{} dmg={} hp={}->{}",
		player->getName(), botLevel, attacker->getName(), atkLevel, dmg, hp, attacker->getHealth());
}

void BotEngine::doSelfDefense(BotState& bot) {
	auto player = bot.getPlayer();
	if (!player) return;

	// Handle ignored attacker (outleveled)
	if (bot.ignoredAttackerId > 0) {
		auto ignored = g_game().getCreatureByID(bot.ignoredAttackerId);
		if (!ignored || ignored->isRemoved() || ignored->getHealth() <= 0) {
			bot.ignoredAttackerId = 0;
			return;
		}
		auto target = ignored->getAttackedCreature();
		if (!target || target->getID() != player->getID()) {
			bot.ignoredAttackerId = 0;
			return;
		}
		// Hit back once (50% chance) -- the spec's percentages are unchanged. The HIT is not a real
		// attack spell any more (#123): castSpell picks the bot's best damage option, and an
		// "ignoring" level-500 bot one-shot the level-8 baseline character 3 times out of 6
		// deaths, which made "ignore" the deadliest branch. ignoreHitBack scales the damage to
		// the level gap and can never kill.
		if (!bot.ignoredHitBack) {
			bot.ignoredHitBack = true;
			if (uniform_random(1, 2) == 1) {
				ignoreHitBack(bot, player, ignored);
			}
		}
		return;
	}

	// Scan for players attacking us — uses cached spectators (target selection).
	// Cache TTL 600ms matches Gesior's b_possible_targets refresh cadence.
	std::shared_ptr<Creature> attacker;
	refreshSpectatorCacheIfStale(bot);
	int32_t bestDist = 999;
	for (uint32_t pid : bot.cachedPlayerIds) {
		auto creature = g_game().getCreatureByID(pid);
		if (!creature) continue;
		if (creature->getID() == player->getID()) continue;
		if (creature->isRemoved() || creature->getHealth() <= 0) continue;
		auto p = creature->getPlayer();
		if (!p) continue;
		if (!stillFights(p, player)) continue;  // Stale target — PZ-lock expired, not actively PvPing
		auto target = creature->getAttackedCreature();
		const bool personalHit = botcompat::expertPvpOn() && p->hasAttacked(player);
		if (!personalHit && (!target || target->getID() != player->getID())) continue;
		// #79: a guild-ally BOT is never fought back (bot logic never starts PvP on an ally, so this is
		// a stray hit). A real player always counts as an attacker.
		if (p->isBotPlayer() && guildPvpRefused(bot, p, "self_defense")) continue;
		auto cpos = creature->getPosition();
		if (cpos.z != bot.currentPos.z) continue;
		int32_t dist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(cpos.x)),
								std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(cpos.y)));
		if (dist < bestDist) {
			bestDist = dist;
			attacker = creature;
		}
	}

	if (!attacker) {
		// No one targeting us in spectator range.
		// If already in combat/fleeing, stay while attacker still has PZ-lock (PVP flag)
		if (bot.state == BotAIState::COMBAT || bot.state == BotAIState::FLEEING) {
			if (bot.attackerId > 0) {
				auto storedAttacker = g_game().getCreatureByID(bot.attackerId);
				if (storedAttacker && !storedAttacker->isRemoved() && storedAttacker->getHealth() > 0) {
					auto atkPlayer = storedAttacker->getPlayer();
					if (stillFights(atkPlayer, player)) {
						// Attacker still PZ-locked — stay in combat, chase stored attacker
						if (bot.state == BotAIState::COMBAT) {
							chaseTarget(bot, storedAttacker);
						}
						return;
					}
					// Attacker lost PZ-lock — exit combat
					castLog(bot, "COMBAT END: Attacker PZ-lock expired");
					exitCombat(bot);
					return;
				}
			}
			castLog(bot, "COMBAT END: Attacker dead or gone");
			exitCombat(bot);
		}
		return;
	}

	// Already in combat — update attacker and refresh "last seen" timestamp
	if (bot.state == BotAIState::COMBAT || bot.state == BotAIState::FLEEING) {
		bot.attackerId = attacker->getID();
		s_lastAttackerSeenTime[bot.guid] = OTSYS_TIME(); // Attacker confirmed in spectator range
		return;
	}

	// PKing — if our PK target retaliates, stay in PK_ATTACK (don't switch to self-defense)
	if (bot.state == BotAIState::PK_ATTACK && bot.pkTarget == attacker->getID()) {
		return;
	}

	// Remember if we were PKing (need to clean up if we fight/flee, but not if we ignore)
	bool wasPKing = (bot.state == BotAIState::PK_ATTACK);
	const bool fromJourney = bot.state == BotAIState::TRAVELING; // #301

	// Enter combat — make decision
	// Clear return walk on new combat entry
	s_returnPos.erase(bot.guid);
	s_returnStartTime.erase(bot.guid);

	bot.combatStartTime = OTSYS_TIME();
	bot.lastCombatProgress = OTSYS_TIME();
	bot.combatHpCheckTime = OTSYS_TIME();
	bot.combatHpBaseline = 0;
	bot.combatStalemateCount = 0;
	bot.attackerId = attacker->getID();
	bot.hasWalkTarget = false;
	bot.currentPOI = nullptr;
	bot.preCombatPos = bot.currentPos;
	bot.hasPCPos = true;
	bot.pvpManaSpent = 0;

	// Level-based combat decision
	int32_t botLevel = player->getLevel();
	int32_t attackerLevel = 0;
	auto ap = attacker->getPlayer();
	if (ap) attackerLevel = ap->getLevel();

	bool outleveling = (attackerLevel > 0 && botLevel >= attackerLevel * 2);

	if (botcompat::expertPvpOn() && ap && ap->getZoneType() != ZONE_PVP
	    && g_game().getWorldType() == WORLD_TYPE_PVP
	    && !ap->hasAttacked(player) && !player->isInWar(ap)) {
		// Avoid taking a skull when secure retaliation is unavailable (he only targets us so far).
		bot.state = BotAIState::FLEEING;
		bot.combatDecision = "flee";
		bot.fleeWatch = {};
		bot.hasFleeTarget = false;
		bot.fleeDirectional = false;
		bot.followingCityRoute = false;
		bot.cityRouteWps.clear();
		bot.cityRouteIdx = 0;
	} else if (outleveling) {
		// 17% fight, 83% ignore
		if (uniform_random(1, 6) == 1) {
			bot.state = BotAIState::COMBAT;
			bot.combatDecision = "fight";
			tryEmitChat(bot, player, "combat", /*channelId=*/0);
		} else {
			bot.ignoredAttackerId = attacker->getID();
			bot.ignoredHitBack = false;
			bot.combatStartTime = 0;
			bot.attackerId = 0;
			return;
		}
	} else {
		// 50% fight, 50% flee
		if (uniform_random(1, 2) == 1) {
			bot.state = BotAIState::COMBAT;
			bot.combatDecision = "fight";
			tryEmitChat(bot, player, "combat", /*channelId=*/0);
		} else {
			bot.state = BotAIState::FLEEING;
			bot.combatDecision = "flee";
			bot.fleeWatch = {};
			// Clean flee-to-PZ state for fresh calculation
			bot.hasFleeTarget = false;
			bot.fleeDirectional = false;
			bot.followingCityRoute = false;
			bot.cityRouteWps.clear();
			bot.cityRouteIdx = 0;
			tryEmitChat(bot, player, "flee", /*channelId=*/0);
		}
	}

	if (botcompat::expertPvpOn()) {
		player->setAttackedCreature(nullptr);
		botcompat::resetHand(player);
	}
	// #301: a journey this fight interrupts is resumed by exitCombat (resumeJourneyAfterFight), not dropped.
	if (fromJourney) {
		s_fightJourney[bot.guid] = OTSYS_TIME();
	} else {
		s_fightJourney.erase(bot.guid);
	}

	// Clean up PK state if we were PKing and decided to fight/flee (ignore already returned above)
	if (wasPKing) {
		castLog(bot, fmt::format("PK interrupted by {} — switching to self-defense ({})",
			attacker->getName(), bot.combatDecision));
		bot.pkTarget = 0;
	}

	castLog(bot, fmt::format("COMBAT: {} vs {} (lv{} vs lv{}) decision={}",
		player->getName(), attacker->getName(), botLevel, attackerLevel, bot.combatDecision));
	if (ap && player->isInWar(ap)) {
		g_logger().info("[GUILD_WAR] attacked bot={} attacker={} decision={} expert={}", bot.name, ap->getName(), bot.combatDecision, ExpertPvp::isEnabled() ? 1 : 0);
		if (bot.state == BotAIState::COMBAT) s_warFightSince[bot.guid] = OTSYS_TIME();
	}

	// #80: a guild bot that takes up the fight (or runs) calls its guild. Never on the ignore branch
	// above (it returned). The decision itself is unchanged; bot_guild_assist.cpp gates the call.
	// #452: a bot in a PLAYER guild calls that guild's bots too.
	if (botGuildSidesActive()) {
		guildAssistOnAttacked(bot, player, attacker);
	}
}

// ============================================================================
// Combat state (Phase 3)
// ============================================================================

void BotEngine::doCombat(BotState& bot) {
	BotCostScope costScope(BCB_COMBAT); // #395
	auto player = bot.getPlayer();
	if (!player) return;

	auto attacker = g_game().getCreatureByID(bot.attackerId);
	if (!attacker || attacker->isRemoved() || attacker->getHealth() <= 0) {
		castLog(bot, "COMBAT END: Attacker dead or gone");
		exitCombat(bot);
		return;
	}

	const auto intent = isAssistFighting(bot.guid) ? botpvp::Intent::Assist
		: player->getPvpMode() == PVP_MODE_YELLOW_HAND ? botpvp::Intent::Vigilante
		: botpvp::Intent::Defence;
	if (!botcompat::preparePvp(player, attacker, intent)) {
		exitCombat(bot);
		return;
	}
	if (const auto enemy = attacker->getPlayer(); enemy && player->isInWar(enemy)) {
		// Classic rules: a guild-war attack leaves no mark on the attacker, so with secure mode on the server
		// refuses every hit back. exitCombat turns it on again.
		if (!botcompat::expertPvpOn() && player->hasSecureMode()) {
			player->setSecureMode(false);
		}
		if (const auto it = s_warFightSince.find(bot.guid); it != s_warFightSince.end()) {
			const auto hits = enemy->getDamageMap();
			if (const auto hit = hits.find(player->getID()); hit != hits.end() && hit->second.ticks >= it->second) {
				g_logger().info("[GUILD_WAR] hit_back bot={} attacker={} after={}ms", bot.name, enemy->getName(), hit->second.ticks - it->second);
				s_warFightSince.erase(it);
			}
		}
	}

	// 120s no-progress timeout — extend if attacker still PVP-flagged
	if (OTSYS_TIME() - bot.lastCombatProgress > 120000) {
		auto atkPlayer = attacker->getPlayer();
		if (stillFights(atkPlayer, player)) {
			// Attacker still PVP-flagged — reset progress timer, keep fighting
			bot.lastCombatProgress = OTSYS_TIME();
			castLog(bot, "COMBAT: 120s no-progress but attacker still PVP-flagged — persisting");
		} else {
			castLogError(bot, "COMBAT END: 120s timeout (no progress)");
			exitCombat(bot);
			return;
		}
	}

	// HP stalemate detection: every 60s check if HP changed <10% for both sides
	int64_t now = OTSYS_TIME();
	if (now - bot.combatHpCheckTime >= 60000) {
		bot.combatHpCheckTime = now;
		int32_t botHpPct = player->getMaxHealth() > 0 ? (player->getHealth() * 100 / player->getMaxHealth()) : 100;
		int32_t atkHpPct = 100;
		if (attacker->getMaxHealth() > 0) {
			atkHpPct = attacker->getHealth() * 100 / attacker->getMaxHealth();
		}
		if (bot.combatHpBaseline > 0) {
			int32_t baselineBotHp = bot.combatHpBaseline >> 16;
			int32_t baselineAtkHp = bot.combatHpBaseline & 0xFFFF;
			bool botStale = std::abs(botHpPct - baselineBotHp) < 10;
			bool atkStale = std::abs(atkHpPct - baselineAtkHp) < 10;
			if (botStale && atkStale) {
				bot.combatStalemateCount++;
				if (bot.combatStalemateCount >= 5) {
					castLog(bot, "COMBAT END: 5min stalemate (no HP change)");
					exitCombat(bot);
					return;
				}
			} else {
				bot.combatStalemateCount = 0;
				bot.combatHpBaseline = (botHpPct << 16) | (atkHpPct & 0xFFFF);
			}
		} else {
			bot.combatHpBaseline = (botHpPct << 16) | (atkHpPct & 0xFFFF);
			bot.combatStalemateCount = 0;
		}
	}

	// #99: no new HP low on the attacker for 60 s -> drop the fight and walk back (exitCombat).
	if (bot.combatDecision == "fight" && fightProgressTick(bot, attacker, "combat")) {
		const uint32_t droppedId = attacker->getID();
		exitCombat(bot);
		// Treat it as "ignored" from here on, or doSelfDefense re-enters the same fight next tick.
		bot.ignoredAttackerId = droppedId;
		bot.ignoredHitBack = true;
		return;
	}

	auto tpos = attacker->getPosition();

	// Check if attacker lost PZ-lock (PVP flag) — sole exit criterion
	auto combatAtkPlayer = attacker->getPlayer();
	bool combatAtkPzLocked = stillFights(combatAtkPlayer, player);
	if (!combatAtkPzLocked) {
		if (botcompat::expertPvpOn() && player->getAttackedCreature()) player->setAttackedCreature(nullptr);
		// Attacker lost PZ-lock — 3s grace period then exit
		auto ntIt = s_combatNoTargetSince.find(bot.guid);
		if (ntIt == s_combatNoTargetSince.end()) {
			s_combatNoTargetSince[bot.guid] = OTSYS_TIME();
			return;
		}
		if (OTSYS_TIME() - ntIt->second < 3000) {
			// During grace: still chase but don't attack (prevent white skull)
			chaseTarget(bot, attacker);
			return;
		}
		s_combatNoTargetSince.erase(bot.guid);
		castLog(bot, "COMBAT END: Attacker PZ-lock expired");
		exitCombat(bot);
		return;
	} else {
		s_combatNoTargetSince.erase(bot.guid);
	}

	// Z-level pursuit: target changed floors
	if (tpos.z != bot.currentPos.z) {
		if (bot.resident) return; // Never leaves its floor
		if (bot.fcState == FloorChangeState::NONE) {
			// Cooldown: 1s between z-pursuit attempts (fast chase)
			auto pursuitIt = s_lastZPursuitTime.find(bot.guid);
			if (pursuitIt != s_lastZPursuitTime.end() && OTSYS_TIME() - pursuitIt->second < 1000) {
				return;
			}
			// No attempt limit — Lua had none. Protection = 120s no-progress + 5min stalemate timeouts
			bool goDown = tpos.z > bot.currentPos.z;
			castLog(bot, fmt::format("COMBAT Z-PURSUIT: Target at z={}, bot at z={}, going {}",
				tpos.z, bot.currentPos.z, goDown ? "down" : "up"));
			startFloorChange(bot, goDown, tpos);
			bot.lastCombatProgress = OTSYS_TIME();
			s_lastZPursuitTime[bot.guid] = OTSYS_TIME();
		}
		return;
	}

	// Track target's position while on same z (for transition selection if they change floors)
	s_targetLastSameZPos[bot.guid] = tpos;
	// Record target position in breadcrumb trail for door tracking
	s_targetTrail[bot.guid].add(tpos);

	// BOT_PVP_REALISM: dynamic flee — bail to FLEEING when low on HP (gesior parity:
	// a human runs instead of trading to the death). With haste + walls this is what
	// produces the emergent "running around" the fight.
	int32_t combatHpPct = player->getMaxHealth() > 0 ? (player->getHealth() * 100 / player->getMaxHealth()) : 100;
	if (combatHpPct <= pvpCfg_.fleeHpPct) {
		castLog(bot, fmt::format("COMBAT->FLEE: HP {}% <= {}%", combatHpPct, pvpCfg_.fleeHpPct));
		bot.state = BotAIState::FLEEING;
		bot.combatDecision = "flee";
		bot.fleeWatch = {};
		bot.hasFleeTarget = false;
		bot.fleeDirectional = false;
		bot.followingCityRoute = false;
		bot.cityRouteWps.clear();
		bot.cityRouteIdx = 0;
		bot.combatStartTime = OTSYS_TIME();
		if (player->getAttackedCreature() == attacker) player->setAttackedCreature(nullptr);
		pvpCastBestHaste(bot, player);
		return;
	}

	// Same z-level: attack only if attacker still PZ-locked (prevents white skull on unflagged target)
	if (combatAtkPzLocked) {
		if (player->getAttackedCreature() != attacker) {
			player->setAttackedCreature(attacker);
		}
		// Haste mid-fight when hurt so we can keep pace / reposition.
		if (combatHpPct <= pvpCfg_.hasteHpPct) {
			pvpCastBestHaste(bot, player);
		}
		castSpell(bot, attacker);
		bot.lastPvpAttackTime = OTSYS_TIME();
		// Engaging magic wall: drop one beyond the target to deny a straight escape.
		pvpTryPlaceWall(bot, attacker, /*fleeing=*/false);
	} else {
		// Clear attack target — don't hit unflagged players
		if (player->getAttackedCreature() == attacker) {
			player->setAttackedCreature(nullptr);
		}
	}
	pvpReposition(bot, attacker);
	bot.lastCombatProgress = OTSYS_TIME();
}

void BotEngine::doFleeing(BotState& bot) {
	BotCostScope costScope(BCB_COMBAT); // #395
	auto player = bot.getPlayer();
	if (!player) return;

	auto attacker = g_game().getCreatureByID(bot.attackerId);
	if (!attacker || attacker->isRemoved() || attacker->getHealth() <= 0) {
		castLog(bot, "FLEE END: Attacker dead or gone");
		exitCombat(bot);
		return;
	}

	// Check if attacker lost PZ-lock (PVP flag)
	auto fleeAttackerPlayer = attacker->getPlayer();
	bool attackerPzLocked = stillFights(fleeAttackerPlayer, player);
	if (!attackerPzLocked) {
		// Attacker lost PZ-lock — 3s grace period then exit
		auto ntIt = s_combatNoTargetSince.find(bot.guid);
		if (ntIt == s_combatNoTargetSince.end()) {
			s_combatNoTargetSince[bot.guid] = OTSYS_TIME();
			return;
		}
		if (OTSYS_TIME() - ntIt->second < 3000) {
			return; // Still in grace period — keep fleeing
		}
		s_combatNoTargetSince.erase(bot.guid);
		castLog(bot, "FLEE END: Attacker PZ-lock expired");
		exitCombat(bot);
		return;
	} else {
		s_combatNoTargetSince.erase(bot.guid);
	}

	// The lock alone can last for hours (the attacker fights somebody else), so the flee has two ends of its
	// own. A returning attacker starts a new fight.
	const int64_t now = OTSYS_TIME();
	const Position apos = attacker->getPosition();
	const int32_t attackerDist = std::max(std::abs(static_cast<int32_t>(apos.x) - static_cast<int32_t>(bot.currentPos.x)),
		std::abs(static_cast<int32_t>(apos.y) - static_cast<int32_t>(bot.currentPos.y)));
	const auto fleeEnd = bot.fleeWatch.tick(now, apos.z == bot.currentPos.z && attackerDist <= botflee::VIEW_RANGE);
	if (fleeEnd != botflee::End::None) {
		const auto fleeTile = g_game().map.getTile(bot.currentPos);
		const int inPz = fleeTile && fleeTile->hasFlag(TILESTATE_PROTECTIONZONE) ? 1 : 0;
		if (fleeEnd == botflee::End::HardCap) {
			botlog::debug("[FLEE_STUCK] bot='{}' attacker='{}' still fleeing after {}s pz={} dist={} pos=({},{},{})", bot.name,
				attacker->getName(), bot.fleeWatch.elapsed(now) / 1000, inPz, attackerDist, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		}
		botlog::debug("[FLEE_END] bot='{}' attacker='{}' reason={} after={}s pz={} pos=({},{},{})", bot.name, attacker->getName(),
			fleeEnd == botflee::End::OutOfView ? "out_of_view" : "hard_cap", bot.fleeWatch.elapsed(now) / 1000, inPz,
			bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		castLog(bot, fleeEnd == botflee::End::OutOfView ? "FLEE END: attacker out of view" : "FLEE END: long enough");
		exitCombat(bot);
		// The attacker is still about: don't walk back to where the fight began.
		s_returnPos.erase(bot.guid);
		s_returnStartTime.erase(bot.guid);
		return;
	}

	// 30s flee timeout — extend if attacker still PVP-flagged
	if (OTSYS_TIME() - bot.combatStartTime > 30000) {
		auto attackerPlayer = attacker->getPlayer();
		if (stillFights(attackerPlayer, player)) {
			// Attacker still PVP-flagged — keep fleeing, reset timer
			bot.combatStartTime = OTSYS_TIME();
		} else {
			castLogError(bot, "FLEE END: 30s timeout, attacker PVP flag expired");
			exitCombat(bot);
			return;
		}
	}

	// Check if already in PZ — safe, just wait for timeout/flag expiry
	auto myTile = g_game().map.getTile(bot.currentPos);
	if (myTile && myTile->hasFlag(TILESTATE_PROTECTIONZONE)) {
		return; // Safe in PZ, timeout or flag expiry will exit combat
	}

	// BOT_PVP_REALISM: active-flee behaviors, run every exposed tick.
	//  1) execute a pending vacated-tile wall (placed once we've stepped off the tile),
	//  2) haste to actually outrun the chaser,
	//  3) drop a magic wall between us and the chaser to break pursuit.
	pvpRunPendingWall(bot);
	pvpCastBestHaste(bot, player);
	if (attacker->getPosition().z == bot.currentPos.z) {
		pvpTryPlaceWall(bot, attacker, /*fleeing=*/true);
	}
	if (bot.resident) { // Its own way, inside its area
		residentFlee(bot, attacker);
		return;
	}

	// If following a city route (flee-to-PZ or hunt return), continue
	if (bot.followingCityRoute) {
		if (!followCityRoute(bot)) {
			// Route completed — should be at or near PZ now
			castLog(bot, "FLEE: Reached PZ destination via route");
		}
		return;
	}

	// First time in flee without a target — determine flee path
	if (!bot.hasFleeTarget) {
		bot.hasFleeTarget = true;

		// Option 1: If hunting, use hunt's travelFromWaypoints to return to town
		if (bot.huntScriptId > 0) {
			const HuntScript* script = nullptr;
			for (const auto& s : huntScripts_) {
				if (s.id == bot.huntScriptId) { script = &s; break; }
			}
			if (script && !script->travelFromWaypoints.empty()) {
				// Load hunt return waypoints into city route system
				bot.cityRouteWps = script->travelFromWaypoints;
				bot.cityRouteIdx = 0;
				bot.followingCityRoute = true;
				castLog(bot, fmt::format("FLEE: Following {} hunt return waypoints to town",
					script->travelFromWaypoints.size()));
				// Release hunt reservation so other bots can use this spawn
				activeHunts_.erase(bot.huntScriptId);
				for (auto& s : huntScripts_) {
					if (s.id == bot.huntScriptId && !s.spawnGroup.empty()) {
						activeSpawnGroups_.erase(s.spawnGroup);
						break;
					}
				}
				bot.huntScriptId = 0;
				bot.huntTargetId = 0;
				return;
			}
		}

		// Option 2: Use city routes to nearest PZ (temple/depot/boat).
		// BOT_PVP_REALISM: a pz-locked bot physically cannot enter a PZ — routing there
		// just strands it at the edge. Skip the PZ route while locked and run+haste+wall
		// instead; once the lock expires this re-evaluates and heads to safety.
		bool pzBlocked = pvpCfg_.enablePzAwareFlee && isBotPzLocked(bot);
		if (pzBlocked) {
			castLog(bot, "FLEE: pz-locked — skipping PZ route, running until lock expires");
		}
		if (!pzBlocked && bot.townId > 0) {
			auto graphIt = cityRouteGraphs_.find(bot.townId);
			if (graphIt != cityRouteGraphs_.end()) {
				// Find the PZ destination with the closest route source
				std::string bestDest;
				int32_t bestSourceDist = INT32_MAX;
				for (const std::string& dst : {"temple", "depot", "boat"}) {
					std::string src = findBestRouteSource(bot.townId, bot.currentPos, dst, {});
					if (src.empty()) continue;
					auto poiIt = graphIt->second.pois.find(src);
					if (poiIt == graphIt->second.pois.end()) continue;
					int32_t d = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(poiIt->second.x))
						+ std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(poiIt->second.y))
						+ std::abs(static_cast<int32_t>(bot.currentPos.z) - static_cast<int32_t>(poiIt->second.z)) * 10;
					if (d < bestSourceDist) {
						bestSourceDist = d;
						bestDest = dst;
					}
				}
				if (!bestDest.empty() && startCityRoute(bot, "", bestDest)) {
					castLog(bot, fmt::format("FLEE: Navigating to PZ via city route to '{}'", bestDest));
					return;
				}
			}
		}

		// Option 3: No route available — fall back to directional flee
		castLog(bot, "FLEE: No PZ route found, using directional flee");
		bot.fleeDirectional = true;
	}

	// Directional flee fallback (original behavior)
	if (!player->listWalkDir.empty() || !bot.fleeWatch.mayWalk(now)) return;

	if (apos.z != bot.currentPos.z) return;

	int32_t dx = static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(apos.x);
	int32_t dy = static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(apos.y);
	int32_t dist = std::max(std::abs(dx), std::abs(dy));
	if (dist == 0) dist = 1;

	Position fleePos;
	fleePos.x = static_cast<uint16_t>(static_cast<int32_t>(bot.currentPos.x) + (dx * FLEE_DISTANCE / dist));
	fleePos.y = static_cast<uint16_t>(static_cast<int32_t>(bot.currentPos.y) + (dy * FLEE_DISTANCE / dist));
	fleePos.z = bot.currentPos.z;

	if (!goTo(bot, fleePos)) {
		bot.fleeWatch.walkFailed(now);
	}
}

void BotEngine::doPKAttack(BotState& bot) {
	BotCostScope costScope(BCB_COMBAT); // #395
	auto player = bot.getPlayer();
	if (!player) return;

	// #28: a raid member first runs the squad clock (DISENGAGE) and the FOCUS election, which may
	// move bot.pkTarget onto a defender (or back to the victim) before the validity check below.
	if (s_gangByGuid.count(bot.guid) > 0 && gangTickSession(bot)) return;

	auto target = g_game().getCreatureByID(bot.pkTarget);
	if (!target || target->isRemoved() || target->getHealth() <= 0) {
		castLog(bot, "PK: Target dead or gone");
		s_pkExitWhy = "target_gone";
		exitPK(bot);
		return;
	}
	if (humanPartyPvpBlocked(bot, target, "pk_attack")) { // #91 follow-up: defence only in a human party
		exitPK(bot);
		return;
	}
	// #79: never fight a guild ally (a raid FOCUS switch onto a defender, a re-engage, a forced raid).
	if (const auto tp = target->getPlayer(); tp && guildPvpRefused(bot, tp, "pk_attack")) {
		s_pkExitWhy = "guild_ally";
		exitPK(bot);
		return;
	}

	if (!botcompat::preparePvp(player, target, s_gangByGuid.count(bot.guid)
	    ? botpvp::Intent::Raid : botpvp::Intent::Focus)) {
		s_pkExitWhy = "expert_pvp";
		exitPK(bot);
		return;
	}

	// Hard max PK duration (#172): each fight draws its own cap in
	// [PK_MAX_DURATION_MIN_MS, PK_MAX_DURATION_MAX_MS] instead of a flat 5 min, so fights
	// do not all end on the same clock. Derived from (guid, combatStartTime): stable for the
	// whole fight, different per fight, and no per-bot state to keep or clear.
	{
		const uint64_t seed = (static_cast<uint64_t>(bot.guid) * 0x9E3779B97F4A7C15ull) ^ static_cast<uint64_t>(bot.combatStartTime);
		const int64_t fightCapMs = PK_MAX_DURATION_MIN_MS
			+ static_cast<int64_t>((seed ^ (seed >> 29)) % static_cast<uint64_t>(PK_MAX_DURATION_MAX_MS - PK_MAX_DURATION_MIN_MS + 1));
		if (OTSYS_TIME() - bot.combatStartTime > fightCapMs) {
			castLog(bot, fmt::format("PK END: max duration reached ({}s)", fightCapMs / 1000));
			botlog::debug("[PK_END] guid={} name='{}' reason=max_duration cap={}s", bot.guid, bot.name, fightCapMs / 1000);
			s_pkExitWhy = "max_duration";
			exitPK(bot);
			return;
		}
	}

	// No-progress timeout (target unreachable, stuck, etc.)
	if (OTSYS_TIME() - bot.lastCombatProgress > PK_TIMEOUT * 1000) {
		castLogError(bot, "PK: Timeout, giving up");
		if (!s_gangByGuid.count(bot.guid)) { // gang members never solo-reengage their raid victim
			s_reengageTarget[bot.guid] = bot.pkTarget;
			s_reengageUntil[bot.guid] = OTSYS_TIME() + 60000;
		}
		s_pkExitWhy = "timeout";
		exitPK(bot);
		return;
	}

	// HP stalemate detection: every 60s check if HP changed <10% for both sides
	int64_t now = OTSYS_TIME();
	if (now - bot.combatHpCheckTime >= 60000) {
		bot.combatHpCheckTime = now;
		int32_t botHpPct = player->getMaxHealth() > 0 ? (player->getHealth() * 100 / player->getMaxHealth()) : 100;
		int32_t tgtHpPct = 100;
		if (target->getMaxHealth() > 0) {
			tgtHpPct = target->getHealth() * 100 / target->getMaxHealth();
		}
		if (bot.combatHpBaseline > 0) {
			int32_t baselineBotHp = bot.combatHpBaseline >> 16;
			int32_t baselineTgtHp = bot.combatHpBaseline & 0xFFFF;
			bool botStale = std::abs(botHpPct - baselineBotHp) < 10;
			bool tgtStale = std::abs(tgtHpPct - baselineTgtHp) < 10;
			if (botStale && tgtStale) {
				bot.combatStalemateCount++;
				if (bot.combatStalemateCount >= 3) {
					castLog(bot, "PK END: 3min stalemate (no HP change)");
					s_pkExitWhy = "stalemate";
					exitPK(bot);
					return;
				}
			} else {
				bot.combatStalemateCount = 0;
				bot.combatHpBaseline = (botHpPct << 16) | (tgtHpPct & 0xFFFF);
			}
		} else {
			bot.combatHpBaseline = (botHpPct << 16) | (tgtHpPct & 0xFFFF);
			bot.combatStalemateCount = 0;
		}
	}

	auto tpos = target->getPosition();

	// PZ check.
	auto tile = g_game().map.getTile(tpos);
	if (tile && tile->hasFlag(TILESTATE_PROTECTIONZONE)) {
		// Gang member: the victim reached safety — it either DIED (respawned in the temple PZ) or
		// fled into a depot/temple. The raid is over: disband and do NOT camp the edge or re-engage
		// (the per-victim cooldown prevents re-jumping). Normal 1:1 PK still waits at the edge below.
		if (s_gangByGuid.count(bot.guid)) {
			s_reengageTarget.erase(bot.guid);
			s_reengageUntil.erase(bot.guid);
			castLog(bot, "GANG PK: victim reached a PZ (dead/fled) — disbanding");
			s_pkExitWhy = "victim_pz";
			exitPK(bot); // calls leaveGang internally
			return;
		}
		if (!player->isPzLocked()) {
			castLog(bot, "PK: Our PVP flag expired while waiting at PZ");
			exitPK(bot);
			return;
		}
		// Keep progress timer fresh — don't let PK_TIMEOUT trigger while waiting
		bot.lastCombatProgress = OTSYS_TIME();
		return; // Wait at PZ edge, resume automatically when target exits PZ
	}

	// Exit PK if neither side has PZ-lock (fight is truly over)
	// Grace period: skip for first 5s so bot can land initial attack and create PZ-lock
	if (!player->isPzLocked() && OTSYS_TIME() - bot.combatStartTime > 5000) {
		auto targetPlayer = target->getPlayer();
		if (targetPlayer && !stillFights(player, targetPlayer) && !stillFights(targetPlayer, player)) {
			castLog(bot, "PK END: Neither side has PZ-lock, fight over");
			s_pkExitWhy = "no_pzlock";
			exitPK(bot);
			return;
		}
	}

	// #28 / #103: off screen the bot stops reading the target's position and tracks it with exiva.
	if (pvpHandleLostTarget(bot, player, target)) return;

	// #99: no new HP low on the target for 60 s -> drop the fight (exitPK walks back to the
	// pre-combat tile along a pathfinder-verified route).
	if (fightProgressTick(bot, target, "pk")) {
		s_pkExitWhy = "no_progress";
		exitPK(bot);
		return;
	}

	// Leash — extended range for PK commands (30 tiles)
	if (tpos.z == bot.currentPos.z) {
		int32_t dist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(tpos.x)),
								std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(tpos.y)));
		if (dist > 30) {
			castLogError(bot, "PK: Target too far, giving up");
			if (!s_gangByGuid.count(bot.guid)) { // gang members never solo-reengage their raid victim
				s_reengageTarget[bot.guid] = bot.pkTarget;
				s_reengageUntil[bot.guid] = OTSYS_TIME() + 60000;
			}
			s_pkExitWhy = "leash";
			exitPK(bot);
			return;
		}
	}

	// Z-level pursuit: target changed floors
	if (tpos.z != bot.currentPos.z) {
		if (bot.fcState == FloorChangeState::NONE) {
			// Cooldown: 1s between z-pursuit attempts (fast chase)
			auto pursuitIt = s_lastZPursuitTime.find(bot.guid);
			if (pursuitIt != s_lastZPursuitTime.end() && OTSYS_TIME() - pursuitIt->second < 1000) {
				return;
			}
			// No attempt limit — Lua had none. Protection = 120s no-progress + PK timeout
			bool goDown = tpos.z > bot.currentPos.z;
			castLog(bot, fmt::format("PK Z-PURSUIT: Target at z={}, bot at z={}, going {}",
				tpos.z, bot.currentPos.z, goDown ? "down" : "up"));
			startFloorChange(bot, goDown, tpos);
			bot.lastCombatProgress = OTSYS_TIME();
			s_lastZPursuitTime[bot.guid] = OTSYS_TIME();
		}
		return;
	}

	// Track target's position while on same z (for transition selection if they change floors)
	s_targetLastSameZPos[bot.guid] = tpos;
	// Record target position in breadcrumb trail for door tracking
	s_targetTrail[bot.guid].add(tpos);

	// #256: a raid member standing in a PZ steps out (or leaves the raid); nothing below can hit from there.
	if (s_gangByGuid.count(bot.guid) && gangHandlePz(bot, player, target)) return;

	// Same rule as a normal player: no weapon auto-attack while standing in a protection zone, nor
	// against a target in one. Clear the engine attack-target if either is in a PZ (the bot keeps
	// repositioning out / waits at the edge) so it never deals weapon damage from a PZ.
	{
		auto selfTile = g_game().map.getTile(bot.currentPos);
		auto tgtTile = g_game().map.getTile(tpos);
		bool blockedByPz = (selfTile && selfTile->hasFlag(TILESTATE_PROTECTIONZONE))
			|| (tgtTile && tgtTile->hasFlag(TILESTATE_PROTECTIONZONE));
		if (blockedByPz) {
			if (player->getAttackedCreature()) player->setAttackedCreature(nullptr);
		} else if (player->getAttackedCreature() != target) {
			// Same z-level: set attacked creature for weapon auto-attacks
			player->setAttackedCreature(target);
			// chaseMode=true auto-sets followCreature which walks to dist=0.
			// For keepDist bots, clear follow — our chaseTarget handles positioning.
			int32_t kd = getEffectiveKeepDistance(bot);
			if (kd > 0) {
				player->setFollowCreature(nullptr);
			}
		}
	}

	castSpell(bot, target);
	// BOT_PVP_REALISM: as the aggressor, wall a fleeing victim's straight escape, and
	// reposition like a human (knights circle, distance vocs kite) instead of standing still.
	if (s_gangByGuid.count(bot.guid)) {
		// Gang member (Feature 1): coordinated escape-tile wall-box (one-bot-per-tile, never on an
		// ally's line of fire) + ED paralyze on a fleeing victim. Replaces the 1:1 single wall.
		maintainGangBox(bot);
		gangParalyzeIfFleeing(bot);
	} else {
		pvpTryPlaceWall(bot, target, /*fleeing=*/false);
	}
	if (s_gangByGuid.count(bot.guid)) {
		gangReposition(bot, player, target); // #256
	} else {
		pvpReposition(bot, target);
	}
	if (s_gangByGuid.count(bot.guid)) {
		noteGangStall(bot, target); // #166 telemetry: a raid member that cannot hit the focus
		// #166 fix: a raid member walled off / queued behind its mates stops crowding the way in once
		// it could not hit for GANG_STALL_LEAVE_MS (a magic wall lasts ~20 s, so one wall is waited
		// out) instead of standing there for the full PK_TIMEOUT, and leaves while the others fight.
		if (s_botYieldEnabled) {
			auto st = s_gangStallSince.find(bot.guid);
			if (st != s_gangStallSince.end() && OTSYS_TIME() - st->second > GANG_STALL_LEAVE_MS) {
				castLog(bot, "GANG PK: cannot reach the victim (walled / queued) -- dropping out");
				s_pkExitWhy = "unreachable";
				exitPK(bot);
				return;
			}
		}
	}

	// PZ-lock tracking (lastCombatProgress NOT reset here — let stalemate/timeout detect stuck fights)
	bot.lastPvpAttackTime = OTSYS_TIME();
}

// ============================================================================
// Combat helpers (Phase 3)
// ============================================================================

// ============================================================================
// BOT_LURE_KITE — kite-backtrack.
//
// A keep-distance bot that has run out of room (A* retreat found nothing, the
// single-step retreat failed, or the 15-tile waypoint drift cap refused the
// retreat) used to STAND STILL and tank the pack. It now retraces the patrol
// waypoints it has ALREADY WALKED — ground the bot demonstrably crossed, so it is
// walkable and on the right floor — ping-ponging over that stretch until the pack
// is dead, then resuming the patrol at the waypoint it is physically standing on.
//
// Three things make this safe rather than a new source of oscillation:
//   * while kiting, the kite IS the retreat — the stock PHASE-1 retreat is skipped,
//     so the two cannot fight each other for the same tick's movement;
//   * a direction is only taken if it INCREASES distance to the nearest threat, and
//     the burst path is rejected if it would pass through the threat's keep-distance
//     band — walking back into the pack at equal move speed is the obvious failure;
//   * both of scanAndAttackMonster's target-abandonment checks are suppressed while
//     kiting (see the comments there), which is exactly why the give-up exit arms
//     botKiteCooldownMs: without it a give-up could re-arm on the next tick and
//     starve those checks forever, leaving only the 5400s/12600s safety ceiling.
// ============================================================================

void BotEngine::endKiteBacktrack(BotState& bot, bool gaveUp, const char* reason) {
	auto it = s_kite.find(bot.guid);
	if (it == s_kite.end() || !it->second.active) return;
	auto& run = it->second;

	const HuntScript* script = nullptr;
	for (const auto& s : huntScripts_) {
		if (s.id == bot.huntScriptId) { script = &s; break; }
	}

	// Resume where the bot PHYSICALLY IS, not where it was when the kite started. The
	// cursor is the waypoint it last walked to, so the forward route from there is short
	// and known-walkable; jumping back to the pre-kite index would hand followWaypoints a
	// head tens of tiles away and let its 30s per-waypoint stuck timer eat the difference.
	// (The lookahead skip may then fast-forward through the re-walked stretch — benign,
	// and arguably what a player would do.)
	// #413: the cursor indexes the PATROL list of the script the run began on. A run that outlives its
	// patrol (the phase moved to LEAVING mid-kite, or the hunt changed) must not write it into the new
	// phase's cursor: hunt 23 entered LEAVING, the kite exited, and `LEAVING wp 60/16` ended the leg at once.
	const bool patrolStillOwns = bot.state == BotAIState::HUNTING && bot.huntPhase == HuntPhase::PATROLLING
		&& run.scriptId == bot.huntScriptId;
	if (!gaveUp && !patrolStillOwns) {
		botlog::debug("[KITE_STALE] bot='{}' script={} run_script={} state={} phase={} cursor={} kept_wp={} reason={}",
			bot.name, bot.huntScriptId, run.scriptId, botStateName(bot.state), static_cast<int>(bot.huntPhase),
			run.cursor, bot.huntWaypointIdx, reason);
	}
	if (!gaveUp && patrolStillOwns && script && run.cursor < script->patrolWaypoints.size()) {
		bot.huntWaypointIdx = run.cursor;
		bot.huntWaypointSkipCount = 0;
		// The per-waypoint stuck timer self-resets on an index change, but not if the
		// cursor happens to equal the index it already held.
		s_routeWpTimer.erase(bot.guid);
	}

	const int64_t cooldownUntil = gaveUp ? OTSYS_TIME() + lureCfg_.kiteCooldownMs : 0;
	castLog(bot, fmt::format("KITE: exit ({}) legs={} resumeWp={}", reason, run.legs,
		bot.huntWaypointIdx));
	botlog::debug("[BotEngine] KITE {} script={} legs={} elapsed={}s resumeWp={} reason={}",
		bot.name, bot.huntScriptId, run.legs,
		run.startMs > 0 ? (OTSYS_TIME() - run.startMs) / 1000 : 0, bot.huntWaypointIdx, reason);

	KiteRun fresh;
	fresh.cooldownUntilMs = cooldownUntil;
	run = fresh;
}

// Blocked in the current direction — either A* found nothing or the burst would dive into
// the pack. Reverse ONLY if the other end of the window actually improves our distance to
// the threat; otherwise there is nothing to gain by running into it, so give up and let the
// stock stand-and-fight take over (with the give-up cooldown armed, so the suppressed
// target-abandonment checks get their turn).
// Returns true if the run continues (caller owns the tick), false if the run ended.
bool BotEngine::kiteReverseOrGiveUp(BotState& bot, KiteRun& run,
                                    const std::vector<Waypoint>& wps, const Position& threatPos) {
	if (++run.pathFails < 2) return true; // one blocked tick is noise, not a decision
	run.pathFails = 0;
	const size_t alt = (run.dir < 0)
		? std::min(run.cursor + 1, run.anchorIdx)
		: (run.cursor > run.minIdx ? run.cursor - 1 : run.cursor);
	const auto& altWp = wps[std::min(alt, wps.size() - 1)];
	const int32_t curThreatDist = std::max(
		std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(threatPos.x)),
		std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(threatPos.y)));
	const int32_t altThreatDist = std::max(
		std::abs(static_cast<int32_t>(altWp.pos.x) - static_cast<int32_t>(threatPos.x)),
		std::abs(static_cast<int32_t>(altWp.pos.y) - static_cast<int32_t>(threatPos.y)));
	if (alt == run.cursor || altThreatDist <= curThreatDist) {
		endKiteBacktrack(bot, /*gaveUp=*/true, "no_direction_improves");
		return false;
	}
	run.dir = static_cast<int8_t>(-run.dir);
	++run.legs;
	run.cursor = std::min(alt, wps.size() - 1);
	return true;
}

bool BotEngine::tryKiteBacktrack(BotState& bot, const Position& threatPos, int32_t keepDist) {
	if (!lureCfg_.kiteEnable) return false;
	auto player = bot.getPlayer();
	if (!player) return false;

	// Only a hunting bot on a patrol has a trail of already-walked waypoints to use.
	if (bot.state != BotAIState::HUNTING || bot.huntPhase != HuntPhase::PATROLLING) {
		clearKiteRun(bot.guid);
		return false;
	}
	const HuntScript* script = nullptr;
	for (const auto& s : huntScripts_) {
		if (s.id == bot.huntScriptId) { script = &s; break; }
	}
	// A kite leads back along the lap, so it stops when the hunt time is up.
	if (!script || script->patrolWaypoints.empty() || huntOvertimeMs(bot, script) > 0) {
		clearKiteRun(bot.guid);
		return false;
	}
	const auto& wps = script->patrolWaypoints;

	auto& run = s_kite[bot.guid];
	const int64_t now = OTSYS_TIME();

	// Staleness stamp: every other condition in this gate is equally TRUE for a NEW hunt
	// on a DIFFERENT script (a virtual reroll during hibernation produces exactly that),
	// while the cursors would still index the OLD script's patrol — an out-of-bounds read
	// that no amount of phase checking would catch.
	if (run.active && (run.scriptId != bot.huntScriptId
	                   || run.cursor >= wps.size() || run.minIdx >= wps.size()
	                   || run.anchorIdx > wps.size())) {
		KiteRun fresh;
		fresh.cooldownUntilMs = run.cooldownUntilMs;
		run = fresh;
	}

	if (!run.active) {
		if (now < run.cooldownUntilMs) return false;
		// huntWaypointIdx == size is a real state: the lap-wrap reset lives BELOW the
		// target gate in doHuntPatrol, so the index stays one past the end for the whole
		// duration of a fight at the lap boundary. And at index 0 the already-walked
		// stretch belongs to the PREVIOUS lap, which this window model cannot represent.
		// Post-wrap kiting is therefore unavailable by design.
		if (bot.huntWaypointIdx == 0 || bot.huntWaypointIdx >= wps.size()) return false;

		// Build the window: walk backwards while the ground stays same-floor, is not a
		// floor-change/teleport waypoint (kiting through a ladder would drop the pack and
		// can strand the bot), and stays inside the span cap.
		size_t minIdx = bot.huntWaypointIdx;
		for (size_t i = bot.huntWaypointIdx; i-- > 0;) {
			const auto& w = wps[i];
			if (w.pos.z != bot.currentPos.z) break;
			if (isFloorChangeType(w.type) || w.isWalkOnFc) break;
			const int32_t d = std::max(
				std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(w.pos.x)),
				std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(w.pos.y)));
			if (d > lureCfg_.kiteMaxSpanTiles) break;
			minIdx = i;
			if (bot.huntWaypointIdx - i >= static_cast<size_t>(std::max(1, lureCfg_.kiteDepthWps))) break;
		}
		// Fewer than two usable waypoints is not a corridor to run in — keep the old
		// stand-and-fight behaviour rather than inventing a one-tile shuffle.
		if (bot.huntWaypointIdx - minIdx < 2) return false;

		run = KiteRun {};
		run.active = true;
		run.scriptId = bot.huntScriptId;
		run.anchorIdx = bot.huntWaypointIdx;
		run.minIdx = minIdx;
		run.cursor = bot.huntWaypointIdx - 1;
		run.dir = -1;
		run.startMs = now;
		runawayStats().kites++;
		castLog(bot, fmt::format("KITE: enter window wp {}..{} (cursor {})",
			run.minIdx, run.anchorIdx, run.cursor));
	}

	// --- give-up bounds ---------------------------------------------------------------
	if (run.legs > static_cast<uint8_t>(std::max(1, lureCfg_.kiteMaxLegs))) {
		endKiteBacktrack(bot, /*gaveUp=*/true, "max_legs");
		return false;
	}
	if (now - run.startMs > lureCfg_.kiteMaxMs) {
		endKiteBacktrack(bot, /*gaveUp=*/true, "timeout");
		return false;
	}
	// Drifted off the corridor entirely (PHASE 3 approach can do this between threats).
	const auto& cursorWp = wps[run.cursor];
	int32_t distToCursor = std::max(
		std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(cursorWp.pos.x)),
		std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(cursorWp.pos.y)));
	if (cursorWp.pos.z != bot.currentPos.z || distToCursor > lureCfg_.kiteMaxSpanTiles) {
		endKiteBacktrack(bot, /*gaveUp=*/true, "off_corridor");
		return false;
	}
	// No-progress watchdog. A kite that is not closing on its cursor is not kiting, and
	// riding the full kiteMaxMs to find that out costs 45s of suppressed target
	// abandonment for nothing (measured live: most give-ups were `legs=0 timeout`).
	// Anything stalled this long has already been through the reversal logic twice.
	if (run.bestDistMs == 0 || distToCursor < run.bestDist) {
		run.bestDist = static_cast<int32_t>(distToCursor);
		run.bestDistMs = now;
	} else if (now - run.bestDistMs > KITE_NO_PROGRESS_MS) {
		endKiteBacktrack(bot, /*gaveUp=*/true, "no_progress");
		return false;
	}

	// --- advance the cursor when we reach it, ping-ponging inside the window ----------
	if (distToCursor <= 1) {
		size_t next = run.cursor;
		if (run.dir < 0) {
			if (run.cursor > run.minIdx) {
				next = run.cursor - 1;
			} else {
				run.dir = 1;
				++run.legs;
				next = std::min(run.cursor + 1, run.anchorIdx);
			}
		} else {
			if (run.cursor + 1 <= run.anchorIdx) {
				next = run.cursor + 1;
			} else {
				run.dir = -1;
				++run.legs;
				next = run.cursor > run.minIdx ? run.cursor - 1 : run.cursor;
			}
		}
		run.cursor = std::min(next, wps.size() - 1);
		// New cursor, new baseline: the watchdog measures progress toward the waypoint
		// currently being walked to, and every advance legitimately increases the distance.
		run.bestDistMs = 0;
		distToCursor = std::max(
			std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(wps[run.cursor].pos.x)),
			std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(wps[run.cursor].pos.y)));
	}

	// Don't interrupt an in-flight walk, and honour the shared retreat cooldown so
	// spells still get their tick between bursts (same contract as the stock retreat).
	if (!player->listWalkDir.empty()) return true;
	const auto rIt = s_retreatUntil.find(bot.guid);
	if (rIt != s_retreatUntil.end() && now < rIt->second) return true;

	// --- walk a 2-step burst toward the cursor ----------------------------------------
	const Position target = wps[run.cursor].pos;
	FindPathParams fpp;
	fpp.fullPathSearch = false;
	fpp.clearSight = false;
	fpp.allowDiagonal = true;
	fpp.keepDistance = false;
	fpp.maxSearchDist = 12;
	fpp.minTargetDist = 0;
	fpp.maxTargetDist = 1;

	std::vector<Direction> dirList;
	if (!g_game().map.getPathMatching(player, target, dirList,
			FrozenPathingConditionCall(target), fpp)) {
		if (kiteReverseOrGiveUp(bot, run, wps, threatPos)) return true;
		return false;
	}
	// NOTE: pathFails is NOT reset here. A path can be found and then rejected below
	// for diving into the pack, and resetting on "A* succeeded" would zero the counter
	// every tick — so the rejection path could never reach its reversal threshold, which
	// is the stand-still bug re-created through a different door. It resets only once a
	// walk is actually issued.

	const size_t steps = trimChasePath(dirList, 2);
	// Same FC guard the stock retreat uses: the window excludes floor-change WAYPOINTS,
	// but the A* path between two same-z waypoints can still cross a floor-change TILE.
	if (hasRetreatHazardInPath(bot.currentPos, dirList)) {
		endKiteBacktrack(bot, /*gaveUp=*/true, "fc_tile_in_path");
		return false;
	}
	// Reject a burst that would walk us THROUGH the pack. Simulated step by step, because a
	// two-step path can dive past a monster and come out the far side looking fine at both
	// endpoints.
	//
	// The threshold is RELATIVE to where we already stand, not an absolute keep-distance
	// band. An absolute band is unsatisfiable exactly when the kite matters most: a bot
	// cornered at distance 1 with keepDist 3 has every escape step land at distance 2,
	// inside the band, so every burst was rejected and the bot stood still for the full
	// 45s timeout while believing it was kiting. Measured live 2026-08-20: 8 of 12 runs
	// ended `legs=0 reason=timeout`. Allowing any step that does not bring us CLOSER than
	// we already are keeps the "don't dive past the monster" guarantee and still lets a
	// cornered bot leave.
	{
		const int32_t band = std::max(1, keepDist > 0 ? keepDist - 1 : 1);
		const int32_t startDist = std::max(
			std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(threatPos.x)),
			std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(threatPos.y)));
		const int32_t floorDist = std::min(band, startDist);
		const bool dives = botnav::anyWalkTile(bot.currentPos, dirList, [&](const Position& sim) {
			const int32_t td = std::max(
				std::abs(static_cast<int32_t>(sim.x) - static_cast<int32_t>(threatPos.x)),
				std::abs(static_cast<int32_t>(sim.y) - static_cast<int32_t>(threatPos.y)));
			return sim.z == threatPos.z && td < floorDist;
		});
		if (dives) {
			// This way dives into the pack. Treat it exactly like a failed path — the
			// reversal logic below is what decides whether the other direction is any
			// better, and gives up if neither is. Returning here without doing that was
			// the second half of the stand-still bug: pathFails grew forever and nothing
			// ever reconsidered the direction.
			if (kiteReverseOrGiveUp(bot, run, wps, threatPos)) return true;
			return false;
		}
	}

	run.pathFails = 0; // a real step was taken; earlier blocked/rejected ticks are history
	botStartAutoWalk(bot, player, dirList);
	// Recording progress is not cosmetic: scanAndAttackMonster's Check 1 fires whenever
	// lastCombatProgress did not change this tick, and the stock retreat sets it for
	// exactly this reason.
	bot.lastCombatProgress = now;
	s_retreatUntil[bot.guid] = now + static_cast<int64_t>(steps) * 300LL + 300LL;
	if (bot.tickCounter % 10 == 0) {
		castLog(bot, fmt::format("KITE: {} steps -> wp {} ({},{},{}) dir={} legs={}",
			steps, run.cursor, target.x, target.y, target.z, static_cast<int>(run.dir), run.legs));
	}
	return true;
}

void BotEngine::chaseTarget(BotState& bot, const std::shared_ptr<Creature>& target, bool finish) {
	auto player = bot.getPlayer();
	if (!player) return;
	if (bot.resident) { // Only on its own tiles
		residentFightMove(bot, target);
		return;
	}

	auto tpos = target->getPosition();
	if (tpos.z != bot.currentPos.z) return; // different floor, skip

	uint8_t baseVoc = getBaseVocation(bot.vocationId);
	int32_t attackRange = getAttackRange(baseVoc);
	int32_t keepDist = getEffectiveKeepDistance(bot);

	int32_t dist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(tpos.x)),
							std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(tpos.y)));

	// Which branch a hunter's tick took.
	const auto note = [&](ChaseBranch b) {
		if (target->getID() == bot.huntTargetId) runawayStats().chase[static_cast<size_t>(b)]++;
	};
	const auto flees = [](const std::shared_ptr<Creature>& c) {
		const auto m = s_runawayEnabled ? c->getMonster() : nullptr;
		return m && m->isFleeing();
	};

	// === KEEP-DISTANCE: UNIFIED KITING ===
	// Three phases: (1) Retreat from ANY nearby monster too close,
	//               (2) Deadband — stay put if in [keepDist, keepDist+1] from target,
	//               (3) Approach target if too far (bot must get into attack range).
	if (keepDist > 0) {
		// #352: the band ends where the bot can still hit. It used to be max(keepDist + 1, attackRange),
		// i.e. 3-4 for a mage whose every target spell has range 3 (bar one).
		const int32_t oldMax = std::max(keepDist + 1, attackRange);
		const botnav::HoldBand band = getHoldBand(bot, keepDist);

		// CRITICAL: chaseMode=true causes setAttackedCreature to auto-set followCreature,
		// which walks the bot to dist=0 and completely overrides our keepDistance logic.
		if (player->getFollowCreature()) {
			player->setFollowCreature(nullptr);
		}

		// Don't interrupt active walking — let current steps complete
		if (!player->listWalkDir.empty()) {
			note(ChaseBranch::Walking);
			return;
		}

		// Step after a target that runs away until it can be hit again.
		if (finish) {
			s_retreatUntil.erase(bot.guid);
			FindPathParams fpp;
			fpp.fullPathSearch = true;
			fpp.clearSight = true;
			fpp.allowDiagonal = true;
			fpp.keepDistance = true;
			fpp.maxSearchDist = 2 * botrunaway::FINISH_RADIUS;
			fpp.minTargetDist = 1;
			fpp.maxTargetDist = band.hi;
			std::vector<Direction> dirList;
			if (g_game().map.getPathMatching(player, tpos, dirList, FrozenPathingConditionCall(tpos), fpp)) {
				trimChasePath(dirList, 3);
				if (!dirList.empty() && !hasRetreatHazardInPath(bot.currentPos, dirList)) {
					botStartAutoWalk(bot, player, dirList);
					bot.lastCombatProgress = OTSYS_TIME();
					note(ChaseBranch::Finish);
					return;
				}
			}
			// No way to it: keep distance as usual until the switch.
			botrunaway::endFinish(s_runaway[bot.guid]);
		}

		// After a retreat burst, pause 1 tick to allow spell casting
		auto retreatIt = s_retreatUntil.find(bot.guid);
		if (retreatIt != s_retreatUntil.end() && OTSYS_TIME() < retreatIt->second) {
			note(ChaseBranch::Pause);
			return; // cooldown active — stay put, let spells fire
		}
		s_retreatUntil.erase(bot.guid);

		// === PHASE 1: Check ALL nearby monsters for threats (not just attacked target) ===
		// This fixes bots only keeping distance from the targeted monster while
		// another monster walks right up to dist=0.
		// Uses cached spectators (target selection cadence, 600ms TTL).
		Position nearestThreatPos;
		int32_t nearestThreatDist = 999;
		refreshSpectatorCacheIfStale(bot);
		for (uint32_t mid : bot.cachedMonsterIds) {
			auto creature = g_game().getCreatureByID(mid);
			if (!creature || creature->isRemoved() || creature->getHealth() <= 0) continue;
			if (flees(creature)) continue; // It does not come closer
			auto cpos = creature->getPosition();
			if (cpos.z != bot.currentPos.z) continue;
			int32_t d = std::max(
				std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(cpos.x)),
				std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(cpos.y)));
			if (d < band.lo && d < nearestThreatDist) {
				nearestThreatDist = d;
				nearestThreatPos = cpos;
			}
		}

		bool hasThreat = (nearestThreatDist < band.lo);
		if (hasThreat) {
			auto kIt = s_kite.find(bot.guid);
			if (kIt != s_kite.end()) kIt->second.clearTicks = 0;
		}

		if (hasThreat) {
			// A monster is too close — retreat takes priority over everything

			// BOT_LURE_KITE: if a kite run is already live, IT is the retreat. Checked
			// before the drift cap and before the A* retreat so the two cannot fight over
			// the same tick's movement — the stock retreat pulls toward "away from the
			// threat", the kite toward "back along the trail", and alternating between
			// them is how the bot would end up never reaching a cursor waypoint at all.
			if (botIsKiting(bot.guid)) {
				if (tryKiteBacktrack(bot, nearestThreatPos, keepDist)) {
					note(ChaseBranch::Kite);
					return;
				}
				// Kite just ended (gave up); fall through to the stock retreat below.
			}

			// Waypoint drift cap: don't kite >15 tiles from patrol waypoint
			if (bot.state == BotAIState::HUNTING && bot.huntPhase == HuntPhase::PATROLLING) {
				const HuntScript* script = nullptr;
				for (const auto& s : huntScripts_) {
					if (s.id == bot.huntScriptId) { script = &s; break; }
				}
				if (script && bot.huntWaypointIdx < script->patrolWaypoints.size()) {
					auto wpPos = script->patrolWaypoints[bot.huntWaypointIdx].pos;
					int32_t wpDist = std::max(
						std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(wpPos.x)),
						std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(wpPos.y)));
					if (wpDist > 15) {
						// BOT_LURE_KITE: drifted too far to retreat further, which used to
						// mean "stand here and take it". Running back along the waypoints
						// already walked is both an escape and a way back onto the route.
						if (tryKiteBacktrack(bot, nearestThreatPos, keepDist)) {
							note(ChaseBranch::Kite);
							return;
						}
						note(ChaseBranch::Drift);
						if (bot.tickCounter % 30 == 0) {
							castLog(bot, fmt::format("KEEPDIST: Too far from waypoint ({}), not retreating", wpDist));
						}
						return;
					}
				}
			}

			// A* retreat from nearest threat to the hold band
			FindPathParams fpp;
			fpp.fullPathSearch = false;
			fpp.clearSight = true;
			fpp.allowDiagonal = true;
			fpp.keepDistance = true;
			fpp.maxSearchDist = 12;
			fpp.minTargetDist = band.lo;
			fpp.maxTargetDist = band.hi;

			std::vector<Direction> dirList;
			if (g_game().map.getPathMatching(player, nearestThreatPos, dirList,
					FrozenPathingConditionCall(nearestThreatPos), fpp)) {
				const size_t stepsToTake = trimChasePath(dirList, 2);
				if (!hasRetreatHazardInPath(bot.currentPos, dirList)) {
				botStartAutoWalk(bot, player,dirList);
				note(ChaseBranch::Retreat);
				bot.lastCombatProgress = OTSYS_TIME();
				s_retreatUntil[bot.guid] = OTSYS_TIME() + static_cast<int64_t>(stepsToTake) * 300LL + 300LL;
				if (bot.tickCounter % 10 == 0) {
					castLog(bot, fmt::format("KEEPDIST: Retreat {} steps from ({},{},{}) dist={} (bot=({},{},{}) kd={})",
						stepsToTake,
						nearestThreatPos.x, nearestThreatPos.y, nearestThreatPos.z, nearestThreatDist,
						bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, keepDist));
				}
				return;
				}
			}

			// A* failed — try single-step retreat
			Direction retreatDir;
			if (getRetreatStep(bot, nearestThreatPos, retreatDir)) {
				botStartAutoWalk(bot, player,{retreatDir});
				note(ChaseBranch::Retreat);
				bot.lastCombatProgress = OTSYS_TIME();
				s_retreatUntil[bot.guid] = OTSYS_TIME() + 600LL;
				return;
			}
			// Cornered: A* found no retreat and no single step helps. Before accepting
			// the position, try running back along the patrol waypoints already walked —
			// that ground is known-walkable and leads away from the spawn.
			if (tryKiteBacktrack(bot, nearestThreatPos, keepDist)) {
				note(ChaseBranch::Kite);
				return;
			}

			// Cornered — accept position, keep attacking
			note(ChaseBranch::Corner);
			return;
		}

		// BOT_LURE_KITE: no threat inside keepDist any more. Give the pack a few ticks to
		// prove it is really gone (a monster stepping in and out of the band must not end
		// the run), then resume the patrol at the waypoint the bot is standing on.
		if (botIsKiting(bot.guid)) {
			auto& kr = s_kite[bot.guid];
			if (++kr.clearTicks >= 3) {
				endKiteBacktrack(bot, /*gaveUp=*/false, "threat_clear");
			} else {
				note(ChaseBranch::Clear);
				return; // hold position this tick rather than starting a fresh approach
			}
		}

		// === PHASE 2: Deadband check — in safe band with LOS, stay put ===
		bool hasLOS = g_game().map.isSightClear(bot.currentPos, tpos, true);
		noteHoldBand(dist, hasLOS, band, getHitReach(bot, player), keepDist, oldMax);
		// Next to a target that runs away is fine; stepping back to the band would lose it.
		const bool fleeingTarget = flees(target);
		if (hasLOS && (band.contains(dist) || (fleeingTarget && dist <= band.hi))) {
			s_inRangeSince.erase(bot.guid);
			s_inRangeAttackSnapshot.erase(bot.guid);
			note(ChaseBranch::Hold);
			return;
		}

		// === PHASE 3: Approach target if too far (or no LOS) ===
		// The bot must get within the hold band of the target to attack.
		// Use fullPathSearch + larger maxSearchDist for reliable approach.
		{
			FindPathParams fpp;
			fpp.fullPathSearch = true; // find optimal path, not just first match
			fpp.clearSight = true;
			fpp.allowDiagonal = true;
			fpp.keepDistance = true;
			fpp.maxSearchDist = PATH_MAX_DIST;
			fpp.minTargetDist = fleeingTarget ? 1 : band.lo;
			fpp.maxTargetDist = band.hi;
			note(ChaseBranch::Approach);

			std::vector<Direction> dirList;
			if (g_game().map.getPathMatching(player, tpos, dirList,
					FrozenPathingConditionCall(tpos), fpp)) {
				// Approach: take up to 4 steps since we're far and no nearby threats
				const size_t stepsToTake = trimChasePath(dirList, 4);
				if (!hasRetreatHazardInPath(bot.currentPos, dirList)) {
					botStartAutoWalk(bot, player,dirList);
					bot.lastCombatProgress = OTSYS_TIME();
					if (bot.tickCounter % 10 == 0) {
						castLog(bot, fmt::format("KEEPDIST: Approach {} steps to ({},{},{}) dist={} (bot=({},{},{}) kd={})",
							stepsToTake, tpos.x, tpos.y, tpos.z, dist,
							bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, keepDist));
					}
					return;
				}
			}

			// Fallback: retry without clearSight (may be behind obstacle)
			fpp.clearSight = false;
			dirList.clear();
			if (g_game().map.getPathMatching(player, tpos, dirList,
					FrozenPathingConditionCall(tpos), fpp)) {
				trimChasePath(dirList, 4);
				if (!hasRetreatHazardInPath(bot.currentPos, dirList)) {
					botStartAutoWalk(bot, player,dirList);
					bot.lastCombatProgress = OTSYS_TIME();
					return;
				}
			}

			// #352: no tile in the band. A paladin whose spears are shorter than its spells may still
			// cast from vocation range (a gap it cannot cross).
			if (attackRange > band.hi && !(dist <= attackRange && hasLOS)) {
				fpp.clearSight = true;
				fpp.maxTargetDist = attackRange;
				dirList.clear();
				if (g_game().map.getPathMatching(player, tpos, dirList, FrozenPathingConditionCall(tpos), fpp)) {
					trimChasePath(dirList, 4);
					if (!dirList.empty() && !hasRetreatHazardInPath(bot.currentPos, dirList)) {
						botStartAutoWalk(bot, player, dirList);
						bot.lastCombatProgress = OTSYS_TIME();
						return;
					}
				}
			}
			s_chase60sNoPath++;
			note(ChaseBranch::NoPath);
		}
		return; // keepDist > 0 always returns here, never falls through to melee code
	}

	// === MELEE / NON-KEEPDIST LOGIC (keepDist == 0) ===
	bool inRangeWithSight = dist <= attackRange &&
		g_game().map.isSightClear(bot.currentPos, tpos, true);
	if (inRangeWithSight) {
		if (dist <= 1) {
			s_inRangeSince.erase(bot.guid);
			s_inRangeAttackSnapshot.erase(bot.guid);
			return;
		}
		// Ranged distance: track whether spells are landing (detect wall/window blocking)
		int64_t now = OTSYS_TIME();
		auto rangeIt = s_inRangeSince.find(bot.guid);
		if (rangeIt == s_inRangeSince.end()) {
			s_inRangeSince[bot.guid] = now;
			s_inRangeAttackSnapshot[bot.guid] = bot.lastAttackTime;
			return;
		}
		bool attacked = bot.lastAttackTime > s_inRangeAttackSnapshot[bot.guid];
		if (attacked) {
			s_inRangeSince[bot.guid] = now;
			s_inRangeAttackSnapshot[bot.guid] = bot.lastAttackTime;
			return;
		}
		if (turnLost(bot, botefficiency::Kind::ATTACK)) { // It could strike and does not, nothing is in the way
			rangeIt->second = now;
			return;
		}
		if (now - rangeIt->second < 3000) {
			return;
		}
		castLog(bot, "CHASE STALE: Forcing melee approach");
		efficiencyNote(bot, EfficiencyNote::STALE);
	} else {
		s_inRangeSince.erase(bot.guid);
		s_inRangeAttackSnapshot.erase(bot.guid);
	}

	// Don't interrupt active walking
	if (!player->listWalkDir.empty()) return;

	// Stale-range override (only when keepDist == 0)
	bool staleRange = s_inRangeSince.count(bot.guid) > 0 &&
		OTSYS_TIME() - s_inRangeSince[bot.guid] >= 3000 &&
		bot.lastAttackTime <= s_inRangeAttackSnapshot[bot.guid];

	// Pathfind to target
	FindPathParams fpp;
	fpp.fullPathSearch = true;
	fpp.clearSight = staleRange ? false : true;
	fpp.allowDiagonal = true;
	fpp.keepDistance = false;
	fpp.maxSearchDist = PATH_MAX_DIST;
	fpp.minTargetDist = 0;
	fpp.maxTargetDist = staleRange ? 1 : attackRange;

	// crystal #88 (fix re-run): the approach never crosses a step-in MoveEvent cell either (#420's retreat test).
	// Kazordoon's Fury Gate (aid 9710) sits next to its exit; a bot put out there chased a wolf over the gate
	// and was back in the dungeon in a second. Counted in [CHASE] 60s hazard=.
	std::vector<Direction> dirList;
	if (g_game().map.getPathMatching(player, tpos, dirList, FrozenPathingConditionCall(tpos), fpp)) {
		if (!hasRetreatHazardInPath(bot.currentPos, dirList)) {
			botStartAutoWalk(bot, player,dirList);
			bot.lastCombatProgress = OTSYS_TIME();
		}
	} else {
		// Fallback: retry without clearSight (Lua pattern)
		fpp.clearSight = false;
		dirList.clear();
		if (g_game().map.getPathMatching(player, tpos, dirList, FrozenPathingConditionCall(tpos), fpp)) {
			if (!hasRetreatHazardInPath(bot.currentPos, dirList)) {
				botStartAutoWalk(bot, player,dirList);
				bot.lastCombatProgress = OTSYS_TIME();
			}
		} else {
			// Pathfinding fully failed — try doors then blocker
			// 1. Trail-based: check if target walked through a door that's now closed
			if (tryOpenDoorsOnTrail(bot, player)) {
				// Door found on trail — opened or walking to it
			}
			// 2. Directional: check tiles between bot and target for closed doors
			else if (tryOpenDoors(bot, player, tpos)) {
				// Door opened in direction of target
			}
			// 3. Blocker: try attacking blocking monster
			else {
				tryAttackBlockingMonster(bot);
			}
			if (bot.state == BotAIState::PK_ATTACK) { // #166 telemetry (PvP chase only)
				noteBotBlocked(bot, "pk_chase", tpos, probeBotBlocker(bot, tpos, std::max<int32_t>(1, attackRange)));
			}
		}
	}
}

bool BotEngine::inHumanLedParty(const BotState& bot) const {
	if (bot.partyHuntId != 0) return false; // autonomous bot-led party hunt
	if (s_partyLeaderId.count(bot.guid) > 0 || s_rvMember.count(bot.guid) > 0) {
		// s_partyLeaderId is only written for human-led parties (doPartyFollow); still confirm on the body.
		if (const auto p = g_game().getPlayerByGUID(bot.guid)) {
			const auto party = p->getParty();
			const auto leader = party ? party->getLeader() : nullptr;
			if (leader) return !leader->isBotPlayer();
		}
		return true;
	}
	if (const auto p = g_game().getPlayerByGUID(bot.guid)) {
		const auto party = p->getParty();
		const auto leader = party ? party->getLeader() : nullptr;
		return leader && !leader->isBotPlayer();
	}
	return false;
}

// One [PVP_SKIP] line per bot per 5 s.
// A spell the server keeps refusing (botSaySpell != TALKACTION_BREAK) is
// benched per bot. A spell script can have a rule the selector cannot see (a shield for `exori ico scu` and
// `exori scu`, which attackSpellAffordable checks by now): the bot would pick it every 2 s and cast nothing.
// Three refusals in a row bench the spell for 60 s, doubling per repeat up to 10 min; a cast that
// goes out clears the record. One transient refusal (exhaust race) never benches anything.
namespace {
struct SpellRefusal {
	uint8_t streak = 0;
	uint8_t benches = 0;
	int64_t until = 0;
};
std::unordered_map<uint64_t, SpellRefusal> s_spellRefusals; // (guid << 16 | spellId)
std::unordered_map<uint32_t, int64_t> s_spellRefusedLogMs;
inline uint64_t spellRefusalKey(uint32_t guid, uint16_t spellId) {
	return (static_cast<uint64_t>(guid) << 16) | spellId;
}
} // namespace

static bool spellBenched(const BotState& bot, const ResolvedSpell& spell) {
	if (spell.spellId == 0) return false;
	const auto it = s_spellRefusals.find(spellRefusalKey(bot.guid, spell.spellId));
	return it != s_spellRefusals.end() && it->second.until > OTSYS_TIME();
}

static void noteSpellCastResult(const BotState& bot, const ResolvedSpell& spell, bool castOk) {
	if (spell.spellId == 0) return;
	const uint64_t key = spellRefusalKey(bot.guid, spell.spellId);
	if (castOk) {
		s_spellRefusals.erase(key);
		return;
	}
	auto& r = s_spellRefusals[key];
	if (++r.streak < 3) return;
	r.streak = 0;
	const int64_t benchMs = std::min<int64_t>(60000LL << std::min<uint8_t>(r.benches, 4), 600000);
	if (r.benches < 255) ++r.benches;
	const int64_t now = OTSYS_TIME();
	r.until = now + benchMs;
	auto& last = s_spellRefusedLogMs[bot.guid];
	if (now - last >= 10000) {
		last = now;
		botlog::debug("[SPELL_REFUSED] bot='{}' spell='{}' benchMs={} benches={} state={}", bot.name, spell.words,
			benchMs, r.benches, botStateName(bot.state));
	}
}

static std::unordered_map<uint32_t, int64_t> s_pvpSkipLogMs;

bool BotEngine::starterIslandPeace(const BotState& bot, const Position& target, const char* site) {
	if (!botresident::onStarterIsland(bot.currentPos) && !botresident::onStarterIsland(target)) {
		return false;
	}
	const int64_t now = OTSYS_TIME();
	if (auto& last = s_pvpSkipLogMs[bot.guid]; now - last >= 30000) {
		last = now;
		botlog::debug("[PVP_SKIP] reason=starter_island bot='{}' site={} state={}", bot.name, site, botStateName(bot.state));
	}
	return true;
}

bool BotEngine::humanPartyPvpBlocked(BotState& bot, const std::shared_ptr<Creature>& target, const char* site) {
	const auto tp = target ? target->getPlayer() : nullptr;
	if (!tp || !inHumanLedParty(bot)) return false;
	const auto self = bot.getPlayer();
	if (!self) return false;
	const auto party = self->getParty();
	const auto leader = party ? party->getLeader() : nullptr;
	// Defence is allowed: the target is attacking this bot, the leader or a partner. On a starter island only
	// this bot, or it would open a skull on somebody who defends himself against its leader.
	if (const auto at = tp->getAttackedCreature()) {
		if (at == self) return false;
		if (!botresident::onStarterIsland(bot.currentPos) && !botresident::onStarterIsland(tp->getPosition())) {
			if (leader && at == leader) return false;
			if (const auto ap = at->getPlayer(); ap && self->isPartner(ap)) return false;
		}
	}
	if (bot.attackerId != 0 && bot.attackerId == tp->getID()) return false;
	const int64_t now = OTSYS_TIME();
	auto& last = s_pvpSkipLogMs[bot.guid];
	if (now - last >= 5000) {
		last = now;
		botlog::debug("[PVP_SKIP] reason=human_party bot='{}' site={} target='{}' leader='{}' state={}",
			bot.name, site, tp->getName(), leader ? leader->getName() : std::string("?"), botStateName(bot.state));
	}
	return true;
}

// #378: the single-target spells #378 found silent in a live test (RP exori gran con, every utori DoT).
// selectAttackSpell records, per call, why each of them did not win; castSpell adds what beat the
// single-target winner and reports through botSpellSkipDue ([SPELL_SKIP], rate-limited).
namespace {
struct WatchedSpellEval {
	const ResolvedSpell* spell = nullptr;
	const char* why = nullptr; // nullptr = it was the single-target winner
	double dmg = 0;            // its score this call (0 = not scored)
};
std::vector<WatchedSpellEval> s_watchedSpellEval; // one castSpell call at a time (dispatcher thread)
const ResolvedSpell* s_watchedBestSingle = nullptr;
double s_watchedBestSingleDmg = 0;
constexpr const char* kWhyLostSingle = "lost_single";

bool isSkipWatchedSingle(const ResolvedSpell& s) {
	return s.isDot || s.words == "exori gran con";
}
} // namespace

// Can a single-target attack reach `target`? A spell of its own longer range counts only while that
// spell is ready; the short cooldown all attacks share does not matter here.
bool BotEngine::canHitNow(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Creature>& target) {
	const Position tpos = target->getPosition();
	if (tpos.z != bot.currentPos.z || !g_game().map.isSightClear(bot.currentPos, tpos, true)) return false;
	const int32_t dist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(tpos.x)),
	                              std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(tpos.y)));
	if (dist <= getHitReach(bot, player)) return true;

	const uint8_t baseVoc = getBaseVocation(bot.vocationId);
	const int32_t level = player->getLevel();
	for (const auto& spell : resolvedSingleSpells_[baseVoc]) {
		if (spell.range < dist || spell.isDot || static_cast<int32_t>(spell.level) > level) continue;
		if (spell.level > 0 && spell.level < 10 && level >= 10) continue;
		if (player->hasCondition(CONDITION_SPELLCOOLDOWN, spell.spellId) || spellBenched(bot, spell)) continue;
		if (getElementResistance(target, spell.combatType) < 50) return true;
	}
	if (dist > RUNE_RANGE || resolvedSdRune_.runeId == 0 || (baseVoc != 1 && baseVoc != 2)) return false;
	const auto sd = g_spells().getRuneSpell(resolvedSdRune_.runeId);
	return findRuneInBackpack(player, resolvedSdRune_.runeId)
		&& (!sd || (level >= static_cast<int32_t>(sd->getLevel()) && player->getMagicLevel() >= sd->getMagicLevel()
		            && !player->hasCondition(CONDITION_SPELLCOOLDOWN, sd->getSpellId())))
		&& getElementResistance(target, resolvedSdRune_.combatType) < 50;
}

void BotEngine::castSpell(BotState& bot, const std::shared_ptr<Creature>& target) {
	auto player = bot.getPlayer();
	if (!player || !target) return;
	// #91 follow-up: a human-led party member never opens PvP (defence only).
	if (humanPartyPvpBlocked(bot, target, "castSpell")) return;

	// Same rule as a normal player: you cannot perform a hostile action while standing in a
	// protection zone, nor against a target standing in one. Gate ALL bot spell/rune attacks on it
	// so a bot never attacks from (or into) a PZ — applies to every combat state, not just gangs.
	{
		auto selfTile = g_game().map.getTile(bot.currentPos);
		if (selfTile && selfTile->hasFlag(TILESTATE_PROTECTIONZONE)) return;
		auto tgtTile = g_game().map.getTile(target->getPosition());
		if (tgtTile && tgtTile->hasFlag(TILESTATE_PROTECTIONZONE)) return;
	}

	// #358: focus / crippling / pull / party spells ride the SUPPORT group, so they never take the
	// attack slot below; own 1 s throttle inside. Before the 2 s attack gate on purpose.
	tryCombatBuff(bot, target);
	s_watchedSpellEval.clear(); // #378: never report a previous call's evaluations

	// Minimum interval between spell attempts (prevents spam when server rejects spell)
	int64_t now = OTSYS_TIME();
	if (bot.lastAttackTime > 0 && now - bot.lastAttackTime < 2000) {
		return;
	}
	if (turnLost(bot, botefficiency::Kind::ATTACK)) return;

	// PORT(crystal) Phase D: ask the core's own PvP gate up front for a player target. A real player
	// never gets this far (Game::playerSetAttackedCreature refuses the target); a bot sets its target
	// directly and relied on every spell path re-checking. Combat::doCombatChain applies the
	// first link through CombatHealthFunc without canDoCombat, so a chain spell (before
	// this: a level-857 EK one-shot a real player on a No-PvP world) hit where melee and every other
	// spell were refused. Same answer the core gives on Canary, so no behaviour change there.
	if (target->getPlayer()) {
		const ReturnValue pvpRet = Combat::canDoCombat(player, target, true);
		if (pvpRet != RETURNVALUE_NOERROR) {
			static std::unordered_map<uint32_t, int64_t> s_pvpRefusedLogAt;
			int64_t& at = s_pvpRefusedLogAt[bot.guid];
			if (now - at >= 10000) {
				at = now;
				botlog::debug("[PVP_REFUSED] bot='{}' target='{}' ret={} ({}) state={}", bot.name, target->getName(),
					static_cast<int>(pvpRet), getReturnMessage(pvpRet), botStateName(bot.state));
			}
			bot.lastAttackTime = now; // same 2 s pacing as a rejected cast
			return;
		}
	}

	// Gang-PK single-target lock + nuke-hold (Feature 1). A gang member only ever nukes the
	// victim with single-target spells/runes (no AoE -> no collateral on nearby bots/players).
	// In engage-then-trap mode (openMode 1) nukes are held until the trap is up.
	//
	// A fishing bot defending its shore joins the same latch. The AoE bystander check further
	// down is gated on `targetIsPlayer`, so a MONSTER-target wave or GFB goes out with no check
	// at all — fine in a remote spawn, not fine at a town shoreline, which is the most
	// bystander-dense place a bot ever fights. Clipping one real player on an open-PvP world
	// means an unjustified attack, a white skull and a PZ-lock on a bot that was only fishing.
	const bool gangSingleTarget = s_gangNoAoe.count(bot.guid) > 0 || isFishDefending(bot.guid);
	if (gangSingleTarget) {
		auto sgIt = s_gangByGuid.find(bot.guid);
		if (sgIt != s_gangByGuid.end()) {
			auto seIt = s_gangSessions.find(sgIt->second);
			if (seIt != s_gangSessions.end() && now < seIt->second.nukeHoldUntil) return; // trap-first hold
		}
	}

	// Suppress all attack attempts during z-change grace period
	auto zIt = s_lastZChangeTime.find(bot.guid);
	if (zIt != s_lastZChangeTime.end() && now - zIt->second < Z_CHANGE_GRACE_MS) {
		if (now - zIt->second < 100) {
			castLog(bot, fmt::format("Z_GRACE: Suppressing attacks for {}ms after floor change (z={}->{})",
				Z_CHANGE_GRACE_MS, bot.lastPos.z, bot.currentPos.z));
		}
		return;
	}

	auto tpos = target->getPosition();
	if (tpos.z != bot.currentPos.z) return;
	const uint8_t baseVoc = getBaseVocation(bot.vocationId);
	const bool targetIsPlayer = target->getPlayer() != nullptr;
	const bool huntTarget = !targetIsPlayer && target->getID() == bot.huntTargetId;
	// A monster behind a corner stops the attacks aimed at it, not the area ones on the others.
	const bool sight = g_game().map.isSightClear(bot.currentPos, tpos, true);
	if (!sight) {
		if (huntTarget) runawayStats().noSight++;
		if (!s_runawayEnabled || targetIsPlayer || baseVoc == BOT_BASE_VOC_MONK || getEffectiveKeepDistance(bot) <= 0) return;
	}

	int32_t level = player->getLevel();
	int32_t mlevel = player->getMagicLevel();

	// #358: a needTarget area spell (Divine Grenade) is aimed at the attacked creature. A PvE caster
	// attacks this target anyway (the single-spell path below sets it right before casting).
	if (!targetIsPlayer && player->getAttackedCreature() != target) {
		player->setAttackedCreature(target);
	}

	// #197: monks run their own harmony rule ladder (bot_monk.cpp), not the damage maximiser below.
	if (baseVoc == BOT_BASE_VOC_MONK) {
		castMonkSpell(bot, target, gangSingleTarget);
		return;
	}

	// Runes for all vocations except knights and monks (SD further restricted to MS/ED). A monk
	// with the forced ML 100 throwing GFB would look wrong (#197).
	bool canUseRunes = (baseVoc != 4 && baseVoc != BOT_BASE_VOC_MONK);

	// ================================================================
	// Unified scoring: evaluate ALL attack options, pick highest total damage
	// ================================================================
	enum AttackType : uint8_t { NONE, AOE_SPELL, AOE_RUNE, SINGLE_SPELL, SD_RUNE };
	AttackType bestType = NONE;
	double bestScore = 0;

	// Option data for the winner
	const ResolvedSpell* winnerAoeSpell = nullptr;
	Direction winnerAoeDir = DIRECTION_NORTH;
	const ResolvedSpell* winnerSingleSpell = nullptr;
	uint16_t winnerRuneId = 0;
	Position winnerRunePos;

	// --- Option 1: AoE spells --- (skipped entirely for gang members — single-target only)
	if (!gangSingleTarget) {
		Direction aoeDir = DIRECTION_NORTH;
		double aoeScore = 0;
		const ResolvedSpell* aoeSpell = selectAoeSpell(bot, aoeDir, nullptr, &aoeScore,
			targetIsPlayer ? target : nullptr);
		// BOT_PVP_REALISM: bias AoE/wave higher vs a lone player so bots actually throw
		// waves/AoE for flair instead of only SD. The bystander-safety fallback further
		// below still prevents hitting other bots / innocent players.
		if (aoeSpell && targetIsPlayer && pvpCfg_.enableAoeBias) {
			aoeScore *= (1.0 + static_cast<double>(pvpCfg_.aoeBiasPct) / 100.0);
		}
		if (aoeSpell && aoeScore > bestScore) {
			bestScore = aoeScore;
			bestType = AOE_SPELL;
			winnerAoeSpell = aoeSpell;
			winnerAoeDir = aoeDir;
		}
	}

	// --- Option 2: AoE runes (dynamically resolved from Lua files) --- (skip for gang members)
	if (canUseRunes && !gangSingleTarget) {
		for (const auto& rune : resolvedAoeRunes_) {
			auto runeItem = findRuneInBackpack(player, rune.runeId);
			if (!runeItem) continue;
			// crystal #52: a PZ-locking rune (field / wall / bomb) at a monster would hold an event run's next
			// town leg; a player target keeps every rune (PvP is unchanged).
			if (rune.pzLock && !targetIsPlayer && eventHoldsPzRune(bot, rune.runeId)) continue;

			// Check rune level/maglevel requirements + cooldowns via server spell system
			auto runeSpell = g_spells().getRuneSpell(rune.runeId);
			if (runeSpell) {
				if (level < static_cast<int32_t>(runeSpell->getLevel())) continue;
				if (static_cast<uint32_t>(mlevel) < runeSpell->getMagicLevel()) continue;
				if (player->hasCondition(CONDITION_SPELLCOOLDOWN, runeSpell->getSpellId())) continue;
				if (player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, runeSpell->getGroup())) continue;
			}
			if (!attackRuneAffordable(bot, player, rune.runeId, nullptr)) continue; // #510: executeRune refuses it

			auto [pos, count, weightedCount] = findBestRunePosition(bot, rune.combatType);
			// For PvP: if no monsters but target player is in range, use their position
			if (count < RUNE_AOE_MIN_TARGETS && targetIsPlayer && target) {
				auto tpos = target->getPosition();
				int32_t tdist = std::max(
					std::abs(static_cast<int32_t>(tpos.x) - static_cast<int32_t>(bot.currentPos.x)),
					std::abs(static_cast<int32_t>(tpos.y) - static_cast<int32_t>(bot.currentPos.y)));
				if (tpos.z == bot.currentPos.z && tdist <= RUNE_RANGE &&
					g_game().map.isSightClear(bot.currentPos, tpos, true)) {
					pos = tpos;
					count = 1;
					weightedCount = 1.0;
				}
			}
			if (count < RUNE_AOE_MIN_TARGETS) continue;

			double dmg = estimateDamage(level, mlevel, rune.avgMlCoef, rune.avgConst);
			double score = dmg * weightedCount;
			if (targetIsPlayer && pvpCfg_.enableAoeBias) {
				score *= (1.0 + static_cast<double>(pvpCfg_.aoeBiasPct) / 100.0);
			}
			if (score > bestScore) {
				bestScore = score;
				bestType = AOE_RUNE;
				winnerRuneId = rune.runeId;
				winnerRunePos = pos;
			}
		}
	}

	// --- Option 3: Single-target spells ---
	double singleScore = 0;
	const ResolvedSpell* singleSpell = sight ? selectAttackSpell(bot, target, &singleScore) : nullptr;
	if (singleSpell && singleScore > bestScore) {
		bestScore = singleScore;
		bestType = SINGLE_SPELL;
		winnerSingleSpell = singleSpell;
	}

	// --- Option 4: SD rune ---
	const bool sdPossible = sight && resolvedSdRune_.runeId > 0 && (baseVoc == 1 || baseVoc == 2);
	if (canUseRunes && sdPossible) {
		auto sdItem = findRuneInBackpack(player, resolvedSdRune_.runeId);
		if (sdItem) {
			auto sdSpell = g_spells().getRuneSpell(resolvedSdRune_.runeId);
			bool sdReady = true;
			if (sdSpell) {
				if (level < static_cast<int32_t>(sdSpell->getLevel())) sdReady = false;
				if (static_cast<uint32_t>(mlevel) < sdSpell->getMagicLevel()) sdReady = false;
				if (player->hasCondition(CONDITION_SPELLCOOLDOWN, sdSpell->getSpellId())) sdReady = false;
				if (player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, sdSpell->getGroup())) sdReady = false;
			}
			if (sdReady && !attackRuneAffordable(bot, player, resolvedSdRune_.runeId, "sd_select")) sdReady = false; // #510
			int32_t sdResist = getElementResistance(target, resolvedSdRune_.combatType);
			if (sdReady && sdResist < 50) {
				int32_t dist = std::max(
					std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(tpos.x)),
					std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(tpos.y)));
				if (dist <= RUNE_RANGE) {
					double sdDmg = estimateDamage(level, mlevel, resolvedSdRune_.avgMlCoef, resolvedSdRune_.avgConst);
					sdDmg *= (100.0 - static_cast<double>(sdResist)) / 100.0;
					if (sdDmg > bestScore) {
						bestScore = sdDmg;
						bestType = SD_RUNE;
					}
				}
			}
		}
	}

	// #378 [SPELL_SKIP]: why each watched single-target spell was not cast this call. `winnerWhy` is the
	// reason of the one that WAS the single-target winner (nullptr = it is being cast now).
	auto reportWatchedSkips = [&](const char* winnerWhy, const char* beatenBy, double beatenScore) {
		for (const auto& e : s_watchedSpellEval) {
			const char* why = e.why ? e.why : winnerWhy;
			if (!why) continue;
			const uint32_t n = botSpellSkipDue(e.spell->words.c_str(), why);
			if (n == 0) continue;
			const int32_t d = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(tpos.x)),
				std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(tpos.y)));
			const bool lostSingle = e.why != nullptr && s_watchedBestSingle && e.spell != s_watchedBestSingle;
			botlog::debug("[SPELL_SKIP] spell='{}' why={} n={} bot='{}' lvl={} voc={} target='{}' hp={}/{} dist={} range={} dmg={:.0f} beatenBy='{}' score={:.0f} state={}",
				e.spell->words, why, n, bot.name, level, baseVoc, target->getName(), target->getHealth(), target->getMaxHealth(),
				d, e.spell->range, e.dmg,
				lostSingle ? s_watchedBestSingle->words : std::string(beatenBy ? beatenBy : "-"),
				lostSingle ? s_watchedBestSingleDmg : beatenScore, botStateName(bot.state));
		}
		s_watchedSpellEval.clear();
	};

	// AoE bystander safety: no player the server WOULD damage (aoeWouldDamage) who is not a hostile
	// may be in the area (#91 follow-up: an ED's UE on a rat beside its level-8 leader killed the
	// leader AND a stranger, b7_control_verbs a4). Fall back to single-target / SD / auto-attack.
	if (bestType == AOE_SPELL || bestType == AOE_RUNE) {
		const bool clips = !aoeClipsBystander(bot, bestType == AOE_SPELL ? winnerAoeSpell : nullptr, winnerAoeDir,
			bestType == AOE_RUNE ? &winnerRunePos : nullptr, target->getID(), targetIsPlayer, "castSpell").empty();
		if (clips) {
			const std::string aoeWords = bestType == AOE_SPELL && winnerAoeSpell ? winnerAoeSpell->words : std::string("rune");
			if (winnerSingleSpell) {
				bestType = SINGLE_SPELL;
			} else if (sdPossible && findRuneInBackpack(player, resolvedSdRune_.runeId)) {
				bestType = SD_RUNE;
			} else {
				bestType = NONE;
			}
			logAoeFallback(bot, aoeWords, bestType == SINGLE_SPELL ? winnerSingleSpell->words
				: bestType == SD_RUNE ? std::string("sd") : std::string("none"), targetIsPlayer, "castSpell");
		}
	}

	// ================================================================
	// Execute the winning option
	// ================================================================
	if (bestType == NONE) {
		if (huntTarget && sight) runawayStats().noOption++;
		reportWatchedSkips("no_option", nullptr, 0);
		return;
	}
	if (!mayAct(bot, botefficiency::Kind::ATTACK, target)) return;
	if (huntTarget && !sight) runawayStats().areaNoSight++;
	bool singleCast = false; // #378: the single-target winner went out (directly or as an AoE fallback)

	switch (bestType) {
		case AOE_SPELL: {
			// Debug: capture affected tiles + targets pre-cast
			if (auto* dcfg = getDebugCfg(bot.guid); dcfg && dcfg->eventsEnabled && winnerAoeSpell) {
				auto tiles = dbgComputeAoeTiles(bot.currentPos, *winnerAoeSpell, winnerAoeDir);
				dbgRecordPreCast(bot, fmt::format("AOE_SPELL words={} type={} dir={} size={} inner={} area={} score={:.0f}",
					winnerAoeSpell->words, aoeAreaTypeName(winnerAoeSpell->aoeAreaType),
					dirShort(winnerAoeDir), winnerAoeSpell->aoeAreaSize, winnerAoeSpell->aoeInnerSize,
					winnerAoeSpell->areaPatternName.empty() ? "?" : winnerAoeSpell->areaPatternName,
					bestScore), tiles);
			}
			if (castAoeSpell(bot, winnerAoeSpell, winnerAoeDir, target->getID())) break;
			// The pre-cast recount refused it (bystander, ultimate gate, mana reserve, nothing in the
			// area at the real position): fall back to the single-target spell instead of a dead tick.
			if (auto* dcfg = getDebugCfg(bot.guid); dcfg) dcfg->pending.active = false;
			{
				const std::string aoeWords = winnerAoeSpell ? winnerAoeSpell->words : std::string("?");
				if (winnerSingleSpell) {
					logAoeFallback(bot, aoeWords, winnerSingleSpell->words, targetIsPlayer, "castAoe");
					bestType = SINGLE_SPELL;
					goto castSingleSpell;
				}
				if (sdPossible && findRuneInBackpack(player, resolvedSdRune_.runeId)) {
					logAoeFallback(bot, aoeWords, "sd", targetIsPlayer, "castAoe");
					bestType = SD_RUNE;
					goto castSdRune;
				}
				logAoeFallback(bot, aoeWords, "none", targetIsPlayer, "castAoe");
			}
			break;
		}
		case AOE_RUNE: {
			auto runeItem = findRuneInBackpack(player, winnerRuneId);
			if (runeItem) {
				// Debug: capture 3x3 area around rune target pre-cast
				if (auto* dcfg = getDebugCfg(bot.guid); dcfg && dcfg->eventsEnabled) {
					std::vector<Position> tiles;
					for (int32_t dx = -1; dx <= 1; ++dx) {
						for (int32_t dy = -1; dy <= 1; ++dy) {
							tiles.push_back(Position(
								static_cast<uint16_t>(static_cast<int32_t>(winnerRunePos.x) + dx),
								static_cast<uint16_t>(static_cast<int32_t>(winnerRunePos.y) + dy),
								winnerRunePos.z));
						}
					}
					dbgRecordPreCast(bot, fmt::format("AOE_RUNE id={} center=({},{},{}) score={:.0f}",
						winnerRuneId, winnerRunePos.x, winnerRunePos.y, winnerRunePos.z, bestScore), tiles);
				}
				if (executeRune(bot, runeItem, winnerRunePos, nullptr)) {
					castLog(bot, fmt::format("RUNE_AOE: id={} -> pos ({},{},{}) score={:.0f} (bot={},{},{})",
						winnerRuneId,
						winnerRunePos.x, winnerRunePos.y, winnerRunePos.z, bestScore,
						bot.currentPos.x, bot.currentPos.y, bot.currentPos.z));
				} else {
					castLog(bot, fmt::format("RUNE_AOE_FAIL: id={} -> pos ({},{},{})",
						winnerRuneId,
						winnerRunePos.x, winnerRunePos.y, winnerRunePos.z));
					// Cancel pending precast on failure
					if (auto* dcfg = getDebugCfg(bot.guid); dcfg) dcfg->pending.active = false;
					if (auto* dcfg2 = getDebugCfg(bot.guid)) {
						dbgEmitEvent(bot, dcfg2, "rune_aoe_fail",
							fmt::format("id={} pos=({},{},{})", winnerRuneId, winnerRunePos.x, winnerRunePos.y, winnerRunePos.z));
					}
					bot.lastAttackTime = OTSYS_TIME(); // throttle on failure too
				}
			}
			break;
		}
		case SINGLE_SPELL:
		castSingleSpell: {
			// Mana restore — PvP is budgeted, PvE is unlimited
			const auto& instantSpellCheck = g_spells().getInstantSpell(winnerSingleSpell->words);
			uint32_t manaCost = 0;
			if (instantSpellCheck) {
				manaCost = instantSpellCheck->getManaCost(player);
			}
			// #187: keep a reserve for heals -- an attack never spends the last of the pool.
			if (!attackManaOk(player, manaCost)) {
				reportWatchedSkips("mana_reserve", nullptr, 0);
				return;
			}
			if (player->getMana() < manaCost) {
				if (!legacyManaRefill()) {
					reportWatchedSkips("mana", nullptr, 0);
					return; // #187: no instant refill -- the potion slot drinks, the cast waits
				}
				if (targetIsPlayer) {
					uint32_t maxMana = player->getMaxMana();
					uint32_t budget = maxMana * 5 / 2;
					if (bot.pvpManaSpent < budget) {
						player->mana = player->getMaxMana();
						g_game().addPlayerMana(player);
						bot.pvpManaSpent += maxMana;
					} else {
						reportWatchedSkips("pvp_mana_budget", nullptr, 0);
						return; // PvP mana budget exceeded
					}
				} else {
					player->mana = player->getMaxMana();
					g_game().addPlayerMana(player);
				}
			}

			// Ensure target is set (spells that use getAttackedCreature() need this)
			if (player->getAttackedCreature() != target) {
				player->setAttackedCreature(target);
			}

			// Face the target for directional spells
			if (winnerSingleSpell->needDirection) {
				Direction dir = getDirectionTo(bot.currentPos, tpos);
				if (dir > DIRECTION_WEST) {
					int_fast32_t dx = Position::getOffsetX(bot.currentPos, tpos);
					int_fast32_t dy = Position::getOffsetY(bot.currentPos, tpos);
					if (std::abs(dx) >= std::abs(dy)) {
						dir = dx < 0 ? DIRECTION_EAST : DIRECTION_WEST;
					} else {
						dir = dy > 0 ? DIRECTION_NORTH : DIRECTION_SOUTH;
					}
				}
				botTurn(player, dir);
			}

			// Cast via server spell system
			std::string words = winnerSingleSpell->words;
			auto result = botSaySpell(player, words);
			bot.lastAttackTime = OTSYS_TIME();
			noteSpellCastResult(bot, *winnerSingleSpell, result == TALKACTION_BREAK);

			if (result == TALKACTION_BREAK) {
				singleCast = true;
				bot.lastCombatProgress = OTSYS_TIME();
				s_lastAttackCast[bot.guid] = OTSYS_TIME();
				if (targetIsPlayer) {
					bot.lastPvpAttackTime = OTSYS_TIME();
				}
				player->saySpell(TALKTYPE_SAY, words, false);
				castLog(bot, fmt::format("SPELL: {} -> {} (hp={}/{}) dist={} score={:.0f} (bot={},{},{} dir={})",
					words, target->getName(), target->getHealth(), target->getMaxHealth(),
					std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(tpos.x)),
						std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(tpos.y))),
					bestScore,
					player->getPosition().x, player->getPosition().y, player->getPosition().z,
					dirToStr(player->getDirection())));
				// Debug: single-target spell — affected tile is target's position
				if (auto* dcfg = getDebugCfg(bot.guid); dcfg && dcfg->eventsEnabled) {
					dbgRecordPreCast(bot, fmt::format("SINGLE_SPELL words={} target={}#{} dist={} score={:.0f}",
						words, target->getName(), target->getID(),
						std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(tpos.x)),
							std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(tpos.y))),
						bestScore), { tpos });
				}
			} else {
				castLog(bot, fmt::format("SPELL_FAIL: {} -> {} dist={} result={} (bot={},{},{} target={},{},{})",
					words, target->getName(),
					std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(tpos.x)),
						std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(tpos.y))),
					static_cast<int>(result),
					bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
					tpos.x, tpos.y, tpos.z));
				if (auto* dcfg = getDebugCfg(bot.guid)) {
					dbgEmitEvent(bot, dcfg, "spell_fail",
						fmt::format("words={} target={}#{} result={}",
							words, target->getName(), target->getID(), static_cast<int>(result)));
				}
			}
			break;
		}
		case SD_RUNE:
		castSdRune: {
			auto sdItem = findRuneInBackpack(player, resolvedSdRune_.runeId);
			if (sdItem) {
				// Debug: SD rune is single-target at tpos
				if (auto* dcfg = getDebugCfg(bot.guid); dcfg && dcfg->eventsEnabled) {
					dbgRecordPreCast(bot, fmt::format("SD_RUNE id={} target={}#{} score={:.0f}",
						resolvedSdRune_.runeId, target->getName(), target->getID(), bestScore), { tpos });
				}
				if (executeRune(bot, sdItem, tpos, target)) {
					castLog(bot, fmt::format("RUNE_SD: sudden_death -> {} (hp={}/{}) dist={} score={:.0f}",
						target->getName(), target->getHealth(), target->getMaxHealth(),
						std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(tpos.x)),
							std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(tpos.y))),
						bestScore));
				} else {
					castLog(bot, fmt::format("RUNE_SD_FAIL: sudden_death -> {}",
						target->getName()));
					if (auto* dcfg = getDebugCfg(bot.guid); dcfg) dcfg->pending.active = false;
					bot.lastAttackTime = OTSYS_TIME();
				}
			}
			break;
		}
		default: break;
	}
	// #378: what the watched single-target winner lost to (or that the server refused it).
	if (singleCast) {
		reportWatchedSkips(nullptr, nullptr, 0);
	} else if (bestType == SINGLE_SPELL) {
		reportWatchedSkips("server_refused", nullptr, 0);
	} else {
		const std::string beat = bestType == AOE_SPELL && winnerAoeSpell ? winnerAoeSpell->words
			: bestType == AOE_RUNE ? fmt::format("rune {}", winnerRuneId) : std::string("sd");
		reportWatchedSkips(bestType == AOE_SPELL ? "lost_to_aoe" : bestType == AOE_RUNE ? "lost_to_rune" : "lost_to_sd",
			beat.c_str(), bestScore);
	}
}

const ResolvedSpell* BotEngine::selectAttackSpell(BotState& bot, const std::shared_ptr<Creature>& target,
	double* outBestScore) {
	uint8_t baseVoc = getBaseVocation(bot.vocationId);
	auto player = bot.getPlayer();
	if (!player) return nullptr;

	int32_t level = player->getLevel();
	const auto& spells = resolvedSingleSpells_[baseVoc];

	auto tpos = target->getPosition();
	int32_t dist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(tpos.x)),
							std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(tpos.y)));
	bool targetIsPlayer = target->getPlayer() != nullptr;

	// Select best spell by estimated damage
	const ResolvedSpell* bestSpell = nullptr;
	double bestDmg = 0;

	// #358: what one 2 s attack slot takes off this target at best (strikes only, cooldowns ignored):
	// the kill speed a DoT's delivered share is measured against.
	// Each spell's formula is evaluated once per call (expected[], -1 = not yet).
	std::vector<double> expected(spells.size(), -1.0);
	auto expectedOf = [&](size_t i) {
		if (expected[i] < 0) expected[i] = spellExpectedDamage(player, spells[i]);
		return expected[i];
	};
	double strikePer2s = 0;
	for (size_t i = 0; i < spells.size(); ++i) {
		const auto& spell = spells[i];
		if (spell.isDot || static_cast<int32_t>(spell.level) > level) continue;
		if (spell.level > 0 && spell.level < 10 && level >= 10) continue;
		const int32_t resist = targetIsPlayer ? 0 : getElementResistance(target, spell.combatType);
		if (resist >= 50) continue;
		strikePer2s = std::max(strikePer2s, expectedOf(i) * (100.0 - resist) / 100.0);
	}

	// #378: why each watched spell (isSkipWatchedSingle) did not win; read by castSpell. Below the spell's
	// level and its own / group cooldown are not reasons a fair run needs explained: not recorded.
	s_watchedSpellEval.clear();
	s_watchedBestSingle = nullptr;
	s_watchedBestSingleDmg = 0;
	auto watchSkip = [&](const ResolvedSpell& s, const char* why, double dmg) {
		if (isSkipWatchedSingle(s)) s_watchedSpellEval.push_back({ &s, why, dmg });
	};

	for (size_t si = 0; si < spells.size(); ++si) {
		const auto& spell = spells[si];
		if (static_cast<int32_t>(spell.level) > level) continue;
		if (spell.level > 0 && spell.level < 10 && level >= 10) continue;
		if (spell.range > 0 && dist > spell.range) {
			watchSkip(spell, "range", 0);
			continue;
		}
		if (spell.isChain && s_noSplash.count(bot.guid) > 0) {
			watchSkip(spell, "no_splash", 0);
			continue;
		}
		// A chain that starts at the caster only finds a first target this near.
		if (spell.isChain && !spell.chainFromTarget && spell.chainFirst > 0 && dist > spell.chainFirst) {
			watchSkip(spell, "range", 0);
			continue;
		}
		if (spellBenched(bot, spell)) continue; // server kept refusing it (Lua gate)
		// Check server-managed cooldowns (primary + secondary group)
		if (player->hasCondition(CONDITION_SPELLCOOLDOWN, spell.spellId)) continue;
		if (player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, spell.group)) continue;
		if (spell.secondaryGroup != SPELLGROUP_NONE &&
			player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, spell.secondaryGroup)) continue;

		// Check target resistance (skip for player targets — PvP has different mechanics)
		if (!targetIsPlayer) {
			int32_t resist = getElementResistance(target, spell.combatType);
			if (resist >= 50) {              // immune or heavily resisted — skip
				watchSkip(spell, "resist", 0);
				continue;
			}
		}

		// #358: damage-over-time (utori *). Never on a target that already carries that condition,
		// and only on one with the HP for all of it. Scored below by the share of the payload that
		// lands before this bot alone would kill the target (botDotDeliveredShare), not the whole
		// payload: on an ordinary monster a strike wins, on a boss-sized one the DoT does.
		if (spell.isDot) {
			if (spell.dotCondition != CONDITION_NONE && target->hasCondition(spell.dotCondition)) {
				watchSkip(spell, "dot_running", 0);
				continue;
			}
			const int32_t resist = targetIsPlayer ? 0 : getElementResistance(target, spell.combatType);
			if (static_cast<double>(target->getHealth()) < spell.dotTotal * (100.0 - resist) / 100.0) {
				watchSkip(spell, "dot_hp", 0);
				continue;
			}
		}

		// Score by expected damage: #358 evaluates the spell's own onGetFormulaValues (skill spells
		// used to tie at 0.5 x max weapon damage, so exori ico could win over exori gran ico).
		double dmg = expectedOf(si);
		if (spell.isDot) {
			dmg *= botDotDeliveredShare(spell.dotDurationMs, static_cast<double>(target->getHealth()), strikePer2s);
		}

		// Apply resistance/weakness modifier
		if (!targetIsPlayer) {
			int32_t resist = getElementResistance(target, spell.combatType);
			dmg *= (100.0 - static_cast<double>(resist)) / 100.0;
		}

		if (dmg > bestDmg && !attackSpellAffordable(bot, player, spell, "single_select")) {
			watchSkip(spell, "nomana", dmg); // #510: the cast path would refuse it (mana / soul)
			continue;
		}
		if (dmg > bestDmg) {
			// PvP: a chain spell that could jump onto an uninvolved player is not an option, so the
			// caller ends up with the next attack it would have used.
			if (targetIsPlayer && spell.isChain
			    && !chainReachesBystander(bot, spell, target, "castSpell").empty()) continue;
			bestDmg = dmg;
			bestSpell = &spell;
		}
		watchSkip(spell, kWhyLostSingle, dmg); // the winner's own entry is cleared below
	}

	// #378: the winner's entry gets its reason from castSpell (cast, or what beat it); the rest lost on score.
	for (auto& e : s_watchedSpellEval) {
		if (e.spell == bestSpell && e.why == kWhyLostSingle) e.why = nullptr;
	}
	s_watchedBestSingle = bestSpell;
	s_watchedBestSingleDmg = bestDmg;

	if (outBestScore) *outBestScore = bestDmg;
	return bestSpell;
}

// ============================================================================
// AoE spell system
// ============================================================================

// Matrix-driven hit predicate. Uses the actual AREA_<name> array parsed from
// register_spells.lua, so it matches the server's spell engine exactly.
//
// The matrix is defined in the array's "facing" orientation (cardinal matrix is
// N-facing; diagonal matrix is one diagonal — typically NW-facing). To check a hit
// for arbitrary direction, we map the target's world offset (dx, dy) back to matrix
// coordinates by rotating, then index the matrix.
//
// The anchor cell ({3} or {2}) marks the spell's center tile in world space:
//   - needDirection=true: spell center = caster + 1 step in dir
//   - needDirection=false: spell center = caster (self-area)
//
// Hit predicate: cell == 1 (always a hit) || cell == 3 (anchor is also a hit for
// directional waves — the target tile takes damage). Cell == 2 is NEVER a hit
// (RING-style caster marker with hole around it).
bool BotEngine::isInAreaMatrix(const Position& casterPos, const Position& targetPos,
	const AreaMatrix* cardinal, const AreaMatrix* diagonal,
	Direction dir, bool needDirection) {
	bool isDiagonal = (dir & DIRECTION_DIAGONAL_MASK) != 0;
	const AreaMatrix* m = isDiagonal && diagonal ? diagonal : cardinal;
	if (!m || m->cells.empty()) return false;

	int32_t dx = static_cast<int32_t>(targetPos.x) - static_cast<int32_t>(casterPos.x);
	int32_t dy = static_cast<int32_t>(targetPos.y) - static_cast<int32_t>(casterPos.y);

	// Offset target relative to spell center (which is the anchor cell in the matrix).
	// For needDirection waves, spell center = caster + 1 step forward; subtract that
	// forward step so dx/dy become offsets from the anchor instead of the caster.
	if (needDirection && !isDiagonal) {
		switch (dir) {
			case DIRECTION_NORTH: dy += 1; break;  // spell center is 1 N of caster
			case DIRECTION_SOUTH: dy -= 1; break;
			case DIRECTION_EAST:  dx -= 1; break;
			case DIRECTION_WEST:  dx += 1; break;
			default: break;
		}
	}
	// For diagonal needDirection waves, the diagonal matrix already encodes the
	// caster-to-anchor offset in its geometry (the {3} sits at the corner), so we
	// don't apply an extra step here — the rotation below handles it.

	// Rotate world (dx, dy) into the matrix's native (N-facing) coordinate system.
	// Convention: the matrix is defined with col=right-of-caster (+x_canonical), row=behind-
	// caster (+y_canonical, with anchor at higher row). To look up a world target, rotate so
	// "forward of caster" in world maps to -y_canonical in the matrix.
	//   N: caster forward = world -y      → identity         (x_can = dx,  y_can = dy)
	//   S: caster forward = world +y      → 180° flip        (x_can = -dx, y_can = -dy)
	//   E: caster forward = world +x      → world +x = -y_can, world +y = +x_can
	//                                       (x_can = dy,  y_can = -dx)
	//   W: caster forward = world -x      → world +x = +y_can, world +y = -x_can
	//                                       (x_can = -dy, y_can = dx)
	int32_t rx = 0, ry = 0;
	if (!isDiagonal) {
		switch (dir) {
			case DIRECTION_NORTH: rx = dx;  ry = dy;  break;
			case DIRECTION_SOUTH: rx = -dx; ry = -dy; break;
			case DIRECTION_EAST:  rx = dy;  ry = -dx; break;
			case DIRECTION_WEST:  rx = -dy; ry = dx;  break;
			default: return false;
		}
	} else {
		// Diagonal: matrix is NW-facing. Other diagonals are mirrors.
		// World "NW" direction in world coords is (-1, -1). For NW, no transform.
		// For NE (+1, -1): flip x. For SW (-1, +1): flip y. For SE (+1, +1): flip both.
		switch (dir) {
			case DIRECTION_NORTHWEST: rx = dx;  ry = dy;  break;
			case DIRECTION_NORTHEAST: rx = -dx; ry = dy;  break;
			case DIRECTION_SOUTHWEST: rx = dx;  ry = -dy; break;
			case DIRECTION_SOUTHEAST: rx = -dx; ry = -dy; break;
			default: return false;
		}
	}

	int32_t row = m->centerRow + ry;
	int32_t col = m->centerCol + rx;
	if (row < 0 || row >= static_cast<int32_t>(m->cells.size())) return false;
	const auto& matrixRow = m->cells[static_cast<size_t>(row)];
	if (col < 0 || col >= static_cast<int32_t>(matrixRow.size())) return false;
	uint8_t v = matrixRow[static_cast<size_t>(col)];
	return v == 1 || v == 3;
}

bool BotEngine::spellHits(const Position& casterPos, const Position& targetPos,
	const ResolvedSpell& spell, Direction dir) {
	if (spell.cardinalMatrix) {
		return isInAreaMatrix(casterPos, targetPos, spell.cardinalMatrix,
			spell.diagonalMatrix, dir, spell.needDirection);
	}
	return isInAoeArea(casterPos, targetPos, spell.aoeAreaType, dir,
		spell.aoeAreaSize, spell.aoeInnerSize);
}

bool BotEngine::runeHits(const Position& casterPos, const Position& targetPos,
	const ResolvedRune& rune, Direction dir) {
	if (rune.cardinalMatrix) {
		// Runes don't have needDirection — they target a specific tile, area is centered there.
		// Pass needDirection=false; the matrix anchor (caster tile in non-directional context)
		// becomes the target tile here, which the server places at the rune's target position.
		return isInAreaMatrix(casterPos, targetPos, rune.cardinalMatrix,
			rune.diagonalMatrix, dir, false);
	}
	// Fallback: legacy CIRCLE predicate via isInAoeArea. AoE runes typically use CIRCLE.
	return isInAoeArea(casterPos, targetPos, AoeAreaType::CIRCLE, dir, 3);
}

// Check if a target position falls within a spell's area pattern for a given direction
bool BotEngine::isInAoeArea(const Position& botPos, const Position& targetPos,
	AoeAreaType areaType, Direction dir, int32_t areaSize, int32_t innerSize) {
	int32_t dx = static_cast<int32_t>(targetPos.x) - static_cast<int32_t>(botPos.x);
	int32_t dy = static_cast<int32_t>(targetPos.y) - static_cast<int32_t>(botPos.y);

	switch (areaType) {
		case AoeAreaType::MELEE_CIRCLE: {
			// AREA_SQUARE1X1: all 8 adjacent tiles (Chebyshev distance <= 1)
			return std::max(std::abs(dx), std::abs(dy)) <= 1 && (dx != 0 || dy != 0);
		}
		case AoeAreaType::CIRCLE: {
			// Tibia "CIRCLE" arrays are actually Manhattan diamonds, not Euclidean disks.
			// Verified against AREA_CIRCLE3X3 (Manhattan radius 3), CIRCLE5X5 (radius 5),
			// CIRCLE6X6 (radius 6) — the leading size matches Manhattan radius exactly.
			// Euclidean predicate over-counted corners (e.g. (+3,+3) for size=5: Euclidean=4.24,
			// Manhattan=6, actual array=0).
			return (std::abs(dx) + std::abs(dy)) <= areaSize && (dx != 0 || dy != 0);
		}
		case AoeAreaType::RING: {
			// AREA_RING<innerName>_BURST<burstName>: empty 3x3 hole + Manhattan-shaped outer ring.
			// Looking at the actual array for RING1_BURST3, the outer boundary is a Manhattan
			// diamond: |dx|+|dy| <= burstName+2 (= areaSize+1, since areaSize=burstName+1).
			// Inner hole: Chebyshev <= innerName (= innerSize-1, since innerSize=innerName+1).
			// Predicate: cheb >= innerSize AND manhattan <= areaSize+1.
			int32_t cheb = std::max(std::abs(dx), std::abs(dy));
			int32_t manhattan = std::abs(dx) + std::abs(dy);
			return cheb >= innerSize && manhattan <= areaSize + 1;
		}
		case AoeAreaType::WAVE4: {
			// {3} marker = SPELL CENTER (caster + 1 step forward for needDirection waves).
			// fwd=1 is the spell center tile; fwd=2+ extend further forward.
			// Shape varies by areaSize (trailing digit of AREA_<name>):
			//   size=3 (AREA_SHORTWAVE3): fwd 1-3. fwd=1 side==0; fwd=2,3 side<=1.
			//     { 1, 1, 1 },  row 0 → fwd=3
			//     { 1, 1, 1 },  row 1 → fwd=2
			//     { 0, 3, 0 },  row 2 → fwd=1 (center only)
			//   size=4 (AREA_WAVE4): fwd 1-4. fwd=1 side==0; fwd=2,3 side<=1; fwd=4 side<=2.
			//     { 1, 1, 1, 1, 1 },  fwd=4 (widest)
			//     { 0, 1, 1, 1, 0 },  fwd=3
			//     { 0, 1, 1, 1, 0 },  fwd=2
			//     { 0, 0, 3, 0, 0 },  fwd=1 (center)
			// AREADIAGONAL_WAVE4 (NW-facing): triangle pattern, dist 1-6 with caster at corner.
			int32_t fwd, side;
			bool isDiagonal = (dir & DIRECTION_DIAGONAL_MASK) != 0;

			if (!isDiagonal) {
				// Cardinal directions: rotate (dx, dy) so "forward" is in the direction
				switch (dir) {
					case DIRECTION_NORTH: fwd = -dy; side = std::abs(dx); break;
					case DIRECTION_SOUTH: fwd = dy;  side = std::abs(dx); break;
					case DIRECTION_EAST:  fwd = dx;  side = std::abs(dy); break;
					case DIRECTION_WEST:  fwd = -dx; side = std::abs(dy); break;
					default: return false;
				}
				if (areaSize == 3) {
					// SHORTWAVE3 (Strong Ice Wave / Strong Terra Wave): no fwd=4 row.
					if (fwd < 1 || fwd > 3) return false;
					if (fwd == 1) return side == 0;
					return side <= 1;
				}
				// AREA_WAVE4 default: fwd 1-4 with widest row at fwd=4.
				if (fwd < 1 || fwd > 4) return false;
				if (fwd == 1) return side == 0;
				if (fwd == 4) return side <= 2;
				return side <= 1;
			} else {
				// Diagonal: transform to (fwd, perp) along diagonal axis
				// For NW direction (base): target at (-dx, -dy) relative to caster
				// Forward = distance along diagonal, perpendicular = deviation
				int32_t fdx = dx, fdy = dy;
				switch (dir) {
					case DIRECTION_NORTHWEST: fdx = -dx; fdy = -dy; break;
					case DIRECTION_NORTHEAST: fdx = dx;  fdy = -dy; break;
					case DIRECTION_SOUTHWEST: fdx = -dx; fdy = dy;  break;
					case DIRECTION_SOUTHEAST: fdx = dx;  fdy = dy;  break;
					default: return false;
				}
				// AREADIAGONAL_WAVE4: triangle shape, center at targetPos (1 diagonal step)
				// Server offset: range is 1-6, not 1-5
				if (fdx < 0 || fdy < 0) return false;
				int32_t dist = fdx + fdy;
				if (dist < 1 || dist > 6) return false;
				if (dist == 1) return true; // center marker
				return fdx <= 5 && fdy <= 5;
			}
		}
		case AoeAreaType::SQUAREWAVE5: {
			// AREA_SQUAREWAVE5 (north-facing base pattern):
			//   { 1, 1, 1 },  row 0: forward=4, sideways <= 1
			//   { 1, 1, 1 },  row 1: forward=3, sideways <= 1
			//   { 1, 1, 1 },  row 2: forward=2, sideways <= 1
			//   { 0, 1, 0 },  row 3: forward=1, sideways = 0
			//   { 0, 3, 0 },  caster
			// AREADIAGONAL_SQUAREWAVE5 (NW-facing):
			//   { 1, 1, 1, 0, 0 },
			//   { 1, 1, 1, 0, 0 },
			//   { 1, 1, 1, 0, 0 },
			//   { 0, 0, 0, 1, 0 },
			//   { 0, 0, 0, 0, 3 },
			int32_t fwd, side;
			bool isDiagonal = (dir & DIRECTION_DIAGONAL_MASK) != 0;

			if (!isDiagonal) {
				switch (dir) {
					case DIRECTION_NORTH: fwd = -dy; side = std::abs(dx); break;
					case DIRECTION_SOUTH: fwd = dy;  side = std::abs(dx); break;
					case DIRECTION_EAST:  fwd = dx;  side = std::abs(dy); break;
					case DIRECTION_WEST:  fwd = -dx; side = std::abs(dy); break;
					default: return false;
				}
				// Server places area center at targetPos (1 step forward)
				// fwd=1,2 are center marker + narrow tip, data rows at fwd=3,4,5
				if (fwd < 1 || fwd > 5) return false;
				if (fwd <= 2) return side == 0; // center marker + narrow tip
				return side <= 1; // fwd=3,4,5: 3 tiles wide
			} else {
				int32_t fdx = dx, fdy = dy;
				switch (dir) {
					case DIRECTION_NORTHWEST: fdx = -dx; fdy = -dy; break;
					case DIRECTION_NORTHEAST: fdx = dx;  fdy = -dy; break;
					case DIRECTION_SOUTHWEST: fdx = -dx; fdy = dy;  break;
					case DIRECTION_SOUTHEAST: fdx = dx;  fdy = dy;  break;
					default: return false;
				}
				// AREADIAGONAL_SQUAREWAVE5: center at targetPos (1 diagonal step)
				// Server offset: range is 1-5, not 1-4
				if (fdx < 0 || fdy < 0) return false;
				int32_t dist = fdx + fdy;
				if (dist < 1 || dist > 5) return false;
				if (dist <= 2) return true; // center marker + first diagonal step
				return fdx <= 4 && fdy <= 4;
			}
		}
		case AoeAreaType::BEAM5: {
			// AREA_BEAM5: 5 tiles forward in a straight line, 1 tile wide
			// Server center at targetPos (1 step forward), beam extends 4 more = fwd 1-5
			switch (dir) {
				case DIRECTION_NORTH: return dx == 0 && dy >= -5 && dy <= -1;
				case DIRECTION_SOUTH: return dx == 0 && dy >= 1  && dy <= 5;
				case DIRECTION_EAST:  return dy == 0 && dx >= 1  && dx <= 5;
				case DIRECTION_WEST:  return dy == 0 && dx >= -5 && dx <= -1;
				default: return false;
			}
		}
		default:
			return false;
	}
}

// Find the direction that maximizes targets hit by a wave spell
Direction BotEngine::findBestWaveDirection(BotState& bot, const ResolvedSpell* spell,
	const std::vector<std::shared_ptr<Creature>>& nearby, int32_t& outCount,
	double* outWeightedCount) {
	Direction bestDir = DIRECTION_NORTH;
	outCount = 0;
	double bestWeighted = 0;
	auto combatType = spell->combatType;

	// Only test cardinal directions (N=0, E=1, S=2, W=3) — real players can only
	// face cardinal directions when casting wave spells. Diagonal directions use
	// different area matrices (AREADIAGONAL_*) that don't match expected behavior.
	for (uint8_t d = 0; d <= DIRECTION_WEST; d++) {
		auto dir = static_cast<Direction>(d);
		int32_t count = 0;
		double weighted = 0;
		for (const auto& creature : nearby) {
			if (spellHits(bot.currentPos, creature->getPosition(), *spell, dir)) {
				// LOS check — server's AreaCombat::getList() checks isSightClear per tile (combat.cpp:2153)
				if (g_game().map.isSightClear(bot.currentPos, creature->getPosition(), true)) {
					count++;
					int32_t resist = getElementResistance(creature, combatType);
					weighted += (100.0 - static_cast<double>(resist)) / 100.0;
				}
			}
		}
		if (weighted > bestWeighted) {
			bestWeighted = weighted;
			outCount = count;
			bestDir = dir;
		}
	}
	if (outWeightedCount) *outWeightedCount = bestWeighted;
	return bestDir;
}

// Count valid AoE targets in the spell's area, filtering by immunity
// #358: a needTarget area spell (Divine Grenade) lands on its target, not around the caster: the
// script explodes at caster:getWithinRange(target, 4). Returns the origin the area is centred on;
// an unset Position (x == 0) when the spell has no target in reach (then it hits nothing).
static Position aoeOrigin(const Position& me, const std::shared_ptr<Player>& self, const ResolvedSpell& spell) {
	if (!spell.needTarget) return me;
	const auto t = self ? self->getAttackedCreature() : nullptr;
	if (!t || t->isRemoved() || t->getHealth() <= 0) return {};
	const Position tp = t->getPosition();
	if (tp.z != me.z || std::max(std::abs(static_cast<int32_t>(tp.x) - static_cast<int32_t>(me.x)),
	                             std::abs(static_cast<int32_t>(tp.y) - static_cast<int32_t>(me.y))) > (spell.range > 0 ? std::min<int32_t>(spell.range, 4) : 4)) {
		return {};
	}
	if (!g_game().map.isSightClear(me, tp, true)) return {}; // The server refuses it
	return tp;
}

int32_t BotEngine::countAoeTargets(BotState& bot, const ResolvedSpell* spell, Direction dir,
	std::vector<std::shared_ptr<Creature>>& outTargets, double* outWeightedCount) {
	auto player = bot.getPlayer();
	if (!player) return 0;

	outTargets.clear();
	auto combatType = spell->combatType;
	double weighted = 0;

	// Determine scan radius — prefer matrix extents (source of truth), fall back to enum-based.
	// Add +1 forward for needDirection waves (spell center is caster + 1 forward, so the
	// farthest hit tile is at (maxExtent + 1) from caster in the forward axis).
	int32_t scanRadius;
	if (spell->cardinalMatrix) {
		int32_t baseR = std::max(spell->cardinalMatrix->maxRowExtent,
			spell->cardinalMatrix->maxColExtent);
		scanRadius = baseR + (spell->needDirection ? 1 : 0);
		if (scanRadius < 1) scanRadius = 1;
	} else {
		switch (spell->aoeAreaType) {
			case AoeAreaType::MELEE_CIRCLE: scanRadius = 1; break;
			case AoeAreaType::WAVE4:        scanRadius = 5; break;
			case AoeAreaType::SQUAREWAVE5:  scanRadius = 5; break;
			case AoeAreaType::BEAM5:        scanRadius = 5; break;
			case AoeAreaType::CIRCLE:       scanRadius = spell->aoeAreaSize; break;
			default: scanRadius = spell->aoeAreaSize; break;
		}
	}

	// #358: centred on the target for needTarget area spells (bot.currentPos otherwise, as before).
	const Position origin = aoeOrigin(bot.currentPos, player, *spell);
	if (origin.x == 0) {
		if (outWeightedCount) *outWeightedCount = 0;
		return 0;
	}

	// Scan for monsters only (exclude players, bots, NPCs)
	auto spectators = Spectators().find<Monster>(origin, false,
		scanRadius, scanRadius, scanRadius, scanRadius);

	for (const auto& creature : spectators) {
		if (creature->isRemoved() || creature->getHealth() <= 0) continue;
		auto cpos = creature->getPosition();
		if (cpos.z != origin.z) continue;

		// Resistance check — skip creatures with >=50% resistance to this damage type
		int32_t resist = getElementResistance(creature, combatType);
		if (resist >= 50) continue;

		// Area check
		if (!spellHits(origin, cpos, *spell, dir)) continue;

		// LOS check — server's AreaCombat::getList() checks isSightClear per tile (combat.cpp:2153)
		if (!g_game().map.isSightClear(origin, cpos, true)) continue;

		outTargets.push_back(creature);
		weighted += (100.0 - static_cast<double>(resist)) / 100.0;
	}

	if (outWeightedCount) *outWeightedCount = weighted;
	return static_cast<int32_t>(outTargets.size());
}

// Select the best AoE spell — returns nullptr if single-target should be used
// Optionally outputs the target count and estimated total damage score for unified comparison
const ResolvedSpell* BotEngine::selectAoeSpell(BotState& bot, Direction& outBestDir,
	int32_t* outBestCount, double* outBestScore,
	const std::shared_ptr<Creature>& pvpTarget) {
	auto player = bot.getPlayer();
	if (!player) return nullptr;

	uint8_t baseVoc = getBaseVocation(bot.vocationId);
	int32_t level = player->getLevel();
	const auto& aoeSpells = resolvedAoeSpells_[baseVoc];
	if (aoeSpells.empty()) return nullptr;

	const ResolvedSpell* bestSpell = nullptr;
	double bestScore = 0;
	int32_t bestCount = 0;
	Direction bestDir = DIRECTION_NORTH;

	std::vector<std::shared_ptr<Creature>> targets;
	int8_t pvpCtx = -1; // ultimate-AoE PvP context, resolved lazily (only when an ultimate is a candidate)
	// PvP: enemy players count as AoE targets (the pvpTarget is one of them when it is hostile; a
	// lone player with no monster near is a valid AoE target). Bystanders stay with aoeClipsBystander.
	uint32_t enemyTargetId = pvpTarget ? pvpTarget->getID() : 0;
	if (enemyTargetId == 0) {
		if (const auto at = player->getAttackedCreature(); at && at->getPlayer()) enemyTargetId = at->getID();
	}
	const auto enemies = collectAoeEnemyPlayers(bot, enemyTargetId);

	for (const auto& spell : aoeSpells) {
		if (static_cast<int32_t>(spell.level) > level) continue;
		// Skip trivially weak spells (infir tier) for bots over level 10
		if (spell.level > 0 && spell.level < 10 && level >= 10) continue;

		if (spellBenched(bot, spell)) continue; // server kept refusing it (Lua gate)
		// Check server-managed cooldowns (primary + secondary group)
		if (player->hasCondition(CONDITION_SPELLCOOLDOWN, spell.spellId)) continue;
		if (player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, spell.group)) continue;
		if (spell.secondaryGroup != SPELLGROUP_NONE &&
			player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, spell.secondaryGroup)) continue;

		int32_t count = 0;
		int32_t monsterCount = 0; // monsters only, for the ultimate-AoE gate
		Direction spellDir = DIRECTION_NORTH;
		double weightedCount = 0;

		if (spell.aoeAreaType == AoeAreaType::WAVE4 || spell.aoeAreaType == AoeAreaType::SQUAREWAVE5
			|| spell.aoeAreaType == AoeAreaType::BEAM5) {
			auto combatType = spell.combatType;
			int32_t scanRadius = 5;

			auto spectators = Spectators().find<Monster>(bot.currentPos, false,
				scanRadius, scanRadius, scanRadius, scanRadius);

			std::vector<std::shared_ptr<Creature>> nearby;
			for (const auto& creature : spectators) {
				if (creature->isRemoved() || creature->getHealth() <= 0) continue;
				auto cpos = creature->getPosition();
				if (cpos.z != bot.currentPos.z) continue;
				if (getElementResistance(creature, combatType) >= 50) continue;
				nearby.push_back(creature);
			}

			const size_t monstersInNearby = nearby.size();
			// Include enemy players (the PvP target among them) in wave direction evaluation
			for (const auto& e : enemies) nearby.push_back(e);
			spellDir = findBestWaveDirection(bot, &spell, nearby, count, &weightedCount);
			// waves: count holds enemy players too; ultimates are self-centred circles, and a
			// player in the wave means PvP, where the gate passes anyway.
			monsterCount = monstersInNearby > 0 ? count : 0;
		} else {
			count = countAoeTargets(bot, &spell, DIRECTION_NORTH, targets, &weightedCount);
			monsterCount = count; // countAoeTargets scans monsters only, through the spell's real area matrix
			// Enemy players in the real area count as targets (PvP)
			const Position origin = aoeOrigin(bot.currentPos, player, spell);
			const int32_t playersHit = origin.x == 0 ? 0 : countAoeEnemyHits(origin, spell, DIRECTION_NORTH, enemies);
			count += playersHit;
			weightedCount += static_cast<double>(playersHit);
		}

		if (count < spell.minTargets) continue;

		// Ultimate AoE (40 s cooldown): never burned on one or two monsters in PvE.
		if (spell.isUltimateAoe) {
			if (pvpCtx < 0) pvpCtx = (ultAoePvpContext(bot, pvpTarget) || !enemies.empty()) ? 1 : 0;
			if (!ultAoeAllowed(bot, spell, monsterCount, pvpCtx == 1, "select", true)) continue;
		}

		// Score: expected damage per target (#358: the spell's own formula) * resistance-weighted count
		const double dmgPerTarget = spellExpectedDamage(player, spell);
		double score = dmgPerTarget * weightedCount;
		// #510: a winner the bot cannot pay for was refused by castAoeSpell, leaving the slot empty.
		if (score > bestScore && !attackSpellAffordable(bot, player, spell, "aoe_select")) continue;
		if (score > bestScore) {
			bestScore = score;
			bestCount = count;
			bestSpell = &spell;
			bestDir = spellDir;
		}
	}

	outBestDir = bestDir;
	if (outBestCount) *outBestCount = bestCount;
	if (outBestScore) *outBestScore = bestScore;
	return bestSpell;
}

// Cast an AoE spell, applying damage to all valid targets in the area
// #91 follow-up: rate-limited [AOE_SPARE] journal line, one per bot per 5 s (castSpell is 2 s-gated,
// the party AoE path runs every tick). Only this TU touches it.
static std::unordered_map<uint32_t, int64_t> s_aoeSpareLogMs;
static std::unordered_map<uint32_t, int64_t> s_aoeFallbackLogMs;
static std::unordered_map<uint32_t, int64_t> s_aoePartyLogMs;

void BotEngine::logAoeFallback(BotState& bot, const std::string& aoe, const std::string& to, bool pvp, const char* site) {
	const int64_t now = OTSYS_TIME();
	auto& last = s_aoeFallbackLogMs[bot.guid];
	if (now - last < 5000) return;
	last = now;
	botlog::debug("[AOE_FALLBACK] bot='{}' site={} aoe='{}' to={} pvp={} state={}", bot.name, site, aoe, to,
		pvp ? 1 : 0, botStateName(bot.state));
}

// #510 [SPELL_SKIP] reason=nomana|nosoul|notarget: an attack spell/rune the selectors now skip (or the
// AoE pre-cast recount refused for an empty area). Detail line 5 s per bot+reason; summary every 60 s
// (emitted by the first skip after the window closes). Only this TU touches the state.
namespace {
struct SpellSkip510Window {
	int64_t startMs = 0;
	uint32_t nomana = 0, nosoul = 0, noshield = 0, notarget = 0;
	std::unordered_set<uint32_t> bots;
};
SpellSkip510Window s_skip510;
std::unordered_map<uint64_t, int64_t> s_skip510DetailMs; // (guid << 8 | reason char) -> last line
} // namespace

void BotEngine::noteSpellSkip(BotState& bot, const char* reason, const std::string& words, const char* site, uint32_t cost) {
	const int64_t now = OTSYS_TIME();
	auto& w = s_skip510;
	if (w.startMs == 0) w.startMs = now;
	if (now - w.startMs >= 60000) {
		botlog::debug("[SPELL_SKIP] summary window={}s nomana={} nosoul={} noshield={} notarget={} bots={}",
			(now - w.startMs) / 1000, w.nomana, w.nosoul, w.noshield, w.notarget, w.bots.size());
		w = SpellSkip510Window {};
		w.startMs = now;
	}
	const std::string_view r(reason);
	if (r == "nomana") ++w.nomana;
	else if (r == "nosoul") ++w.nosoul;
	else if (r == "noshield") ++w.noshield;
	else ++w.notarget;
	w.bots.insert(bot.guid);

	auto& last = s_skip510DetailMs[(static_cast<uint64_t>(bot.guid) << 8) | static_cast<uint8_t>(reason[2])];
	if (now - last < 5000) return;
	last = now;
	auto p = bot.getPlayer();
	botlog::debug("[SPELL_SKIP] spell='{}' reason={} site={} bot='{}' lvl={} voc={} mana={}/{} cost={} soul={} state={}",
		words, reason, site ? site : "-", bot.name, p ? p->getLevel() : 0, getBaseVocation(bot.vocationId),
		p ? p->getMana() : 0, p ? p->getMaxMana() : 0, cost, p ? p->getSoul() : 0, botStateName(bot.state));
}

bool BotEngine::attackSpellAffordable(BotState& bot, const std::shared_ptr<Player>& p, const ResolvedSpell& spell,
	const char* site) {
	if (!p) return false;
	// After stairs, a teleport and on leaving a protection zone nobody can attack for two seconds (stairJumpExhaustion).
	if (p->hasCondition(CONDITION_PACIFIED)) return false;
	const auto& sp = g_spells().getInstantSpell(spell.words);
	if (!sp) return true; // the cast path resolves (and refuses) it itself
	const uint32_t cost = sp->getManaCost(p);
	// Legacy mode refills mana instantly in the cast path: only the reserve rule applies there (it is
	// a no-op in legacy mode), so nothing is unaffordable.
	if (!legacyManaRefill() && (!attackManaOk(p, cost) || p->getMana() < cost)) {
		if (site) noteSpellSkip(bot, "nomana", spell.words, site, cost);
		return false;
	}
	if (const uint32_t soul = sp->getSoulCost(); soul > 0 && p->getSoul() < soul) {
		if (site) noteSpellSkip(bot, "nosoul", spell.words, site, soul);
		return false;
	}
	// The two shield spells check the shield in their own script, so the registry doesn't know about it.
	if (spell.words == "exori scu" || spell.words == "exori ico scu") {
		std::shared_ptr<Item> shield;
		std::shared_ptr<Item> weapon;
		p->getShieldAndWeapon(shield, weapon);
		if (!shield) {
			if (site) noteSpellSkip(bot, "noshield", spell.words, site, 0);
			return false;
		}
	}
	return true;
}

bool BotEngine::attackRuneAffordable(BotState& bot, const std::shared_ptr<Player>& p, uint16_t runeId, const char* site) {
	if (!p || p->hasCondition(CONDITION_PACIFIED)) return false;
	const auto runeSpell = g_spells().getRuneSpell(runeId);
	if (!runeSpell) return true;
	const uint32_t cost = runeSpell->getMana();
	if (!legacyManaRefill() && p->getMana() < cost) { // executeRune's own check (no reserve for runes)
		if (site) noteSpellSkip(bot, "nomana", fmt::format("rune:{}", runeId), site, cost);
		return false;
	}
	if (const uint32_t soul = runeSpell->getSoulCost(); soul > 0 && p->getSoul() < soul) {
		if (site) noteSpellSkip(bot, "nosoul", fmt::format("rune:{}", runeId), site, soul);
		return false;
	}
	return true;
}

std::string BotEngine::aoeClipsBystander(BotState& bot, const ResolvedSpell* spell, Direction dir,
	const Position* runeCenter, uint32_t spareId, bool anyPlayer, const char* site) {
	auto self = bot.getPlayer();
	if (!self || (!spell && !runeCenter)) return {};
	const Position me = self->getPosition();
	// Combat round 2026-11-23, corrected: MIRROR the server. An area spell refuses only when a player
	// it WOULD actually damage, and who is not a legitimate hostile (isAoeEnemyPlayer), stands in the
	// area. "Would damage" is asked of the server itself, per player in the area: Combat::canDoCombat
	// (the call Combat::doAreaCombat makes per creature, combat.cpp ~1610): protection level, PZ /
	// no-PvP tile, GM flag, and the Lua onTargetCombat (data/events/scripts/creature.lua: same-party
	// players are never hit; a caster in secure mode never hits an unmarked player), plus the
	// Expert-PvP area-spell decision on an expert-pvp world. So bot-only party hunts keep full AoE
	// (partners are party-protected), and a bot in secure mode does not refuse over an unmarked
	// passer-by it cannot hurt.
	if (botcompat::worldIsNoPvp()) return {}; // no player takes area damage there
	// The wheel makes some spells one tile larger on every side.
	const auto sp = spell ? g_spells().getInstantSpell(spell->words) : nullptr;
	const int32_t margin = sp && botcompat::wheel(self).getSpellAdditionalArea(sp->getName()) ? 1 : 0;
	// A rune lands up to RUNE_RANGE away and reaches 3 tiles further.
	const int32_t rx = runeCenter ? RUNE_RANGE + 3 : 8, ry = runeCenter ? RUNE_RANGE + 3 : 7;
	for (const auto& spec : Spectators().find<Player>(me, false, rx, rx, ry, ry)) {
		const auto p = spec ? spec->getPlayer() : nullptr;
		// The target itself (spareId) is NOT exempt: it must pass isAoeEnemyPlayer like everyone else.
		if (!p || p.get() == self.get()) continue;
		if (p->isRemoved() || p->getHealth() <= 0 || p->isInGhostMode()) continue;
		const Position pp = p->getPosition();
		if (pp.z != me.z) continue;
		bool in = false;
		if (spell) {
			const Position origin = aoeOrigin(me, self, *spell);
			for (int32_t dx = -margin; dx <= margin && !in && origin.x != 0; ++dx) {
				for (int32_t dy = -margin; dy <= margin && !in; ++dy) {
					in = spellHits(origin, Position(static_cast<uint16_t>(pp.x + dx), static_cast<uint16_t>(pp.y + dy), pp.z), *spell, dir);
				}
			}
		} else {
			in = std::max(std::abs(static_cast<int32_t>(pp.x) - static_cast<int32_t>(runeCenter->x)),
				std::abs(static_cast<int32_t>(pp.y) - static_cast<int32_t>(runeCenter->y))) <= 3;
		}
		if (!in) continue;
		// An enemy (hostile to the bot or its party; never a partner) is a target, not a bystander.
		if (isAoeEnemyPlayer(bot, self, p, spareId)) continue;
		if (!aoeWouldDamage(self, p)) continue; // the server spares this player: no reason to refuse
		const int64_t now = OTSYS_TIME();
		auto& last = s_aoeSpareLogMs[bot.guid];
		if (now - last >= 5000) {
			last = now;
			botlog::debug("[AOE_SPARE] bot='{}' reason=bystander site={} aoe='{}' bystander='{}' human={} partner={} pvpTarget={} secure={}",
				bot.name, site, spell ? spell->words : std::string("rune"), p->getName(), p->isBotPlayer() ? 0 : 1,
				self->isPartner(p) ? 1 : 0, anyPlayer ? 1 : 0, self->hasSecureMode() ? 1 : 0);
		}
		return p->getName();
	}
	return {};
}

bool BotEngine::aoeWouldDamage(const std::shared_ptr<Player>& self, const std::shared_ptr<Player>& p) {
	if (!self || !p || p.get() == self.get()) return false;
	if (Combat::canDoCombat(self, p, true) != RETURNVALUE_NOERROR) return false;
	if (botcompat::expertPvpBlocksArea(self, p)) return false;
	return true;
}

// ---- PvP splash: chain spells (the target is a player) and area ammo (any target). ----
static std::unordered_map<uint32_t, int64_t> s_splashChainLogMs; // [PVP_SPLASH] kind=chain, per bot, 5 s
struct PvpAmmoState {
	bool plain = false; // the last shot was a one-target arrow
	uint32_t plainShots = 0;
	int64_t lastLogMs = 0;
};
static std::unordered_map<uint32_t, PvpAmmoState> s_pvpAmmo;

bool BotEngine::isPvpBystander(BotState& bot, const std::shared_ptr<Player>& self,
	const std::shared_ptr<Player>& p, const std::shared_ptr<Creature>& target) const {
	if (!self || !p || p.get() == self.get()) return false;
	if (p->isRemoved() || p->getHealth() <= 0 || p->isInGhostMode()) return false;
	if (isAoeEnemyPlayer(bot, self, p, target ? target->getID() : 0)) return false;
	return aoeWouldDamage(self, p);
}

// The target count the spell's getChainValue returns (Executioner's Throw: by its wheel stage).
static int32_t chainMaxTargets(const std::shared_ptr<Player>& self, const ResolvedSpell& spell) {
	if (spell.words == "exori amp kor") {
		const int32_t stage = std::max<int32_t>(botcompat::wheel(self).getStage(WheelStage_t::EXECUTIONERS_THROW), 1);
		return std::min(stage, 3) + 2; // 2/3/4 bounces, + 1
	}
	return spell.words == "exori gran mas nia" ? 6 : 10;
}

std::string BotEngine::chainReachesBystander(BotState& bot, const ResolvedSpell& spell,
	const std::shared_ptr<Creature>& target, const char* site) {
	const auto self = bot.getPlayer();
	if (!self || !target || !spell.isChain || botcompat::worldIsNoPvp()) return {};

	// Combat::pickChainTargets as it really runs: doCombatChain passes (aggressive, backtracking) into
	// parameters defined the other way round, so a link is picked with canDoCombat(aggressive = false),
	// i.e. ANY creature in sight links (the caster, NPCs, partners, protected players), and backtracking
	// is on. Only the damage asks canDoCombat(aggressive). The loop runs while links <= max: `max` hops
	// past the target, max + 1 from the caster. Breadth-first over that is a superset of every greedy
	// walk, whatever the spectator order and the backtracking.
	// A hop is NOT limited to the spell's chain distance: Spectators::checkCache drops the distance test
	// for an all-creature query (`... || (!onlyPlayers && !onlyMonsters && !onlyNpcs)`), so on a cache
	// hit the picker gets every creature the cached query at that tile covered, the default viewport
	// (MAP_MAX_VIEW_PORT_X/Y) at least, and picks the closest one in sight. Measured: amp kor (distance
	// 3) hit a player 5 sqm from the target. So a hop reaches the viewport, and this scan runs uncached:
	// a cached scan at the target's tile would widen the very cache the cast reads next.
	const std::shared_ptr<Creature> start = spell.chainFromTarget ? target : self->getCreature();
	const int32_t maxHops = chainMaxTargets(self, spell) + (spell.chainFromTarget ? 0 : 1);
	const Position origin = start->getPosition();
	const int32_t hopX = std::max<int32_t>(spell.chainHop, MAP_MAX_VIEW_PORT_X);
	const int32_t hopY = std::max<int32_t>(spell.chainHop, MAP_MAX_VIEW_PORT_Y);
	const int32_t reachX = std::min(hopX * maxHops, 40);
	const int32_t reachY = std::min(hopY * maxHops, 40);
	std::vector<std::shared_ptr<Creature>> cands;
	for (const auto& c : Spectators().find<Creature>(origin, false, reachX, reachX, reachY, reachY, false)) {
		if (c && c.get() != start.get() && !c->isRemoved() && c->getPosition().z == origin.z) cands.push_back(c);
	}

	const auto refuse = [&](const std::shared_ptr<Player>& p, int32_t hops) -> std::string {
		const int64_t now = OTSYS_TIME();
		auto& last = s_splashChainLogMs[bot.guid];
		if (now - last >= 5000) {
			last = now;
			botlog::debug("[PVP_SPLASH] bot='{}' kind=chain action=refuse site={} spell='{}' target='{}' bystander='{}' human={} hops={} state={}",
				bot.name, site, spell.words, target->getName(), p->getName(), p->isBotPlayer() ? 0 : 1, hops, botStateName(bot.state));
		}
		return p->getName();
	};
	// The target follows the AoE rule like everyone else (a partner, guild or gang mate is protected).
	if (const auto tp = target->getPlayer(); tp && isPvpBystander(bot, self, tp, target)) return refuse(tp, 0);

	std::vector<bool> seen(cands.size(), false);
	std::vector<Position> frontier { origin };
	for (int32_t hop = 0; hop < maxHops && !frontier.empty(); ++hop) {
		std::vector<Position> next;
		for (const auto& from : frontier) {
			for (size_t i = 0; i < cands.size(); ++i) {
				if (seen[i]) continue;
				const Position to = cands[i]->getPosition();
				const int32_t dx = std::abs(static_cast<int32_t>(to.x) - static_cast<int32_t>(from.x));
				const int32_t dy = std::abs(static_cast<int32_t>(to.y) - static_cast<int32_t>(from.y));
				if (dx > hopX || dy > hopY || !g_game().map.isSightClear(from, to, true)) continue;
				seen[i] = true;
				next.push_back(to);
				const auto p = cands[i]->getPlayer();
				if (p && isPvpBystander(bot, self, p, target)) return refuse(p, hop + 1);
			}
		}
		frontier = std::move(next);
	}
	return {};
}

std::shared_ptr<Item> BotEngine::pvpSafeAmmo(const std::shared_ptr<Player>& self, const std::shared_ptr<Item>& ammo,
	const std::shared_ptr<Creature>& target) {
	constexpr uint16_t BURST_ARROW = 3449; // 3x3
	constexpr uint16_t PLAIN_ARROW = 3447; // no level requirement, no area script
	constexpr uint16_t CRYSTALLINE_ARROW = 15793; // level 90, one target: what a paladin shoots when the blast would hit people
	if (!self || !ammo || !target) return nullptr;
	const uint16_t id = ammo->getID();
	const bool diamond = id == ITEM_DIAMOND_ARROW || id == ITEM_OLD_DIAMOND_ARROW; // 5x5 minus the corners
	if (!diamond && id != BURST_ARROW) return nullptr;
	// At a monster too: on a retro-pvp world secure mode does not keep the blast off unmarked players, party
	// members and raid mates included. Where the server protects them, isPvpBystander finds nobody.
	const bool pve = !target->getPlayer();
	auto* bot = getBotState(self->getGUID());
	const bool never = bot && pve && s_noSplash.count(bot->guid) > 0; // another monster near the target must live
	if (!bot || (!never && botcompat::worldIsNoPvp())) return nullptr;

	// A MISS still explodes: WeaponDistance sends it to a random tile beside the target (to the target's
	// own tile when adjacent), so every tile the blast can be centred on counts.
	const Position tpos = target->getPosition();
	const Position me = self->getPosition();
	const int32_t scatter = Position::areInRange<1, 1, 0>(me, tpos) ? 0 : 1;
	const int32_t radius = diamond ? 2 : 1;
	const int32_t scan = radius + scatter;
	std::shared_ptr<Player> hit;
	int32_t hitDist = -1; // bystander to target, for the log
	for (const auto& spec : Spectators().find<Player>(tpos, false, scan, scan, scan, scan)) {
		const auto p = spec ? spec->getPlayer() : nullptr;
		if (!p || p->getPosition().z != tpos.z) continue;
		const int32_t dx = static_cast<int32_t>(p->getPosition().x) - static_cast<int32_t>(tpos.x);
		const int32_t dy = static_cast<int32_t>(p->getPosition().y) - static_cast<int32_t>(tpos.y);
		bool in = false;
		for (int32_t sx = -scatter; sx <= scatter && !in; ++sx) {
			for (int32_t sy = -scatter; sy <= scatter && !in; ++sy) {
				const int32_t ax = std::abs(dx - sx);
				const int32_t ay = std::abs(dy - sy);
				in = ax <= radius && ay <= radius && !(diamond && ax == 2 && ay == 2);
			}
		}
		if (in && isPvpBystander(*bot, self, p, target)) {
			hit = p;
			hitDist = std::max(std::abs(dx), std::abs(dy));
			break;
		}
	}

	auto& st = s_pvpAmmo[bot->guid];
	const int64_t now = OTSYS_TIME();
	const auto logAmmo = [&](const char* action, const std::string& bystander, int human) {
		if (now - st.lastLogMs < 5000) return;
		st.lastLogMs = now;
		botlog::debug("[PVP_SPLASH] bot='{}' kind=ammo action={} ammo={} target='{}' bystander='{}' human={} dist={} scan={} plainShots={} state={}",
			bot->name, action, id, target->getName(), bystander, human, hitDist, scan, st.plainShots, botStateName(bot->state));
	};
	if (!hit && !never) {
		if (st.plain) logAmmo("back", "", 0);
		st.plain = false;
		return nullptr;
	}
	const std::string nearby = hit ? hit->getName() : "(no splash)";
	const int human = hit && !hit->isBotPlayer() ? 1 : 0;
	// A transient arrow: in no container, and the server never consumes a bot's ammo
	// (Weapon::onUsedWeapon), so nothing can pile up, run out, drop on death or reach a save.
	auto &single = pve && diamond ? pveSingleArrow_ : pvpPlainArrow_; // diamond arrows need level 150, so the bot may use it
	if (!single) single = Item::CreateItem(pve && diamond ? CRYSTALLINE_ARROW : PLAIN_ARROW, 1);
	const auto weapon = single ? g_weapons().getWeapon(single) : nullptr;
	if (!weapon || weapon->isLoadedScriptId() || single->getAmmoType() != ammo->getAmmoType()) {
		logAmmo("no_plain_ammo", nearby, human);
		return nullptr;
	}
	st.plainShots++;
	logAmmo(st.plain ? "keep" : "switch", nearby, human);
	st.plain = true;
	return single;
}

int32_t BotEngine::countAoeSparedPartners(const std::shared_ptr<Player>& self, const ResolvedSpell& spell, Direction dir) {
	const auto party = self ? self->getParty() : nullptr;
	if (!party) return 0;
	const Position me = self->getPosition();
	int32_t n = 0;
	auto count = [&](const std::shared_ptr<Player>& m) {
		if (!m || m.get() == self.get() || m->isRemoved()) return;
		const Position mp = m->getPosition();
		if (mp.z != me.z || !spellHits(me, mp, spell, dir)) return;
		if (!aoeWouldDamage(self, m)) ++n;
	};
	for (const auto& m : party->getMembers()) count(m);
	count(party->getLeader());
	return n;
}

bool BotEngine::isAoeEnemyPlayer(BotState& bot, const std::shared_ptr<Player>& self,
	const std::shared_ptr<Player>& p, uint32_t targetId) const {
	if (!self || !p || p.get() == self.get()) return false;
	if (p->isRemoved() || p->getHealth() <= 0 || p->isInGhostMode()) return false;
	if (p->hasFlag(PlayerFlags_t::CannotBeAttacked) || botcompat::expertPvpBlocksArea(self, p)) return false;
	if (self->isPartner(p)) return false; // never a party member (human-led or not)
	const auto party = self->getParty();
	const auto leader = party ? party->getLeader() : nullptr;
	if (leader && leader.get() == p.get()) return false;
	if (const auto g = self->getGuild(); g && p->getGuild() == g) return false; // guild mate
	if (const auto mi = s_gangByGuid.find(bot.guid); mi != s_gangByGuid.end()) { // gang mate
		if (const auto pi = s_gangByGuid.find(p->getGUID()); pi != s_gangByGuid.end() && pi->second == mi->second) return false;
	}
	if (const auto tile = p->getTile(); tile && tile->hasFlag(TILESTATE_PROTECTIONZONE)) return false;
	// Defence: p attacks the bot, its leader or a partner, or is the bot's recorded attacker.
	if (const auto at = p->getAttackedCreature()) {
		if (at.get() == self.get() || (leader && at.get() == leader.get())) return true;
		if (const auto ap = at->getPlayer(); ap && self->isPartner(ap)) return true;
	}
	if (bot.attackerId != 0 && bot.attackerId == p->getID()) return true;
	// Offence: the bot's own player target, except in a human-led party (defence only, #91).
	if (targetId != 0 && p->getID() == targetId && !inHumanLedParty(bot)) return true;
	return false;
}

std::vector<std::shared_ptr<Player>> BotEngine::collectAoeEnemyPlayers(BotState& bot, uint32_t targetId) const {
	std::vector<std::shared_ptr<Player>> out;
	const auto self = bot.getPlayer();
	if (!self) return out;
	const Position me = self->getPosition();
	for (const auto& spec : Spectators().find<Player>(me, false, 8, 8, 6, 6)) {
		const auto p = spec ? spec->getPlayer() : nullptr;
		if (!p || p->getPosition().z != me.z) continue;
		if (isAoeEnemyPlayer(bot, self, p, targetId)) out.push_back(p);
	}
	return out;
}

int32_t BotEngine::countAoeEnemyHits(const Position& me, const ResolvedSpell& spell, Direction dir,
	const std::vector<std::shared_ptr<Player>>& enemies) {
	int32_t n = 0;
	for (const auto& e : enemies) {
		if (!e || e->isRemoved() || e->getHealth() <= 0) continue;
		const Position ep = e->getPosition();
		if (ep.z != me.z) continue;
		if (!spellHits(me, ep, spell, dir)) continue;
		if (!g_game().map.isSightClear(me, ep, true)) continue;
		++n;
	}
	return n;
}

// Ultimate AoE gate. A PvP fight = the target (or what the bot attacks) is a player, a player is
// attacking the bot, the bot is in PK_ATTACK, or it hit a player in the last 10 s. There the ultimate
// stays unlimited (combo material). Otherwise it needs botUltAoeMinMonsters monsters in its area.
static std::unordered_map<uint32_t, int64_t> s_ultAoeSkipLogMs; // per bot, 5 s; selection runs per tick

bool BotEngine::ultAoePvpContext(BotState& bot, const std::shared_ptr<Creature>& target) {
	if (target && target->getPlayer()) return true;
	if (bot.state == BotAIState::PK_ATTACK) return true;
	if (bot.attackerId != 0 && g_game().getPlayerByID(bot.attackerId) != nullptr) return true;
	if (bot.lastPvpAttackTime > 0 && OTSYS_TIME() - bot.lastPvpAttackTime < 10000) return true;
	if (const auto p = bot.getPlayer()) {
		if (const auto at = p->getAttackedCreature(); at && at->getPlayer()) return true;
	}
	return false;
}

bool BotEngine::ultAoeAllowed(BotState& bot, const ResolvedSpell& spell, int32_t monsters, bool pvp,
	const char* site, bool logSkip) {
	if (!spell.isUltimateAoe || pvp) return true;
	const int32_t need = livenessCfg_.ultAoeMinMonsters;
	if (monsters >= need) return true;
	if (logSkip) {
		const auto p = bot.getPlayer();
		const bool watched = bot.verboseLog || getDebugCfg(bot.guid) != nullptr || (p && p->getCastViewerCount() > 0);
		const int64_t now = OTSYS_TIME();
		auto& last = s_ultAoeSkipLogMs[bot.guid];
		if (watched && now - last >= 5000) {
			last = now;
			botlog::debug("[ULT_AOE] skip bot='{}' spell='{}' monsters={} need={} pvp=0 site={} state={}",
				bot.name, spell.words, monsters, need, site, botStateName(bot.state));
		}
	}
	return false;
}

bool BotEngine::castAoeSpell(BotState& bot, const ResolvedSpell* spell, Direction bestDir, uint32_t spareId) {
	auto player = bot.getPlayer();
	if (!player || !spell) return false;

	// Turn bot to face optimal direction (instant, same tick)
	botTurn(player, bestDir);

	// Check mana cost before casting — restore if needed
	const auto& instantSpellAoe = g_spells().getInstantSpell(spell->words);
	if (instantSpellAoe) {
		uint32_t manaCost = instantSpellAoe->getManaCost(player);
		if (!attackManaOk(player, manaCost)) {
			noteSpellSkip(bot, "nomana", spell->words, "castAoe", manaCost); // #510: a selector let it through
			return false; // #187: heal reserve
		}
		if (player->getMana() < manaCost) {
			if (!legacyManaRefill()) {
				noteSpellSkip(bot, "nomana", spell->words, "castAoe", manaCost); // #510
				return false; // #187: no instant refill
			}
			// For AoE spells during PvP, check budget
			if (bot.attackerId > 0 && g_game().getPlayerByID(bot.attackerId) != nullptr) {
				uint32_t maxMana = player->getMaxMana();
				uint32_t budget = maxMana * 5 / 2;
				if (bot.pvpManaSpent < budget) {
					player->mana = player->getMaxMana();
					g_game().addPlayerMana(player);
					bot.pvpManaSpent += maxMana;
				} else {
					return false; // PvP mana budget exceeded
				}
			} else {
				player->mana = player->getMaxMana();
				g_game().addPlayerMana(player);
			}
		}
	}

	// Re-sync position before counting (bot.currentPos may be stale from tick start)
	bot.currentPos = player->getPosition();

	// Final safety net for every AoE caster (castSpell AND the party reposition path, which never
	// went through castSpell's bystander check): never clip a player the server would damage.
	if (const auto atk = player->getAttackedCreature(); spareId == 0 && atk) spareId = atk->getID();
	if (!aoeClipsBystander(bot, spell, bestDir, nullptr, spareId, false, "castAoe").empty()) return false;

	// Count targets BEFORE casting (spell may kill some — post-cast count would underreport)
	std::vector<std::shared_ptr<Creature>> preCastTargets;
	countAoeTargets(bot, spell, bestDir, preCastTargets);
	const int32_t preCastMonsters = static_cast<int32_t>(preCastTargets.size());
	// PvP: enemy players in the real area are targets too (a lone player with no monster near used
	// to be refused here, so the bot cast nothing that tick). Bystanders were refused above.
	const auto enemies = collectAoeEnemyPlayers(bot, spareId);
	const Position castOrigin = aoeOrigin(bot.currentPos, player, *spell);
	const int32_t preCastPlayers = castOrigin.x == 0 ? 0 : countAoeEnemyHits(castOrigin, *spell, bestDir, enemies);
	const int32_t preCastCount = preCastMonsters + preCastPlayers;

	// Skip cast if no targets at actual position (prevents wasted spells)
	if (preCastCount == 0) {
		noteSpellSkip(bot, "notarget", spell->words, "castAoe"); // #510
		return false;
	}

	// Ultimate-AoE gate, final say for BOTH callers (castSpell and the party reposition path), on the
	// MONSTER count at the bot's real position; an enemy player in the area makes it PvP (no limit).
	bool ultPvp = false;
	if (spell->isUltimateAoe) {
		std::shared_ptr<Creature> ctxTarget = player->getAttackedCreature();
		if (!ctxTarget && spareId != 0) ctxTarget = g_game().getCreatureByID(spareId);
		ultPvp = preCastPlayers > 0 || ultAoePvpContext(bot, ctxTarget);
		if (!ultAoeAllowed(bot, *spell, preCastMonsters, ultPvp, "cast", true)) return false;
	}

	const bool hitPlayer = preCastPlayers > 0;

	// castSpell asked already (the same turn, the same answer); the area spells of a team come here directly.
	if (!mayAct(bot, botefficiency::Kind::ATTACK, spareId != 0 ? g_game().getCreatureByID(spareId) : player->getAttackedCreature())) return false;

	// Cast via server spell system — handles area damage, effects, cooldowns, mana, everything
	std::string words = spell->words;
	auto result = botSaySpell(player, words);
	noteSpellCastResult(bot, *spell, result == TALKACTION_BREAK);

	if (result == TALKACTION_BREAK) {
		int64_t now = OTSYS_TIME();
		bot.lastAttackTime = now;
		bot.lastCombatProgress = now;
		s_lastAttackCast[bot.guid] = now;
		if (hitPlayer) bot.lastPvpAttackTime = now;

		// Broadcast spell words visually
		player->saySpell(TALKTYPE_SAY, words, false);
		auto serverPos = player->getPosition();
		auto spellTargetPos = getNextPosition(bestDir, serverPos);
		if (spell->isUltimateAoe) {
			botlog::debug("[ULT_AOE] cast bot='{}' spell='{}' monsters={} need={} pvp={} players={} state={}",
				bot.name, words, preCastMonsters, livenessCfg_.ultAoeMinMonsters, ultPvp ? 1 : 0, preCastPlayers,
				botStateName(bot.state));
		} else if (preCastPlayers > 0) {
			// PvP AoE acceptance signal (unconditional: rare, one line per cast).
			botlog::debug("[PVP_AOE] cast bot='{}' spell='{}' monsters={} players={} state={}",
				bot.name, words, preCastMonsters, preCastPlayers, botStateName(bot.state));
		}
		// Party AoE acceptance signal: partners inside the area that the server spares (5 s/bot).
		if (const int32_t partners = countAoeSparedPartners(player, *spell, bestDir); partners > 0) {
			auto& lastP = s_aoePartyLogMs[bot.guid];
			if (now - lastP >= 5000) {
				lastP = now;
				botlog::debug("[AOE_PARTY] cast bot='{}' spell='{}' partners={} monsters={} humanLed={} state={}",
					bot.name, words, partners, preCastMonsters, inHumanLedParty(bot) ? 1 : 0, botStateName(bot.state));
			}
		}
		castLog(bot, fmt::format("AOE: {} -> {} targets (monsters={} players={}) (bot={},{},{} dir={} spellHit={},{},{})",
			words, preCastCount, preCastMonsters, preCastPlayers,
			serverPos.x, serverPos.y, serverPos.z,
			dirToStr(bestDir),
			spellTargetPos.x, spellTargetPos.y, spellTargetPos.z));
		return true;
	}
	return false;
}

// ============================================================================
// Rune system — uses real server RuneSpell::executeUse() path
// ============================================================================

double BotEngine::estimateDamage(int32_t level, int32_t mlevel, double avgMlevelCoef, double avgConstant) {
	return static_cast<double>(level) / 5.0 + static_cast<double>(mlevel) * avgMlevelCoef + avgConstant;
}

std::shared_ptr<Item> BotEngine::findRuneInBackpack(const std::shared_ptr<Player>& player, uint16_t runeItemId) {
	auto bpItem = player->getInventoryItem(CONST_SLOT_BACKPACK);
	if (!bpItem) return nullptr;
	auto container = bpItem->getContainer();
	if (!container) return nullptr;
	for (uint32_t i = 0; i < container->size(); i++) {
		auto item = container->getItemByIndex(i);
		if (item && item->getID() == runeItemId) {
			return item;
		}
	}
	// The seeded runes lie in the bags inside it. Any other rune in there is a supply, not a weapon.
	if (std::ranges::find(kSeededRuneIds, runeItemId) == std::end(kSeededRuneIds)) return nullptr;
	for (const auto& inner : container->getItemList()) {
		const auto& bag = inner ? inner->getContainer() : nullptr;
		if (!bag) continue;
		for (const auto& item : bag->getItemList()) {
			if (item && item->getID() == runeItemId) return item;
		}
	}
	return nullptr;
}

std::tuple<Position, int32_t, double> BotEngine::findBestRunePosition(BotState& bot, CombatType_t combatType) {
	auto player = bot.getPlayer();
	if (!player) return {{}, 0, 0};

	// Scan radius = rune range (7) for all monsters on same z
	auto spectators = Spectators().find<Monster>(bot.currentPos, false,
		RUNE_RANGE, RUNE_RANGE, RUNE_RANGE, RUNE_RANGE);

	// Collect non-resistant monsters with their resistance weight
	struct MonsterTarget {
		Position pos;
		double weight; // (100 - resist) / 100 — >1.0 for weaknesses, <1.0 for partial resistance
	};
	std::vector<MonsterTarget> monsters;
	for (const auto& creature : spectators) {
		if (creature->isRemoved() || creature->getHealth() <= 0) continue;
		if (creature->getPlayer()) continue; // skip players
		auto cpos = creature->getPosition();
		if (cpos.z != bot.currentPos.z) continue;
		int32_t resist = getElementResistance(creature, combatType);
		if (resist >= 50) continue;
		double weight = (100.0 - static_cast<double>(resist)) / 100.0;
		monsters.push_back({cpos, weight});
	}

	if (monsters.empty()) return {{}, 0, 0};

	Position bestPos;
	int32_t bestCount = 0;
	double bestWeighted = 0;

	// Test each monster position as candidate rune landing center
	for (const auto& candidate : monsters) {
		// Check rune range (Chebyshev distance ≤ 7) from bot
		int32_t distX = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(candidate.pos.x));
		int32_t distY = std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(candidate.pos.y));
		if (std::max(distX, distY) > RUNE_RANGE) continue;

		// Check LOS from bot to rune landing position
		if (!g_game().map.isSightClear(bot.currentPos, candidate.pos, true)) continue;

		// Count monsters in 3x3 area (Chebyshev distance ≤ 1 from center)
		int32_t count = 0;
		double weighted = 0;
		for (const auto& m : monsters) {
			int32_t dx = std::abs(static_cast<int32_t>(candidate.pos.x) - static_cast<int32_t>(m.pos.x));
			int32_t dy = std::abs(static_cast<int32_t>(candidate.pos.y) - static_cast<int32_t>(m.pos.y));
			if (std::max(dx, dy) <= 1) {
				count++;
				weighted += m.weight;
			}
		}

		if (weighted > bestWeighted) {
			bestWeighted = weighted;
			bestCount = count;
			bestPos = candidate.pos;
		}
	}

	return {bestPos, bestCount, bestWeighted};
}

bool BotEngine::executeRune(BotState& bot, const std::shared_ptr<Item>& runeItem,
	const Position& targetPos, const std::shared_ptr<Creature>& targetCreature) {
	auto player = bot.getPlayer();
	if (!player || !runeItem) return false;

	auto runeSpell = g_spells().getRuneSpell(runeItem->getID());
	if (!runeSpell) {
		castLog(bot, fmt::format("RUNE_ERR: No RuneSpell found for itemId={}", runeItem->getID()));
		return false;
	}

	// Restore mana if needed (unlimited for PvE hunting)
	uint32_t manaCost = runeSpell->getMana();
	if (player->getMana() < manaCost) {
		if (!legacyManaRefill()) {
			return false; // #187: no instant refill
		}
		player->mana = player->getMaxMana();
		g_game().addPlayerMana(player);
	}

	// executeUse handles validation, cooldowns, combat, everything
	bool success = runeSpell->executeUse(player, runeItem, player->getPosition(),
		targetCreature, targetPos, true);

	if (success) {
		int64_t now = OTSYS_TIME();
		bot.lastAttackTime = now;
		bot.lastCombatProgress = now;
		s_lastAttackCast[bot.guid] = now;
	}

	return success;
}

// ============================================================================
// PvP realism — player-aware movement, haste, and magic-wall play
//
// Goal: make bot vs. player fights look human instead of two creatures frozen
// on adjacent SQMs. Knights circle their target (ported from Monster::getDanceStep),
// distance vocations kite away from the human (PvP keep-distance — note the hunt
// keep-distance is 0 when not hunting), everyone hastes to chase/escape, and
// capable bots drop magic-wall runes to block an escape or a pursuit. All gated
// by PvpCfg (hot-reloadable, each behavior independently disableable).
// ============================================================================

void BotEngine::pvpResolveHasteSpells() {
	for (auto& v : resolvedHaste_) v.clear();
	// Candidate haste words, strongest first. Vocation gating is read from the
	// server spell registry (vocMap) so we only keep what each voc can actually cast.
	static const char* kCandidates[] = { "utani gran hur", "utani tempo hur", "utani hur" };
	for (const uint8_t baseVoc : kBotBaseVocs) {
		const uint16_t promVocId = promotedVocId(baseVoc); // promoted vocation id (monk 9 -> 10)
		for (const char* words : kCandidates) {
			const auto& spell = g_spells().getInstantSpell(words);
			if (!spell) continue;
			const auto& vocMap = spell->getVocMap();
			if (vocMap.find(promVocId) == vocMap.end()) continue;
			resolvedHaste_[baseVoc].emplace_back(words);
		}
		botlog::debug("[BotEngine] Voc {}: {} haste spell(s) resolved", baseVoc, resolvedHaste_[baseVoc].size());
	}
}

int32_t BotEngine::getPvpKeepDistance(uint8_t baseVoc) const {
	switch (baseVoc) {
		case 1: case 2: return pvpCfg_.mageKeepDist;  // sorcerer / druid
		case 3: return pvpCfg_.paladinKeepDist;       // paladin
		case 4: return 0;                             // knight = melee
		case BOT_BASE_VOC_MONK: return 0;             // #197: monk = melee
		default: return 0;
	}
}

bool BotEngine::pvpCastBestHaste(BotState& bot, const std::shared_ptr<Player>& player) {
	if (!pvpCfg_.enableHaste || !player) return false;
	uint8_t baseVoc = getBaseVocation(bot.vocationId);
	if (!isBotBaseVoc(baseVoc)) return false;
	const auto& cands = resolvedHaste_[baseVoc];
	if (cands.empty()) return false;
	if (player->hasCondition(CONDITION_HASTE)) return false; // already hasted

	int64_t now = OTSYS_TIME();
	auto cdIt = s_pvpHasteCd.find(bot.guid);
	if (cdIt != s_pvpHasteCd.end() && now < cdIt->second) return false;

	int32_t level = player->getLevel();
	// #358: a FLEEING paladin uses Swift Foot (utamo tempo san, level 55, focus group): a stronger
	// haste than utani hur that pacifies its own attacks for 10 s -- exactly the trade of a flight,
	// never mid-fight. Falls through to the normal list when it is cooling down.
	std::vector<std::string> order;
	if (baseVoc == 3 && bot.state == BotAIState::FLEEING) order.emplace_back("utamo tempo san");
	order.insert(order.end(), cands.begin(), cands.end());
	for (const auto& words : order) {
		const auto& spell = g_spells().getInstantSpell(words);
		if (!spell) continue;
		if (level < static_cast<int32_t>(spell->getLevel())) continue;
		if (player->hasCondition(CONDITION_SPELLCOOLDOWN, spell->getSpellId())) continue;
		if (player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, spell->getGroup())) continue;
		if (spell->getSecondaryGroup() != SPELLGROUP_NONE
		    && player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, spell->getSecondaryGroup())) continue;

		uint32_t manaCost = spell->getManaCost(player);
		if (!attackManaOk(player, manaCost)) continue; // #187: heal reserve
		if (player->getMana() < manaCost) {
			// Haste draws from the same PvP mana budget as damage, but cheaply
			// (we only charge the spell's cost, not a full refill).
			if (!legacyManaRefill()) continue; // #187: no instant refill
			uint32_t budget = player->getMaxMana() * 5 / 2;
			if (bot.pvpManaSpent >= budget) return false;
			player->mana = player->getMaxMana();
			g_game().addPlayerMana(player);
			bot.pvpManaSpent += manaCost;
		}
		std::string w = words;
		auto result = botSaySpell(player, w);
		if (result == TALKACTION_BREAK) {
			s_pvpHasteCd[bot.guid] = now + pvpCfg_.hasteCooldownMs;
			player->saySpell(TALKTYPE_SAY, w, false);
			castLog(bot, fmt::format("PVP_HASTE: {} (pvpManaSpent={}/{})",
				w, bot.pvpManaSpent, player->getMaxMana() * 5 / 2));
			return true;
		}
	}
	return false;
}

// Single-step "dance" around the target while preserving the exact distance,
// LOS and walkability — the same idea as Monster::getDanceStep, gated by a
// per-tick probability + cooldown. desiredDist 1 = knight circling adjacent;
// desiredDist == band = mage/paladin lateral strafe to dodge.
bool BotEngine::pvpDanceStep(BotState& bot, const std::shared_ptr<Player>& player,
	const Position& targetPos, int32_t desiredDist) {
	if (!pvpCfg_.enableDance || !player) return false;
	if (!player->listWalkDir.empty()) return false; // don't interrupt an active step
	if (bot.currentPos.z != targetPos.z) return false;

	int64_t now = OTSYS_TIME();
	auto cdIt = s_pvpDanceCd.find(bot.guid);
	if (cdIt != s_pvpDanceCd.end() && now < cdIt->second) return false;

	const Position& pos = bot.currentPos;
	int32_t curDist = std::max(std::abs(static_cast<int32_t>(pos.x) - static_cast<int32_t>(targetPos.x)),
	                           std::abs(static_cast<int32_t>(pos.y) - static_cast<int32_t>(targetPos.y)));
	if (curDist != desiredDist) return false; // only dance when exactly at the desired distance

	// Probability gate — most ticks we hold position (and pause re-rolls briefly).
	if (uniform_random(1, 100) > pvpCfg_.danceChancePct) {
		s_pvpDanceCd[bot.guid] = now + pvpCfg_.danceCooldownMs;
		return false;
	}

	// Cardinal candidates that keep the SAME chebyshev distance to the target,
	// stay on the same floor, are walkable/empty, and keep line of sight.
	std::vector<Direction> dirs;
	auto tryDir = [&](Direction d, int32_t nx, int32_t ny) {
		int32_t nd = std::max(std::abs(nx - static_cast<int32_t>(targetPos.x)),
		                      std::abs(ny - static_cast<int32_t>(targetPos.y)));
		if (nd != desiredDist) return;
		Position np(static_cast<uint16_t>(nx), static_cast<uint16_t>(ny), pos.z);
		if (wouldChangeZ(pos, np)) return;
		if (!g_game().map.canWalkTo(player, np)) return;
		if (!g_game().map.isSightClear(np, targetPos, true)) return;
		if (s_gangByGuid.count(bot.guid) > 0 && botTileInPz(np)) return; // #256
		dirs.push_back(d);
	};
	tryDir(DIRECTION_NORTH, static_cast<int32_t>(pos.x), static_cast<int32_t>(pos.y) - 1);
	tryDir(DIRECTION_SOUTH, static_cast<int32_t>(pos.x), static_cast<int32_t>(pos.y) + 1);
	tryDir(DIRECTION_EAST,  static_cast<int32_t>(pos.x) + 1, static_cast<int32_t>(pos.y));
	tryDir(DIRECTION_WEST,  static_cast<int32_t>(pos.x) - 1, static_cast<int32_t>(pos.y));

	if (dirs.empty()) {
		s_pvpDanceCd[bot.guid] = now + pvpCfg_.danceCooldownMs;
		return false;
	}
	Direction chosen = dirs[uniform_random(0, static_cast<int32_t>(dirs.size()) - 1)];
	botStartAutoWalk(bot, player, { chosen });
	s_pvpDanceCd[bot.guid] = now + pvpCfg_.danceCooldownMs;
	bot.lastCombatProgress = now;
	return true;
}

// Player-aware combat positioning. Replaces chaseTarget() for the attacking ticks
// of a PvP fight so distance vocations actually back off the human (hunt
// keep-distance is 0 when not hunting) and knights circle instead of standing still.
void BotEngine::pvpReposition(BotState& bot, const std::shared_ptr<Creature>& target) {
	auto player = bot.getPlayer();
	if (!player || !target) return;
	if (!pvpCfg_.enableReposition || bot.resident) { chaseTarget(bot, target); return; }

	auto tpos = target->getPosition();
	if (tpos.z != bot.currentPos.z) { chaseTarget(bot, target); return; } // z-pursuit handled upstream

	uint8_t baseVoc = getBaseVocation(bot.vocationId);
	int32_t keepDist = getPvpKeepDistance(baseVoc);
	int32_t attackRange = getAttackRange(baseVoc);
	int32_t dist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(tpos.x)),
	                        std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(tpos.y)));

	// --- Knight / melee: close to adjacency, then circle the target ---
	if (keepDist <= 0) {
		if (dist <= 1) {
			pvpDanceStep(bot, player, tpos, 1);
			return;
		}
		chaseTarget(bot, target); // aggressive close-in reuses the proven chase path
		return;
	}

	// --- Distance vocations: hold keepDist from the HUMAN, kite + strafe ---
	// #352: the band ends where the bot can still hit (a mage used to hold at 4 with a reach of 3).
	const int32_t oldMax = std::max(keepDist + 1, attackRange);
	const botnav::HoldBand band = getHoldBand(bot, keepDist);
	if (player->getFollowCreature()) player->setFollowCreature(nullptr);
	if (!player->listWalkDir.empty()) return;

	auto rIt = s_retreatUntil.find(bot.guid);
	if (rIt != s_retreatUntil.end() && OTSYS_TIME() < rIt->second) return;
	s_retreatUntil.erase(bot.guid);

	if (dist < band.lo) {
		// Too close — retreat to the hold band.
		FindPathParams fpp;
		fpp.fullPathSearch = false;
		fpp.clearSight = true;
		fpp.allowDiagonal = true;
		fpp.keepDistance = true;
		fpp.maxSearchDist = 12;
		fpp.minTargetDist = band.lo;
		fpp.maxTargetDist = band.hi;
		std::vector<Direction> dirList;
		if (g_game().map.getPathMatching(player, tpos, dirList, FrozenPathingConditionCall(tpos), fpp)) {
			size_t steps;
			bool walkable;
			if (s_gangByGuid.count(bot.guid) > 0) {
				walkable = gangFirstSteps(bot.currentPos, dirList, 2); // #256
				steps = dirList.size();
			} else {
				steps = trimChasePath(dirList, 2);
				walkable = !hasFloorChangeTileInPath(bot.currentPos, dirList);
			}
			if (walkable) {
				botStartAutoWalk(bot, player, dirList);
				bot.lastCombatProgress = OTSYS_TIME();
				s_retreatUntil[bot.guid] = OTSYS_TIME() + static_cast<int64_t>(steps) * 300LL + 300LL;
				return;
			}
		}
		Direction rd;
		if (getRetreatStep(bot, tpos, rd)) {
			botStartAutoWalk(bot, player, { rd });
			bot.lastCombatProgress = OTSYS_TIME();
			s_retreatUntil[bot.guid] = OTSYS_TIME() + 600LL;
		}
		return;
	}

	const bool hasLOS = g_game().map.isSightClear(bot.currentPos, tpos, true);
	noteHoldBand(dist, hasLOS, band, getHitReach(bot, player), keepDist, oldMax);
	if (band.contains(dist) && hasLOS) {
		// In the safe band with LOS — occasionally strafe sideways, else hold and cast.
		pvpDanceStep(bot, player, tpos, dist);
		return;
	}

	// Too far / no LOS — approach back into the band.
	FindPathParams fpp;
	fpp.fullPathSearch = true;
	fpp.clearSight = true;
	fpp.allowDiagonal = true;
	fpp.keepDistance = true;
	fpp.maxSearchDist = PATH_MAX_DIST;
	fpp.minTargetDist = band.lo;
	fpp.maxTargetDist = band.hi;
	std::vector<Direction> dirList;
	bool found = g_game().map.getPathMatching(player, tpos, dirList, FrozenPathingConditionCall(tpos), fpp);
	if (!found && attackRange > band.hi) {
		// No tile in the band: a paladin may still cast from vocation range (see chaseTarget).
		if (dist <= attackRange && hasLOS) return;
		fpp.maxTargetDist = attackRange;
		dirList.clear();
		found = g_game().map.getPathMatching(player, tpos, dirList, FrozenPathingConditionCall(tpos), fpp);
	}
	if (found) {
		bool walkable;
		if (s_gangByGuid.count(bot.guid) > 0) {
			walkable = gangFirstSteps(bot.currentPos, dirList, 3); // #256
		} else {
			trimChasePath(dirList, 3);
			walkable = !hasFloorChangeTileInPath(bot.currentPos, dirList);
		}
		if (walkable) {
			botStartAutoWalk(bot, player, dirList);
			bot.lastCombatProgress = OTSYS_TIME();
		}
	} else {
		s_chase60sNoPath++;
		if (bot.state == BotAIState::PK_ATTACK) { // #166 telemetry
			noteBotBlocked(bot, "pk_approach", tpos, probeBotBlocker(bot, tpos, band.hi));
		}
	}
}

// Place a magic wall (rune 3180) to block a straight-line escape or pursuit.
//  - ENGAGING (fleeing=false): wall one tile BEYOND the opponent on the bot->opponent
//    line, so the opponent cannot run straight away.
//  - FLEEING (fleeing=true): if a gap already exists, wall the tile between bot and
//    chaser immediately; if the chaser is adjacent, record a pending wall on the bot's
//    current tile and place it next tick once the bot has stepped off it (can't place
//    a wall on your own SQM).
bool BotEngine::pvpTryPlaceWall(BotState& bot, const std::shared_ptr<Creature>& target, bool fleeing) {
	auto player = bot.getPlayer();
	if (!pvpCfg_.enableMagicWall || !player || !target) return false;
	// Rune requirements: level 32 + magic level 9 (any vocation). Gate up-front so a
	// doomed cast never burns the shared 2s attack-group cooldown.
	if (player->getLevel() < 32 || player->getMagicLevel() < 9) return false;

	int64_t now = OTSYS_TIME();
	auto cdIt = s_pvpWallCd.find(bot.guid);
	if (cdIt != s_pvpWallCd.end() && now < cdIt->second) return false;

	auto tpos = target->getPosition();
	if (tpos.z != bot.currentPos.z) return false;
	int32_t dist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(tpos.x)),
	                        std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(tpos.y)));

	// Probability gate (brief reroll delay so we don't roll every tick).
	if (uniform_random(1, 100) > pvpCfg_.wallChancePct) {
		s_pvpWallCd[bot.guid] = now + 1000;
		return false;
	}

	auto clampStep = [](int32_t v) -> int32_t { return v > 0 ? 1 : (v < 0 ? -1 : 0); };

	Position wallTile;
	if (!fleeing) {
		// Wall one tile beyond the opponent on the bot->opponent line.
		int32_t sx = clampStep(static_cast<int32_t>(tpos.x) - static_cast<int32_t>(bot.currentPos.x));
		int32_t sy = clampStep(static_cast<int32_t>(tpos.y) - static_cast<int32_t>(bot.currentPos.y));
		if (sx == 0 && sy == 0) return false;
		wallTile = Position(static_cast<uint16_t>(static_cast<int32_t>(tpos.x) + sx),
		                    static_cast<uint16_t>(static_cast<int32_t>(tpos.y) + sy), tpos.z);
	} else {
		// Direction from bot toward the chaser.
		int32_t sx = clampStep(static_cast<int32_t>(tpos.x) - static_cast<int32_t>(bot.currentPos.x));
		int32_t sy = clampStep(static_cast<int32_t>(tpos.y) - static_cast<int32_t>(bot.currentPos.y));
		if (sx == 0 && sy == 0) return false;
		if (dist <= 1) {
			// Chaser adjacent — can't wall our own tile; record it and place after we move.
			s_pvpPendingWall[bot.guid] = { bot.currentPos, now + 2000 };
			return false;
		}
		// Gap already exists — wall the tile one step toward the chaser (between us).
		wallTile = Position(static_cast<uint16_t>(static_cast<int32_t>(bot.currentPos.x) + sx),
		                    static_cast<uint16_t>(static_cast<int32_t>(bot.currentPos.y) + sy), bot.currentPos.z);
	}

	// Validity: in range, LOS, open walkable floor, not a field/stair/PZ, unoccupied.
	int32_t wdist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(wallTile.x)),
	                         std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(wallTile.y)));
	if (wdist > RUNE_RANGE) return false;
	if (!g_game().map.isSightClear(bot.currentPos, wallTile, true)) return false;
	auto wt = g_game().map.getTile(wallTile);
	if (!wt) return false;
	if (wt->hasFlag(TILESTATE_FLOORCHANGE) || wt->hasFlag(TILESTATE_PROTECTIONZONE)) return false;
	if (wt->getTopVisibleCreature(nullptr) != nullptr) return false; // occupied — placement would fail/waste
	if (!g_game().map.canWalkTo(player, wallTile)) return false;     // must be an open path tile to matter

	auto rune = findRuneInBackpack(player, 3180);
	if (!rune) return false;
	if (!executeRune(bot, rune, wallTile, nullptr)) return false;

	bot.lastPvpAttackTime = now; // placing IS a hostile action — keep bot-side pz-lock state honest
	s_pvpWallCd[bot.guid] = now + pvpCfg_.wallCooldownMs;
	castLog(bot, fmt::format("PVP_WALL: magic wall at ({},{},{}) mode={} (bot=({},{},{}) target=({},{},{}))",
		wallTile.x, wallTile.y, wallTile.z, fleeing ? "flee" : "engage",
		bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, tpos.x, tpos.y, tpos.z));
	return true;
}

// Execute a pending fleeing wall once the bot has physically vacated the tile.
bool BotEngine::pvpRunPendingWall(BotState& bot) {
	auto it = s_pvpPendingWall.find(bot.guid);
	if (it == s_pvpPendingWall.end()) return false;
	auto player = bot.getPlayer();
	int64_t now = OTSYS_TIME();
	Position wallTile = it->second.first;
	int64_t deadline = it->second.second;

	// Expired, engine gone, or wall behavior disabled — drop it.
	if (!player || !pvpCfg_.enableMagicWall || now > deadline) {
		s_pvpPendingWall.erase(it);
		return false;
	}
	// Still standing on the tile (move not yet resolved) — wait one more tick.
	if (bot.currentPos == wallTile) return false;
	// We've moved off it — consume the pending request regardless of outcome below.
	s_pvpPendingWall.erase(it);

	if (wallTile.z != bot.currentPos.z) return false;
	int32_t wdist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(wallTile.x)),
	                         std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(wallTile.y)));
	if (wdist > RUNE_RANGE) return false;
	if (!g_game().map.isSightClear(bot.currentPos, wallTile, true)) return false;
	auto wt = g_game().map.getTile(wallTile);
	if (!wt) return false;
	if (wt->hasFlag(TILESTATE_FLOORCHANGE) || wt->hasFlag(TILESTATE_PROTECTIONZONE)) return false;
	if (wt->getTopVisibleCreature(nullptr) != nullptr) return false;
	if (!g_game().map.canWalkTo(player, wallTile)) return false;

	auto rune = findRuneInBackpack(player, 3180);
	if (!rune) return false;
	if (!executeRune(bot, rune, wallTile, nullptr)) return false;

	bot.lastPvpAttackTime = now;
	s_pvpWallCd[bot.guid] = now + pvpCfg_.wallCooldownMs;
	castLog(bot, fmt::format("PVP_WALL: magic wall on vacated tile ({},{},{}) (bot now=({},{},{}))",
		wallTile.x, wallTile.y, wallTile.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z));
	return true;
}

// ============================================================================
// Gang-PK alpha-strike (Feature 1) — implementation
// ============================================================================

// Place a magic wall on a SPECIFIC tile (gang box). Standalone copy of pvpTryPlaceWall's validity
// checks for an explicit tile — pvpTryPlaceWall stays unchanged for the 1:1 path.
bool BotEngine::pvpPlaceWallAt(BotState& bot, const Position& tile) {
	auto player = bot.getPlayer();
	if (!pvpCfg_.enableMagicWall || !player) return false;
	if (player->getLevel() < 32 || player->getMagicLevel() < 9) return false;
	int64_t now = OTSYS_TIME();
	auto cdIt = s_pvpWallCd.find(bot.guid);
	if (cdIt != s_pvpWallCd.end() && now < cdIt->second) return false;
	if (tile.z != bot.currentPos.z) return false;
	int32_t wdist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(tile.x)),
	                         std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(tile.y)));
	if (wdist > RUNE_RANGE) return false;
	if (!g_game().map.isSightClear(bot.currentPos, tile, true)) return false;
	auto wt = g_game().map.getTile(tile);
	if (!wt) return false;
	if (wt->hasFlag(TILESTATE_FLOORCHANGE) || wt->hasFlag(TILESTATE_PROTECTIONZONE)) return false;
	if (wt->getTopVisibleCreature(nullptr) != nullptr) return false;
	if (!g_game().map.canWalkTo(player, tile)) return false;
	auto rune = findRuneInBackpack(player, 3180);
	if (!rune) return false;
	if (!executeRune(bot, rune, tile, nullptr)) return false;
	bot.lastPvpAttackTime = now;
	s_pvpWallCd[bot.guid] = now + pvpCfg_.wallCooldownMs;
	castLog(bot, fmt::format("GANG_WALL: magic wall at ({},{},{})", tile.x, tile.y, tile.z));
	return true;
}

// Initiator scan: a bot standing in a PZ tries to recruit nearby idle bots to jump an exposed
// victim just outside the PZ. Sets up a shared GangSession; members are driven by handleGangStaging.
void BotEngine::checkGangJump(BotState& bot) {
	if (inHumanLedParty(bot)) { // #91 follow-up: no self-initiated PvP in a human-led party
		const int64_t now = OTSYS_TIME();
		auto& last = s_pvpSkipLogMs[bot.guid];
		if (now - last >= 30000) {
			last = now;
			botlog::debug("[PVP_SKIP] reason=human_party bot='{}' site=gang_jump target='-' state={}", bot.name, botStateName(bot.state));
		}
		return;
	}
	if (!g_configManager().getBoolean(BOT_GANG_ENABLE)) return;
	if (bot.state != BotAIState::IDLE) return;
	// Debug-pinned bots take no self-initiated actions (#124): no raid scouting either.
	if (s_debugPinned.count(bot.guid) > 0) return;
	if (s_gangByGuid.count(bot.guid)) return;
	if (starterIslandPeace(bot, bot.currentPos, "gang_jump")) return;
	auto player = bot.getPlayer();
	if (!player) return;
	int64_t now = OTSYS_TIME();

	auto scIt = s_gangNextScan.find(bot.guid);
	if (scIt != s_gangNextScan.end() && now < scIt->second) return;
	s_gangNextScan[bot.guid] = now + g_configManager().getNumber(BOT_GANG_SCAN_COOLDOWN_MS);

	if (now == s_gangLastInitTickMs) return; // soft one-gang-per-tick guard

	if (bot.lastDeathTime > 0 && now - bot.lastDeathTime < 60000) return;
	if (player->isPzLocked()) return; // cooling down — don't start a new raid right after a fight

	// A raid SUMMONS its attackers to assemble near the victim, so the initiator no longer needs to
	// stand in a PZ or be adjacent to the victim — it just has to be an idle bot in the victim's
	// town that detects an exposed player/bot near a PZ edge. Cheap pre-gate: only proceed if an
	// observer/anchor (real player or cast-watched bot) is within town range of this initiator.
	const int32_t VICTIM_TOWN_RANGE = 150; // Chebyshev tiles — keeps a raid within the initiator's town
	refreshAnchorsIfStale(5000);
	if (currentAnchorPts_.empty()) return;
	if (minChebToAnchor(bot.currentPos) > VICTIM_TOWN_RANGE) return;

	// Skull cap (current) + kill-limit headroom (mirror checkRandomPK).
	uint32_t skulled = 0, active = 0;
	for (const auto& b : bots_) {
		if (!b.active || b.resident) continue;
		active++;
		auto p = b.getPlayer();
		if (p && p->getSkull() >= SKULL_WHITE) skulled++;
	}
	{
		double dayKills = 0, weekKills = 0, monthKills = 0;
		const bool expert = botcompat::expertPvpOn();
		auto killTime = time(nullptr);
		for (const auto& kill : player->unjustifiedKills) {
			auto diff = killTime - kill.time;
			const double share = expert ? kill.weight : 1.0;
			if (diff <= (expert ? 24 : 4) * 60 * 60) dayKills += share;
			if (diff <= 7 * 24 * 60 * 60) weekKills += share;
			if (diff <= 30 * 24 * 60 * 60) monthKills += share;
		}
		int32_t dayRed = g_configManager().getNumber(DAY_KILLS_TO_RED);
		int32_t weekRed = g_configManager().getNumber(WEEK_KILLS_TO_RED);
		int32_t monthRed = g_configManager().getNumber(MONTH_KILLS_TO_RED);
		bool oneFromRed = player->getSkull() < SKULL_RED &&
			(dayKills >= dayRed - 1 || weekKills >= weekRed - 1 || monthKills >= monthRed - 1);
		bool oneFromBlack = player->getSkull() < SKULL_BLACK &&
			(dayKills >= 2 * dayRed - 1 || weekKills >= 2 * weekRed - 1 || monthKills >= 2 * monthRed - 1);
		if (oneFromRed || oneFromBlack) return;
	}

	// Find a victim: an exposed player (or bot) standing just outside a PZ within this initiator's
	// town. Real players are scanned town-wide (few of them); bots via the local spectator cache.
	// No-PvP worlds: Canary's combat refuses player-vs-player damage, but a raid would still wall,
	// paralyze and chase the victim. Real players are never raid targets there, whatever
	// botGangTargetPlayers says.
	const bool targetPlayers = g_configManager().getBoolean(BOT_GANG_TARGET_PLAYERS)
		&& !botcompat::worldIsNoPvp();
	const int32_t victimBand = static_cast<int32_t>(g_configManager().getNumber(BOT_GANG_VICTIM_BAND));
	// #123: a trivially weak victim never draws a raid (baseline: 5 bots on a level-8 character).
	const int32_t minVictimLevel = static_cast<int32_t>(g_configManager().getNumber(BOT_GANG_MIN_VICTIM_LEVEL));
	auto victimEligible = [&](const std::shared_ptr<Creature>& c) -> bool {
		if (!c || c->getID() == player->getID()) return false;
		if (c->isRemoved() || c->getHealth() <= 0) return false;
		auto vp = c->getPlayer();
		if (!vp) return false;
		if (vp->getGroup() && vp->getGroup()->access) return false;
		if (guildPvpRefused(bot, vp, "gang_victim")) return false; // #79: the scout never raids a guild ally
		if (botresident::onStarterIsland(vp->getPosition())) return false;
		if (minVictimLevel > 0 && static_cast<int32_t>(vp->getLevel()) < minVictimLevel) return false;
		if (gangVictimAlreadyTargeted(c->getID())) return false; // one raid per victim at a time
		if (gangVictimOnCooldown(vp->getGUID())) return false;   // already jumped recently (cooldown)
		// Never raid a bot that belongs to somebody's PARTY. Observed live: a five-bot raid formed
		// on a druid that was following a real player, which yanked it out of PARTY state and
		// wrecked the player's party. The attacker-side filter has excluded party members since
		// 7d712c54f, but victim selection never had ANY party check — so a member could still be
		// the target. Covers human-led members (s_partyLeaderId), members mid-walk-in (s_rvMember),
		// and autonomous party-hunt members (s_botToPartyHunt).
		if (vp->isBotPlayer()) {
			const uint32_t vguid = vp->getGUID();
			if (s_partyLeaderId.count(vguid) > 0 || s_rvMember.count(vguid) > 0
			    || s_botToPartyHunt.count(vguid) > 0) {
				return false;
			}
			// Belt-and-braces on engine state, in case a map entry was cleared but the bot is
			// still following: PARTY is the authoritative "this bot belongs to someone" marker.
			if (auto vbIt = guidToIndex_.find(vguid); vbIt != guidToIndex_.end()) {
				const auto& vb = bots_[vbIt->second];
				if (vb.state == BotAIState::PARTY || vb.partyHuntId != 0) return false;
			}
		}
		auto vpos = c->getPosition();
		auto vt = g_game().map.getTile(vpos);
		if (!vt || vt->hasFlag(TILESTATE_PROTECTIONZONE)) return false; // must be OUTSIDE a PZ
		// Only raid victims who are IN A TOWN (within its footprint near the temple), never out in
		// the wilderness / hunting grounds. Bots are summoned to a hidden town PZ and walk in.
		auto vtown = g_game().map.towns.getTown(findNearestTown(vpos));
		if (!vtown) return false;
		int32_t dTemple = std::max(std::abs(static_cast<int32_t>(vpos.x) - static_cast<int32_t>(vtown->getTemplePosition().x)),
		                           std::abs(static_cast<int32_t>(vpos.y) - static_cast<int32_t>(vtown->getTemplePosition().y)));
		if (dTemple > 70) return false; // outside the town footprint
		return true;
	};

	std::shared_ptr<Creature> victim;
	bool victimIsBot = false;
	int32_t realInRange = 0;

	// 1) Real players, town-wide (the "raid on an exposed player" path). Pick the nearest eligible.
	if (targetPlayers) {
		int32_t oddsP = std::max(1, static_cast<int32_t>(g_configManager().getNumber(BOT_GANG_ODDS_VS_PLAYER)));
		std::shared_ptr<Player> best;
		int32_t bestD = 1 << 30;
		for (const auto& [id, pl] : g_game().getPlayers()) {
			if (!pl || pl->isBotPlayer()) continue;
			int32_t d = std::max(std::abs(static_cast<int32_t>(pl->getPosition().x) - static_cast<int32_t>(bot.currentPos.x)),
			                     std::abs(static_cast<int32_t>(pl->getPosition().y) - static_cast<int32_t>(bot.currentPos.y)));
			if (d > VICTIM_TOWN_RANGE) continue;
			realInRange++;
			if (!victimEligible(pl)) continue;
			if (d < bestD) { bestD = d; best = pl; }
		}
		if (best && uniform_random(1, oddsP) == 1) { victim = best; victimIsBot = false; }
	}
	// 2) Bot victim via the local spectator cache (fallback / when no real player is exposed).
	if (!victim) {
		refreshSpectatorCacheIfStale(bot);
		int32_t oddsB = std::max(1, static_cast<int32_t>(g_configManager().getNumber(BOT_GANG_ODDS_VS_BOT)));
		for (uint32_t pid : bot.cachedPlayerIds) {
			auto c = g_game().getCreatureByID(pid);
			if (!victimEligible(c) || !c->getPlayer()->isBotPlayer()) continue;
			if (uniform_random(1, oddsB) != 1) continue;
			victim = c;
			victimIsBot = true;
			break;
		}
	}
	if (!victim) return;
	(void)realInRange;
	// A bot victim still needs a real observer near it; a real-player victim is self-observed.
	if (victimIsBot && g_configManager().getBoolean(BOT_GANG_REQUIRE_OBSERVER)) {
		int32_t mc = minChebToAnchor(victim->getPosition());
		if (mc < 0 || mc > 12) return;
	}

	const bool victimSkulled = victim->getSkull() >= SKULL_WHITE;
	const int32_t victimLevel = victim->getPlayer()->getLevel();
	const Position V = victim->getPosition();

	// Gang size: at least minSize attackers, NO upper cap — we summon as many as needed (the gang
	// "raid" brings the required attacker bots in from the town to assemble near the victim).
	const int32_t minSize = std::max(2, static_cast<int32_t>(g_configManager().getNumber(BOT_GANG_MIN_SIZE)));

	// Gather candidate attackers: awake, non-combat bots in the initiator's town, ON THE SAME FLOOR
	// and within walking range of the victim (they WALK in — no teleport), nearest-to-victim first.
	struct GangCand { uint32_t guid; int32_t dist; };
	std::vector<GangCand> cands;
	const int32_t GANG_WALK_MAX = 35; // Chebyshev tiles a recruit may be from the victim (walkable in)
	// The initiator is just the scout — it joins only if it itself qualifies (same floor + in range).
	// Members are the nearest qualifying bots so every attacker can actually walk in.
	for (auto& b : bots_) {
		if (!b.active || b.hibernated) continue;
		if (b.partyHuntId != 0) continue;
		if (s_gangByGuid.count(b.guid)) continue;
		if (s_debugPinned.count(b.guid)) continue; // never conscript a debug-pinned bot (#124)
		if (b.townId != bot.townId) continue; // same town as the initiator
		if (b.currentPos.z != V.z) continue;  // same floor (walk-in, no cross-z pathing)
		if (b.state == BotAIState::COMBAT || b.state == BotAIState::PK_ATTACK
		    || b.state == BotAIState::FLEEING || b.state == BotAIState::PARTY) continue;
		// BOT_PARTY_INVITE_RENDEZVOUS: never conscript a bot that belongs to a human-led party.
		// The state check above catches ARRIVED members (PARTY), but one still WALKING_IN is
		// state-IDLE with partyHuntId==0 and would otherwise be seatable — and gang staging
		// preempts earlier in doIdle than assembly staging does, so gang would win the race and
		// burst the member into PK_ATTACK on its way to its leader.
		if (s_rvMember.count(b.guid) > 0 || s_partyLeaderId.count(b.guid) > 0) continue;
		auto bp = b.getPlayer();
		if (!bp || bp->isPzLocked()) continue;
		if (bp->getID() == victim->getID()) continue; // never recruit the victim
		if (guildPvpRefused(b, victim->getPlayer(), "gang_recruit")) continue; // #79: nor an ally of it
		int32_t d = std::max(std::abs(static_cast<int32_t>(b.currentPos.x) - static_cast<int32_t>(V.x)),
		                     std::abs(static_cast<int32_t>(b.currentPos.y) - static_cast<int32_t>(V.y)));
		if (d > GANG_WALK_MAX) continue; // too far to walk in within the assembly window
		cands.push_back({ b.guid, d });
	}
	std::sort(cands.begin(), cands.end(), [](const GangCand& a, const GangCand& b) { return a.dist < b.dist; });
	std::vector<uint32_t> memberGuids;
	for (auto& c : cands) {
		if (static_cast<int32_t>(memberGuids.size()) >= minSize) break;
		memberGuids.push_back(c.guid);
	}
	if (static_cast<int32_t>(memberGuids.size()) < minSize) return; // not enough attackers in range

	// #123: no raid when the victim is no threat. If the strongest chosen attacker already
	// outlevels the victim by botGangMaxLevelRatio, any one of them could settle it alone (the
	// Combat Decision spec calls 2x "outleveling"), so a coordinated 5-bot burst is not a fight.
	// Checked as soon as the members are known -- before the seat search -- and a declined victim
	// goes on a short cooldown, so later scans neither redo this work nor re-roll for it.
	if (const int32_t maxRatio = static_cast<int32_t>(g_configManager().getNumber(BOT_GANG_MAX_LEVEL_RATIO));
	    maxRatio > 0 && victimLevel > 0) {
		int32_t strongest = 0;
		for (uint32_t mg : memberGuids) {
			if (auto mit = guidToIndex_.find(mg); mit != guidToIndex_.end()) {
				const auto& mb = bots_[mit->second];
				auto mp = mb.getPlayer();
				strongest = std::max(strongest, mp ? static_cast<int32_t>(mp->getLevel()) : static_cast<int32_t>(mb.cachedLevel));
			}
		}
		if (strongest >= victimLevel * maxRatio) {
			constexpr int64_t GANG_DECLINE_COOLDOWN_MS = 5 * 60 * 1000;
			auto& cd = s_gangVictimCooldown[victim->getPlayer()->getGUID()];
			cd = std::max(cd, now + GANG_DECLINE_COOLDOWN_MS); // never shortens a real raid cooldown
			botlog::debug("[GANG] declined RAID victim='{}' lv{} reason=outleveled strongest=lv{} ratio>={} "
				"size={} (victim skipped for {}s)",
				victim->getName(), victimLevel, strongest, maxRatio, memberGuids.size(),
				GANG_DECLINE_COOLDOWN_MS / 1000);
			return;
		}
	}

	const int32_t plannedUnjust = victimSkulled ? 0 : static_cast<int32_t>(memberGuids.size());
	if (active > 0 && static_cast<int32_t>(skulled + s_gangPlannedUnjustified + plannedUnjust) * 100 > static_cast<int32_t>(active) * 5) {
		return; // would exceed the 5% skull cap
	}

	// Seat members. Collect every usable ATTACK tile near the victim (non-PZ, walkable, LOS to the
	// victim), closest first, and pair each with a distinct nearby PZ STAGE tile (members teleport
	// to the stage, then step/walk out to the attack tile on the burst). This yields many seats so
	// a 5+ raid forms even when the victim's nearest PZ edge is short.
	auto tileUsable = [&](const Position& p) -> bool {
		if (p == V) return false; // never the victim's own sqm
		auto t = g_game().map.getTile(p);
		if (!t) return false;
		if (t->hasFlag(TILESTATE_PROTECTIONZONE) || t->hasFlag(TILESTATE_FLOORCHANGE)) return false;
		if (t->hasFlag(TILESTATE_BLOCKSOLID) || t->hasFlag(TILESTATE_BLOCKPATH)) return false;
		if (t->getCreatureCount() > 0) return false;                 // occupied (no stacking)
		if (s_gangClaimedTiles.count(gangPackPos(p))) return false;  // claimed by another raid
		if (!g_game().map.isSightClear(p, V, true)) return false;
		return true;
	};
	std::vector<std::pair<Position, int32_t>> attackList; // (tile, distToVictim)
	const int32_t AR = victimBand + 5;
	for (int32_t dx = -AR; dx <= AR; dx++) {
		for (int32_t dy = -AR; dy <= AR; dy++) {
			if (dx == 0 && dy == 0) continue;
			Position ap(static_cast<uint16_t>(static_cast<int32_t>(V.x) + dx), static_cast<uint16_t>(static_cast<int32_t>(V.y) + dy), V.z);
			if (!tileUsable(ap)) continue;
			attackList.push_back({ ap, std::max(std::abs(dx), std::abs(dy)) });
		}
	}
	std::sort(attackList.begin(), attackList.end(), [](const auto& a, const auto& b) { return a.second < b.second; });

	// Seat members on distinct attack tiles near the victim. They WALK to these from wherever they
	// currently are (no teleport) and the barrier holds until all are in range, so they strike at
	// once. Distinct tiles + the global claim below keep two bots off the same sqm.
	std::vector<GangMember> seated;
	size_t ai = 0;
	for (uint32_t guid : memberGuids) {
		if (ai >= attackList.size()) break;
		int32_t lvl = 0;
		for (auto& b : bots_) {
			if (b.guid != guid) continue;
			auto bp = b.getPlayer();
			lvl = bp ? bp->getLevel() : static_cast<int32_t>(b.cachedLevel);
			break;
		}
		bool surrounder = (victimLevel <= 0) || (lvl > victimLevel / 2);
		GangMember m;
		m.guid = guid;
		m.attackPos = attackList[ai++].first; // walks here from its current spot, attacks from here
		m.surrounder = surrounder;
		m.unjustified = !victimSkulled;
		seated.push_back(m);
	}
	if (static_cast<int32_t>(seated.size()) < minSize) return; // not enough seats — abort, no commit

	// Commit the session.
	GangSession sess;
	sess.id = s_gangSessionSeq++;
	sess.targetId = victim->getID();
	sess.members = seated;
	// Assembly window: members WALK in from nearby (≤35 sqm), so a short window is enough before
	// forcing the strike / giving up on stragglers.
	sess.burstDeadline = now + std::max<int64_t>(15000, g_configManager().getNumber(BOT_GANG_STAGE_WINDOW_MS));
	sess.engaged = false;
	sess.noAoe = true;
	sess.openMode = static_cast<uint8_t>(uniform_random(0, 1)); // 50/50 nuke-first vs engage-then-trap
	sess.nukeHoldUntil = 0;
	// Remember the raid party as recent allies (mutually) so they never turn on each other after the
	// kill, even once the session is gone and they're still white-skulled.
	const int64_t allyExpiry = now + GANG_ALLY_TTL_MS;
	for (auto& a : sess.members) {
		for (auto& b : sess.members) {
			if (a.guid != b.guid) s_gangRecentAllies[a.guid][b.guid] = allyExpiry;
		}
	}
	// Per-victim cooldown: this victim can't be jumped again until it expires (configurable).
	s_gangVictimCooldown[victim->getPlayer()->getGUID()] =
		now + g_configManager().getNumber(BOT_GANG_VICTIM_COOLDOWN_SEC) * 1000LL;
	for (auto& m : sess.members) {
		s_gangByGuid[m.guid] = sess.id;
		s_gangNoAoe.insert(m.guid);
		if (m.unjustified) s_gangPlannedUnjustified++;
		// Reserve this member's attack tile globally so no other raid seats a bot on the same sqm.
		s_gangClaimedTiles[gangPackPos(m.attackPos)] = m.guid;
		for (auto& b : bots_) {
			if (b.guid != m.guid) continue;
			// Release any hunt/travel reservation so joining the raid doesn't strand a hunt lock.
			if (b.huntScriptId > 0) {
				activeHunts_.erase(b.huntScriptId);
				for (auto& s : huntScripts_) if (s.id == b.huntScriptId && !s.spawnGroup.empty()) { activeSpawnGroups_.erase(s.spawnGroup); break; }
				b.huntScriptId = 0;
			}
			b.pendingNavDest.clear();
			b.hasWalkTarget = false;
			b.currentPOI = nullptr;
			b.followingCityRoute = false;
			b.travelDestTownId = 0;
			b.travelPhase.clear();
			b.state = BotAIState::IDLE;
			b.dwellUntil = 0;
			// No teleport: handleGangStaging walks the member from its CURRENT position to its attack
			// tile, then the barrier fires the synchronized strike once all are in range.
			break;
		}
	}
	const uint8_t logMode = sess.openMode;
	// Diagnostic: a raid must never contain a party-bound bot on EITHER side. Live, four members of
	// a human-led party were seated as attackers against the fifth even though two independent
	// filters (state==PARTY and s_partyLeaderId) should have excluded them — cause not yet
	// established, so make it impossible to miss next time rather than assuming it is fixed.
	{
		std::string partyBound;
		for (uint32_t g : memberGuids) {
			if (s_partyLeaderId.count(g) > 0 || s_rvMember.count(g) > 0 || s_botToPartyHunt.count(g) > 0) {
				if (!partyBound.empty()) partyBound += ",";
				partyBound += std::to_string(g);
			}
		}
		if (!partyBound.empty()) {
			botlog::error("[GANG] BUG: raid seated PARTY-BOUND attackers guids=[{}] victim='{}' "
				"— the candidate filter was bypassed", partyBound, victim->getName());
		}
	}
	s_gangSessions[sess.id] = std::move(sess);
	s_gangLastInitTickMs = now;
	botlog::debug("[GANG] formed RAID size={} victim='{}' ({}) mode={} town={} (skulled={}) — attackers walk in",
		seated.size(), victim->getName(), victimIsBot ? "bot" : "player", logMode, bot.townId, victimSkulled);
}

// #166 test hook: `gangtest <victim>;<attacker>;<attacker>...` forms a raid on demand so a magic-wall
// corner can be reproduced (an organic raid needs an exposed victim, an observer and a 1-in-N roll,
// a handful per day server-wide). It commits EXACTLY what checkGangJump commits -- same session
// fields, same per-member teardown -- with the candidate/odds/skull gates skipped, and it never
// teleports: the attackers walk in from wherever they stand. Debug-pinned bots are accepted (the
// operator named them).
std::string BotEngine::gangForceRaid(const std::string& args) {
	std::vector<std::string> names;
	size_t st = 0;
	while (st <= args.size()) {
		size_t e = args.find_first_of(";|", st); // '|' for the harness, whose steps format splits on ';'
		if (e == std::string::npos) e = args.size();
		std::string n = args.substr(st, e - st);
		while (!n.empty() && n.front() == ' ') n.erase(n.begin());
		while (!n.empty() && n.back() == ' ') n.pop_back();
		if (!n.empty()) names.push_back(n);
		st = e + 1;
	}
	if (names.size() < 2) return "usage: gangtest <victim>|<attacker>[|<attacker>...]  (';' also separates)";
	auto victim = g_game().getPlayerByName(names[0]);
	if (!victim) return fmt::format("gangtest: victim '{}' not online", names[0]);
	if (gangVictimAlreadyTargeted(victim->getID())) return "gangtest: victim already has a raid";
	const int64_t now = OTSYS_TIME();
	GangSession sess;
	sess.id = s_gangSessionSeq++;
	sess.targetId = victim->getID();
	std::string seatedNames;
	for (size_t i = 1; i < names.size(); ++i) {
		BotState* mb = nullptr;
		for (auto& b : bots_) {
			if (strcasecmp(b.name.c_str(), names[i].c_str()) == 0) { mb = &b; break; }
		}
		if (!mb || !mb->active || mb->hibernated || !mb->getPlayer()) return fmt::format("gangtest: '{}' is not an awake bot", names[i]);
		if (s_gangByGuid.count(mb->guid)) return fmt::format("gangtest: '{}' is already in a raid", names[i]);
		if (mb->getPlayer()->getID() == victim->getID()) return "gangtest: the victim cannot attack itself";
		GangMember m;
		m.guid = mb->guid;
		m.attackPos = victim->getPosition();
		m.surrounder = true;
		m.unjustified = victim->getSkull() < SKULL_WHITE;
		sess.members.push_back(m);
		if (!seatedNames.empty()) seatedNames += ",";
		seatedNames += mb->name;
	}
	sess.burstDeadline = now + std::max<int64_t>(15000, g_configManager().getNumber(BOT_GANG_STAGE_WINDOW_MS));
	sess.engaged = false;
	sess.noAoe = true;
	sess.openMode = static_cast<uint8_t>(uniform_random(0, 1));
	const int64_t allyExpiry = now + GANG_ALLY_TTL_MS;
	for (auto& a : sess.members) {
		for (auto& b : sess.members) {
			if (a.guid != b.guid) s_gangRecentAllies[a.guid][b.guid] = allyExpiry;
		}
	}
	for (auto& m : sess.members) {
		s_gangByGuid[m.guid] = sess.id;
		s_gangNoAoe.insert(m.guid);
		if (m.unjustified) s_gangPlannedUnjustified++;
		BotState& b = bots_[guidToIndex_[m.guid]];
		if (b.huntScriptId > 0) {
			activeHunts_.erase(b.huntScriptId);
			for (auto& sc : huntScripts_) if (sc.id == b.huntScriptId && !sc.spawnGroup.empty()) { activeSpawnGroups_.erase(sc.spawnGroup); break; }
			b.huntScriptId = 0;
		}
		b.pendingNavDest.clear();
		b.hasWalkTarget = false;
		b.currentPOI = nullptr;
		b.followingCityRoute = false;
		b.travelDestTownId = 0;
		b.travelPhase.clear();
		b.state = BotAIState::IDLE;
		b.dwellUntil = 0;
	}
	const size_t n = sess.members.size();
	const uint8_t mode = sess.openMode;
	s_gangSessions[sess.id] = std::move(sess);
	botlog::debug("[GANG] formed RAID size={} victim='{}' (forced gangtest) mode={} members=[{}] — attackers walk in",
		n, victim->getName(), mode, seatedNames);
	return fmt::format("gangtest: raid size={} on '{}' members={}", n, victim->getName(), seatedNames);
}

// Stage->barrier->burst for one gang member. Returns true if it consumed the tick.
bool BotEngine::handleGangStaging(BotState& bot) {
	auto sgIt = s_gangByGuid.find(bot.guid);
	if (sgIt == s_gangByGuid.end()) return false;
	auto seIt = s_gangSessions.find(sgIt->second);
	if (seIt == s_gangSessions.end()) { leaveGang(bot.guid); return false; }
	auto player = bot.getPlayer();
	if (!player) { leaveGang(bot.guid); return false; }
	GangSession& sess = seIt->second;
	int64_t now = OTSYS_TIME();

	GangMember* me = nullptr;
	for (auto& m : sess.members) if (m.guid == bot.guid) { me = &m; break; }
	if (!me) { leaveGang(bot.guid); return false; }

	// Validate the victim is still alive, online, and not ducked into a PZ. Hard assembly lifetime:
	// if nobody has struck by the deadline + grace, give up (frees the victim for a future raid).
	auto victim = g_game().getCreatureByID(sess.targetId);
	bool ok = victim && !victim->isRemoved() && victim->getHealth() > 0;
	if (ok) {
		auto vt = g_game().map.getTile(victim->getPosition());
		if (!vt || vt->hasFlag(TILESTATE_PROTECTIONZONE)) ok = false; // victim ducked into a PZ
	}
	if (!ok || player->isPzLocked() || bot.state != BotAIState::IDLE || now > sess.burstDeadline + 12000) {
		// #256: every way out of the assembly names its reason.
		const char* why = !victim ? "target_gone" : !ok ? (victim->getHealth() <= 0 || victim->isRemoved() ? "target_gone" : "victim_pz")
			: player->isPzLocked() ? "pz_locked" : bot.state != BotAIState::IDLE ? "state"
			: botTileInPz(player->getPosition()) ? "pz" : "stage_timeout";
		botlog::debug("[GANG] member-exit guid={} name='{}' reason={} stage=assembly pos=({},{},{})", bot.guid, bot.name, why,
			bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		leaveGang(bot.guid, nullptr);
		return false;
	}

	// Walk in from the member's CURRENT position toward the victim. "Ready" = standing OUTSIDE a PZ,
	// in range + LOS of the victim (able to open). The non-PZ requirement is critical: a bot cannot
	// legally attack from within a protection zone (Canary blocks it), so a member must fully step
	// out of the depot/temple PZ before it bursts — exactly like normal 1:1 PvP engagement. (Once it
	// lands its first hit it becomes pz-locked and can no longer re-enter a PZ.) The barrier holds
	// until ALL members are ready (or the deadline) so the whole raid strikes at once.
	const Position vpos = victim->getPosition();
	Position cur = player->getPosition();
	int32_t dToVic = std::max(std::abs(static_cast<int32_t>(cur.x) - static_cast<int32_t>(vpos.x)),
	                          std::abs(static_cast<int32_t>(cur.y) - static_cast<int32_t>(vpos.y)));
	auto curTile = g_game().map.getTile(cur);
	bool curInPz = curTile && curTile->hasFlag(TILESTATE_PROTECTIONZONE);
	bool canHit = !curInPz && (cur.z == vpos.z) && dToVic <= RUNE_RANGE && g_game().map.isSightClear(cur, vpos, true);

	// #256: one approach step. gangApproach only ever ends on a tile outside a PZ; a member that is in a
	// PZ and finds no way out of it for GANG_PZ_LEAVE_MS leaves the raid instead of standing there.
	bool leftForPz = false;
	auto approach = [&]() {
		const bool idle = player->listWalkDir.empty();
		const bool walking = !idle || gangApproach(bot, player, vpos, "gang_stage");
		if (!curInPz || walking) {
			s_gangPzSince.erase(bot.guid);
			return;
		}
		auto& since = s_gangPzSince[bot.guid];
		if (since == 0) since = now;
		if (auto& next = s_gangPzLogNext[bot.guid]; now >= next) {
			next = now + 3000;
			botlog::debug("[GANG_PZ] guid={} name='{}' stage=assembly inPzMs={} noway pos=({},{},{}) vpos=({},{},{})", bot.guid,
				bot.name, now - since, cur.x, cur.y, cur.z, vpos.x, vpos.y, vpos.z);
		}
		if (now - since > GANG_PZ_LEAVE_MS) {
			castLog(bot, "GANG PK: no way out of the protection zone -- dropping out");
			botlog::debug("[GANG] member-exit guid={} name='{}' reason=pz stage=assembly inPzMs={} pos=({},{},{})", bot.guid,
				bot.name, now - since, cur.x, cur.y, cur.z);
			leaveGang(bot.guid, nullptr);
			leftForPz = true;
		}
	};
	// In range already: do not let the walk in flight carry the member on into a PZ.
	if (canHit && !player->listWalkDir.empty()) {
		Position p = cur;
		for (auto it = player->listWalkDir.rbegin(); it != player->listWalkDir.rend(); ++it) {
			p = getNextPosition(*it, p);
			if (botTileInPz(p)) {
				player->listWalkDir.clear();
				player->stopEventWalk();
				break;
			}
		}
	}

	if (!sess.engaged) {
		me->ready = canHit;
		// Chase the victim's CURRENT position (not a stale attack tile) so a moving victim is hunted
		// down. canHit stops the approach once in range + LOS on a non-PZ tile.
		if (!canHit) {
			approach();
			if (leftForPz) return false;
		}
		bool allReady = true;
		for (auto& m : sess.members) if (!m.ready) { allReady = false; break; }
		if (allReady || now >= sess.burstDeadline) {
			sess.engaged = true;
			if (sess.openMode == 1) sess.nukeHoldUntil = now + 1500;
		} else {
			return true; // still assembling (walking in toward the victim)
		}
	}

	// Engaged: strike when in range+LOS; otherwise keep closing on the victim (bounded by the grace).
	if (!canHit) {
		approach();
		return !leftForPz;
	}

	s_gangPzSince.erase(bot.guid);
	bot.currentPos = cur;
	if (starterIslandPeace(bot, victim->getPosition(), "gang_burst") || !botcompat::preparePvp(player, victim, botpvp::Intent::Raid)) {
		leaveGang(bot.guid);
		return false;
	}
	if (!botcompat::expertPvpOn()) player->setSecureMode(false);
	bot.state = BotAIState::PK_ATTACK;
	bot.pkTarget = sess.targetId;
	bot.combatStartTime = now;
	bot.lastCombatProgress = now;
	bot.combatHpCheckTime = now;
	bot.combatHpBaseline = 0;
	bot.combatStalemateCount = 0;
	bot.hasWalkTarget = false;
	bot.currentPOI = nullptr;
	bot.pvpManaSpent = 0;
	bot.preCombatPos = bot.currentPos;
	bot.hasPCPos = true;
	bot.lastAttackTime = 0;            // pass the 2s castSpell gate for the opening nuke
	bot.lastPvpAttackTime = now;
	player->setAttackedCreature(victim); // weapon auto-attack engage (only ever the victim)
	s_returnPos.erase(bot.guid);
	s_returnStartTime.erase(bot.guid);

	if (sess.openMode == 0) {
		castSpell(bot, victim);
		botlog::debug("[GANG] BURST guid={} mode=0 nuke-first on '{}'", bot.guid, victim->getName());
	} else {
		botlog::debug("[GANG] BURST guid={} mode=1 engage-then-trap on '{}'", bot.guid, victim->getName());
	}
	// Keep the session ALIVE — maintainGangBox + paralyze run from doPKAttack for its duration.
	return true;
}

// Surround + escape-tile magic-wall maintenance, called from doPKAttack for gang members only.
namespace {
	// The bearing the real spell reports (data/scripts/spells/support/find_person.lua), turned into
	// a unit step. dx/dy = target - caster. Under 5 sqm the spell says "next to you" with no
	// direction, so the sign of the offset is the best a player could do.
	void exivaBearing(int32_t dx, int32_t dy, int8_t& ox, int8_t& oy) {
		auto sgn = [](int32_t v) -> int8_t { return v > 0 ? 1 : (v < 0 ? -1 : 0); };
		ox = 0;
		oy = 0;
		if (std::max(std::abs(dx), std::abs(dy)) < 5) {
			ox = sgn(dx);
			oy = sgn(dy);
			return;
		}
		const double t = dx != 0 ? static_cast<double>(dy) / static_cast<double>(dx) : 10.0;
		if (std::abs(t) < 0.4142) {
			ox = sgn(dx);
		} else if (std::abs(t) < 2.4142) {
			ox = sgn(dx);
			oy = sgn(dy);
		} else {
			oy = sgn(dy);
		}
	}

	const char* exivaBand(int32_t dist) {
		return dist < 5 ? "beside" : dist < 101 ? "close" : dist < 275 ? "far" : "very_far";
	}

	int32_t hpPctOf(const std::shared_ptr<Creature>& c) {
		return (c && c->getMaxHealth() > 0) ? c->getHealth() * 100 / c->getMaxHealth() : 100;
	}

	bool onBotScreen(const Position& me, const Position& p) {
		return p.z == me.z && std::abs(static_cast<int32_t>(p.x) - static_cast<int32_t>(me.x)) <= 8
			&& std::abs(static_cast<int32_t>(p.y) - static_cast<int32_t>(me.y)) <= 6;
	}

	bool onPzTile(const Position& p) {
		auto t = g_game().map.getTile(p);
		return t && t->hasFlag(TILESTATE_PROTECTIONZONE);
	}

	// Open escape tiles around the victim: walkable, unoccupied, not PZ, not a floor change.
	int32_t gangEscapeOpen(const std::shared_ptr<Player>& walker, const Position& V) {
		static const int32_t dxA[] = { 0, 1, 0, -1, 1, 1, -1, -1 };
		static const int32_t dyA[] = { -1, 0, 1, 0, -1, 1, 1, -1 };
		int32_t open = 0;
		for (int d = 0; d < 8; d++) {
			Position W(static_cast<uint16_t>(V.x + dxA[d]), static_cast<uint16_t>(V.y + dyA[d]), V.z);
			auto t = g_game().map.getTile(W);
			if (!t) continue;
			if (t->hasFlag(TILESTATE_PROTECTIONZONE) || t->hasFlag(TILESTATE_FLOORCHANGE)) continue;
			if (t->getTopVisibleCreature(nullptr) != nullptr) continue;
			if (!g_game().map.canWalkTo(walker, W)) continue;
			open++;
		}
		return open;
	}
}

void BotEngine::maintainGangBox(BotState& bot) {
	auto sgIt = s_gangByGuid.find(bot.guid);
	if (sgIt == s_gangByGuid.end()) return;
	auto seIt = s_gangSessions.find(sgIt->second);
	if (seIt == s_gangSessions.end()) { leaveGang(bot.guid); return; }
	GangSession& sess = seIt->second;
	auto player = bot.getPlayer();
	if (!player) return;
	// #28: the box closes on the elected FOCUS, which starts as the raid victim.
	auto victim = g_game().getCreatureByID(sess.focusId != 0 ? sess.focusId : sess.targetId);
	if (!victim || victim->isRemoved() || victim->getHealth() <= 0) return;
	const Position V = victim->getPosition();
	if (V.z != bot.currentPos.z) return;
	int64_t now = OTSYS_TIME();

	// #28 TRAP_TARGET: the target is nearly boxed in (<= 3 open escape tiles) or hurt (<= 60 % HP).
	// Members then wall the escape tiles nearest-first on a 1.5 s per-bot cooldown instead of the
	// ordinary per-roll chance, and druids paralyze (gangParalyzeIfFleeing).
	const int32_t escapeOpen = gangEscapeOpen(player, V);
	const bool trap = escapeOpen <= 3 || hpPctOf(victim) <= 60;
	if (trap && !sess.trapLogged) {
		sess.trapLogged = true;
		botlog::debug("[GANG] trap session={} target='{}' open={} hp={}%", sess.id, victim->getName(),
			escapeOpen, hpPctOf(victim));
	}

	// Reap expired wall claims (frees tiles of dead/stuck claimants).
	for (auto it = sess.wallClaims.begin(); it != sess.wallClaims.end();) {
		it = (now > it->second.expiry) ? sess.wallClaims.erase(it) : std::next(it);
	}

	GangMember* me = nullptr;
	for (auto& m : sess.members) if (m.guid == bot.guid) { me = &m; break; }
	if (!me) return;
	// Keep the box body engaged — but never auto-attack from inside a PZ or against a victim in one.
	if (me->surrounder) {
		auto selfTile = g_game().map.getTile(bot.currentPos);
		auto vTile = g_game().map.getTile(V);
		bool pzBlocked = (selfTile && selfTile->hasFlag(TILESTATE_PROTECTIONZONE))
			|| (vTile && vTile->hasFlag(TILESTATE_PROTECTIONZONE));
		if (pzBlocked) { if (player->getAttackedCreature()) player->setAttackedCreature(nullptr); }
		else player->setAttackedCreature(victim);
	}

	// Wall-capable check + per-bot box-roll throttle (so we don't roll every 100ms tick).
	if (player->getLevel() < 32 || player->getMagicLevel() < 9) return;
	auto wcd = s_pvpWallCd.find(bot.guid);
	if (wcd != s_pvpWallCd.end() && now < wcd->second) return;
	auto brIt = s_gangBoxRollNext.find(bot.guid);
	if (brIt != s_gangBoxRollNext.end() && now < brIt->second) return;

	auto clampStep = [](int32_t v) -> int32_t { return v > 0 ? 1 : (v < 0 ? -1 : 0); };
	// Tiles to NEVER wall: the tile adjacent to the victim on each ranged member's line of fire
	// (a magic wall there blocks BLOCKPROJECTILE and would blind that attacker).
	auto isProtected = [&](const Position& W) -> bool {
		for (auto& m : sess.members) {
			if (m.surrounder) continue;
			Position R;
			bool found = false;
			for (auto& b : bots_) if (b.guid == m.guid) { R = b.currentPos; found = true; break; }
			if (!found) continue;
			int32_t dR = std::max(std::abs(static_cast<int32_t>(R.x) - static_cast<int32_t>(V.x)),
			                      std::abs(static_cast<int32_t>(R.y) - static_cast<int32_t>(V.y)));
			if (dR <= 1) continue;
			Position blockTile(static_cast<uint16_t>(V.x + clampStep(static_cast<int32_t>(R.x) - static_cast<int32_t>(V.x))),
			                   static_cast<uint16_t>(V.y + clampStep(static_cast<int32_t>(R.y) - static_cast<int32_t>(V.y))), V.z);
			if (W == blockTile) return true;
		}
		return false;
	};

	static const int32_t dxA[] = { 0, 1, 0, -1, 1, 1, -1, -1 };
	static const int32_t dyA[] = { -1, 0, 1, 0, -1, 1, 1, -1 };
	std::vector<Position> openTiles;
	for (int d = 0; d < 8; d++) {
		Position W(static_cast<uint16_t>(V.x + dxA[d]), static_cast<uint16_t>(V.y + dyA[d]), V.z);
		auto t = g_game().map.getTile(W);
		if (!t) continue;
		if (t->hasFlag(TILESTATE_PROTECTIONZONE) || t->hasFlag(TILESTATE_FLOORCHANGE)) continue;
		if (t->getTopVisibleCreature(nullptr) != nullptr) continue; // body already blocks it
		if (!g_game().map.canWalkTo(player, W)) continue;            // not open (already a wall, etc.)
		if (isProtected(W)) continue;
		int32_t wd = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(W.x)),
		                      std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(W.y)));
		if (wd > RUNE_RANGE) continue;
		if (!g_game().map.isSightClear(bot.currentPos, W, true)) continue;
		uint64_t key = gangPackPos(W);
		auto ci = sess.wallClaims.find(key);
		if (ci != sess.wallClaims.end() && ci->second.guid != bot.guid && now < ci->second.expiry) continue;
		openTiles.push_back(W);
	}
	if (openTiles.empty()) return;

	if (trap) {
		const Position me = bot.currentPos;
		auto cheb = [&](const Position& p) {
			return std::max(std::abs(static_cast<int32_t>(p.x) - static_cast<int32_t>(me.x)),
			                std::abs(static_cast<int32_t>(p.y) - static_cast<int32_t>(me.y)));
		};
		std::sort(openTiles.begin(), openTiles.end(),
			[&](const Position& a, const Position& b) { return cheb(a) < cheb(b); });
		const Position W = openTiles.front();
		sess.wallClaims[gangPackPos(W)] = { bot.guid, now + 2000 };
		if (pvpPlaceWallAt(bot, W)) {
			s_pvpWallCd[bot.guid] = now + GANG_TRAP_WALL_CD_MS;
			botlog::debug("[GANG] trap-wall session={} guid={} tile=({},{},{}) open={}", sess.id, bot.guid,
				W.x, W.y, W.z, escapeOpen);
		}
		s_gangBoxRollNext[bot.guid] = now + 300;
		return;
	}

	int32_t wallPct = static_cast<int32_t>(g_configManager().getNumber(BOT_GANG_WALL_CHANCE_PCT));
	if (uniform_random(1, 100) > wallPct) {
		s_gangBoxRollNext[bot.guid] = now + 1000; // throttle only — DO NOT burn the wall cooldown
		return;
	}
	Position W = openTiles[uniform_random(0, static_cast<int32_t>(openTiles.size()) - 1)];
	sess.wallClaims[gangPackPos(W)] = { bot.guid, now + 2000 };
	pvpPlaceWallAt(bot, W);
	s_gangBoxRollNext[bot.guid] = now + 500;
}

// ED-only paralyze rune on a fleeing victim, called from doPKAttack for gang members only.
void BotEngine::gangParalyzeIfFleeing(BotState& bot) {
	auto sgIt = s_gangByGuid.find(bot.guid);
	if (sgIt == s_gangByGuid.end()) return;
	if (getBaseVocation(bot.vocationId) != 2) return; // druid / elder druid only
	auto seIt = s_gangSessions.find(sgIt->second);
	if (seIt == s_gangSessions.end()) return;
	auto player = bot.getPlayer();
	if (!player) return;
	const GangSession& gs = seIt->second;
	auto victim = g_game().getCreatureByID(gs.focusId != 0 ? gs.focusId : gs.targetId);
	if (!victim || victim->isRemoved() || victim->getHealth() <= 0) return;
	const Position V = victim->getPosition();
	if (V.z != bot.currentPos.z) return;

	// Paralyze when the victim is MOVING (walking/kiting/circling), not only fleeing straight away:
	// fire if the victim's position changed since this bot's last check. #28 TRAP_TARGET (the same
	// trigger as maintainGangBox) paralyzes a trapped, not-yet-paralyzed target whether it moves or not.
	// #363: the baseline is per bot AND per victim. Keyed on the bot alone, a focus/target switch (or a
	// new raid's victim) compared two different creatures' tiles and read a still victim as moving.
	static std::unordered_map<uint32_t, uint32_t> s_gangVictimLastId; // guid -> victim the baseline is of
	auto& lastPos = s_gangVictimLastPos[bot.guid];
	auto& lastId = s_gangVictimLastId[bot.guid];
	const bool moving = lastId == victim->getID() && lastPos.x != 0 && !(lastPos == V);
	lastPos = V;
	lastId = victim->getID();
	const int32_t escapeOpen = gangEscapeOpen(player, V);
	const int32_t victimHpPct = hpPctOf(victim);
	const bool trap = (escapeOpen <= 3 || victimHpPct <= 60)
		&& !victim->hasCondition(CONDITION_PARALYZE);
	if (!moving && !trap) return;

	int32_t dist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(V.x)),
	                        std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(V.y)));
	if (dist > RUNE_RANGE) return;
	auto rune = findRuneInBackpack(player, 3165);
	if (!rune) return;
	auto rs = g_spells().getRuneSpell(3165);
	if (!rs) return;
	if (player->getLevel() < static_cast<int32_t>(rs->getLevel())) return;
	if (static_cast<uint32_t>(player->getMagicLevel()) < rs->getMagicLevel()) return;
	if (player->hasCondition(CONDITION_SPELLCOOLDOWN, rs->getSpellId())) return;
	if (player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, rs->getGroup())) return;
	if (!g_game().map.isSightClear(bot.currentPos, V, true)) return;
	int32_t pct = static_cast<int32_t>(g_configManager().getNumber(BOT_GANG_PARALYZE_CHANCE_PCT));
	if (!trap && uniform_random(1, 100) > pct) return;
	if (executeRune(bot, rune, V, victim)) {
		bot.lastPvpAttackTime = OTSYS_TIME();
		// #363: name the trigger that fired. A still victim that is boxed / hurt is re-paralyzed each time
		// the 6 s paralyze (paralyze_rune.lua) runs out: that is "trapped", not "moving".
		if (moving) {
			botlog::debug("[GANG] PARALYZE guid={} on moving victim '{}'", bot.guid, victim->getName());
		} else {
			botlog::debug("[GANG] PARALYZE guid={} on trapped victim '{}' escape={} hp={}%", bot.guid,
				victim->getName(), escapeOpen, victimHpPct);
		}
	}
}

// ============================================================================
// #28 / #103: exiva probe chase, FOCUS lock, DISENGAGE
// ============================================================================

// Off-screen PvP target. Returns true = the tick is consumed (the bot is chasing blind, or gave up
// and left PK). Rules (issue #28 / #103): the real exiva, 12 s per-bot cooldown, a 250 ms gap across
// the whole population so bots never exiva in unison, an 18 s window that each exiva which did not
// lose ground re-opens, 3 strikes, and a floor change instead of a walk when the answer is another
// floor within 100 sqm. Telemetry: [GANG] exiva lost|cast|reacquired|giveup.
bool BotEngine::pvpHandleLostTarget(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Creature>& target) {
	const Position tpos = target->getPosition();
	const Position me = bot.currentPos;
	const int32_t dx = static_cast<int32_t>(tpos.x) - static_cast<int32_t>(me.x);
	const int32_t dy = static_cast<int32_t>(tpos.y) - static_cast<int32_t>(me.y);
	const int32_t dist = std::max(std::abs(dx), std::abs(dy));
	const int64_t now = OTSYS_TIME();
	const int gang = s_gangByGuid.count(bot.guid) > 0 ? 1 : 0;

	if (onBotScreen(me, tpos)) {
		auto it = s_exivaChase.find(bot.guid);
		if (it != s_exivaChase.end()) {
			if (it->second.lostSinceMs > 0) {
				botlog::debug("[GANG] exiva reacquired guid={} name='{}' target='{}' afterMs={} strikes={} gang={}",
					bot.guid, bot.name, target->getName(), now - it->second.lostSinceMs, it->second.strikes, gang);
			}
			s_exivaChase.erase(it);
		}
		return false;
	}

	auto& ex = s_exivaChase[bot.guid];
	if (ex.lostSinceMs == 0) {
		ex = ExivaChase {};
		ex.lostSinceMs = now;
		ex.lastProgressMs = now;
		player->setAttackedCreature(nullptr);
		player->setFollowCreature(nullptr);
		botlog::debug("[GANG] exiva lost guid={} name='{}' target='{}' dist={} dz={} gang={}",
			bot.guid, bot.name, target->getName(), dist, static_cast<int>(tpos.z) - static_cast<int>(me.z), gang);
	}

	const char* giveUp = nullptr;
	if (ex.strikes >= EXIVA_MAX_STRIKES) giveUp = "strikes";
	else if (now - ex.lastProgressMs > EXIVA_WINDOW_MS) giveUp = "window";
	if (giveUp) {
		botlog::debug("[GANG] exiva giveup guid={} name='{}' target='{}' reason={} lostMs={} strikes={} gang={}",
			bot.guid, bot.name, target->getName(), giveUp, now - ex.lostSinceMs, ex.strikes, gang);
		castLog(bot, fmt::format("PK: lost {} ({}), giving up the exiva chase", target->getName(), giveUp));
		s_pkExitWhy = "exiva_giveup";
		s_exivaChase.erase(bot.guid);
		exitPK(bot);
		return true;
	}

	if (bot.fcState != FloorChangeState::NONE) return true;
	if (!player->listWalkDir.empty()) return true; // a leg is still being walked

	// One leg of 4-10 steps along a bearing. Verified by the pathfinder (goToWithDoors refuses an
	// unreachable tile), shortened once before it counts as a failed leg.
	auto walkLeg = [&](int8_t ox, int8_t oy) -> int32_t {
		const int32_t steps = uniform_random(4, 10);
		for (int32_t s : { steps, std::max<int32_t>(5, steps / 2) }) {
			Position d(static_cast<uint16_t>(static_cast<int32_t>(me.x) + ox * s),
			           static_cast<uint16_t>(static_cast<int32_t>(me.y) + oy * s), me.z);
			if (goToWithDoors(bot, d)) return s;
		}
		return 0;
	};

	const bool canCast = now >= ex.nextCastMs && now - s_exivaLastGlobalMs >= EXIVA_GLOBAL_GAP_MS;
	if (!canCast) {
		// Cooldown running: keep going the way the last exiva pointed, a bounded number of legs.
		if ((ex.bearingDx != 0 || ex.bearingDy != 0) && ex.legs < EXIVA_MAX_LEGS) {
			ex.legs++;
			if (walkLeg(ex.bearingDx, ex.bearingDy) == 0) ex.legs = EXIVA_MAX_LEGS;
		}
		return true;
	}

	s_exivaLastGlobalMs = now;
	ex.nextCastMs = now + EXIVA_BOT_COOLDOWN_MS;
	ex.legs = 0;
	std::string words = fmt::format("exiva \"{}\"", target->getName());
	if (botSaySpell(player, words) != TALKACTION_BREAK) {
		ex.strikes++;
		ex.nextCastMs = now + 2000; // mana / spell cooldown: try again soon, but it costs a strike
		botlog::debug("[GANG] exiva cast-failed guid={} name='{}' target='{}' strikes={} gang={}",
			bot.guid, bot.name, target->getName(), ex.strikes, gang);
		return true;
	}
	player->saySpell(TALKTYPE_SAY, fmt::format("exiva \"{}\"", target->getName()), false);

	// What the spell just told the caster.
	if (dist >= 275) {
		ex.strikes = EXIVA_MAX_STRIKES; // "very far": nothing to chase
	} else if (ex.lastDist < 0 || dist <= ex.lastDist + 2) {
		ex.lastProgressMs = now; // not losing ground: the window re-opens
	} else {
		ex.strikes++;
	}
	ex.lastDist = dist;

	if (tpos.z != me.z) {
		const bool goDown = tpos.z > me.z;
		if (dist <= EXIVA_FLOOR_RANGE) {
			startFloorChange(bot, goDown, tpos);
		} else {
			ex.strikes++;
		}
		botlog::debug("[GANG] exiva cast guid={} name='{}' target='{}' band={} floor={} dist={} strikes={} gang={}",
			bot.guid, bot.name, target->getName(), exivaBand(dist), goDown ? "down" : "up", dist, ex.strikes, gang);
		return true;
	}

	exivaBearing(dx, dy, ex.bearingDx, ex.bearingDy);
	const int32_t walked = walkLeg(ex.bearingDx, ex.bearingDy);
	if (walked == 0) ex.strikes++;
	botlog::debug("[GANG] exiva cast guid={} name='{}' target='{}' band={} bearing={},{} dist={} steps={} strikes={} gang={}",
		bot.guid, bot.name, target->getName(), exivaBand(dist), ex.bearingDx, ex.bearingDy, dist, walked, ex.strikes, gang);
	castLog(bot, fmt::format("PK: exiva {} -> {} ({},{}), walking {}", target->getName(), exivaBand(dist),
		ex.bearingDx, ex.bearingDy, walked));
	return true;
}

// #166 [GANG_STALL]: a raid member in PK_ATTACK that cannot hit its focus (other floor, out of its
// attack range, or no line of sight) for 3 s+ logs what is in the way every 5 s, and once more with
// the total when it can hit again. "No progress toward the victim" is measured from these lines.
void BotEngine::noteGangStall(BotState& bot, const std::shared_ptr<Creature>& victim) {
	auto player = bot.getPlayer();
	if (!player || !victim) return;
	const int64_t now = OTSYS_TIME();
	const Position vpos = victim->getPosition();
	const int32_t range = std::max<int32_t>(1, getAttackRange(getBaseVocation(bot.vocationId)));
	const int32_t dist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(vpos.x)),
	                              std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(vpos.y)));
	// #256: nothing can be hit from inside a PZ, whatever the range and the line of sight say.
	const bool canHit = vpos.z == bot.currentPos.z && dist <= range && !botTileInPz(bot.currentPos)
		&& g_game().map.isSightClear(bot.currentPos, vpos, true);
	auto it = s_gangStallSince.find(bot.guid);
	if (canHit) {
		if (it != s_gangStallSince.end()) {
			if (now - it->second >= 3000) {
				botlog::debug("[GANG_STALL] guid={} name='{}' end stallMs={} dist={}", bot.guid, bot.name, now - it->second, dist);
			}
			s_gangStallSince.erase(it);
			s_gangStallLogNext.erase(bot.guid);
		}
		return;
	}
	if (it == s_gangStallSince.end()) {
		s_gangStallSince[bot.guid] = now;
		return;
	}
	if (now - it->second < 3000) return;
	auto& next = s_gangStallLogNext[bot.guid];
	if (now < next) return;
	next = now + 5000;
	const BotBlockProbe& pr = vpos.z == bot.currentPos.z ? probeBotBlocker(bot, vpos, range) : BotBlockProbe {};
	std::string blocker = "-";
	if (pr.kind == BotBlockProbe::Kind::CREATURE) {
		if (auto c = g_game().getCreatureByID(pr.blockerId)) blocker = c->getName();
	}
	const bool mate = pr.kind == BotBlockProbe::Kind::CREATURE && pr.blockerIsBot && s_gangByGuid.count(pr.blockerGuid)
		&& s_gangByGuid[pr.blockerGuid] == s_gangByGuid[bot.guid];
	botlog::debug("[GANG_STALL] guid={} name='{}' victim='{}' stallMs={} dist={} dz={} los={} kind={} blocker='{}' mate={} pos=({},{},{}) vpos=({},{},{})",
		bot.guid, bot.name, victim->getName(), now - it->second, dist,
		static_cast<int>(vpos.z) - static_cast<int>(bot.currentPos.z),
		g_game().map.isSightClear(bot.currentPos, vpos, true) ? 1 : 0, BotBlockProbe::kindName(pr.kind), blocker, mate ? 1 : 0,
		bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, vpos.x, vpos.y, vpos.z);
}

// ============================================================================
// #256: raid members and protection zones
// ============================================================================

namespace {
	struct GangTileBase : BotTileQueryAdapter {
		bool inPz(const Position& p) const {
			return botTileInPz(p);
		}
	};
	// The planner's node budget: the approach is one unchunked search (a chunk end may be a PZ tile).
	botnav::PathNodePool& gangPathPool() {
		static botnav::PathNodePool pool(4096);
		return pool;
	}
}

// One leg toward a tile OUTSIDE every PZ from which the victim is in sight (bot_gangcore.hpp). Replaces
// goToWithDoors(vpos, 1) for raid members: that one's goal test and its random-offset retries end
// inside a temple or depot PZ next to the victim. True = walking, or already on such a tile.
bool BotEngine::gangApproach(BotState& bot, const std::shared_ptr<Player>& player, const Position& vpos, const char* site) {
	const Position cur = player->getPosition();
	const int32_t cheb = std::max(std::abs(static_cast<int32_t>(cur.x) - static_cast<int32_t>(vpos.x)),
	                              std::abs(static_cast<int32_t>(cur.y) - static_cast<int32_t>(vpos.y)));
	if (cur.z != vpos.z || cheb > PATH_MAX_DIST) {
		return goToWithDoors(bot, vpos, 1); // floor change / too far for one search: as before
	}
	const int64_t now = OTSYS_TIME();
	auto& next = s_gangApproachNext[bot.guid];
	if (now < next) return false;
	const int32_t range = bot.state == BotAIState::PK_ATTACK
		? std::max<int32_t>(1, getAttackRange(getBaseVocation(bot.vocationId))) : RUNE_RANGE;
	botnav::GangApproachProvider<GangTileBase> prov;
	prov.creature = player;
	std::vector<Position> path;
	if (botnav::findGangApproach(cur, vpos, range, PATH_MAX_DIST, prov, gangPathPool(), path)) {
		next = 0;
		if (path.empty()) return true; // already there
		// A short last leg goes through goTo, so a watched member walks it in the human path shape and
		// the detour guard still applies. Exact arrival: no random-offset retry.
		if (path.size() <= botnav::GANG_LEG_STEPS && goTo(bot, path.back(), 0)) return true;
		if (path.size() > botnav::GANG_LEG_STEPS) path.resize(botnav::GANG_LEG_STEPS);
		std::vector<Direction> dirs;
		botPathToDirs(cur, path, dirs);
		if (dirs.empty()) return false;
		botStartAutoWalk(bot, player, dirs);
		return true;
	}
	if (tryOpenDoors(bot, player, vpos) || tryBridgeDoorLeg(bot, player, vpos)) return true;
	next = now + GANG_APPROACH_RETRY_MS;
	const BotBlockProbe& gpr = probeBotBlocker(bot, vpos, 1); // #166
	noteBotBlocked(bot, site, vpos, gpr);
	// Closing up behind a mate must not end in a PZ either: wait outside it.
	const bool queueInPz = gpr.kind == BotBlockProbe::Kind::CREATURE && gpr.blockIdx > 0
		&& static_cast<size_t>(gpr.blockIdx) <= gpr.path.size() && botTileInPz(gpr.path[gpr.blockIdx - 1]);
	if (!queueInPz) resolveBotBlock(bot, gpr, site);
	return false;
}

// A raid member in PK_ATTACK that stands in a PZ: walk out to a tile it can attack from, or leave the
// raid after GANG_PZ_LEAVE_MS (an attack from a PZ is refused, so it would only stand there). True =
// the tick is consumed (or the raid was left).
bool BotEngine::gangHandlePz(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Creature>& target) {
	const int64_t now = OTSYS_TIME();
	if (!botTileInPz(player->getPosition())) {
		if (auto it = s_gangPzSince.find(bot.guid); it != s_gangPzSince.end()) {
			botlog::debug("[GANG_PZ] guid={} name='{}' stage=pk out inPzMs={}", bot.guid, bot.name, now - it->second);
			s_gangPzSince.erase(it);
		}
		return false;
	}
	auto& since = s_gangPzSince[bot.guid];
	if (since == 0) since = now;
	if (player->getAttackedCreature()) player->setAttackedCreature(nullptr);
	player->setFollowCreature(nullptr);
	if (now - since > GANG_PZ_LEAVE_MS) {
		castLog(bot, "GANG PK: stuck in a protection zone -- dropping out");
		s_pkExitWhy = "pz";
		exitPK(bot);
		return true;
	}
	const bool walking = !player->listWalkDir.empty() || gangApproach(bot, player, target->getPosition(), "gang_pz");
	if (auto& next = s_gangPzLogNext[bot.guid]; now >= next) {
		next = now + 3000;
		botlog::debug("[GANG_PZ] guid={} name='{}' stage=pk inPzMs={} {} pos=({},{},{})", bot.guid, bot.name, now - since,
			walking ? "stepping_out" : "noway", bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	}
	noteGangStall(bot, target);
	return true;
}

// pvpReposition for a raid member. Until it has landed a hit it is not PZ-locked, so the chase may still
// route into a PZ: closing in goes through gangApproach instead. Once it can hit, or is PZ-locked
// (the server refuses it every PZ tile), the ordinary dance / kite runs.
void BotEngine::gangReposition(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Creature>& target) {
	const Position vpos = target->getPosition();
	const int32_t dist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(vpos.x)),
	                              std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(vpos.y)));
	const int32_t range = std::max<int32_t>(1, getAttackRange(getBaseVocation(bot.vocationId)));
	const bool canHit = vpos.z == bot.currentPos.z && dist <= range && g_game().map.isSightClear(bot.currentPos, vpos, true);
	if (!canHit && !player->isPzLocked() && vpos.z == bot.currentPos.z) {
		player->setFollowCreature(nullptr); // the engine follow knows no PZ
		if (player->listWalkDir.empty() && gangApproach(bot, player, vpos, "gang_chase")) {
			bot.lastCombatProgress = OTSYS_TIME();
		}
		return;
	}
	pvpReposition(bot, target);
}

uint32_t BotEngine::gangFocusOf(uint32_t guid) const {
	auto sg = s_gangByGuid.find(guid);
	if (sg == s_gangByGuid.end()) return 0;
	auto se = s_gangSessions.find(sg->second);
	if (se == s_gangSessions.end()) return 0;
	return se->second.focusId != 0 ? se->second.focusId : se->second.targetId;
}

// Squad clock + FOCUS election for one raid member, run at the top of doPKAttack. Returns true when
// the raid was disengaged (this bot already left PK).
//   DISENGAGE: the focus unseen by every member for 20 s, the session over 5 min, or half the squad
//              below 35 % HP or 8 % mana.            -> [GANG] disengage reason=unseen|session_time|squad_low
//   FOCUS:     one elected target held 2.2-3.8 s. A switch needs a clearly better candidate: 30+
//              points lower HP, the current focus stalled (no new HP low for 10 s) or unreachable
//              (off every screen 3 s), or the candidate hitting a squad mate while the focus is not.
//              -> [GANG] focus from= to= reason=
bool BotEngine::gangTickSession(BotState& bot) {
	auto sg = s_gangByGuid.find(bot.guid);
	if (sg == s_gangByGuid.end()) return false;
	auto se = s_gangSessions.find(sg->second);
	if (se == s_gangSessions.end()) return false;
	GangSession& s = se->second;
	if (!s.engaged) return false;
	const uint32_t sessionId = s.id;
	const int64_t now = OTSYS_TIME();
	if (s.startedMs == 0) {
		s.startedMs = now;
		s.lastSeenMs = now;
		s.focusId = s.targetId;
		s.focusLastHpDropMs = now;
	}

	auto isMate = [&](const std::shared_ptr<Creature>& c) -> bool {
		auto p = c ? c->getPlayer() : nullptr;
		if (!p) return false;
		auto it = s_gangByGuid.find(p->getGUID());
		return it != s_gangByGuid.end() && it->second == sessionId;
	};
	auto usable = [&](const std::shared_ptr<Creature>& c) -> bool {
		return c && !c->isRemoved() && c->getHealth() > 0 && !onPzTile(c->getPosition());
	};

	auto focus = g_game().getCreatureByID(s.focusId != 0 ? s.focusId : s.targetId);
	if (focus && onBotScreen(bot.currentPos, focus->getPosition())) s.lastSeenMs = now;
	if (focus && (s.focusLowHp == 0 || focus->getHealth() < s.focusLowHp)) {
		s.focusLowHp = focus->getHealth();
		s.focusLastHpDropMs = now;
	}

	// ---- DISENGAGE
	const char* reason = nullptr;
	if (now - s.lastSeenMs > GANG_UNSEEN_DISENGAGE_MS) {
		reason = "unseen";
	} else if (now - s.startedMs > GANG_SESSION_MAX_MS) {
		reason = "session_time";
	} else {
		int32_t alive = 0, low = 0;
		for (const auto& m : s.members) {
			auto idx = guidToIndex_.find(m.guid);
			if (idx == guidToIndex_.end()) continue;
			auto mp = bots_[idx->second].getPlayer();
			if (!mp || mp->getMaxHealth() <= 0) continue;
			alive++;
			const bool lowHp = mp->getHealth() * 100 / mp->getMaxHealth() < 35;
			const bool lowMana = mp->getMaxMana() > 0 && mp->getMana() * 100 / mp->getMaxMana() < 8;
			if (lowHp || lowMana) low++;
		}
		if (alive > 0 && low * 2 >= alive) reason = "squad_low";
	}
	if (reason) {
		std::vector<uint32_t> guids;
		for (const auto& m : s.members) guids.push_back(m.guid);
		botlog::debug("[GANG] disengage session={} reason={} victim={} members={} sessionMs={} unseenMs={}",
			sessionId, reason, s.targetId, guids.size(), now - s.startedMs, now - s.lastSeenMs);
		for (uint32_t g : guids) {
			auto idx = guidToIndex_.find(g);
			if (idx == guidToIndex_.end()) { leaveGang(g); continue; }
			BotState& mb = bots_[idx->second];
			s_pkExitWhy = reason;
			if (mb.state == BotAIState::PK_ATTACK) exitPK(mb);
			else leaveGang(g, reason);
		}
		return true;
	}

	// ---- FOCUS
	const uint32_t curId = s.focusId != 0 ? s.focusId : s.targetId;
	const bool curUsable = usable(focus);
	if (curUsable && now < s.focusLockUntil) {
		if (bot.pkTarget != curId) bot.pkTarget = curId;
		return false;
	}

	std::shared_ptr<Creature> best;
	bool bestHitsMate = false;
	refreshSpectatorCacheIfStale(bot);
	for (uint32_t pid : bot.cachedPlayerIds) {
		auto c = g_game().getCreatureByID(pid);
		if (!usable(c) || isMate(c) || c->getPosition().z != bot.currentPos.z) continue;
		auto p = c->getPlayer();
		if (!p || (p->getGroup() && p->getGroup()->access) || p->hasFlag(PlayerFlags_t::CannotBeAttacked)) continue;
		const bool hitsMate = isMate(c->getAttackedCreature());
		if (c->getID() != s.targetId && !hitsMate) continue; // only the victim or its defenders
		if (!best || (hitsMate && !bestHitsMate)
		    || (hitsMate == bestHitsMate && hpPctOf(c) < hpPctOf(best))) {
			best = c;
			bestHitsMate = hitsMate;
		}
	}

	const char* why = nullptr;
	if (!curUsable) {
		why = "focus_lost";
	} else if (best && best->getID() != curId) {
		const bool curHitsMate = isMate(focus->getAttackedCreature());
		if (hpPctOf(best) <= hpPctOf(focus) - 30) why = "low_hp";
		else if (now - s.focusLastHpDropMs > 10000) why = "stalled";
		else if (now - s.lastSeenMs > 3000) why = "unreachable";
		else if (bestHitsMate && !curHitsMate) why = "hitting_mate";
	}
	uint32_t newId = curId;
	if (why) {
		if (best) newId = best->getID();
		else if (!curUsable) newId = s.targetId; // nothing better on screen: back to the victim
	}
	if (newId != curId) {
		botlog::debug("[GANG] focus session={} from={} to={} reason={} hp={}%->{}%",
			sessionId, curId, newId, why, curUsable ? hpPctOf(focus) : -1,
			hpPctOf(g_game().getCreatureByID(newId)));
		s.focusId = newId;
		auto nf = g_game().getCreatureByID(newId);
		s.focusLowHp = nf ? nf->getHealth() : 0;
		s.focusLastHpDropMs = now;
		s.lastSeenMs = now;
		s_exivaChase.erase(bot.guid);
	}
	s.focusLockUntil = now + uniform_random(2200, 3800);
	if (s.focusId != 0 && bot.pkTarget != s.focusId) bot.pkTarget = s.focusId;
	return false;
}

void BotEngine::doHealing(BotState& bot) {
	auto player = bot.getPlayer();
	if (!player) return;

	// #87: while a spar is in its FIGHT phase the bot does not self-heal above the spar floor, or
	// the 30 % stop line is never reached. The partner heals it in the HEAL phase.
	if (sparSuppressesHealing(bot)) return;

	int32_t hp = player->getHealth();
	int32_t maxHp = player->getMaxHealth();
	if (maxHp <= 0) return;

	// Three-mode heal ladder (selected by HP and paralysis status):
	//   dispelOnly  — paralyzed at full HP: pick strongest heal sharing the minimum CD
	//                 (cures paralysis without burning long cooldowns; all heal spells in
	//                 Canary set COMBAT_PARAM_DISPEL=CONDITION_PARALYZE).
	//   emergency   — HP <= HEAL_EMERGENCY_PCT: unlock long-CD heals (e.g. exura gran ico).
	//   routine     — HP <= HEAL_THRESHOLD_PCT: only short-CD heals (skip emergency spells).
	bool paralyzed = player->hasCondition(CONDITION_PARALYZE) &&
		bot.state != BotAIState::COMBAT && bot.state != BotAIState::PK_ATTACK;
	int32_t hpPct = hp * 100 / maxHp;
	uint8_t baseVoc = getBaseVocation(bot.vocationId);
	// Knights heal by spell from botKnightHealSpellPct (88): exura med ico is ~20 HP per mana on its
	// own 1 s cooldown, a health potion ~7 and it costs the mana potion that slot (#187 follow-up).
	const int32_t healLine = baseVoc == 4 ? livenessCfg_.knightHealSpellPct : HEAL_THRESHOLD_PCT;
	bool needHeal  = hpPct <= healLine;
	bool emergency = hpPct <= HEAL_EMERGENCY_PCT;
	// #232: utamo vita for every sorcerer/druid, not only a party ED. Soak 2026-11-24: a woken lv1143
	// sorcerer, boxed in by a goanna pack, traded exura vita / exura gran for GFBs from 47 % down to
	// 12 % HP and died with 90 % mana -- the only shield cast in the engine sat in the party-hunt
	// support path. Before the heal (its own spell group; the server enforces both cooldowns).
	if (baseVoc == 1 || baseVoc == 2) {
		tryCastUtamoVita(bot, "low_hp");
	}
	if (!needHeal && !paralyzed) return;

	int64_t now = OTSYS_TIME();
	if (now - bot.lastHealTime < HEAL_COOLDOWN * 1000) return;
	if (turnLost(bot, botefficiency::Kind::HEAL)) return;

	// #197: a monk at <= 30 % with harmony >= 3 spends it on exura mas nia first (never in PvP —
	// spending harmony on a heal resets the damage cycle, which a duel cannot afford).
	if (baseVoc == BOT_BASE_VOC_MONK && emergency && !paralyzed
	    && monkEmergencyHeal(bot, hpPct, ultAoePvpContext(bot, player->getAttackedCreature()))) {
		bot.lastHealTime = now;
		return;
	}

	auto& healSpells = getHealSpells(baseVoc);

	if (healSpells.empty()) {
		castLog(bot, fmt::format("HEAL: No heal spells for voc={} (base={})", bot.vocationId, baseVoc));
		bot.lastHealTime = now; // prevent spam
		return;
	}

	int32_t level = player->getLevel();

	bool dispelOnly = paralyzed && !needHeal;
	int32_t maxAcceptableCd;
	if (dispelOnly) {
		// Shortest-CD heals only — free dispel without burning long CDs (e.g. exura max vita 6s, gran ico 600s)
		maxAcceptableCd = INT32_MAX;
		for (const auto& s : healSpells) if (s.cd < maxAcceptableCd) maxAcceptableCd = s.cd;
	} else if (emergency) {
		maxAcceptableCd = INT32_MAX;  // unlock long-CD emergency heals
	} else {
		maxAcceptableCd = HEAL_LONG_CD_THRESHOLD_S;  // routine: skip emergency-only spells
	}

	// Pick strongest available spell (iterate backwards = strongest first)
	// Server manages cooldowns via CONDITION_SPELLCOOLDOWN
	for (int i = static_cast<int>(healSpells.size()) - 1; i >= 0; i--) {
		if (level < healSpells[i].level) continue;
		if (healSpells[i].cd > maxAcceptableCd) continue;

		const auto& instantSpell = g_spells().getInstantSpell(healSpells[i].name);
		if (!instantSpell) continue;
		if (player->hasCondition(CONDITION_SPELLCOOLDOWN, instantSpell->getSpellId())) continue;
		if (player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, instantSpell->getGroup())) continue;

		// Check mana cost before casting — restore if needed (PvP budgeted, PvE unlimited)
		uint32_t manaCost = instantSpell->getManaCost(player);
		if (player->getMana() < manaCost) {
			if (!legacyManaRefill()) {
				continue; // #187: no instant refill -- try a cheaper heal
			}
			bool inPvP = bot.attackerId > 0 && g_game().getPlayerByID(bot.attackerId) != nullptr;
			if (inPvP) {
				uint32_t maxMana = player->getMaxMana();
				uint32_t budget = maxMana * 5 / 2;
				if (bot.pvpManaSpent < budget) {
					player->mana = player->getMaxMana();
					g_game().addPlayerMana(player);
					bot.pvpManaSpent += maxMana;
				} else {
					continue; // PvP mana budget exceeded, try cheaper spell
				}
			} else {
				player->mana = player->getMaxMana();
				g_game().addPlayerMana(player);
			}
		}

		if (!mayAct(bot, botefficiency::Kind::HEAL)) return;

		// Cast via server spell system — handles heal amount, mana deduction, cooldowns
		std::string words = healSpells[i].name;
		auto result = botSaySpell(player, words);
		if (result == TALKACTION_BREAK) {
			bot.lastHealTime = now;
			player->saySpell(TALKTYPE_SAY, words, false);
			const char* mode = dispelOnly ? " (paralysis cure)" : (emergency ? " (emergency)" : "");
			// #125: log the HP the ladder DECIDED on, then the result. The old line printed only
			// the post-cast HP, so every successful heal read "exura vita (1585/1585)" -- a heal
			// "at full HP" that was really cast at <= HEAL_THRESHOLD_PCT (75 %) and topped the bot up.
			castLog(bot, fmt::format("HEAL: {} hp {}->{}/{} (decided at {}%){}", words,
				hp, player->getHealth(), player->getMaxHealth(), hpPct, mode));
			return;
		}
	}
}

void BotEngine::exitCombat(BotState& bot) {
	// BOT_LURE_KITE hygiene. Correctness does NOT depend on this — both features
	// re-validate their own gate every tick and self-clear (beginHuntPhase is
	// explicitly not a funnel). This just keeps stale entries from lingering.
	clearLureKiteState(bot.guid);
	fightProgressReset(bot.guid); // #99
	if (const auto it = s_warFightSince.find(bot.guid); it != s_warFightSince.end()) {
		g_logger().info("[GUILD_WAR] no_hit_back bot={} after={}ms", bot.name, OTSYS_TIME() - it->second);
		s_warFightSince.erase(it);
	}

	auto player = bot.getPlayer();
	if (player) {
		player->setAttackedCreature(nullptr);
		player->setFollowCreature(nullptr);
		player->setSecureMode(true);
		botcompat::resetHand(player);
		if (!player->listWalkDir.empty()) {
			player->listWalkDir.clear();
			player->stopEventWalk();
		}
	}

	castLog(bot, "COMBAT END: Exiting combat");

	// Post-combat PK immunity: remember who we fought (before clearing attackerId)
	if (bot.attackerId > 0) {
		s_lastFoughtCreature[bot.guid] = bot.attackerId;
		s_lastCombatExitTime[bot.guid] = OTSYS_TIME();
	}

	// Return walk: save pre-combat position if not resuming a hunt (or a journey, #301)
	if (bot.hasPCPos && bot.huntScriptId == 0 && !s_fightJourney.contains(bot.guid)) {
		s_returnPos[bot.guid] = bot.preCombatPos;
		s_returnStartTime[bot.guid] = OTSYS_TIME();
	}

	bot.combatDecision.clear();
	bot.combatStartTime = 0;
	bot.lastCombatProgress = 0;
	bot.attackerId = 0;
	bot.ignoredAttackerId = 0;
	bot.ignoredHitBack = false;
	bot.pvpManaSpent = 0;
	bot.hasPCPos = false;
	bot.combatStalemateCount = 0;

	// Clear flee-to-PZ state
	bot.hasFleeTarget = false;
	bot.fleeDirectional = false;
	bot.fleeWatch = {};
	bot.followingCityRoute = false;
	bot.cityRouteWps.clear();
	bot.cityRouteIdx = 0;
	bot.triedRouteSources.clear();
	bot.lastRouteDestination.clear();

	// Adventurer's Stone trip cleanup — combat interrupting a trip should abort it
	if (bot.advStoneActive) {
		castLog(bot, "COMBAT END: aborting Adventurer's Stone trip");
		endAdventurerStoneTrip(bot);
	}

	// Clear z-pursuit + combat tracking
	s_lastZPursuitTime.erase(bot.guid);
	s_targetLastSameZPos.erase(bot.guid);
	s_lastAttackerSeenTime.erase(bot.guid);
	s_combatNoTargetSince.erase(bot.guid);
	s_targetTrail.erase(bot.guid);
	s_inRangeSince.erase(bot.guid);
	s_inRangeAttackSnapshot.erase(bot.guid);
	s_retreatUntil.erase(bot.guid);
	s_approachCooldown.erase(bot.guid);
	s_spreadCooldown.erase(bot.guid);
	s_pvpDanceCd.erase(bot.guid);
	s_pvpHasteCd.erase(bot.guid);
	s_pvpWallCd.erase(bot.guid);
	s_pvpPendingWall.erase(bot.guid);
	s_gangVictimLastDist.erase(bot.guid);
	s_gangFleeStreak.erase(bot.guid);
	s_gangBoxRollNext.erase(bot.guid);
	s_gangVictimLastPos.erase(bot.guid);
	leaveGang(bot.guid, "combat_end"); // Feature 1: drop gang membership if combat ends via exitCombat

	// #301: a journey the fight interrupted goes on (a hunt-bound one hunts on arrival). This used to
	// fall through to HUNTING/IDLE, dropping the journey mid-way.
	if (resumeJourneyAfterFight(bot, "live")) {
		return;
	}

	// Resume hunting if in progress
	if (bot.huntScriptId > 0) {
		bot.state = BotAIState::HUNTING;
		return;
	}

	bot.state = BotAIState::IDLE;
	bot.hasWalkTarget = false;
	bot.currentPOI = nullptr;
}

void BotEngine::exitPK(BotState& bot) {
	auto player = bot.getPlayer();
	if (player) {
		player->setAttackedCreature(nullptr);
		player->setFollowCreature(nullptr);
		player->setSecureMode(true);
		botcompat::resetHand(player);
		if (!player->listWalkDir.empty()) {
			player->listWalkDir.clear();
			player->stopEventWalk();
		}
	}

	// Post-combat PK immunity: remember who we fought (before clearing pkTarget)
	if (bot.pkTarget > 0) {
		s_lastFoughtCreature[bot.guid] = bot.pkTarget;
		s_lastCombatExitTime[bot.guid] = OTSYS_TIME();
	}

	// Save return position for post-PK walk-back (non-hunting bots only)
	if (bot.hasPCPos && bot.huntScriptId == 0) {
		s_returnPos[bot.guid] = bot.preCombatPos;
		s_returnStartTime[bot.guid] = OTSYS_TIME();
	}

	bot.pkTarget = 0;
	bot.pvpManaSpent = 0;
	bot.combatStalemateCount = 0;

	// Clear z-pursuit + combat tracking
	s_lastZPursuitTime.erase(bot.guid);
	s_targetLastSameZPos.erase(bot.guid);
	s_lastAttackerSeenTime.erase(bot.guid);
	s_combatNoTargetSince.erase(bot.guid);
	s_targetTrail.erase(bot.guid);
	s_inRangeSince.erase(bot.guid);
	s_inRangeAttackSnapshot.erase(bot.guid);
	s_retreatUntil.erase(bot.guid);
	s_approachCooldown.erase(bot.guid);
	s_spreadCooldown.erase(bot.guid);
	s_pvpDanceCd.erase(bot.guid);
	s_pvpHasteCd.erase(bot.guid);
	s_pvpWallCd.erase(bot.guid);
	s_pvpPendingWall.erase(bot.guid);
	s_gangVictimLastDist.erase(bot.guid);
	s_gangFleeStreak.erase(bot.guid);
	s_gangBoxRollNext.erase(bot.guid);
	s_gangVictimLastPos.erase(bot.guid);
	s_exivaChase.erase(bot.guid);    // #28/#103
	fightProgressReset(bot.guid);    // #99
	// #166: a raid member's exit starts its [GANG_LEAVE] clock (telemetry: how long it takes to get
	// out of where the raid left it).
	if (s_gangByGuid.count(bot.guid) > 0) {
		const int64_t xnow = OTSYS_TIME();
		auto st = s_gangStallSince.find(bot.guid);
		botlog::debug("[GANG] member-exit guid={} name='{}' reason={} stalledMs={} pos=({},{},{})",
			bot.guid, bot.name, s_pkExitWhy ? s_pkExitWhy : "other",
			st != s_gangStallSince.end() ? xnow - st->second : 0,
			bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		s_gangLeave[bot.guid] = GangLeaveTrack { bot.currentPos, xnow, 0, 0 };
	}
	s_pkExitWhy = nullptr;
	s_gangStallSince.erase(bot.guid);
	s_gangStallLogNext.erase(bot.guid);
	leaveGang(bot.guid, nullptr); // Feature 1: end gang membership when this member's PK ends (logged above)

	// Adventurer's Stone trip cleanup — PK interrupting a trip should abort it
	if (bot.advStoneActive) {
		castLog(bot, "PK END: aborting Adventurer's Stone trip");
		endAdventurerStoneTrip(bot);
	}

	// #386: resume a hunt the PK interrupted, the way exitCombat does. This used to set IDLE with the hunt
	// (and its spawn reservation) still held: IDLE never walks a hunt, so the spawn stayed blocked until a
	// reroll or an abort cleared it.
	if (bot.huntScriptId > 0) {
		botlog::debug("[PK_EXIT] bot='{}' guid={} hunt={} phase={} -> HUNTING side=live", bot.name, bot.guid,
			bot.huntScriptId, huntPhaseName(bot.huntPhase));
		castLog(bot, fmt::format("PK END: resuming hunt {} ({})", bot.huntScriptId, huntPhaseName(bot.huntPhase)));
		bot.state = BotAIState::HUNTING;
		return;
	}

	bot.state = BotAIState::IDLE;
	bot.hasWalkTarget = false;
	bot.currentPOI = nullptr;
}

// Engage a skulled player as a vigilante (also the `pvpvigilante` test driver). False: the PvP rules refuse it.
bool BotEngine::startVigilante(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Player>& pker) {
	if (starterIslandPeace(bot, pker->getPosition(), "vigilante_start")) return false;
	if (!botcompat::preparePvp(player, pker, botpvp::Intent::Vigilante)) return false;
	const int64_t now = OTSYS_TIME();
	if (!botcompat::expertPvpOn()) player->setSecureMode(false);
	s_fightJourney.erase(bot.guid); // not a journey (IDLE/DWELLING only)
	bot.state = BotAIState::COMBAT;
	bot.combatDecision = "fight";
	bot.combatStartTime = now;
	bot.lastCombatProgress = now;
	bot.attackerId = pker->getID();
	bot.hasWalkTarget = false;
	bot.currentPOI = nullptr;
	bot.preCombatPos = bot.currentPos;
	bot.hasPCPos = true;
	bot.pvpManaSpent = 0;

	// Clear return walk on new combat entry
	s_returnPos.erase(bot.guid);
	s_returnStartTime.erase(bot.guid);

	castLog(bot, fmt::format("VIGILANTE: Attacking PKer {} (skull={})",
		pker->getName(), static_cast<int>(pker->getSkull())));
	return true;
}

void BotEngine::checkVigilante(BotState& bot) {
	if (inHumanLedParty(bot)) { // #91 follow-up: no self-initiated PvP in a human-led party
		const int64_t now = OTSYS_TIME();
		auto& last = s_pvpSkipLogMs[bot.guid];
		if (now - last >= 30000) {
			last = now;
			botlog::debug("[PVP_SKIP] reason=human_party bot='{}' site=vigilante target='-' state={}", bot.name, botStateName(bot.state));
		}
		return;
	}
	// Debug-pinned bots take no self-initiated PvP (#124). Baseline: a pinned debug bot went
	// IDLE -> PK_ATTACK mid-observation. A pinned bot that is ATTACKED still defends itself —
	// doSelfDefense runs for every awake state and is deliberately not gated.
	if (s_debugPinned.count(bot.guid) > 0) return;
	if (starterIslandPeace(bot, bot.currentPos, "vigilante")) return;
	// v4 (#31): a cake lurer with a golem on the hook starts no PvP (PK_ATTACK stops its lure ticks:
	// v3 golem_lost cases with a GUILD_SIDE allow just before). Defending itself is not gated.
	if (eventLureBusy(bot.guid)) return;
	auto player = bot.getPlayer();
	if (!player) return;

	int64_t now = OTSYS_TIME();
	if (now - bot.lastPKerScanTime < 2000) return;
	bot.lastPKerScanTime = now;

	// Don't attack within 60s of respawn
	if (bot.lastDeathTime > 0 && now - bot.lastDeathTime < 60000) return;

	// Cooling down: a bot that just fought (pz-locked) does NOT initiate new PvP — it chills/roams
	// until the flag clears. This stops a gang from vigilante-ing each other right after a kill.
	if (player->isPzLocked()) return;

	// Don't attack from PZ
	auto myTile = g_game().map.getTile(bot.currentPos);
	if (myTile && myTile->hasFlag(TILESTATE_PROTECTIONZONE)) return;

	// 5% skull cap: skip if >=5% of active bots already have any skull (white or higher)
	{
		uint32_t skulled = 0, active = 0;
		for (const auto& b : bots_) {
			if (!b.active || b.resident) continue;
			active++;
			auto p = b.getPlayer();
			if (p && p->getSkull() >= SKULL_WHITE) skulled++;
		}
		if (active > 0 && skulled * 100 >= active * 5) return;
	}

	// Post-combat PK immunity: don't re-engage recently fought targets
	uint32_t vigFoughtId = 0; int64_t vigFoughtTime = 0;
	{ auto fi = s_lastFoughtCreature.find(bot.guid);
	  if (fi != s_lastFoughtCreature.end()) { vigFoughtId = fi->second;
	    auto ei = s_lastCombatExitTime.find(bot.guid);
	    vigFoughtTime = ei != s_lastCombatExitTime.end() ? ei->second : 0; } }

	// Uses cached spectators (target selection cadence, 600ms TTL).
	refreshSpectatorCacheIfStale(bot);

	for (uint32_t pid : bot.cachedPlayerIds) {
		auto creature = g_game().getCreatureByID(pid);
		if (!creature) continue;
		if (creature->getID() == player->getID()) continue;
		if (creature->isRemoved() || creature->getHealth() <= 0) continue;
		auto p = creature->getPlayer();
		if (!p) continue;
		if (p->getGroup() && p->getGroup()->access) continue;
		// Never vigilante a recent gang-mate (a raid leaves all members white-skulled — without this
		// they'd hunt each other after the kill). Bots DO still vigilante any other skulled bot.
		if (gangIsRecentAlly(bot.guid, p->getGUID())) continue;
		if (guildPvpRefused(bot, p, "vigilante")) continue; // #79: never a guild ally
		// Never vigilante a bot that belongs to somebody's party. Party PvP assist leaves members
		// white-skulled, which would otherwise make them bait — and as PARTY-state bots they do
		// not run doSelfDefense, so it would be a one-sided fight against a target that heals
		// through it and only ends on a stalemate timeout.
		if (s_partyLeaderId.count(p->getGUID()) > 0 || s_botToPartyHunt.count(p->getGUID()) > 0) continue;

		Skulls_t skull = creature->getSkull();
		if (skull < SKULL_WHITE) continue;

		auto tpos = creature->getPosition();
		if (tpos.z != bot.currentPos.z) continue;

		auto tTile = g_game().map.getTile(tpos);
		if (tTile && tTile->hasFlag(TILESTATE_PROTECTIONZONE)) continue;

		// Level-based ignore: if bot outlevels PKer by 6x+, skip entirely
		int32_t pkerLevel = p->getLevel();
		int32_t botLevel = player->getLevel();
		if (pkerLevel > 0 && botLevel >= pkerLevel * 6) continue;

		uint32_t cid = creature->getID();

		// Post-combat immunity: skip recently fought targets (120s cooldown)
		if (vigFoughtId > 0 && cid == vigFoughtId && now - vigFoughtTime < 120000) continue;

		// Already seen?
		if (bot.seenPKers.count(cid)) continue;

		// 5% vigilante roll
		if (uniform_random(1, 20) == 1) {
			if (!startVigilante(bot, player, p)) continue;
			return;
		} else {
			bot.seenPKers[cid] = now;
		}
	}

	// Clean up seenPKers: remove entries for PKers who left visible range 60s+ ago
	for (auto it = bot.seenPKers.begin(); it != bot.seenPKers.end(); ) {
		auto pker = g_game().getCreatureByID(it->first);
		bool visible = false;
		if (pker && !pker->isRemoved()) {
			auto ppos = pker->getPosition();
			int32_t d = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(ppos.x)),
								 std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(ppos.y)));
			visible = (d <= 7 && ppos.z == bot.currentPos.z);
		}
		if (visible) {
			it->second = now;
			++it;
		} else if (now - it->second > 60000) {
			it = bot.seenPKers.erase(it);
		} else {
			++it;
		}
	}
}

// ============================================================================
// Random PK (Phase 3)
// ============================================================================

namespace {
	// [PVP_SKIP] random_pk_level: candidates the victim level floor removed, logged once a minute.
	uint32_t s_randomPkLevelSkips = 0;
	int64_t s_randomPkLevelLogMs = 0;
}

void BotEngine::checkRandomPK(BotState& bot) {
	if (s_randomPkLevelSkips > 0 && OTSYS_TIME() - s_randomPkLevelLogMs >= 60000) {
		s_randomPkLevelLogMs = OTSYS_TIME();
		botlog::debug("[PVP_SKIP] reason=random_pk_level skipped={} minLevel={}", s_randomPkLevelSkips,
			g_configManager().getNumber(BOT_RANDOM_PK_MIN_VICTIM_LEVEL));
		s_randomPkLevelSkips = 0;
	}
	if (inHumanLedParty(bot)) { // #91 follow-up: no self-initiated PvP in a human-led party
		const int64_t now = OTSYS_TIME();
		auto& last = s_pvpSkipLogMs[bot.guid];
		if (now - last >= 30000) {
			last = now;
			botlog::debug("[PVP_SKIP] reason=human_party bot='{}' site=random_pk target='-' state={}", bot.name, botStateName(bot.state));
		}
		return;
	}
	if (s_debugPinned.count(bot.guid) > 0) return; // pinned: no self-initiated PvP (#124)
	if (eventLureBusy(bot.guid)) return; // v4 (#31): a cake lurer with a golem on the hook starts no PvP
	auto player = bot.getPlayer();
	if (!player || bot.state != BotAIState::IDLE) return;
	if (starterIslandPeace(bot, bot.currentPos, "random_pk")) return;

	int64_t now = OTSYS_TIME();

	// Don't PK within 60s of dying
	if (bot.lastDeathTime > 0 && now - bot.lastDeathTime < 60000) return;

	// Cooling down: a pz-locked bot (just fought) doesn't start a new PK — it chills until clear.
	if (player->isPzLocked()) return;

	// Don't PK from PZ
	auto myTile = g_game().map.getTile(bot.currentPos);
	if (myTile && myTile->hasFlag(TILESTATE_PROTECTIONZONE)) return;

	// 5% skull cap: skip if >=5% of active bots already have any skull (white or higher)
	uint32_t skulled = 0, active = 0;
	for (const auto& b : bots_) {
		if (!b.active || b.resident) continue;
		active++;
		auto p = b.getPlayer();
		if (p && p->getSkull() >= SKULL_WHITE) skulled++;
	}
	if (active > 0 && skulled * 100 >= active * 5) return;

	// Skip if bot is 1 kill away from red or black skull in any timeframe
	{
		double dayKills = 0, weekKills = 0, monthKills = 0;
		const bool expert = botcompat::expertPvpOn();
		auto killTime = time(nullptr);
		for (const auto& kill : player->unjustifiedKills) {
			auto diff = killTime - kill.time;
			const double share = expert ? kill.weight : 1.0;
			if (diff <= (expert ? 24 : 4) * 60 * 60) dayKills += share;
			if (diff <= 7 * 24 * 60 * 60) weekKills += share;
			if (diff <= 30 * 24 * 60 * 60) monthKills += share;
		}
		int32_t dayRed = g_configManager().getNumber(DAY_KILLS_TO_RED);
		int32_t weekRed = g_configManager().getNumber(WEEK_KILLS_TO_RED);
		int32_t monthRed = g_configManager().getNumber(MONTH_KILLS_TO_RED);

		bool oneFromRed = player->getSkull() < SKULL_RED &&
			(dayKills >= dayRed - 1 || weekKills >= weekRed - 1 || monthKills >= monthRed - 1);
		bool oneFromBlack = player->getSkull() < SKULL_BLACK &&
			(dayKills >= 2 * dayRed - 1 || weekKills >= 2 * weekRed - 1 || monthKills >= 2 * monthRed - 1);

		if (oneFromRed || oneFromBlack) {
			// 1/100 override chance — still PK despite being close to skull upgrade
			if (uniform_random(1, 100) != 1) {
				return; // 99% skip
			}
		}
	}

	// Post-combat PK immunity: don't re-engage recently fought targets
	uint32_t pkFoughtId = 0; int64_t pkFoughtTime = 0;
	{ auto fi = s_lastFoughtCreature.find(bot.guid);
	  if (fi != s_lastFoughtCreature.end()) { pkFoughtId = fi->second;
	    auto ei = s_lastCombatExitTime.find(bot.guid);
	    pkFoughtTime = ei != s_lastCombatExitTime.end() ? ei->second : 0; } }

	// Find random target from spectators — uses cached spectators (target selection cadence, 600ms TTL).
	refreshSpectatorCacheIfStale(bot);
	std::vector<std::shared_ptr<Player>> candidates;
	for (uint32_t pid : bot.cachedPlayerIds) {
		auto creature = g_game().getCreatureByID(pid);
		if (!creature) continue;
		if (creature->getID() == player->getID()) continue;
		if (creature->isRemoved() || creature->getHealth() <= 0) continue;
		auto p = creature->getPlayer();
		if (!p) continue;
		if (p->getGroup() && p->getGroup()->access) continue;
		// No-PvP worlds: never pick a real player (the damage is refused anyway; the walls are not).
		if (!p->isBotPlayer() && botcompat::worldIsNoPvp()) continue;
		if (gangIsRecentAlly(bot.guid, p->getGUID())) continue; // never PK a recent gang-mate
		if (guildPvpRefused(bot, p, "random_pk")) continue; // #79: never a guild ally (enemies stay candidates)
		auto tpos = creature->getPosition();
		if (tpos.z != bot.currentPos.z) continue;
		auto tTile = g_game().map.getTile(tpos);
		if (tTile && tTile->hasFlag(TILESTATE_PROTECTIONZONE)) continue;
		// Post-combat immunity: skip recently fought targets (120s cooldown)
		if (pkFoughtId > 0 && creature->getID() == pkFoughtId && now - pkFoughtTime < 120000) continue;
		// Victim level floor, players and bots alike (0 = no floor).
		if (static_cast<int64_t>(p->getLevel()) < g_configManager().getNumber(BOT_RANDOM_PK_MIN_VICTIM_LEVEL)) {
			s_randomPkLevelSkips++;
			continue;
		}
		candidates.push_back(p);
	}
	if (candidates.empty()) return;

	// Pick random target and roll appropriate chance
	auto& target = candidates[uniform_random(0, static_cast<int>(candidates.size()) - 1)];
	bool isBot = target->isBotPlayer();
	int32_t chance = isBot ? 4000 : 400;
	if (uniform_random(1, chance) != 1) return;

	// Enter PK_ATTACK
	if (!botcompat::preparePvp(player, target, botpvp::Intent::Focus)) return;
	if (!botcompat::expertPvpOn()) player->setSecureMode(false);
	bot.state = BotAIState::PK_ATTACK;
	bot.pkTarget = target->getID();
	bot.combatStartTime = now;
	bot.lastCombatProgress = now;
	bot.combatHpCheckTime = now;
	bot.combatHpBaseline = 0;
	bot.combatStalemateCount = 0;
	bot.hasWalkTarget = false;
	bot.currentPOI = nullptr;
	bot.pvpManaSpent = 0;
	bot.preCombatPos = bot.currentPos;
	bot.hasPCPos = true;

	// Clear return walk on new PK entry
	s_returnPos.erase(bot.guid);
	s_returnStartTime.erase(bot.guid);

	castLog(bot, fmt::format("RANDOM PK: Targeting {} ({})",
		target->getName(), isBot ? "bot" : "player"));
}


// ============================================================================
// #358: in-combat support spells -- focus, crippling, pull and party buffs
// ============================================================================
//
// Every spell here is a stock canary spell cast through the stock path (botSaySpell ->
// playerSaySpell): own cooldown, group + secondary group, mana and level all enforced by the server.
// The engine only decides WHEN, with one rule per spell:
//   EK  utamo tempo (Protector)        hp <= 50 % and >= 2 monsters adjacent (or a PvP target)
//   EK  utito tempo (Blood Rage)       hp >= 70 % and (>= 2 adjacent, a target with more max hp than
//                                      the bot, or a PvP target)
//   RP  utito tempo san (Sharpshooter) PvE, hp >= 90 % and no monster adjacent (it locks the healing
//                                      group and paralyses for 10 s: potions only), target at range >= 2,
//                                      and (>= 3 monsters near it, or a tough target)
//   RP  utevo grav san (Divine Empowerment) party hunt, still >= 1.5 s, >= 3 monsters within 5, in fight,
//                                      mana after it >= 50 %, 3x3 free of PZ/house/depot/stairs/teleport
//   RP  exana amp res (Divine Dazzle)  PvE, >= 2 ranged monsters within 6, no reward boss on screen
//   EK  exeta amp res (Chivalrous Challenge) same rule as Divine Dazzle (level 150)
//       pulls are not repeated while the last one runs (12-16 s), whatever the spell cooldown
//   MS  exori moe (Expose Weakness)    PvE, >= 3 monsters within 3 of the target, or a tough target
//   MS  exori kor (Sap Strength)       PvE, hp < 70 % and >= 2 monsters adjacent (wins over Expose)
//   MK  exori mas res (Balanced Brawl) PvE, >= 2 ranged monsters within 6, target within 4, faced
//   MS/ED/RP/EK utori/utura/utamo/utito mas sio: in a party with >= 2 members within 7 tiles, every
//                                      115 s (the buff lasts 120 s; the monk keeps its utevo mas sio)
// Focus buffs (Blood Rage / Protector / Sharpshooter) are tracked per bot so one is not recast
// while it runs; the script's own AttrSubId_t::BloodRageProtector swap does the rest.
// Telemetry: [SPELL_CASTS] (10 min, every engine cast) + [COMBAT_BUFF] per cast on watched bots.
namespace {
struct CombatBuffState {
	int64_t nextEvalMs = 0;
	int64_t focusUntilMs = 0;
	uint8_t focusKind = 0; // 1 blood rage, 2 protector, 3 sharpshooter
	int64_t crippleUntilMs = 0;
	int64_t partyBuffNextMs = 0;
	int64_t pullUntilMs = 0; // a pull (dazzle / chivalrous challenge / balanced brawl) is running
	Position stillPos;       // Divine Empowerment: where the bot has stood since stillSinceMs
	int64_t stillSinceMs = 0;
	int64_t empowerCheckMs = 0; // [DIVINE_EMP] check: read the damage bonus back once, ~1 s after the cast
	// #378: the last Divine Empowerment cast, on the engine clock (OTSYS_TIME) and on the monotonic clock
	// (botMonoMs), for the [DIVINE_EMP] gapMs / monoGapMs telemetry only (0 = none yet).
	int64_t empowerLastMs = 0;
	int64_t empowerLastMonoMs = 0;
};
std::unordered_map<uint32_t, CombatBuffState> s_combatBuff;
constexpr int64_t COMBAT_BUFF_EVAL_MS = 1000;
constexpr int64_t PARTY_BUFF_RECAST_MS = 115000;
// Divine Empowerment (utevo grav san): the paladin must have stood on one tile this long, with this many
// monsters within 5, and keep half its mana bar after the 500 mana.
constexpr int64_t DIVINE_EMPOWERMENT_STILL_MS = 1500;
constexpr int32_t DIVINE_EMPOWERMENT_MIN_MONSTERS = 3;

// The 3x3 the spell fills with owned ITEM_DIVINE_EMPOWERMENT for 5 s (divine_empowerment.lua): refuse when
// any of it is a protection zone, a house, a depot / mailbox / trash / bed, stairs or a teleport -- the
// items would sit on furniture someone uses, or the tile is one the paladin is about to leave anyway.
bool divineEmpowermentAreaOk(const Position& me) {
	for (int32_t dx = -1; dx <= 1; ++dx) {
		for (int32_t dy = -1; dy <= 1; ++dy) {
			const auto tile = g_game().map.getTile(static_cast<uint16_t>(me.x + dx), static_cast<uint16_t>(me.y + dy), me.z);
			if (!tile) continue; // no tile: the script skips it too
			if (tile->getHouse()) return false;
			if (tile->hasFlag(TILESTATE_PROTECTIONZONE | TILESTATE_FLOORCHANGE | TILESTATE_TELEPORT | TILESTATE_DEPOT
			                  | TILESTATE_MAILBOX | TILESTATE_TRASHHOLDER | TILESTATE_BED)) {
				return false;
			}
		}
	}
	return true;
}

int32_t buffCheb(const Position& a, const Position& b) {
	return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)),
		std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
}
} // namespace

bool BotEngine::tryCombatBuff(BotState& bot, const std::shared_ptr<Creature>& target) {
	auto player = bot.getPlayer();
	if (!player || !target || target->isRemoved()) return false;
	const int64_t now = OTSYS_TIME();
	auto& st = s_combatBuff[bot.guid];
	if (now < st.nextEvalMs) return false;
	st.nextEvalMs = now + COMBAT_BUFF_EVAL_MS;

	if (player->hasCondition(CONDITION_PACIFIED)) return false; // just used stairs: the server refuses it

	const uint8_t baseVoc = getBaseVocation(bot.vocationId);
	const bool pvp = target->getPlayer() != nullptr;
	const Position me = player->getPosition();
	// [DIVINE_EMP] closed loop: the wheel's onThink has had a second to apply the bonus (fork branch in
	// player_wheel.cpp). Acceptance: dmgBonus=8 with sameTile=1; dmgBonus=0 there = the bonus never reaches bots.
	if (st.empowerCheckMs != 0 && now >= st.empowerCheckMs) {
		st.empowerCheckMs = 0;
		botlog::debug("[DIVINE_EMP] check bot='{}' dmgBonus={} sameTile={}", bot.name,
			botcompat::wheel(player).getMajorStatConditional("Divine Empowerment", WheelMajor_t::DAMAGE), me == st.stillPos ? 1 : 0);
	}
	const Position tp = target->getPosition();
	if (tp.z != me.z) return false;
	const int32_t hpPct = player->getMaxHealth() > 0
		? static_cast<int32_t>(static_cast<int64_t>(player->getHealth()) * 100 / player->getMaxHealth()) : 100;
	const bool tough = !pvp && target->getMaxHealth() > player->getMaxHealth();

	int32_t adjacent = 0, nearTarget = 0, ranged = 0, near5 = 0;
	bool rewardBoss = false;
	for (const auto& c : Spectators().find<Monster>(me, false, 7, 7, 5, 5)) {
		const auto m = c ? c->getMonster() : nullptr;
		if (!m || m->isRemoved() || m->getHealth() <= 0 || m->getMaster()) continue;
		if (m->isRewardBoss()) rewardBoss = true;
		const Position mp = m->getPosition();
		if (mp.z != me.z) continue;
		const int32_t d = buffCheb(me, mp);
		if (d <= 1) ++adjacent;
		if (buffCheb(tp, mp) <= 3) ++nearTarget;
		if (d <= 5) ++near5;
		const auto mt = m->getMonsterType();
		// The pull reaches only what the caster can see; behind a wall it fails with a puff.
		if (mt && mt->info.targetDistance > 1 && d <= 6 && g_game().isSightClear(me, mp, true)) ++ranged;
	}

	// Registry entry when castable now: vocation, level, cooldowns (own, group, secondary), mana
	// within the attack reserve (a buff never eats the heal mana).
	auto ready = [&](const char* words) -> std::shared_ptr<InstantSpell> {
		auto sp = g_spells().getInstantSpell(words);
		if (!sp) return nullptr;
		if (!sp->getVocMap().contains(player->getVocationId())) return nullptr;
		if (player->getLevel() < sp->getLevel()) return nullptr;
		if (player->hasCondition(CONDITION_SPELLCOOLDOWN, sp->getSpellId())) return nullptr;
		if (player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, sp->getGroup())) return nullptr;
		const SpellGroup_t sec = sp->getSecondaryGroup();
		if (sec != SPELLGROUP_NONE && player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, sec)) return nullptr;
		const uint32_t cost = sp->getManaCost(player);
		if (player->getMana() < cost || !attackManaOk(player, cost)) return nullptr;
		return sp;
	};
	auto cast = [&](const char* words, const char* why) -> bool {
		std::string w = words;
		if (botSaySpell(player, w) != TALKACTION_BREAK) return false;
		player->saySpell(TALKTYPE_SAY, words, false);
		castLog(bot, fmt::format("BUFF: {} ({})", words, why));
		if (bot.verboseLog || player->getCastViewerCount() > 0) {
			botlog::debug("[COMBAT_BUFF] bot='{}' voc={} spell='{}' why={} hp={}% adj={} nearTarget={} ranged={} pvp={}",
				bot.name, baseVoc, words, why, hpPct, adjacent, nearTarget, ranged, pvp ? 1 : 0);
		}
		return true;
	};

	// --- party buff: one per vocation, refreshed before it runs out ---
	if (baseVoc != BOT_BASE_VOC_MONK && now >= st.partyBuffNextMs) {
		if (const auto party = player->getParty()) {
			int32_t inRange = 0;
			auto count = [&](const std::shared_ptr<Player>& m) {
				if (!m || m.get() == player.get() || m->isRemoved() || m->getHealth() <= 0) return;
				const Position mp = m->getPosition();
				if (mp.z == me.z && buffCheb(me, mp) <= 7) ++inRange;
			};
			count(party->getLeader());
			for (const auto& m : party->getMembers()) count(m);
			const char* pw = baseVoc == 1 ? "utori mas sio" : baseVoc == 2 ? "utura mas sio"
			               : baseVoc == 3 ? "utamo mas sio" : baseVoc == 4 ? "utito mas sio" : nullptr;
			if (pw && inRange >= 2 && ready(pw) && cast(pw, "party")) {
				st.partyBuffNextMs = now + PARTY_BUFF_RECAST_MS;
				return true;
			}
		}
	}

	switch (baseVoc) {
		case 4: { // EK
			if (hpPct <= 50 && (adjacent >= 2 || pvp) && !(st.focusKind == 2 && now < st.focusUntilMs)) {
				if (ready("utamo tempo") && cast("utamo tempo", "low_hp")) {
					st.focusKind = 2;
					st.focusUntilMs = now + 13000;
					return true;
				}
			}
			if (!pvp && ranged >= 2 && !rewardBoss && now >= st.pullUntilMs && ready("exeta amp res")
			    && cast("exeta amp res", "ranged")) {
				st.pullUntilMs = now + 12000;
				return true;
			}
			if (hpPct >= 70 && (adjacent >= 2 || tough || pvp) && now >= st.focusUntilMs) {
				if (ready("utito tempo") && cast("utito tempo", pvp ? "pvp" : adjacent >= 2 ? "pack" : "tough")) {
					st.focusKind = 1;
					st.focusUntilMs = now + 10000;
					return true;
				}
			}
			break;
		}
		case 3: { // RP
			// Divine Empowerment (owner 2026-12-01): party hunts only, standing still in a fight with several
			// monsters, half the mana bar left after it, never where the 3x3 of items would matter. The bonus
			// (+8 % damage while on an owned tile, 5 s) reaches a bot through divineEmpowermentStage
			// (player_wheel.cpp, fork). It is the caster's own bonus: party members on the tiles get nothing.
			if (me != st.stillPos) {
				st.stillPos = me;
				st.stillSinceMs = now;
			}
			// #378: the same gates in order, each failing one named for [SPELL_SKIP] (party context only:
			// outside a party hunt the spell is not this bot's to cast). Below its level and its own server
			// cooldown are silent. One gap in the round-1 test was 27.4 s against the 32 s registered
			// cooldown. Not a bug: the server's cooldown IS the engine's rate (owner rule) and it subtracts
			// wheel, augment and weapon-proficiency reductions (spells.cpp applyCooldownConditions;
			// proficiencies.json has a -4 s perk for spell 268). The [DIVINE_EMP] cast line carries
			// serverCdMs (what the server applied) and gapMs / monoGapMs so a live test can check that every
			// gap is >= serverCdMs; a gap below it is a finding.
			static constexpr const char* DE_WORDS = "utevo grav san";
			if (!pvp && (bot.partyHuntId > 0 || (player->getParty() && bot.state == BotAIState::HUNTING))) {
				const auto deSp = g_spells().getInstantSpell(DE_WORDS);
				const int64_t baseCd = deSp ? static_cast<int64_t>(deSp->getCooldown()) : 32000;
				const int64_t mono = botMonoMs();
				const char* deWhy = nullptr;
				std::shared_ptr<InstantSpell> sp;
				if (!deSp || player->getLevel() < deSp->getLevel()
				    || player->hasCondition(CONDITION_SPELLCOOLDOWN, deSp->getSpellId())) {
					// not available / the server's own cooldown: silent
				} else if (now - st.stillSinceMs < DIVINE_EMPOWERMENT_STILL_MS) {
					deWhy = "not_still";
				} else if (near5 < DIVINE_EMPOWERMENT_MIN_MONSTERS) {
					deWhy = "few_monsters";
				} else if (!player->hasCondition(CONDITION_INFIGHT)) {
					deWhy = "not_in_fight";
				} else if (!divineEmpowermentAreaOk(me)) {
					deWhy = "area";
				} else if (!(sp = ready(DE_WORDS))) {
					deWhy = player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, deSp->getGroup()) ? nullptr : "mana";
				} else if (static_cast<int64_t>(player->getMana()) - sp->getManaCost(player) < static_cast<int64_t>(player->getMaxMana()) / 2) {
					deWhy = "mana_half";
				} else if (cast(DE_WORDS, "party_still")) {
					const int64_t gap = st.empowerLastMs != 0 ? now - st.empowerLastMs : -1;
					const int64_t monoGap = st.empowerLastMonoMs != 0 ? mono - st.empowerLastMonoMs : -1;
					st.empowerLastMs = now;
					st.empowerLastMonoMs = mono;
					st.empowerCheckMs = now + 1000;
					const auto cdc = player->getCondition(CONDITION_SPELLCOOLDOWN, CONDITIONID_DEFAULT, deSp->getSpellId());
					// gapMs / monoGapMs: since this bot's previous cast (-1 = first); serverCdMs: the cooldown
					// the server applied (baseCdMs minus its reductions). Acceptance: gapMs >= previous serverCdMs - 100.
					botlog::debug("[DIVINE_EMP] cast bot='{}' lvl={} mana={}/{} near5={} party={} gapMs={} monoGapMs={} serverCdMs={} baseCdMs={}",
						bot.name, player->getLevel(), player->getMana(), player->getMaxMana(), near5, bot.partyHuntId, gap, monoGap,
						cdc ? cdc->getDuration() : -1, baseCd);
					return true;
				} else {
					deWhy = "server_refused";
				}
				if (deWhy) {
					if (const uint32_t n = botSpellSkipDue(DE_WORDS, deWhy)) {
						botlog::debug("[SPELL_SKIP] spell='{}' why={} n={} bot='{}' lvl={} voc=3 near5={} stillMs={} inFight={} mana={}/{} sinceLastMs={} monoSinceLastMs={} baseCdMs={} party={} state={}",
							DE_WORDS, deWhy, n, bot.name, player->getLevel(), near5, now - st.stillSinceMs,
							player->hasCondition(CONDITION_INFIGHT) ? 1 : 0, player->getMana(), player->getMaxMana(),
							st.empowerLastMs != 0 ? now - st.empowerLastMs : -1, st.empowerLastMonoMs != 0 ? mono - st.empowerLastMonoMs : -1,
							baseCd, bot.partyHuntId, botStateName(bot.state));
					}
				}
			}
			if (!pvp && hpPct >= 90 && adjacent == 0 && buffCheb(me, tp) >= 2 && (nearTarget >= 3 || tough) && now >= st.focusUntilMs) {
				if (ready("utito tempo san") && cast("utito tempo san", nearTarget >= 3 ? "pack" : "tough")) {
					st.focusKind = 3;
					st.focusUntilMs = now + 10000;
					return true;
				}
			}
			if (!pvp && ranged >= 2 && !rewardBoss && now >= st.pullUntilMs && ready("exana amp res")
			    && cast("exana amp res", "ranged")) {
				st.pullUntilMs = now + 12000;
				return true;
			}
			break;
		}
		case 1: { // MS (crippling group: one of the two every 12 s)
			if (pvp || now < st.crippleUntilMs) break;
			if (hpPct < 70 && adjacent >= 2 && ready("exori kor") && cast("exori kor", "low_hp")) {
				st.crippleUntilMs = now + 16000;
				return true;
			}
			if ((nearTarget >= 3 || tough) && ready("exori moe") && cast("exori moe", nearTarget >= 3 ? "pack" : "tough")) {
				st.crippleUntilMs = now + 16000;
				return true;
			}
			break;
		}
		case BOT_BASE_VOC_MONK: {
			if (!pvp && ranged >= 2 && buffCheb(me, tp) <= 4 && now >= st.pullUntilMs && ready("exori mas res")) {
				Direction dir = getDirectionTo(me, tp);
				if (dir > DIRECTION_WEST) { // a player faces a cardinal only (same rule as castSpell)
					const int_fast32_t dx = Position::getOffsetX(me, tp);
					const int_fast32_t dy = Position::getOffsetY(me, tp);
					dir = std::abs(dx) >= std::abs(dy) ? (dx < 0 ? DIRECTION_EAST : DIRECTION_WEST)
					                                   : (dy > 0 ? DIRECTION_NORTH : DIRECTION_SOUTH);
				}
				botTurn(player, dir);
				if (cast("exori mas res", "ranged")) {
					st.pullUntilMs = now + 16000;
					return true;
				}
			}
			break;
		}
		default:
			break;
	}
	return false;
}

// ============================================================================
// Expert PvP telemetry: damage bots do to players
// ============================================================================

void BotEngine::onBotPvpHit(const std::shared_ptr<Player>& self, const std::shared_ptr<Player>& target, int32_t points) {
	if (!self || !target || self == target || points <= 0) return;
	const uint32_t guid = self->getGUID();
	const auto idx = guidToIndex_.find(guid);
	const BotAIState state = idx != guidToIndex_.end() ? bots_[idx->second].state : BotAIState::IDLE;
	const char* site = s_gangByGuid.count(guid) > 0 ? "gang"
		: isAssistFighting(guid) ? "assist"
		: self->isInWar(target) ? "war"
		: state == BotAIState::PK_ATTACK ? "pk"
		: state == BotAIState::PARTY ? "party"
		: self->getPvpMode() == PVP_MODE_YELLOW_HAND ? "vigilante" : "defence";
	const int64_t now = OTSYS_TIME();
	auto& tally = pvpHits_[(static_cast<uint64_t>(guid) << 32) | target->getGUID()];
	if (tally.hits > 0 && std::string_view(tally.site) != site) {
		botlog::debug("[EXPERTPVP] hit bot={} target={} site={} dmg={} hits={}", tally.bot, tally.target, tally.site, tally.damage, tally.hits);
		tally = {};
	}
	if (tally.hits == 0) {
		tally.bot = self->getName();
		tally.target = target->getName();
		tally.site = site;
		tally.sinceMs = now;
	}
	tally.damage += points;
	tally.hits++;
}

bool BotEngine::areRaidMates(uint32_t guidA, uint32_t guidB) const {
	const auto a = s_gangByGuid.find(guidA);
	const auto b = s_gangByGuid.find(guidB);
	return (a != s_gangByGuid.end() && b != s_gangByGuid.end() && a->second == b->second) || areBossRaidMates(guidA, guidB);
}

void BotEngine::flushBotPvpHits(int64_t now) {
	for (auto it = pvpHits_.begin(); it != pvpHits_.end();) {
		const auto& tally = it->second;
		if (now - tally.sinceMs < 10000) {
			++it;
			continue;
		}
		botlog::debug("[EXPERTPVP] hit bot={} target={} site={} dmg={} hits={}", tally.bot, tally.target, tally.site, tally.damage, tally.hits);
		it = pvpHits_.erase(it);
	}
}
