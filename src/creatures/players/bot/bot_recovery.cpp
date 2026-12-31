/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_recovery.cpp — #99 recovery rules: fruitless fights and death loops.
//
// FRUITLESS FIGHT. A fight is the run of ticks in which the bot has a target, closed by an 8 s
// gap with none. Progress is a target reaching a NEW HP low (a heal back up and the same hit again
// is not progress) or a kill. Sixty seconds without progress drops the fight:
//   - hunt:   the target type is avoided for 30 min, and the bot leaves along a patrol waypoint
//             the pathfinder accepts, at least 10 sqm from the target. If every target type of the
//             script is now avoided, the hunt is aborted.
//   - pk / combat (PvP): the caller's exitPK / exitCombat, which walk back to the pre-combat tile.
// That is the knight-vs-ghosts case (ghosts are 100 % physical immune): the per-target 10 s rule
// drops one ghost and the next one is picked up, forever. This rule spans the whole fight.
//
// DEATH LOOP. Every death records the creature type that was killing the bot and where. A second
// death to the same type inside 30 min makes the bot avoid that type for 30 min, marks both death
// spots, and aborts the hunt it would otherwise resume after the respawn. Hunt selection (live and
// the virtual twin) skips scripts that target an avoided type or patrol within 10 sqm of a marked
// spot.
//
// Everything is per bot and engine-lifetime (a reload forgets it, which is fine for 30-min rules).
// Telemetry: [FRUITLESS] drop|leave, [DEATHLOOP] record|avoid|abort|skip.
// #8 adds the cheap first line of defence, botCanHurt: a monster nothing the bot carries or casts
// can damage is never picked, never kept, and never attacked as a blocker ([IMMUNE_SKIP]); a hunt
// with a target type the bot cannot hurt is not offered (scriptTargetsHurtable, [IMMUNE_HUNT]); and
// a solo hunter boxed in by such monsters leaves the hunt (immuneBoxNoteTry/Exit, [IMMUNE_BOXED]).
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

namespace {
	std::string lowerName(const std::string& n) {
		std::string s = n;
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}

	int32_t cheb2d(const Position& a, const Position& b) {
		return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)),
		                std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
	}
}

void BotEngine::fightProgressReset(uint32_t guid) {
	s_fightProgress.erase(guid);
}

void BotEngine::fightProgressKill(uint32_t guid) {
	auto it = s_fightProgress.find(guid);
	if (it != s_fightProgress.end()) it->second.lastProgressMs = OTSYS_TIME();
}

// Called every tick the bot is fighting `target`. Returns true exactly once, when the fight has
// gone FRUITLESS_MS without progress; the caller drops it.
bool BotEngine::fightProgressTick(BotState& bot, const std::shared_ptr<Creature>& target, const char* kind) {
	if (!target) return false;
	const int64_t now = OTSYS_TIME();
	auto& fp = s_fightProgress[bot.guid];
	if (fp.engagedSinceMs == 0 || now - fp.lastEngagedMs > FIGHT_OVER_GAP_MS) {
		fp = FightProgress {};
		fp.engagedSinceMs = now;
		fp.lastProgressMs = now;
	}
	fp.lastEngagedMs = now;

	const uint32_t id = target->getID();
	const int32_t hp = target->getHealth();
	auto it = fp.lowHp.find(id);
	if (it == fp.lowHp.end()) {
		fp.lowHp.emplace(id, hp); // a fresh target is not progress by itself
	} else if (hp < it->second) {
		it->second = hp;
		fp.lastProgressMs = now;
	}
	if (now - fp.lastProgressMs < FRUITLESS_MS) return false;

	const int32_t hpPct = target->getMaxHealth() > 0 ? hp * 100 / target->getMaxHealth() : 100;
	botlog::debug("[FRUITLESS] drop guid={} name='{}' kind={} target='{}' hp={}% fightMs={} noProgressMs={} targets={}",
		bot.guid, bot.name, kind, target->getName(), hpPct, now - fp.engagedSinceMs, now - fp.lastProgressMs,
		fp.lowHp.size());
	castLogError(bot, fmt::format("FRUITLESS: no progress on {} for {}s, dropping the fight",
		target->getName(), (now - fp.lastProgressMs) / 1000));
	if (target->getMonster()) {
		avoidCreatureType(bot.guid, target->getName(), now + DEATH_AVOID_MS, "fruitless");
	}
	s_fightProgress.erase(bot.guid);
	return true;
}

void BotEngine::avoidCreatureType(uint32_t guid, const std::string& name, int64_t untilMs, const char* why) {
	auto& m = s_avoidType[guid];
	auto& until = m[lowerName(name)];
	until = std::max(until, untilMs);
	botlog::debug("[DEATHLOOP] avoid guid={} type='{}' why={} forSec={}", guid, lowerName(name), why,
		(untilMs - OTSYS_TIME()) / 1000);
}

// #8: can this bot take HP off `target` at all? A knight against Ghosts (ghost.lua: physical 100 %)
// hit for 0 with its weapon and every one of its spells (all physical), yet picked them as targets
// and, as the stuck detector's "blocker", attacked one in place: with chaseMode the attack is a
// follow (Player::setAttackedCreature -> setFollowCreature), whose path update replaces the walk
// queue (Creature::goToFollowCreature -> startAutoWalk), so the bot stood glued to the ghost while
// WP_RECOVER re-planned around it (hunt 54, 2026-12-01: 8 min at one tile).
// True when the auto-attack (weapon / ammo / wand / fists, physical part or element part) does any
// damage, or when an attack spell the bot would cast does (the spell selectors skip resist >= 50).
// Players and non-monsters: always true (PvP has its own rules). False logs [IMMUNE_SKIP], at most
// once per bot per IMMUNE_LOG_EVERY_MS with the skips counted in between.
namespace {
	constexpr int64_t IMMUNE_LOG_EVERY_MS = 30000;
	struct ImmuneLog {
		int64_t lastMs = 0;
		uint32_t skips = 0;
	};
	std::unordered_map<uint32_t, ImmuneLog> s_immuneLog; // only this TU touches it

	constexpr uint16_t hurtBit(CombatType_t t) {
		return static_cast<uint16_t>(1u << static_cast<uint32_t>(t));
	}

	// The profile against one resist lookup (live creature or MonsterType): the same two thresholds
	// botCanHurt has always used.
	template <typename ResistFn>
	bool profileHurts(const BotHurtProfile& p, ResistFn&& resist) {
		if (p.any) return true;
		for (uint32_t i = 0; i < static_cast<uint32_t>(COMBAT_COUNT); ++i) {
			const uint16_t bit = static_cast<uint16_t>(1u << i);
			if (!((p.auto100 | p.spell50) & bit)) continue;
			const int32_t r = resist(static_cast<CombatType_t>(i));
			if ((p.auto100 & bit) && r < 100) return true;
			if ((p.spell50 & bit) && r < 50) return true;
		}
		return false;
	}

	// Type-level twin of getElementResistance (no per-instance m_isImmune: that is a scripted state).
	int32_t typeResist(const MonsterType& mt, CombatType_t t) {
		if (static_cast<uint32_t>(t) < static_cast<uint32_t>(COMBAT_COUNT) && mt.info.m_damageImmunities[static_cast<size_t>(t)]) {
			return 100;
		}
		const auto it = mt.info.elementMap.find(t);
		return it != mt.info.elementMap.end() ? it->second : 0;
	}
}

BotHurtProfile BotEngine::botHurtProfile(const BotState& bot, const std::shared_ptr<Player>& player, bool spells) const {
	BotHurtProfile p;
	if (!player) {
		p.any = true; // nothing to judge by: never filter on a guess
		return p;
	}
	auto add = [&p](uint16_t& set, CombatType_t t) {
		if (t == COMBAT_NONE || static_cast<uint32_t>(t) >= static_cast<uint32_t>(COMBAT_COUNT)) {
			p.any = true;
		} else {
			set |= hurtBit(t);
		}
	};
	const auto item = player->getWeapon();
	const auto weapon = item ? g_weapons().getWeapon(item) : nullptr;
	if (item && item->getWeaponType() == WEAPON_WAND) {
		if (!weapon) {
			p.any = true;
		} else {
			add(p.auto100, weapon->getElementType());
		}
	} else {
		p.auto100 |= hurtBit(COMBAT_PHYSICALDAMAGE);
		if (weapon && weapon->getElementType() != COMBAT_NONE && weapon->getElementDamageValue() > 0) {
			add(p.auto100, weapon->getElementType());
		}
	}
	const uint8_t baseVoc = getBaseVocation(bot.vocationId);
	if (spells && !p.any && baseVoc < BOT_VOC_SLOTS) {
		const int32_t level = static_cast<int32_t>(player->getLevel());
		for (const auto* list : { &resolvedSingleSpells_[baseVoc], &resolvedAoeSpells_[baseVoc] }) {
			for (const auto& sp : *list) {
				if (static_cast<int32_t>(sp.level) > level) continue;
				if (sp.level > 0 && sp.level < 10 && level >= 10) continue; // the selectors skip these too
				add(p.spell50, sp.combatType);
			}
		}
	}
	return p;
}

bool BotEngine::botCanHurt(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Creature>& target,
	const char* site) {
	if (!player || !target || !target->getMonster()) return true;
	auto resist = [&](CombatType_t t) { return getElementResistance(target, t); };
	// The auto-attack decides almost every monster; the spell lists are walked only when it fails.
	if (profileHurts(botHurtProfile(bot, player, false), resist)) return true;
	if (profileHurts(botHurtProfile(bot, player, true), resist)) return true;

	const uint8_t baseVoc = getBaseVocation(bot.vocationId);
	const auto item = player->getWeapon();
	auto& lg = s_immuneLog[bot.guid];
	lg.skips++;
	const int64_t now = OTSYS_TIME();
	if (now - lg.lastMs >= IMMUNE_LOG_EVERY_MS) {
		botlog::debug("[IMMUNE_SKIP] bot='{}' voc={} lvl={} site={} monster='{}' weapon='{}' skips={} hunt={}",
			bot.name, baseVoc, player->getLevel(), site ? site : "?", target->getName(),
			item ? item->getName() : std::string("fist"), lg.skips, bot.huntScriptId);
		lg.lastMs = now;
		lg.skips = 0;
	}
	return false;
}

// #8 prevention. Every target type of the script must be one the bot can hurt: one listed type it
// cannot damage is enough to box it in (hunt 54: Ghost is 1 of 16 types, and five ghosts walled a
// knight into a dead end for 10 min). Names with no MonsterType are not judged. Level gates and the
// town-agnostic pick are untouched: this only drops scripts the bot could never clear.
bool BotEngine::scriptTargetsHurtable(const BotHurtProfile& p, const HuntScript& s, bool virt) {
	if (p.any || s.targetNames.empty()) return true;
	for (const auto& name : s.targetNames) {
		const auto mt = g_monsters().getMonsterType(name, true);
		if (!mt) continue;
		if (profileHurts(p, [&](CombatType_t t) { return typeResist(*mt, t); })) continue;
		s_immuneHunt60s.excluded++;
		if (virt) s_immuneHunt60s.virt++;
		s_immuneHunt60s.byScript[s.id]++;
		return false;
	}
	return true;
}

// #406: the script's vocation_mask (hunt_scripts.csv). It used to be loaded and consulted by
// nothing, so a knight could pick the druid-only spheres (315) and be bounced by the druid
// forcefield. A property of the bot, checked right after the category filter in every pick.
// Level gates and the town-agnostic pick are untouched.
bool BotEngine::scriptVocAllows(const BotState& bot, const HuntScript& s, bool virt) {
	if (huntVocMaskAllows(s.vocationMask, getBaseVocation(bot.vocationId))) return true;
	s_vocMask60s.excluded++;
	if (virt) s_vocMask60s.virt++;
	s_vocMask60s.byScript[s.id]++;
	return false;
}

// #406 party twin: the roster is recruited before the script pick, so the leader picks only from
// scripts every roster vocation fits. vocBits = huntVocBit of each member's base vocation. The
// effective mask carries the same rules as the solo pick ("all" masks, monk via the knight bit).
bool BotEngine::scriptVocFitsParty(const HuntScript& s, uint32_t vocBits) {
	if ((vocBits & ~huntVocMaskEffective(s.vocationMask)) == 0) return true;
	s_vocMask60s.partyExcluded++;
	s_vocMask60s.byScript[s.id]++;
	return false;
}

uint32_t BotEngine::partyRosterVocBits(const BotState& leader, uint32_t ek, uint32_t ed, uint32_t ms, uint32_t rp,
	uint32_t mk) const {
	// The slots are per base vocation (PartyRoster::slotFor), so a filled slot IS that vocation; the
	// leader is added by its own vocation in case it holds no slot.
	uint32_t bits = huntVocBit(getBaseVocation(leader.vocationId));
	if (ek) bits |= huntVocBit(4);
	if (ed) bits |= huntVocBit(2);
	if (ms) bits |= huntVocBit(1);
	if (rp) bits |= huntVocBit(3);
	if (mk) bits |= huntVocBit(BOT_BASE_VOC_MONK);
	return bits;
}

// #8 safety net, one try. Called where a route recovery attempt is made again from where the bot
// stands (WP_RECOVER walk, the per-waypoint timeout skip, the path-fail skip). Counts only for a solo
// hunting bot in TRAVEL_TO / PATROLLING whose neighbours (Chebyshev 1, same floor) hold at least one
// monster it cannot hurt and none it can (a hurtable one is fought / attacked as a blocker instead).
void BotEngine::immuneBoxNoteTry(BotState& bot, const std::shared_ptr<Player>& player, const char* site) {
	if (!player || bot.state != BotAIState::HUNTING || bot.huntScriptId == 0 || bot.partyHuntId != 0
	    || (bot.huntPhase != HuntPhase::TRAVEL_TO && bot.huntPhase != HuntPhase::PATROLLING)) {
		return;
	}
	const Position at = bot.currentPos;
	uint32_t hurtable = 0;
	std::vector<std::string> types;
	auto spectators = Spectators().find<Monster>(at, false, 1, 1, 1, 1);
	for (const auto& spec : spectators) {
		auto m = spec->getMonster();
		if (!m || m->isRemoved() || m->getHealth() <= 0 || m->getPosition().z != at.z) continue;
		if (botCanHurt(bot, player, m, "boxed")) {
			hurtable++;
			break;
		}
		const std::string n = lowerName(m->getName());
		if (std::find(types.begin(), types.end(), n) == types.end()) types.push_back(n);
	}
	if (hurtable > 0 || types.empty()) {
		s_immuneBox.erase(bot.guid);
		return;
	}
	const int64_t now = OTSYS_TIME();
	auto& box = s_immuneBox[bot.guid];
	if (box.tries == 0 || box.anchor.z != at.z || cheb2d(box.anchor, at) > 1 || now - box.lastMs > IMMUNE_BOXED_GAP_MS) {
		box = ImmuneBox {};
		box.anchor = at;
		box.firstMs = now;
	}
	box.tries++;
	box.lastMs = now;
	for (auto& t : types) {
		if (std::find(box.types.begin(), box.types.end(), t) == box.types.end()) box.types.push_back(std::move(t));
	}
	if (!box.fire && box.tries >= IMMUNE_BOXED_TRIES && now - box.firstMs >= IMMUNE_BOXED_MIN_MS) {
		box.fire = true;
		castLogError(bot, fmt::format("IMMUNE_BOXED: {} recovery tries in {}s next to monsters I cannot hurt (last: {})",
			box.tries, (now - box.firstMs) / 1000, site ? site : "?"));
	}
}

// #8 safety net, the exit. From the hunt phases right after followWaypoints. The walk out is exactly
// what the box blocks, so this is the hunt-abort path with the recovery walk skipped (abortHunt sends
// "immune boxed" straight to teleportToTemple, as #97's abort loop does). The unhurtable types are
// avoided for DEATH_AVOID_MS like a #99 fruitless fight, so the pick (isScriptDeathAvoided, live and
// virtual) also skips the hunt for a per-instance immunity the type-level filter cannot see.
bool BotEngine::immuneBoxExit(BotState& bot) {
	auto it = s_immuneBox.find(bot.guid);
	if (it == s_immuneBox.end() || !it->second.fire) return false;
	const ImmuneBox box = std::move(it->second);
	s_immuneBox.erase(it);
	if (bot.state != BotAIState::HUNTING || bot.huntScriptId == 0) return false;
	const int64_t now = OTSYS_TIME();
	std::string types;
	for (const auto& t : box.types) {
		if (!types.empty()) types += ',';
		types += t;
		avoidCreatureType(bot.guid, t, now + DEATH_AVOID_MS, "immune_boxed");
	}
	botlog::debug("[IMMUNE_BOXED] bot='{}' voc={} hunt={} phase={} tries={} boxedSec={} at=({},{},{}) types='{}' kills={} -> abort",
		bot.name, getBaseVocation(bot.vocationId), bot.huntScriptId, huntPhaseName(bot.huntPhase), box.tries,
		(now - box.firstMs) / 1000, box.anchor.x, box.anchor.y, box.anchor.z, types, bot.huntKillCount);
	s_immuneHunt60s.boxed++;
	abortHunt(bot, "immune boxed");
	return true;
}

bool BotEngine::isCreatureTypeAvoided(uint32_t guid, const std::string& name) const {
	auto it = s_avoidType.find(guid);
	if (it == s_avoidType.end() || it->second.empty()) return false;
	auto jt = it->second.find(lowerName(name));
	return jt != it->second.end() && OTSYS_TIME() < jt->second;
}

bool BotEngine::isScriptDeathAvoided(uint32_t guid, const HuntScript& s) const {
	const int64_t now = OTSYS_TIME();
	if (auto it = s_avoidType.find(guid); it != s_avoidType.end() && !it->second.empty()) {
		for (const auto& t : s.targetNames) {
			auto jt = it->second.find(t); // targetNames are pre-lowered at load
			if (jt != it->second.end() && now < jt->second) return true;
		}
	}
	if (auto it = s_avoidSpots.find(guid); it != s_avoidSpots.end() && !it->second.empty()) {
		for (const auto& spot : it->second) {
			if (now >= spot.untilMs) continue;
			for (const auto& wp : s.patrolWaypoints) {
				if (wp.pos.z == spot.pos.z && cheb2d(wp.pos, spot.pos) <= DEATH_SPOT_RADIUS) return true;
			}
		}
	}
	return false;
}

// From pauseBotForDeath, BEFORE it clears the combat fields. The killer is the nearest monster
// that has the bot as its target, else the hunt target; a PvP death is not a creature-type loop.
void BotEngine::recordBotDeath(BotState& bot, const std::shared_ptr<Player>& player) {
	if (!player) return;
	// #187 acceptance: did the bot die with an empty mana pool (potions not keeping up)?
	if (livenessCfg_.manaPotionEnable) {
		const auto lm = s_lastManaPct.find(bot.guid);
		botlog::debug("[BOT_MANA_DEATH] bot='{}' voc={} lvl={} lastManaPct={} state={} shield={}", bot.name,
			getBaseVocation(bot.vocationId), player->getLevel(), lm != s_lastManaPct.end() ? lm->second : -1,
			static_cast<int>(bot.state), player->hasCondition(CONDITION_MANASHIELD) ? 1 : 0);
	}
	const int64_t now = OTSYS_TIME();
	const Position pos = player->getPosition();
	std::string type;
	int32_t best = 999;
	auto spectators = Spectators().find<Monster>(pos, false, 7, 7, 5, 5);
	for (const auto& spec : spectators) {
		auto m = spec->getMonster();
		if (!m || m->getHealth() <= 0 || m->getPosition().z != pos.z) continue;
		auto tgt = m->getAttackedCreature();
		if (!tgt || tgt->getID() != player->getID()) continue;
		const int32_t d = cheb2d(m->getPosition(), pos);
		if (d < best) {
			best = d;
			type = m->getName();
		}
	}
	if (type.empty() && bot.huntTargetId != 0) {
		auto t = g_game().getCreatureByID(bot.huntTargetId);
		if (t && t->getMonster()) type = t->getName();
	}
	if (type.empty()) return;
	type = lowerName(type);

	auto& deaths = s_botDeaths[bot.guid];
	deaths.erase(std::remove_if(deaths.begin(), deaths.end(),
		[&](const BotDeathRecord& d) { return now - d.ms > DEATH_LOOP_WINDOW_MS; }), deaths.end());
	deaths.push_back({ type, pos, now });
	int32_t same = 0;
	for (const auto& d : deaths) if (d.type == type) same++;
	botlog::debug("[DEATHLOOP] record guid={} name='{}' type='{}' pos=({},{},{}) sameType30m={} hunt={}",
		bot.guid, bot.name, type, pos.x, pos.y, pos.z, same, bot.huntScriptId);
	if (same < 2) return;

	avoidCreatureType(bot.guid, type, now + DEATH_AVOID_MS, "death_loop");
	auto& spots = s_avoidSpots[bot.guid];
	spots.erase(std::remove_if(spots.begin(), spots.end(),
		[&](const AvoidSpot& s) { return now >= s.untilMs; }), spots.end());
	for (const auto& d : deaths) {
		if (d.type == type) spots.push_back({ d.pos, now + DEATH_AVOID_MS });
	}
	if (bot.huntScriptId != 0 && bot.partyHuntId == 0) s_deathLoopAbortPending.insert(bot.guid);
}

// ============================================================================
// #98 RESUPPLYING stall detector.
//
// A resupply is STALLED when for RESUP_STALL_MS (60 s) the bot has not moved a tile, its
// prepareStep and cityRouteIdx have not changed, and nothing it is designed to wait on is in
// flight. "In flight" is read from the code that does the waiting, so a designed wait never counts:
//   - player->listWalkDir non-empty           a walk is executing (goTo / followWaypoints / locker)
//   - bot.pendingWalkPauseEventId != 0        a scheduled mid-route walk pause (liveness)
//   - bot.fcState != NONE                     the floor-change machine owns the bot
//   - bot.prepareWaitUntil > now              the depot dwell (30-90 s) or the shop dwell (10-60 s)
//   - s_actionWpPauseUntil > now              door/use/NPC_INTERACT hold and the jitter dwell
//   - s_yieldHoldUntil > now                  #166: stepping aside for another bot
//   - team-return leader at the depot         #193: holds for stragglers (bounded on its own)
// Waits that make doHuntResupply return BEFORE this check (PZ lock, #312 in-view walk-in, combat
// or any other state, hibernation, death pause) simply stop the checks; a gap of RESUP_GAP_MS
// between two checks restarts the clock, so they can never add up to a stall either.
//
// Recovery, smallest step first, RESUP_ESCALATE_MS (5 s) apart while nothing moves:
//   1 reissue    drop the leg and re-plan it from where the bot stands (startCityRoute resumes from
//                the nearest walkable route node, #229); a locker walk forgets its retry count
//   2 next_stop  depot leg (step 0/1) -> treat the depot as done (step 2: the post-depot reroll or,
//                for a pinned bot, the shop leg). Skipped when the bot is already past the depot.
//   3 fallback   finishResupplyAndReroll -- the same code the 5-min RESUPPLY_TIMEOUT runs. Its only
//                teleports are teleportToTemple's #104 rescue teleport (hidden from watchers) and
//                the #336 stranded recovery.
// So a stall is resolved at most 60 + 5 + 5 s after the bot last made progress.
// Telemetry: [RESUP_STALL] stall|resolved and the 60 s counter line in emitRecoveryStatsIfDue.
// ============================================================================

namespace {
	const char* resupStepName(uint8_t step) {
		static const char* names[] = { "walk_depot", "at_depot", "walk_shop", "at_shop", "exit_shop", "done" };
		return step < 6 ? names[step] : "?";
	}
}

bool BotEngine::resupplyStallTick(BotState& bot, const std::shared_ptr<Player>& player) {
	if (!player) return false;
	const int64_t now = OTSYS_TIME();
	auto& r = s_resupStall[bot.guid];
	auto snapshot = [&]() {
		r.pos = bot.currentPos;
		r.step = bot.prepareStep;
		r.routeIdx = bot.cityRouteIdx;
		r.lastProgressMs = now;
	};
	if (r.virt || now - r.lastSeenMs > RESUP_GAP_MS) {
		r = ResupplyStall {};
		snapshot();
		r.lastSeenMs = now;
		return false;
	}
	r.lastSeenMs = now;

	const bool progressed = bot.currentPos != r.pos || bot.prepareStep != r.step || bot.cityRouteIdx != r.routeIdx;
	bool inFlight = !player->listWalkDir.empty() || bot.pendingWalkPauseEventId != 0
		|| bot.fcState != FloorChangeState::NONE || bot.prepareWaitUntil > now
		|| (bot.isPartyHuntLeader && bot.partyHuntId > 0 && bot.prepareStep == 2 && !bot.resupplyRerolled);
	if (!inFlight) {
		if (auto it = s_actionWpPauseUntil.find(bot.guid); it != s_actionWpPauseUntil.end() && it->second > now) {
			inFlight = true;
		} else if (auto yt = s_yieldHoldUntil.find(bot.guid); yt != s_yieldHoldUntil.end() && yt->second > now) {
			inFlight = true;
		}
	}
	if (progressed) {
		if (r.level > 0) {
			const int64_t ms = now - r.stallSinceMs;
			botlog::debug("[RESUP_STALL] resolved guid={} name='{}' level={} step={} afterMs={} pos=({},{},{})",
				bot.guid, bot.name, r.level, resupStepName(bot.prepareStep), ms, bot.currentPos.x, bot.currentPos.y,
				bot.currentPos.z);
			s_resupStall60s.resolved++;
			s_resupStall60s.resolveMsMax = std::max(s_resupStall60s.resolveMsMax, ms);
			r.level = 0;
			r.stallSinceMs = 0;
		}
		snapshot();
		return false;
	}
	if (inFlight) {
		r.lastProgressMs = now; // a designed wait is not idle time; the level is kept (no move yet)
		return false;
	}
	const int64_t idleMs = now - r.lastProgressMs;
	if (idleMs < (r.level == 0 ? RESUP_STALL_MS : RESUP_ESCALATE_MS)) return false;

	if (r.level == 0) {
		r.stallSinceMs = now - idleMs; // start of the idle window
		s_resupStall60s.stalls++;
	}
	const uint8_t step = bot.prepareStep;
	// Only the depot leg has a next stop; later steps go straight from re-issue to the fallback.
	uint8_t level = static_cast<uint8_t>(r.level + 1);
	if (level == 2 && step >= 2) level = 3;
	r.level = level;
	const char* action = level == 1 ? "reissue" : (level == 2 ? "next_stop" : "fallback");
	botlog::debug("[RESUP_STALL] stall guid={} name='{}' level={} action={} step={} idleMs={} pos=({},{},{}) "
		"route={}/{} routeDest='{}' target=({},{},{}) hasTarget={} town={} hunt={}",
		bot.guid, bot.name, level, action, resupStepName(step), idleMs, bot.currentPos.x, bot.currentPos.y,
		bot.currentPos.z, bot.cityRouteIdx, bot.cityRouteWps.size(), bot.lastRouteDestination, bot.prepareTarget.x,
		bot.prepareTarget.y, bot.prepareTarget.z, bot.prepareHasTarget ? 1 : 0, bot.townId, bot.huntScriptId);
	castLogError(bot, fmt::format("RESUPPLY: stalled {}s at step {} -> {}", idleMs / 1000, resupStepName(step), action));

	if (level == 1) {
		s_resupStall60s.reissue++;
		bot.pathFailCount = 0;
		if (step == 1 && bot.prepareHasTarget) {
			s_depotWalkRetries.erase(bot.guid); // the locker walk re-issues its goTo next tick
		} else {
			bot.followingCityRoute = false;
			bot.cityRouteWps.clear();
			bot.cityRouteIdx = 0;
			bot.prepareHasTarget = false; // steps 0/2 re-plan the leg; step 4 re-checks its exit
		}
	} else if (level == 2) {
		s_resupStall60s.nextStop++;
		bot.prepareStep = 2;
		bot.prepareWaitUntil = 0;
		bot.prepareHasTarget = false;
		bot.followingCityRoute = false;
		bot.cityRouteWps.clear();
		bot.cityRouteIdx = 0;
		bot.pathFailCount = 0;
		clearDepotBlacklist(bot.guid);
	} else {
		s_resupStall60s.fallback++;
		s_resupStall60s.resolved++;
		s_resupStall60s.resolveMsMax = std::max(s_resupStall60s.resolveMsMax, now - r.stallSinceMs);
		s_resupStall.erase(bot.guid);
		finishResupplyAndReroll(bot);
		return true;
	}
	// The escalation window starts now; the step change made above is not "progress".
	snapshot();
	return false;
}

// Virtual twin: called at the end of virtualAdvanceHunting's RESUPPLYING case, AFTER its leg
// loader, and never while a leg is being walked (StillWalking returns before it). There the only
// things in flight are a dwell (prepareWaitUntil > now) and a loaded route; with neither, the
// virtual machine has no branch that will ever move it. Those are states it inherits from the live
// machine at hibernation: step 1 with no dwell (hibernated mid locker walk), step 2 with the expired
// depot dwell still set (the live step 1 -> 2 never clears prepareWaitUntil, and the virtual loader
// requires it to be 0), step 3 without a dwell, step 4 (the live-only exit walk). Before #98 they
// sat there until the doubled 10-min timeout.
void BotEngine::virtualResupplyStallTick(BotState& bot) {
	const int64_t now = OTSYS_TIME();
	auto& r = s_resupStall[bot.guid];
	auto snapshot = [&]() {
		r.pos = bot.currentPos;
		r.step = bot.prepareStep;
		r.routeIdx = bot.cityRouteIdx;
		r.lastProgressMs = now;
	};
	// The virtual cadence is coarser and deferrable, so the restart gap is the stall window itself.
	if (!r.virt || now - r.lastSeenMs > RESUP_STALL_MS) {
		r = ResupplyStall {};
		r.virt = true;
		snapshot();
		r.lastSeenMs = now;
		return;
	}
	r.lastSeenMs = now;
	const bool progressed = bot.currentPos != r.pos || bot.prepareStep != r.step || bot.cityRouteIdx != r.routeIdx;
	const bool inFlight = (bot.followingCityRoute && !bot.cityRouteWps.empty()) || bot.prepareWaitUntil > now;
	if (progressed) {
		if (r.level > 0) {
			const int64_t ms = now - r.stallSinceMs;
			botlog::debug("[RESUP_STALL] resolved guid={} name='{}' level={} step={} afterMs={} virtual=1",
				bot.guid, bot.name, r.level, resupStepName(bot.prepareStep), ms);
			s_resupStall60s.resolved++;
			s_resupStall60s.resolveMsMax = std::max(s_resupStall60s.resolveMsMax, ms);
			r.level = 0;
		}
		snapshot();
		return;
	}
	if (inFlight) {
		r.lastProgressMs = now;
		return;
	}
	const int64_t idleMs = now - r.lastProgressMs;
	if (idleMs < (r.level == 0 ? RESUP_STALL_MS : RESUP_ESCALATE_MS)) return;
	if (r.level == 0) {
		r.stallSinceMs = now - idleMs;
		s_resupStall60s.stalls++;
		s_resupStall60s.virt++;
	}
	const uint8_t step = bot.prepareStep;
	r.level = static_cast<uint8_t>(r.level + 1);
	const char* action = r.level == 1 ? "reissue" : (step < 2 ? "next_stop" : "fallback");
	botlog::debug("[RESUP_STALL] stall guid={} name='{}' level={} action={} step={} idleMs={} wait={} virtual=1",
		bot.guid, bot.name, r.level, action, resupStepName(step), idleMs, bot.prepareWaitUntil > 0 ? 1 : 0);
	bot.followingCityRoute = false;
	bot.cityRouteWps.clear();
	bot.cityRouteIdx = 0;
	bot.prepareHasTarget = false;
	bot.prepareWaitUntil = 0;
	if (r.level == 1) {
		// Re-issue in the virtual machine's own terms: with the stale dwell cleared the leg loader
		// runs again (steps 0 and 2); step 1 gets the depot dwell it stands for; steps 3/4 finish
		// (virtual has no exit walk: its step 3 goes to 5 when the dwell ends).
		s_resupStall60s.reissue++;
		if (step == 1) {
			bot.prepareWaitUntil = now + uniform_random(30, 90) * 1000LL;
		} else if (step >= 3) {
			bot.prepareStep = 5;
		}
	} else if (step < 2) {
		s_resupStall60s.nextStop++;
		bot.prepareStep = 2; // the depot is done: the shop leg
	} else {
		// prepareStep 5 is the virtual machine's existing completion path (its fallback).
		s_resupStall60s.fallback++;
		s_resupStall60s.resolved++;
		s_resupStall60s.resolveMsMax = std::max(s_resupStall60s.resolveMsMax, now - r.stallSinceMs);
		bot.prepareStep = 5;
		s_resupStall.erase(bot.guid);
		return;
	}
	snapshot();
}

// ============================================================================
// #100 period-2/3 oscillation detector.
//
// Called ONLY from processBot's "the tile changed" branch, so a standing bot costs nothing and a
// walking one a handful of integer compares; the record is one map node per bot, made the first
// time that bot walks goal-directed, never per tick.
//
// Counted: goal-directed walking only -- HUNTING with no target (travel_to, patrol between fights,
// leaving, prepare/resupply legs) and TRAVELING. Every deliberate back-and-forth is outside that
// set or excluded explicitly: COMBAT / PK / FLEEING / PARTY states, IDLE / DWELLING (roam and its
// pauses, POI wander, house visits and dummy training, shrine idle, sparring, fishing runs), a hunt
// target (chase, lure, melee repositioning), an active kite (the lure/kite backtrack is a designed
// ping-pong), a corpse-loot walk, a fishing run, the death pause.
//
// Progress: the episode context (state, hunt phase, prepare step, route-vs-script, patrol cycle,
// travel phase, script) changing, or a waypoint / route index beyond the episode's furthest. Either
// restarts the counters, so walking a loop of two adjacent waypoints (index wraps -> patrol cycle
// +1) never counts, while a stair flip-flop that bounces the cursor between wp i and i+1 does
// (i+1 is not beyond the best).
//
// Detection: OSC_P2_RETURNS returns to the tile two back (A B A B A B, 3 periods) or
// OSC_P3_RETURNS to the tile three back (A B C A B C A B C, 3 periods). Once per episode: logs the
// tile set, state and goal, then drops the walk (and a floor change in progress) so the owner of the
// walk re-plans from where the bot stands. The z-planner's per-bot anti-ping-pong memory
// (Z_LAST_PORTAL_GUARD_MS) is deliberately KEPT, so the re-plan does not take the same stair back.
// ============================================================================

namespace {
	inline uint64_t oscPack(const Position& p) {
		return (static_cast<uint64_t>(p.x) << 24) | (static_cast<uint64_t>(p.y) << 8) | p.z;
	}
	inline Position oscUnpack(uint64_t k) {
		return Position(static_cast<uint16_t>((k >> 24) & 0xFFFF), static_cast<uint16_t>((k >> 8) & 0xFFFF),
			static_cast<uint8_t>(k & 0xFF));
	}
}

void BotEngine::oscillationNoteMove(BotState& bot, const std::shared_ptr<Player>& player) {
	const bool goalDirected = (bot.state == BotAIState::HUNTING && bot.huntTargetId == 0)
		|| bot.state == BotAIState::TRAVELING;
	auto it = s_osc.find(bot.guid);
	if (!goalDirected) {
		if (it != s_osc.end()) it->second.n = 0; // leave the episode; nothing to allocate
		return;
	}
	s_osc60s.moves++;
	bool excluded = bot.deathPauseUntil > 0 || botIsKiting(bot.guid) || isFishing(bot.guid);
	if (!excluded) {
		if (const auto lt = s_lootRun.find(bot.guid); lt != s_lootRun.end() && lt->second.hasTarget) excluded = true;
		if (teamLootWalking(bot.guid)) excluded = true;
	}
	if (excluded) {
		s_osc60s.excluded++;
		if (it != s_osc.end()) it->second.n = 0;
		return;
	}
	if (it == s_osc.end()) {
		it = s_osc.emplace(bot.guid, OscTrack {}).first;
	}
	OscTrack& o = it->second;
	const int64_t now = OTSYS_TIME();
	const uint64_t ctx = static_cast<uint64_t>(bot.state)
		| (static_cast<uint64_t>(bot.huntPhase) << 8)
		| (static_cast<uint64_t>(bot.prepareStep) << 16)
		| (static_cast<uint64_t>(bot.followingCityRoute ? 1 : 0) << 24)
		| (static_cast<uint64_t>(bot.huntPatrolCycles) << 32)
		| (static_cast<uint64_t>(bot.travelPhase.size() & 0xFF) << 40)
		| (static_cast<uint64_t>(bot.huntScriptId & 0xFFFF) << 48);
	const size_t idx = bot.followingCityRoute ? bot.cityRouteIdx : bot.huntWaypointIdx;
	if (o.n == 0 || o.ctx != ctx || idx > o.bestIdx || now - o.lastMs > OSC_GAP_MS) {
		o.n = 0;
		o.osc2 = o.osc3 = 0;
		o.fired = false;
		o.ctx = ctx;
		o.bestIdx = idx;
	}
	o.lastMs = now;
	const uint64_t p = oscPack(bot.currentPos);
	if (o.n != 0 && o.ring[0] == p) return; // not a new tile
	const bool r2 = o.n >= 2 && o.ring[1] == p;
	const bool r3 = o.n >= 3 && o.ring[2] == p && o.ring[1] != p;
	o.osc2 = r2 ? static_cast<uint8_t>(std::min<int>(o.osc2 + 1, 250)) : 0;
	o.osc3 = r3 ? static_cast<uint8_t>(std::min<int>(o.osc3 + 1, 250)) : 0;
	o.ring[2] = o.ring[1];
	o.ring[1] = o.ring[0];
	o.ring[0] = p;
	if (o.n < 3) o.n++;

	const int period = o.osc2 >= OSC_P2_RETURNS ? 2 : (o.osc3 >= OSC_P3_RETURNS ? 3 : 0);
	if (period == 0) return;
	// Dropping the walk does not help when the ROUTE sends the bot back (hunt 2078: 25 detections in
	// 27 minutes on wp 1). The third detection of the same two tiles at the same waypoint, 20 s after
	// the first at the earliest, skips the waypoint.
	if (period == 2 && oscillationSkipWaypoint(bot, player, o, idx)) return;
	if (o.fired) {
		o.osc2 = o.osc3 = 0; // counted above, logged once per episode
		return;
	}
	o.fired = true;
	s_osc60s.detect++;
	if (period == 2) {
		s_osc60s.p2++;
	} else {
		s_osc60s.p3++;
	}
	const bool fc = bot.fcState != FloorChangeState::NONE;
	if (fc) s_osc60s.fc++;

	const Position a = oscUnpack(o.ring[0]);
	const Position b = oscUnpack(o.ring[1]);
	const Position c = oscUnpack(o.ring[2]);
	std::string goal;
	if (bot.followingCityRoute && !bot.cityRouteWps.empty()) {
		const Position& g = bot.cityRouteWps[std::min(bot.cityRouteIdx, bot.cityRouteWps.size() - 1)].pos;
		goal = fmt::format("route '{}' {}/{} ({},{},{})", bot.lastRouteDestination, bot.cityRouteIdx,
			bot.cityRouteWps.size(), g.x, g.y, g.z);
	} else if (bot.state == BotAIState::TRAVELING) {
		goal = fmt::format("travel '{}' -> town {}", bot.travelPhase, bot.travelDestTownId);
	} else {
		goal = fmt::format("hunt {} {} wp {}", bot.huntScriptId, huntPhaseName(bot.huntPhase), bot.huntWaypointIdx);
		if (bot.huntPhase == HuntPhase::PREPARING || bot.huntPhase == HuntPhase::RESUPPLYING) {
			goal += fmt::format(" step {} target ({},{},{})", bot.prepareStep, bot.prepareTarget.x, bot.prepareTarget.y,
				bot.prepareTarget.z);
		}
	}
	const std::string third = period == 3 ? fmt::format(" ({},{},{})", c.x, c.y, c.z) : std::string();
	botlog::debug("[OSC] detect guid={} name='{}' period={} returns={} tiles=({},{},{}) ({},{},{}){} state={} fc={} "
		"goal={} -> drop walk, re-plan",
		bot.guid, bot.name, period, period == 2 ? o.osc2 : o.osc3, a.x, a.y, a.z, b.x, b.y, b.z, third,
		botStateName(bot.state), static_cast<int>(bot.fcState), goal);
	castLogError(bot, fmt::format("OSC: period-{} bounce, dropping the walk to re-plan", period));

	if (player && !player->listWalkDir.empty()) {
		player->listWalkDir.clear();
		player->stopEventWalk();
	}
	if (fc) resetFloorChange(bot);
	o.osc2 = o.osc3 = 0; // `fired` stays set: no repeat until progress or a new episode
}

bool BotEngine::oscillationSkipWaypoint(BotState& bot, const std::shared_ptr<Player>& player, OscTrack& o, size_t idx) {
	const bool route = bot.followingCityRoute && !bot.cityRouteWps.empty();
	const bool hunt = !bot.followingCityRoute && bot.state == BotAIState::HUNTING
		&& (bot.huntPhase == HuntPhase::TRAVEL_TO || bot.huntPhase == HuntPhase::PATROLLING || bot.huntPhase == HuntPhase::LEAVING);
	if (!route && !hunt) return false;
	const int64_t now = OTSYS_TIME();
	const uint64_t a = std::min(o.ring[0], o.ring[1]), b = std::max(o.ring[0], o.ring[1]);
	const uint32_t ctx = (static_cast<uint32_t>(bot.huntScriptId) << 4) | (static_cast<uint32_t>(bot.huntPhase) << 1) | (route ? 1u : 0u);
	if (o.pairA != a || o.pairB != b || o.pairIdx != idx || o.pairCtx != ctx || now - o.pairSinceMs > OSC_SKIP_WINDOW_MS) {
		o.pairA = a;
		o.pairB = b;
		o.pairIdx = idx;
		o.pairCtx = ctx;
		o.pairRepeats = 0;
		o.pairSinceMs = now;
	}
	if (o.pairRepeats < 250) o.pairRepeats++;
	if (o.pairRepeats < OSC_SKIP_REPEATS || now - o.pairSinceMs < OSC_SKIP_MIN_MS) return false;
	const Position pa = oscUnpack(a), pb = oscUnpack(b);
	botlog::debug("[OSC] skip guid={} name='{}' x{} in {}s tiles=({},{},{}) ({},{},{}) hunt={} phase={} {} {} -> {}",
		bot.guid, bot.name, o.pairRepeats, (now - o.pairSinceMs) / 1000, pa.x, pa.y, pa.z, pb.x, pb.y, pb.z,
		bot.huntScriptId, huntPhaseName(bot.huntPhase), route ? "route" : "wp", idx, idx + 1);
	castLogError(bot, fmt::format("OSC: same two tiles {} times at waypoint {}, skipping it", o.pairRepeats, idx + 1));
	s_osc60s.skip++;
	wpRankCursor(bot, WpRankEv::SKIP); // #6
	if (player && !player->listWalkDir.empty()) {
		player->listWalkDir.clear();
		player->stopEventWalk();
	}
	if (bot.fcState != FloorChangeState::NONE) resetFloorChange(bot);
	(route ? bot.cityRouteIdx : bot.huntWaypointIdx)++; // like every skip in followWaypoints; past the end = route done
	if (hunt) bot.huntWaypointSkipCount = 0;
	bot.pathFailCount = 0;
	o = OscTrack {};
	return true;
}

void BotEngine::emitRecoveryStatsIfDue(int64_t nowMs) {
	if (s_recovery60sLastMs == 0) {
		s_recovery60sLastMs = nowMs;
		return;
	}
	if (nowMs - s_recovery60sLastMs < 60000) return;
	s_recovery60sLastMs = nowMs;
	const auto& rs = s_resupStall60s;
	// #98 acceptance: every stall resolved (resolved ~= stalls; one still open carries into the next
	// window) with resolveMsMax <= 70000; fallback a small share of stalls.
	botlog::debug("[RESUP_STALL] 60s stalls={} reissue={} nextStop={} fallback={} resolved={} resolveMsMax={} "
		"virtual={} tracked={}",
		rs.stalls, rs.reissue, rs.nextStop, rs.fallback, rs.resolved, rs.resolveMsMax, rs.virt, s_resupStall.size());
	// #100 acceptance: detect stays rare (< 1 per 1000 counted moves); a stair flip-flop is caught
	// within 3 periods (returns=4 for period 2, 6 for period 3 on its detect line).
	const auto& os = s_osc60s;
	botlog::debug("[OSC] 60s moves={} excluded={} detect={} p2={} p3={} fc={} skip={} tracked={}",
		os.moves, os.excluded, os.detect, os.p2, os.p3, os.fc, os.skip, s_osc.size());
	// #8 acceptance: excluded > 0 only from scripts listing a target some vocation cannot hurt (54 and
	// 1616 for a melee bot without an elemental weapon); boxed stays ~0 once the filter is in.
	auto& ih = s_immuneHunt60s;
	std::string top;
	{
		std::vector<std::pair<uint32_t, uint32_t>> v(ih.byScript.begin(), ih.byScript.end());
		std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
		for (size_t i = 0; i < v.size() && i < 6; ++i) {
			top += fmt::format("{}{}:{}", top.empty() ? "" : ",", v[i].first, v[i].second);
		}
	}
	botlog::debug("[IMMUNE_HUNT] 60s picks={} excluded={} virtual={} boxed={} byScript={} boxTracked={} restoreDrop={}",
		ih.picks, ih.excluded, ih.virt, ih.boxed, top.empty() ? "-" : top, s_immuneBox.size(), ih.restoreDrop);
	if (!s_immuneHuntScriptsLogged) {
		// Once per engine load (monster types are loaded by now): the scripts a bot that hits only
		// physical (melee / distance without an elemental weapon, no other spell element) is not offered.
		s_immuneHuntScriptsLogged = true;
		BotHurtProfile melee;
		melee.auto100 = static_cast<uint16_t>(1u << static_cast<uint32_t>(COMBAT_PHYSICALDAMAGE));
		melee.spell50 = melee.auto100;
		std::string ids;
		uint32_t n = 0, unknown = 0;
		for (const auto& s : huntScripts_) {
			for (const auto& name : s.targetNames) {
				if (!g_monsters().getMonsterType(name, true)) unknown++;
			}
			if (!scriptTargetsHurtable(melee, s, false)) {
				n++;
				ids += fmt::format("{}{}", ids.empty() ? "" : ",", s.id);
			}
		}
		botlog::debug("[IMMUNE_HUNT] scripts loaded={} physicalOnlyExcluded={} ids={} unknownTargetNames={}",
			huntScripts_.size(), n, ids.empty() ? "-" : ids, unknown);
	}
	// #406 acceptance: excluded/partyExcluded > 0 (wrong-vocation scripts are being refused) and 0 picks
	// of a script against the mask (`[BotEngine] ... starting hunt` / PARTY_HUNT lines vs the ids below).
	auto& vm = s_vocMask60s;
	std::string vmTop;
	{
		std::vector<std::pair<uint32_t, uint32_t>> v(vm.byScript.begin(), vm.byScript.end());
		std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
		for (size_t i = 0; i < v.size() && i < 6; ++i) {
			vmTop += fmt::format("{}{}:{}", vmTop.empty() ? "" : ",", v[i].first, v[i].second);
		}
	}
	botlog::debug("[VOC_MASK] 60s picks={} excluded={} virtual={} partyPicks={} partyExcluded={} restoreDrop={} byScript={}",
		vm.picks, vm.excluded, vm.virt, vm.partyPicks, vm.partyExcluded, vm.restoreDrop, vmTop.empty() ? "-" : vmTop);
	// #508 acceptance: rejects > 0 when weak tolerance parties roll endgame scripts, decisions not collapsed,
	// and every team-ok line's weakest >= threshold.
	{
		auto& pg = s_partyGate60s;
		std::vector<std::pair<uint32_t, uint32_t>> v(pg.byScript.begin(), pg.byScript.end());
		std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
		std::string top;
		for (size_t i = 0; i < v.size() && i < 8; ++i) {
			top += fmt::format("{}{}:{}", top.empty() ? "" : ",", v[i].first, v[i].second);
		}
		botlog::debug("[PARTY_GATE] 60s decisions={} gated={} emptied={} rejects={} hardGate={} teamOk={} byScript={} totals rejects={} teamOk={} "
			"cfg pct={} minMembers={}", pg.decisions, pg.gated, pg.emptied, pg.rejects, pg.hardGate, pg.teamOk, top.empty() ? "-" : top,
			s_partyGateRejectTotal, s_partyGateTeamOkTotal, livenessCfg_.partyTeamMinLevelPct, livenessCfg_.partyTeamMinMembers);
		s_partyGate60s = PartyGateStats {};
	}
	if (!s_vocMaskScriptsLogged) {
		// Once per engine load: how many enabled scripts each base vocation is NOT offered.
		s_vocMaskScriptsLogged = true;
		// mkViaEK = scripts a monk is offered only through the knight bit (owner decision 2026-12-02).
		uint32_t enabled = 0, restrictive = 0, mkViaEK = 0;
		uint32_t notFor[std::size(kBotBaseVocs)] {};
		for (const auto& s : huntScripts_) {
			if (!s.enabled) continue;
			enabled++;
			if (huntVocMonkViaKnight(s.vocationMask)) mkViaEK++;
			bool any = false;
			for (size_t k = 0; k < std::size(kBotBaseVocs); ++k) {
				if (!huntVocMaskAllows(s.vocationMask, kBotBaseVocs[k])) {
					notFor[k]++;
					any = true;
				}
			}
			if (any) restrictive++;
		}
		botlog::debug("[VOC_MASK] scripts enabled={} restrictive={} notForMS={} notForED={} notForRP={} notForEK={} notForMK={} mkViaEK={}",
			enabled, restrictive, notFor[0], notFor[1], notFor[2], notFor[3], notFor[4], mkViaEK);
	}
	s_vocMask60s = VocMaskStats {};
	s_immuneHunt60s = ImmuneHuntStats {}; // also drops the probe's counts above
	s_resupStall60s = ResupplyStallStats {};
	s_osc60s = OscStats {};
}
