/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_guild_assist.cpp — #80 guild assist (epic #77, slice 2).
//
// A guild bot that takes up a fight with a player that is not its guild ally (doSelfDefense, decision
// fight or flee; the outlevel-ignore branch never calls) opens a CALL:
//   OPEN     gates (all logged as `[GUILD_ASSIST] skip reason=`): switch on, a managed guild, the attacker
//            not an ally, not staff, PvP world for a real attacker, attacker level >= botGangMinVictimLevel,
//            the victim not outlevelling the attacker 2x (the "outleveling" rule: no help needed), not in a
//            human-led party, not in a PZ; one open call per guild and per attacker, botGuildAssistMaxCalls
//            server-wide, a per-guild cooldown and a botGuildAssistChancePct roll.
//   ALLIES   bots of the victim's guild or alliance (botGuildRelation == ally), same guild first, then the
//            nearest; never one that outlevels the attacker botGangMaxLevelRatio x (#123), never a party,
//            gang, spar, trade, pinned or recently dead bot. AWAKE ones (IDLE, DWELLING, HUNTING patrol)
//            within botGuildAssistRadius join at once. HIBERNATED ones (IDLE/DWELLING twins) within
//            botGuildAssistWakeRadius are woken ONE per botGuildAssistWakeSpacingMs through the ordinary
//            proximity wake: the #275 in-view guard stages them off-screen (or holds them), the density
//            cap and the z rule apply, `wakeproximity off` suppresses them. They walk in; nobody pops in.
//   APPROACH gangApproach (never ends in a PZ) toward the attacker's current tile.
//   ENGAGE   in range + LOS, outside a PZ, and only when the attacker carries a SKULL (white/red/black):
//            attacking a skulled player is justified, so an ally never takes a skull and never adds an
//            unjustified frag. An unskulled attacker is only watched (`hold reason=unskulled`). The ally
//            enters COMBAT exactly like a vigilante (doCombat runs the fight, spells/runes at engine rates,
//            secure mode stays ON so an unmarked bystander is never hit).
//   AFTER    #452 owner rule: nobody logs out. A hunter goes back to its hunt (exitCombat). Every other ally,
//            awake or woken, waits out PZ lock, in-fight and a white skull (a red or black skull cannot be
//            waited out; it goes on once out of the fight) and then REROLLS its next activity the way a
//            party-hunt member does when the party dissolves (sendExPartyMemberHome: IDLE where it stands,
//            home first from outside every town). `release ... -> reroll`. The hibernate hold lasts until then.
//            Each eligible ally also rolls botGuildAssistAllyChancePct to answer at all (`skip ally= reason=roll`).
//   END      attacker gone/dead, attacker's PZ lock over, or the call TTL. Allies still walking stand down.
//
// Virtual twin: none. A hibernated bot makes no PvP decision and the virtual sim has no fights; an ally
// that hibernates through another path mid-call is dropped (`drop reason=hibernated`) and its twin
// carries on from where it stands like any IDLE bot. The call itself only touches awake bots and the
// wake path.
//
// Perf: nothing runs per bot unless the bot is an ally (one hash lookup per processed bot while any ally
// exists). Candidate scans run once per call open (one pass over bots_). tickGuildAssist is throttled to
// 250 ms and does nothing without a call or ally.
//
// PLAYER GUILDS (#452, owner decision 2026-12-03): the guild may also be a real guild that took bots in
// (#81, g_botPlayerGuildOfBot). Then the VICTIM may be a bot of that guild (doSelfDefense, as above) or a
// REAL member: scanPlayerGuildAssist looks every 500 ms at the online real members of the player guilds
// that have bots, and a member in fight whose damage map holds a hit by a player in the last 2 s opens a
// call exactly like a bot victim (re-checked per (member, attacker) at most every 5 s). The allies are that
// guild's bots only (player guilds have no alliance). Every gate above applies unchanged: #123 levels,
// victim outlevelling, botGangTargetPlayers for a real attacker, no-PvP, staff, PZ, the skull rule at
// engage time, the density reserve, the in-view walk-in, paced wakes, the hibernate hold and the reroll
// afterwards. Sub-switch `/cavebot guilds assist players on|off` (on at every engine load); the call line says
// `victim='X' (player)` and the 60 s summary counts `realVictims=`.
//
// Design credit: guild assist with a paced offline-ally wake queue is the Deletera server's design (OTX
// 15.25 fork, research 02_OTX_FORK_DELTA.md item 2). No code was taken from it.
//
// Telemetry: [GUILD_ASSIST] call|skip|join|wake|arrive|engage|hold|fight-over|cooldown|release (-> reroll)|drop|
// end, plus a 60 s summary. Admin: /cavebot guilds assist [on|off|status],
// /cavebot guilds assisttest <victim>;<attacker>[;<ally>...].
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

#include "creatures/players/grouping/guild.hpp" // #452: online members of a player guild

namespace {
	constexpr int64_t ASSIST_TICK_MS = 250;
	constexpr int64_t ASSIST_SUMMARY_MS = 60000;
	constexpr int64_t ASSIST_ATTACKER_GRACE_MS = 5000;    // the attacker's PZ lock must show up by then
	constexpr int64_t ASSIST_APPROACH_EXTRA_MS = 30000;   // an approach may outlive the TTL by this much
	constexpr int64_t ASSIST_COOLDOWN_MAX_MS = 15 * 60000; // PZ/skull wait cap, then the ally stays awake
	constexpr int64_t ASSIST_FIGHT_MAX_MS = 10 * 60000;   // one fight's cap, then the ally is released
	constexpr int64_t ASSIST_TOTAL_MAX_MS = 30 * 60000;   // a whole assist's cap (a re-attacked ally loops phases)
	constexpr int64_t ASSIST_HOLD_LOG_MS = 30000;         // one `hibernate held` line per ally per 30 s
	// #440: the Lua hysteresis (bot_hibernation.lua) asks to hibernate every 300 ms. After a refused ask it
	// reads `guilds assist held` and does not ask a listed ally again for this long, so an ally released in
	// the meantime waits at most this much longer for its ordinary hibernation.
	constexpr int64_t ASSIST_LUA_RETRY_MS = 15000;
	constexpr int64_t ASSIST_SKIP_LOG_MS = 30000;
	constexpr uint8_t ASSIST_WAKE_ATTEMPTS = 3;
	constexpr int64_t ASSIST_PLAYER_SCAN_MS = 500;        // #452: real-member scan period
	constexpr int64_t ASSIST_PLAYER_HIT_WINDOW_MS = 2000; // #452: a hit this recent counts as "attacked"
	constexpr int64_t ASSIST_PLAYER_RECHECK_MS = 5000;    // #452: one try per (member, attacker) per 5 s

	int32_t cheb(const Position& a, const Position& b) {
		return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)),
			std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
	}

	bool fighting(const BotState& b) {
		return b.state == BotAIState::COMBAT || b.state == BotAIState::FLEEING || b.state == BotAIState::PK_ATTACK;
	}

	// The attacker's OWN skull (not the per-viewer yellow): attacking such a player is justified.
	bool skulled(const std::shared_ptr<Player>& p) {
		if (!p) return false;
		const Skulls_t s = p->getSkull();
		return s == SKULL_WHITE || s == SKULL_RED || s == SKULL_BLACK;
	}

	const char* phaseName(uint8_t p) {
		switch (p) {
			case 0: return "approach";
			case 1: return "fight";
			case 2: return "cooldown";
			default: return "?";
		}
	}

	std::vector<std::string> splitNames(const std::string& args) {
		std::vector<std::string> names;
		size_t st = 0;
		while (st <= args.size()) {
			size_t e = args.find_first_of(";|", st); // '|' for the harness, whose steps format splits on ';'
			if (e == std::string::npos) e = args.size();
			std::string n = botCsvTrim(args.substr(st, e - st));
			if (!n.empty()) names.push_back(n);
			st = e + 1;
		}
		return names;
	}
} // namespace

// ============================================================================
// Opening a call
// ============================================================================

void BotEngine::guildAssistOnAttacked(BotState& victim, const std::shared_ptr<Player>& self, const std::shared_ptr<Creature>& attacker) {
	// A bot in no guild is the common case: silent, not a skip. #452: its player guild counts too.
	const uint32_t guildId = botSideGuildOf(victim.guid);
	if (!assistOn_ || !self || !attacker || guildId == 0) {
		return;
	}
	const auto ap = attacker->getPlayer();
	if (!ap) {
		return;
	}
	AssistVictim v;
	v.bot = &victim;
	v.player = self;
	v.guid = victim.guid;
	v.name = victim.name;
	v.guildId = guildId;
	std::string why;
	std::string detail;
	if (openGuildAssistCall(v, ap, false, {}, why, detail) == 0) {
		guildAssistLogSkip(victim.guid, victim.name, ap->getName(), why, detail);
	}
}

void BotEngine::guildAssistLogSkip(uint32_t victimGuid, const std::string& victimName, const std::string& attackerName,
	const std::string& why, const std::string& detail) {
	assist60s_.skipped++;
	assistTotal_.skipped++;
	// One line per (victim, reason) per 30 s: a long fight re-enters doSelfDefense's decision (or the #452
	// scan) more than once.
	const int64_t now = OTSYS_TIME();
	const uint64_t key = (static_cast<uint64_t>(victimGuid) << 32) ^ std::hash<std::string> {}(why);
	if (assistSkipLogMs_.size() > 4096) {
		assistSkipLogMs_.clear();
	}
	auto& last = assistSkipLogMs_[key];
	if (last == 0 || now - last >= ASSIST_SKIP_LOG_MS) {
		last = now;
		botlog::debug("[GUILD_ASSIST] skip reason={} victim='{}' attacker='{}'{}{}", why, victimName, attackerName,
			detail.empty() ? "" : " ", detail);
	}
}

// #452: a REAL member of a player guild that has bots, hit by a player. Stock combat records every hit in
// the victim's damage map (attacker creature id -> total, last tick); a hit in the last 2 s by a player is
// an attack. Cost: nothing without bots in player guilds; else one pass over the online members of those
// guilds every 500 ms, and a damage-map copy only for a member that is in fight.
void BotEngine::scanPlayerGuildAssist(int64_t nowMs) {
	if (!assistOn_ || !assistPlayersOn_ || g_botPlayerGuildOfBot.empty() || nowMs < assistNextPlayerScanMs_) {
		return;
	}
	assistNextPlayerScanMs_ = nowMs + ASSIST_PLAYER_SCAN_MS;
	if (assistPlayerSeenMs_.size() > 4096) {
		std::erase_if(assistPlayerSeenMs_, [nowMs](const auto& kv) { return nowMs - kv.second > ASSIST_PLAYER_RECHECK_MS; });
	}
	std::unordered_set<uint32_t> guilds;
	for (const auto& [guid, gid] : g_botPlayerGuildOfBot) {
		guilds.insert(gid);
	}
	for (const uint32_t gid : guilds) {
		const auto guild = g_game().getGuild(gid);
		if (!guild) {
			continue; // no real member online has loaded it
		}
		for (const auto& m : guild->getMembersOnline()) {
			if (!m || m->isBotPlayer() || m->isRemoved() || !m->hasCondition(CONDITION_INFIGHT)) {
				continue;
			}
			if (g_game().getPlayerByID(m->getID()) != m) {
				continue;
			}
			for (const auto& [attackerId, cb] : m->getDamageMap()) {
				if (nowMs - cb.ticks > ASSIST_PLAYER_HIT_WINDOW_MS || attackerId == m->getID()) {
					continue;
				}
				const auto ap = g_game().getPlayerByID(attackerId);
				if (!ap) {
					continue; // a monster or a summon: not a guild matter
				}
				const uint64_t key = (static_cast<uint64_t>(m->getGUID()) << 32) | attackerId;
				auto& last = assistPlayerSeenMs_[key];
				if (last != 0 && nowMs - last < ASSIST_PLAYER_RECHECK_MS) {
					continue;
				}
				last = nowMs;
				AssistVictim v;
				v.player = m;
				v.guid = m->getGUID();
				v.name = m->getName();
				v.guildId = gid;
				std::string why;
				std::string detail;
				if (openGuildAssistCall(v, ap, false, {}, why, detail) == 0) {
					guildAssistLogSkip(v.guid, v.name, ap->getName(), why, detail);
				}
			}
		}
	}
}

uint32_t BotEngine::openGuildAssistCall(const AssistVictim& victim, const std::shared_ptr<Player>& attacker, bool forced,
	const std::vector<BotState*>& named, std::string& why, std::string& detail) {
	const int64_t now = OTSYS_TIME();
	const auto vp = victim.player;
	if (!vp || vp->isRemoved() || (victim.bot && victim.bot->hibernated)) {
		why = "victim_not_awake";
		return 0;
	}
	const uint32_t guildId = victim.guildId;
	if (guildId == 0) {
		why = "no_guild";
		return 0;
	}
	// #452: a player guild (#81) rather than a #78 bot guild. Its allies are its own bots (no alliance key).
	const bool playerGuild = !g_botGuildSides.contains(guildId);
	if (playerGuild && !forced && !assistPlayersOn_) {
		why = "player_guilds_off";
		return 0;
	}
	auto isAlly = [&](uint32_t guid) {
		if (playerGuild || !victim.bot) {
			return botSideGuildOf(guid) == guildId;
		}
		return botGuildRelation(victim.guid, guid) == botguild::Relation::ALLY;
	};
	if (!attacker || attacker->isRemoved() || attacker->getHealth() <= 0) {
		why = "attacker_gone";
		return 0;
	}
	if (attacker->getID() == vp->getID()) {
		why = "self";
		return 0;
	}
	if (attacker->isInGhostMode() || (attacker->getGroup() && attacker->getGroup()->access)
	    || attacker->hasFlag(PlayerFlags_t::CannotBeAttacked)) {
		why = "staff";
		return 0;
	}
	if (!attacker->isBotPlayer() && botcompat::worldIsNoPvp()) {
		why = "no_pvp";
		return 0;
	}
	// Owner rule (round 13): a REAL-player attacker is fought only when gangs may target players.
	if (!attacker->isBotPlayer() && !g_configManager().getBoolean(BOT_GANG_TARGET_PLAYERS)) {
		why = "gang_target_players_off";
		return 0;
	}
	if (botGuildRelation(vp, attacker) == botguild::Relation::ALLY) {
		why = "ally_attacker";
		return 0;
	}
	const int32_t attackerLevel = static_cast<int32_t>(attacker->getLevel());
	const int32_t victimLevel = static_cast<int32_t>(vp->getLevel());
	// #123, same limits as a gang raid (the attacker is the assist's "victim").
	const int32_t minLevel = static_cast<int32_t>(g_configManager().getNumber(BOT_GANG_MIN_VICTIM_LEVEL));
	if (minLevel > 0 && attackerLevel < minLevel) {
		why = "attacker_low_level";
		detail = fmt::format("lv{} < botGangMinVictimLevel {}", attackerLevel, minLevel);
		return 0;
	}
	// The Combat Decision spec's outleveling: the victim handles it alone.
	if (attackerLevel > 0 && victimLevel >= attackerLevel * 2) {
		why = "victim_outlevels";
		detail = fmt::format("lv{} vs lv{}", victimLevel, attackerLevel);
		return 0;
	}
	if (victim.bot && inHumanLedParty(*victim.bot)) {
		why = "human_party";
		return 0;
	}
	if (botTileInPz(vp->getPosition())) {
		why = "victim_pz";
		return 0;
	}
	uint32_t open = 0;
	for (const auto& [id, c] : assistCalls_) {
		if (c.closed) continue;
		open++;
		if (c.attackerId == attacker->getID()) {
			why = "already_called";
			detail = fmt::format("call=#{}", id);
			return 0;
		}
		if (!forced && c.guildId == guildId) {
			why = "guild_busy";
			detail = fmt::format("call=#{}", id);
			return 0;
		}
	}
	if (!forced) {
		if (open >= static_cast<uint32_t>(std::max<int64_t>(1, g_configManager().getNumber(BOT_GUILD_ASSIST_MAX_CALLS)))) {
			why = "cap";
			return 0;
		}
		if (auto cd = assistGuildCooldownUntil_.find(guildId); cd != assistGuildCooldownUntil_.end() && now < cd->second) {
			why = "cooldown";
			detail = fmt::format("{}s left", (cd->second - now) / 1000);
			return 0;
		}
		const int32_t chance = static_cast<int32_t>(g_configManager().getNumber(BOT_GUILD_ASSIST_CHANCE_PCT));
		if (uniform_random(1, 100) > chance) {
			why = "chance";
			return 0;
		}
	}

	const int32_t ratio = static_cast<int32_t>(g_configManager().getNumber(BOT_GANG_MAX_LEVEL_RATIO));
	auto levelOf = [&](const BotState& b) -> int32_t {
		if (auto p = b.getPlayer()) return static_cast<int32_t>(p->getLevel());
		if (auto it = hibernationPool_.find(b.guid); it != hibernationPool_.end() && it->second) {
			return static_cast<int32_t>(it->second->getLevel());
		}
		return static_cast<int32_t>(b.cachedLevel);
	};
	auto levelOk = [&](const BotState& b) { return ratio <= 0 || attackerLevel <= 0 || levelOf(b) < attackerLevel * ratio; };
	auto deadRecently = [&](const BotState& b) {
		return dyingBots_.count(b.guid) > 0 || b.deathPauseUntil > now || (b.lastDeathTime > 0 && now - b.lastDeathTime < 60000);
	};
	auto partyBound = [&](const BotState& b) {
		return b.partyHuntId != 0 || b.state == BotAIState::PARTY || s_partyLeaderId.count(b.guid) > 0
			|| s_rvMember.count(b.guid) > 0 || s_botToPartyHunt.count(b.guid) > 0;
	};
	// Never send a bot against its own ally (an alliance can span the attacker's guild only for a bot attacker).
	const uint32_t attackerBotGuid = attacker->isBotPlayer() ? attacker->getGUID() : 0;
	auto allyOfAttacker = [&](const BotState& b) {
		return attackerBotGuid != 0 && botGuildRelation(b.guid, attackerBotGuid) == botguild::Relation::ALLY;
	};
	// nullptr = may answer while awake
	auto awakeWhy = [&](BotState& b, bool isNamed) -> const char* {
		auto bp = b.getPlayer();
		if (!b.active || b.hibernated || !bp) return "not_awake";
		if (assistAllies_.count(b.guid)) return "already_assisting";
		const bool stateOk = b.state == BotAIState::IDLE || b.state == BotAIState::DWELLING
			|| (b.state == BotAIState::HUNTING && b.huntPhase == HuntPhase::PATROLLING);
		if (!stateOk) return "busy_state";
		if (partyBound(b)) return "party";
		if (s_gangByGuid.count(b.guid) || isSparring(b.guid)) return "gang_or_spar";
		if (!isNamed && s_debugPinned.count(b.guid)) return "pinned";
		if (b.advStoneActive || b.fcState != FloorChangeState::NONE) return "busy_trip";
		// Errands with their own run state (roam, house, shrine, fishing): left alone rather than torn down.
		if (s_roam.count(b.guid) || isHouseVisiting(b.guid) || isShrineVisiting(b.guid) || isFishing(b.guid) || ownedByRun(b.guid)) return "busy_errand";
		if (tradeHoldsBot(b.guid)) return "trade";
		if (deadRecently(b)) return "recent_death";
		if (bp->isPzLocked()) return "pz_locked";
		if (allyOfAttacker(b)) return "ally_of_attacker";
		if (!levelOk(b)) return "outlevels";
		return nullptr;
	};
	auto sleepWhy = [&](BotState& b, bool isNamed) -> const char* {
		if (!b.active || !b.hibernated) return "not_hibernated";
		if (assistAllies_.count(b.guid)) return "already_assisting";
		if (b.state != BotAIState::IDLE && b.state != BotAIState::DWELLING) return "busy_state";
		if (partyBound(b)) return "party";
		if (bedSleepRefusesWake(b)) return "bed";
		if (isHouseVisiting(b.guid) || isShrineVisiting(b.guid) || isFishing(b.guid) || ownedByRun(b.guid)) return "busy_errand";
		if (!isNamed && s_debugPinned.count(b.guid)) return "pinned";
		if (deadRecently(b)) return "recent_death";
		if (allyOfAttacker(b)) return "ally_of_attacker";
		if (!levelOk(b)) return "outlevels";
		return nullptr;
	};

	const int32_t maxAllies = static_cast<int32_t>(std::clamp<int64_t>(g_configManager().getNumber(BOT_GUILD_ASSIST_MAX_ALLIES), 1, 10));
	const int32_t maxWakes = static_cast<int32_t>(std::clamp<int64_t>(g_configManager().getNumber(BOT_GUILD_ASSIST_MAX_WAKES), 0, 10));
	const Position V = vp->getPosition();

	GuildAssistCall call;
	call.guildId = guildId;
	call.victimGuid = victim.guid;
	call.victimName = victim.name;
	call.victimReal = victim.bot == nullptr;
	call.attackerId = attacker->getID();
	call.attackerName = attacker->getName();
	call.attackerIsBot = attacker->isBotPlayer();
	call.attackerLevel = attackerLevel;
	call.at = V;
	call.openedMs = now;
	call.expiresMs = now + std::max<int64_t>(10000, g_configManager().getNumber(BOT_GUILD_ASSIST_CALL_TTL_MS));
	call.nextWakeMs = now;
	call.forced = forced;

	std::vector<uint32_t> awake;
	std::string refused;
	auto noteRefused = [&](const std::string& n, const char* r) {
		if (!refused.empty()) refused += ',';
		refused += n + ":" + r;
	};
	if (!named.empty()) {
		for (BotState* b : named) {
			if (b->guid == victim.guid) {
				noteRefused(b->name, "victim");
				continue;
			}
			if (!isAlly(b->guid)) {
				noteRefused(b->name, "not_ally");
				continue;
			}
			if (!b->hibernated) {
				if (const char* r = awakeWhy(*b, true)) noteRefused(b->name, r);
				else awake.push_back(b->guid);
			} else {
				if (const char* r = sleepWhy(*b, true)) noteRefused(b->name, r);
				else {
					call.wakeQueue.push_back(b->guid);
					call.namedWake.insert(b->guid);
				}
			}
		}
	} else {
		struct Cand {
			uint32_t guid;
			bool sameGuild;
			int32_t dist;
		};
		std::vector<Cand> aw, sl;
		const int32_t radius = static_cast<int32_t>(g_configManager().getNumber(BOT_GUILD_ASSIST_RADIUS));
		const int32_t wakeRadius = static_cast<int32_t>(g_configManager().getNumber(BOT_GUILD_ASSIST_WAKE_RADIUS));
		for (auto& b : bots_) {
			if (b.guid == victim.guid || !b.active) continue;
			const uint32_t bg = botSideGuildOf(b.guid); // #452: a bot guild or a player guild
			if (bg == 0) continue;
			if (b.currentPos.z != V.z) continue; // same floor: they walk in
			const int32_t d = cheb(b.currentPos, V);
			if (d > (b.hibernated ? wakeRadius : radius)) continue;
			if (!isAlly(b.guid)) continue;
			if (b.hibernated ? sleepWhy(b, false) != nullptr : awakeWhy(b, false) != nullptr) continue;
			(b.hibernated ? sl : aw).push_back({ b.guid, bg == guildId, d });
		}
		auto better = [](const Cand& a, const Cand& b) {
			return a.sameGuild != b.sameGuild ? a.sameGuild : a.dist < b.dist;
		};
		std::sort(aw.begin(), aw.end(), better);
		std::sort(sl.begin(), sl.end(), better);
		// #452 owner rule: besides the call's own chance, every eligible guildmate rolls whether it answers
		// (botGuildAssistAllyChancePct). Rolled in candidate order, only for the ones the call would take.
		const int32_t allyChance = static_cast<int32_t>(std::clamp<int64_t>(g_configManager().getNumber(BOT_GUILD_ASSIST_ALLY_CHANCE_PCT), 0, 100));
		auto answers = [&](uint32_t guid) {
			if (forced || uniform_random(1, 100) <= allyChance) return true;
			assist60s_.allyRollSkips++;
			assistTotal_.allyRollSkips++;
			auto it = guidToIndex_.find(guid);
			botlog::debug("[GUILD_ASSIST] skip ally='{}' reason=roll chance={}% victim='{}' attacker='{}'",
				it != guidToIndex_.end() ? bots_[it->second].name : std::to_string(guid), allyChance, victim.name, attacker->getName());
			return false;
		};
		for (const auto& c : aw) {
			if (static_cast<int32_t>(awake.size()) >= maxAllies) break;
			if (answers(c.guid)) awake.push_back(c.guid);
		}
		// A few spares behind the wakes: a held or refused wake is retried, then the next one is tried.
		const int32_t wakeSlots = std::min(maxWakes, maxAllies - static_cast<int32_t>(awake.size()));
		for (const auto& c : sl) {
			if (static_cast<int32_t>(call.wakeQueue.size()) >= std::max(0, wakeSlots) * 2) break;
			if (answers(c.guid)) call.wakeQueue.push_back(c.guid);
		}
	}
	if (awake.empty() && call.wakeQueue.empty()) {
		why = "no_allies";
		detail = refused.empty() ? std::string() : "refused=[" + refused + "]";
		return 0;
	}

	// The id is taken only here, once the call is certain to open: every id logs one `open` and one `end`.
	call.id = assistSeq_++;
	const uint32_t id = call.id;
	auto& stored = assistCalls_[id] = std::move(call);
	if (!forced) {
		assistGuildCooldownUntil_[guildId] = now + std::max<int64_t>(0, g_configManager().getNumber(BOT_GUILD_ASSIST_GUILD_COOLDOWN_MS));
	}
	assist60s_.opened++;
	assistTotal_.opened++;
	if (stored.victimReal) {
		assist60s_.realVictims++;
		assistTotal_.realVictims++;
	}
	const auto side = g_botGuildSides.find(guildId);
	const auto pg = gpGuilds_.find(guildId);
	const std::string guildName = side != g_botGuildSides.end() ? side->second.name
		: pg != gpGuilds_.end()                                 ? pg->second.name
		: vp->getGuild()                                        ? vp->getGuild()->getName()
		                                                        : std::string("?");
	botlog::debug("[GUILD_ASSIST] call open id=#{} guild='{}' kind={} victim='{}' ({}) lv{} attacker='{}' ({}) lv{} skull={} at=({},{},{}) "
		"awake={} queued={} ttlS={}{}{}",
		id, guildName, playerGuild ? "player_guild" : "bot_guild", victim.name, stored.victimReal ? "player" : "bot", victimLevel,
		stored.attackerName,
		stored.attackerIsBot ? "bot" : "player", attackerLevel, static_cast<int>(attacker->getSkull()), V.x, V.y, V.z,
		awake.size(), stored.wakeQueue.size(), (stored.expiresMs - now) / 1000, forced ? " (forced assisttest)" : "",
		refused.empty() ? std::string() : " refused=[" + refused + "]");
	for (uint32_t g : awake) {
		if (auto it = guidToIndex_.find(g); it != guidToIndex_.end()) {
			joinGuildAssist(stored, bots_[it->second], false);
		}
	}
	detail = refused;
	return id;
}

void BotEngine::joinGuildAssist(GuildAssistCall& call, BotState& ally, bool woken) {
	const int64_t now = OTSYS_TIME();
	GuildAssistAlly a;
	a.callId = call.id;
	a.guildId = botSideGuildOf(ally.guid); // #452: its bot guild or its player guild
	a.woken = woken;
	a.origin = ally.currentPos;
	a.joinedMs = now;
	a.phaseSinceMs = now;
	a.joinDist = cheb(ally.currentPos, call.at);
	const char* fromState = botStateName(ally.state);
	auto player = ally.getPlayer();
	if (player) {
		if (!player->listWalkDir.empty()) {
			player->listWalkDir.clear();
			player->stopEventWalk();
		}
		player->setAttackedCreature(nullptr);
		player->setFollowCreature(nullptr);
	}
	ally.huntTargetId = 0;
	if (ally.state != BotAIState::HUNTING) {
		// The errand ends here (the same teardown a gang raid does); a HUNTING ally keeps its hunt, and
		// exitCombat puts it back on it after the fight.
		ally.pendingNavDest.clear();
		ally.hasWalkTarget = false;
		ally.currentPOI = nullptr;
		ally.followingCityRoute = false;
		ally.state = BotAIState::IDLE;
		ally.dwellUntil = 0;
	}
	ally.activatedAt = 0; // a woken ally must not hit doIdle's 60 s activation fallback (temple teleport)
	// The walk-in (beginInViewWalkIn) goes to the fight instead of back to the virtual tile; any planner
	// walk or depot wait of the old errand ends too.
	s_inViewWalkIn.erase(ally.guid);
	if (ally.state != BotAIState::HUNTING) {
		clearPlannerWalk(ally.guid);
		s_depotLockerRerollTime.erase(ally.guid);
		s_depotDwellWalkTarget.erase(ally.guid);
	}
	s_returnPos.erase(ally.guid);
	s_returnStartTime.erase(ally.guid);
	assistAllies_[ally.guid] = a;
	call.joined++;
	if (woken) call.woken++;
	assist60s_.joins++;
	assistTotal_.joins++;
	botlog::debug("[GUILD_ASSIST] join id=#{} ally='{}' kind={} from={} dist={} at=({},{},{}) attacker='{}'", call.id, ally.name,
		woken ? "woken" : "awake", fromState, a.joinDist, ally.currentPos.x, ally.currentPos.y, ally.currentPos.z, call.attackerName);
}

void BotEngine::guildAssistRelease(BotState& bot, GuildAssistAlly& a, const char* reason) {
	const int64_t now = OTSYS_TIME();
	assist60s_.releases++;
	assistTotal_.releases++;
	botlog::debug("[GUILD_ASSIST] release id=#{} ally='{}' kind={} phase={} reason={} afterMs={} state={} -> as_is", a.callId, bot.name,
		a.woken ? "woken" : "awake", phaseName(static_cast<uint8_t>(a.phase)), reason, now - a.joinedMs, botStateName(bot.state));
	assistAllies_.erase(bot.guid); // `a` is gone from here on
}

// #452 owner rule (2026-12-03): no ally logs out after an assist. Once the call is over for it (fight over and
// PZ / white skull waited out, or it never got to fight), an ally rerolls its next activity the way a
// party-hunt member does when its party dissolves (dissolvePartyHunt -> sendExPartyMemberHome, #250): IDLE
// where it stands, home first when it stands outside every town (hidden teleport, as #104), and the
// ordinary IDLE tick rolls what it does next. Awake and woken allies alike; the hibernate hold ends here,
// so the ordinary hysteresis may hibernate it later like any other bot (the in-view guard applies).
void BotEngine::guildAssistReroll(BotState& bot, GuildAssistAlly& a, const char* reason) {
	const int64_t now = OTSYS_TIME();
	if (auto p = bot.getPlayer()) {
		if (!p->listWalkDir.empty()) {
			p->listWalkDir.clear();
			p->stopEventWalk();
		}
		p->setAttackedCreature(nullptr);
		p->setFollowCreature(nullptr);
	}
	s_returnPos.erase(bot.guid);
	s_returnStartTime.erase(bot.guid);
	bot.state = BotAIState::IDLE;
	bot.hasWalkTarget = false;
	bot.currentPOI = nullptr;
	bot.dwellUntil = 0;
	sendExPartyMemberHome(bot, 0, "guild_assist"); // the party-disband path: home only from outside every town
	assist60s_.rerolls++;
	assistTotal_.rerolls++;
	botlog::debug("[GUILD_ASSIST] release id=#{} ally='{}' kind={} phase={} reason={} afterMs={} at=({},{},{}) -> reroll", a.callId,
		bot.name, a.woken ? "woken" : "awake", phaseName(static_cast<uint8_t>(a.phase)), reason, now - a.joinedMs, bot.currentPos.x,
		bot.currentPos.y, bot.currentPos.z);
	castLog(bot, fmt::format("GUILD ASSIST: over ({}), next activity", reason));
	assistAllies_.erase(bot.guid); // `a` is gone from here on
}

void BotEngine::guildAssistEndCall(GuildAssistCall& call, const char* reason, int64_t nowMs) {
	if (call.closed) return;
	call.closed = true;
	call.endReason = reason;
	call.wakeQueue.clear();
	botlog::debug("[GUILD_ASSIST] end id=#{} reason={} victim='{}' attacker='{}' joined={} woken={} engaged={} wakeTries={} ms={}",
		call.id, reason, call.victimName, call.attackerName, call.joined, call.woken, call.engaged, call.wakeTries,
		nowMs - call.openedMs);
}

// ============================================================================
// Engine tick: call ends, paced wakes, the 60 s summary
// ============================================================================

void BotEngine::tickGuildAssist(int64_t nowMs) {
	if (nowMs >= assistNextSummaryMs_) {
		if (assistNextSummaryMs_ != 0 && (assist60s_.any() || !assistCalls_.empty() || !assistAllies_.empty())) {
			uint32_t open = 0;
			for (const auto& [id, c] : assistCalls_) open += c.closed ? 0 : 1;
			botlog::debug("[GUILD_ASSIST] 60s on={} players={} open={} allies={} opened={} realVictims={} skipped={} joins={} "
				"wakes=ok:{}/held:{}/refused:{} reserveUsed={} allyRollSkips={} engages={} holds={} hibHeld={} rerolls={} releases={} drops={}",
				assistOn_ ? 1 : 0, assistPlayersOn_ ? 1 : 0, open, assistAllies_.size(), assist60s_.opened, assist60s_.realVictims,
				assist60s_.skipped, assist60s_.joins,
				assist60s_.wakesOk, assist60s_.wakesHeld, assist60s_.wakesRefused, assist60s_.reserveUsed, assist60s_.allyRollSkips, assist60s_.engages,
				assist60s_.holds, assist60s_.hibHeld, assist60s_.rerolls, assist60s_.releases, assist60s_.drops);
		}
		assist60s_ = GuildAssistStats {};
		assistNextSummaryMs_ = nowMs + ASSIST_SUMMARY_MS;
	}
	if (assistCalls_.empty() && assistAllies_.empty()) return;
	if (nowMs < assistNextTickMs_) return;
	assistNextTickMs_ = nowMs + ASSIST_TICK_MS;

	// ---- allies that left the live world through another path ----
	std::vector<uint32_t> dropped;
	for (const auto& [guid, a] : assistAllies_) {
		auto it = guidToIndex_.find(guid);
		const char* why = nullptr;
		if (it == guidToIndex_.end()) why = "unregistered";
		else if (!bots_[it->second].active) why = "inactive";
		else if (bots_[it->second].hibernated) why = "hibernated";
		if (why) {
			botlog::debug("[GUILD_ASSIST] drop id=#{} guid={} reason={} phase={}", a.callId, guid, why, phaseName(static_cast<uint8_t>(a.phase)));
			dropped.push_back(guid);
		}
	}
	for (uint32_t g : dropped) {
		assistAllies_.erase(g);
		assist60s_.drops++;
		assistTotal_.drops++;
	}

	// ---- calls: end conditions, paced wakes ----
	const int32_t maxAllies = static_cast<int32_t>(std::clamp<int64_t>(g_configManager().getNumber(BOT_GUILD_ASSIST_MAX_ALLIES), 1, 10));
	const int32_t maxWakes = static_cast<int32_t>(std::clamp<int64_t>(g_configManager().getNumber(BOT_GUILD_ASSIST_MAX_WAKES), 0, 10));
	const int64_t spacing = std::max<int64_t>(500, g_configManager().getNumber(BOT_GUILD_ASSIST_WAKE_SPACING_MS));
	const bool reserveOn = g_configManager().getBoolean(BOT_GUILD_ASSIST_DENSITY_RESERVE);
	std::vector<uint32_t> erase;
	for (auto& [id, call] : assistCalls_) {
		if (!call.closed) {
			auto atk = g_game().getCreatureByID(call.attackerId);
			auto ap = atk ? atk->getPlayer() : nullptr;
			if (!ap || ap->isRemoved() || ap->getHealth() <= 0) {
				guildAssistEndCall(call, "attacker_gone", nowMs);
			} else if (!ap->isPzLocked() && nowMs - call.openedMs > ASSIST_ATTACKER_GRACE_MS) {
				guildAssistEndCall(call, "attacker_clear", nowMs);
			} else if (nowMs >= call.expiresMs) {
				guildAssistEndCall(call, "ttl", nowMs);
			}
		}
		if (!call.closed && !call.wakeQueue.empty() && nowMs >= call.nextWakeMs
		    && static_cast<int32_t>(call.woken) < maxWakes && static_cast<int32_t>(call.joined) < maxAllies) {
			const uint32_t guid = call.wakeQueue.front();
			call.wakeQueue.erase(call.wakeQueue.begin());
			call.nextWakeMs = nowMs + spacing;
			auto it = guidToIndex_.find(guid);
			if (it != guidToIndex_.end() && bots_[it->second].hibernated && bots_[it->second].active && !assistAllies_.count(guid)) {
				call.wakeTries++;
				const uint8_t attempt = ++call.wakeAttempts[guid];
				const uint32_t heldBefore = s_inView60s.held;
				const Position virtualAt = bots_[it->second].currentPos;
				if (call.namedWake.count(guid)) s_assistWakeGuid = guid;
				// Density reserve: up to botGuildAssistMaxWakes wakes per call may pass a full density ring.
				const bool reserveLeft = reserveOn && static_cast<int32_t>(call.reserveUsed) < maxWakes;
				s_assistReserveGuid = reserveLeft ? guid : 0;
				s_assistDensityOver = false;
				const bool ok = wakeBot(guid);
				s_assistWakeGuid = 0;
				s_assistReserveGuid = 0;
				const bool over = s_assistDensityOver;
				s_assistDensityOver = false;
				BotState& b = bots_[guidToIndex_[guid]];
				if (ok && !b.hibernated) {
					refreshAnchorsIfStale(100);
					const bool seen = wouldBeSeenByAnchor(b.currentPos, 0);
					assist60s_.wakesOk++;
					assistTotal_.wakesOk++;
					if (over) {
						call.reserveUsed++;
						assist60s_.reserveUsed++;
						assistTotal_.reserveUsed++;
					}
					botlog::debug("[GUILD_ASSIST] wake id=#{} ally='{}' result=ok attempt={} virtual=({},{},{}) landing=({},{},{}) inview={} "
						"density={}{}",
						id, b.name, attempt, virtualAt.x, virtualAt.y, virtualAt.z, b.currentPos.x, b.currentPos.y, b.currentPos.z,
						seen ? 1 : 0, over ? "over" : "ok",
						over ? fmt::format(" reserve=used {}/{}", call.reserveUsed, maxWakes)
							 : reserveOn ? std::string() : std::string(" reserve=off"));
					joinGuildAssist(call, b, true);
				} else {
					const char* r = s_inView60s.held > heldBefore ? "held_inview"
						: (!s_wakeProximityOn && !call.namedWake.count(guid)) ? "suppressed_wakeprox" : "refused";
					if (std::string_view(r) == "held_inview") {
						assist60s_.wakesHeld++;
						assistTotal_.wakesHeld++;
					} else {
						assist60s_.wakesRefused++;
						assistTotal_.wakesRefused++;
					}
					const bool retry = attempt < ASSIST_WAKE_ATTEMPTS && std::string_view(r) != "suppressed_wakeprox";
					if (retry) call.wakeQueue.push_back(guid);
					botlog::debug("[GUILD_ASSIST] wake id=#{} ally='{}' result={} attempt={}/{} virtual=({},{},{}) reserve={}{}", id, b.name, r,
						attempt, ASSIST_WAKE_ATTEMPTS, virtualAt.x, virtualAt.y, virtualAt.z,
						!reserveOn ? "off" : reserveLeft ? "offered" : "spent", retry ? " (retried later)" : "");
				}
			}
		}
		if (call.closed) {
			bool referenced = false;
			for (const auto& [g, a] : assistAllies_) {
				if (a.callId == id) { referenced = true; break; }
			}
			if (!referenced) erase.push_back(id);
		}
	}
	for (uint32_t id : erase) assistCalls_.erase(id);

}

// ============================================================================
// Per-bot: approach, engage, after the fight
// ============================================================================

bool BotEngine::tickGuildAssistAlly(BotState& bot, const std::shared_ptr<Player>& player) {
	auto ai = assistAllies_.find(bot.guid);
	if (ai == assistAllies_.end() || !player) return false;
	GuildAssistAlly& a = ai->second;
	const int64_t now = OTSYS_TIME();

	if (bot.lastDeathTime > a.joinedMs) {
		botlog::debug("[GUILD_ASSIST] drop id=#{} ally='{}' reason=died phase={}", a.callId, bot.name, phaseName(static_cast<uint8_t>(a.phase)));
		assist60s_.drops++;
		assistTotal_.drops++;
		assistAllies_.erase(ai);
		return false;
	}
	if (now - a.joinedMs > ASSIST_TOTAL_MAX_MS) {
		guildAssistRelease(bot, a, "max_age"); // bounds the hibernate hold whatever the phases did
		return false;
	}

	auto callIt = assistCalls_.find(a.callId);
	GuildAssistCall* call = callIt != assistCalls_.end() ? &callIt->second : nullptr;

	if (a.phase == AssistPhase::APPROACH) {
		if (fighting(bot)) {
			// Its own self-defence took it into the fight first (the attacker turned on it).
			a.phase = AssistPhase::FIGHT;
			a.phaseSinceMs = now;
			if (call) call->engaged++;
			assist60s_.engages++;
			assistTotal_.engages++;
			botlog::debug("[GUILD_ASSIST] engage id=#{} ally='{}' via=self_defense state={}", a.callId, bot.name, botStateName(bot.state));
			return false;
		}
		const bool stateOk = bot.state == BotAIState::IDLE || bot.state == BotAIState::DWELLING || bot.state == BotAIState::HUNTING;
		if (!stateOk) {
			guildAssistRelease(bot, a, "state");
			return false;
		}
		if (!call || call->closed) {
			// #452: never fought -> the next activity at once (a hunter just hunts on)
			if (bot.state == BotAIState::HUNTING) {
				guildAssistRelease(bot, a, call ? call->endReason : "call_gone");
			} else {
				guildAssistReroll(bot, a, call ? call->endReason : "call_gone");
			}
			return false;
		} else if (now - a.joinedMs > (call->expiresMs - call->openedMs) + ASSIST_APPROACH_EXTRA_MS) {
			if (bot.state == BotAIState::HUNTING) {
				guildAssistRelease(bot, a, "approach_timeout");
			} else {
				guildAssistReroll(bot, a, "approach_timeout");
			}
			return false;
		} else {
			auto atk = g_game().getCreatureByID(call->attackerId);
			auto ap = atk ? atk->getPlayer() : nullptr;
			if (!ap || ap->isRemoved()) {
				return true; // the call tick ends it
			}
			const Position cur = player->getPosition();
			const Position apos = ap->getPosition();
			const int32_t d = cheb(cur, apos);
			const bool canHit = !botTileInPz(cur) && cur.z == apos.z && d <= RUNE_RANGE && g_game().map.isSightClear(cur, apos, true);
			if (!canHit) {
				if (player->listWalkDir.empty()) {
					gangApproach(bot, player, apos, "guild_assist");
				}
				return true;
			}
			if (!a.arrived) {
				a.arrived = true;
				botlog::debug("[GUILD_ASSIST] arrive id=#{} ally='{}' kind={} ms={} joinDist={} dist={}", a.callId, bot.name,
					a.woken ? "woken" : "awake", now - a.joinedMs, a.joinDist, d);
			}
			if (!player->listWalkDir.empty()) {
				player->listWalkDir.clear();
				player->stopEventWalk();
			}
			const bool lawful = skulled(ap) && ap->isPzLocked() && !botTileInPz(apos) && !starterIslandPeace(bot, apos, "guild_assist");
			const bool justified = lawful && botcompat::preparePvp(player, ap, botpvp::Intent::Assist);
			if (!justified) {
				if (!a.holdLogged) {
					a.holdLogged = true;
					assist60s_.holds++;
					assistTotal_.holds++;
					botlog::debug("[GUILD_ASSIST] hold id=#{} ally='{}' attacker='{}' reason={} (watching; no unjustified attack)", a.callId,
						bot.name, ap->getName(), !skulled(ap) ? "unskulled" : !ap->isPzLocked() ? "not_pz_locked" : lawful ? "expert_pvp" : "attacker_in_pz");
				}
				return true;
			}
			// ENGAGE, the vigilante entry (bot_combat.cpp checkVigilante) minus the secure-mode drop: the
			// target carries a skull, so secure mode never refuses it, and it keeps sparing unmarked players.
			s_fightJourney.erase(bot.guid);
			s_returnPos.erase(bot.guid);
			s_returnStartTime.erase(bot.guid);
			bot.state = BotAIState::COMBAT;
			bot.combatDecision = "fight";
			bot.combatStartTime = now;
			bot.lastCombatProgress = now;
			bot.combatHpCheckTime = now;
			bot.combatHpBaseline = 0;
			bot.combatStalemateCount = 0;
			bot.attackerId = ap->getID();
			bot.hasWalkTarget = false;
			bot.currentPOI = nullptr;
			bot.preCombatPos = a.origin; // exitCombat walks it back to where it stood
			bot.hasPCPos = true;
			bot.pvpManaSpent = 0;
			s_lastAttackerSeenTime[bot.guid] = now;
			a.phase = AssistPhase::FIGHT;
			a.phaseSinceMs = now;
			call->engaged++;
			assist60s_.engages++;
			assistTotal_.engages++;
			botlog::debug("[GUILD_ASSIST] engage id=#{} ally='{}' kind={} attacker='{}' skull={} dist={} ms={}", a.callId, bot.name,
				a.woken ? "woken" : "awake", ap->getName(), static_cast<int>(ap->getSkull()), d, now - a.joinedMs);
			castLog(bot, fmt::format("GUILD ASSIST: engaging {} for {}", ap->getName(), call->victimName));
			return false; // doCombat runs this tick
		}
	}

	if (a.phase == AssistPhase::FIGHT) {
		if (fighting(bot) && now - a.phaseSinceMs > ASSIST_FIGHT_MAX_MS) {
			guildAssistRelease(bot, a, "fight_timeout"); // the fight goes on as an ordinary one, without the hold
			return false;
		}
		if (fighting(bot)) return false;
		botlog::debug("[GUILD_ASSIST] fight-over id=#{} ally='{}' kind={} fightMs={} state={} pz={} skull={}", a.callId, bot.name,
			a.woken ? "woken" : "awake", now - a.phaseSinceMs, botStateName(bot.state), player->isPzLocked() ? 1 : 0,
			static_cast<int>(player->getSkull()));
		if (bot.state == BotAIState::HUNTING) {
			// A hunter: exitCombat already put it back on its own hunt, which IS its activity (no reroll).
			botlog::debug("[GUILD_ASSIST] done id=#{} ally='{}' kind={} -> hunt", a.callId, bot.name, a.woken ? "woken" : "awake");
			assistAllies_.erase(ai);
			return false;
		}
		a.phase = AssistPhase::COOLDOWN;
		a.phaseSinceMs = now;
	}

	// COOLDOWN (#452: every ally, awake or woken): wait out the fight marks, then reroll the next activity.
	if (fighting(bot)) {
		a.phase = AssistPhase::FIGHT; // attacked again: fight, then wait again
		a.phaseSinceMs = now;
		return false;
	}
	if (bot.state != BotAIState::IDLE) {
		bot.state = BotAIState::IDLE; // exitCombat's walk back is not wanted: the reroll decides
		bot.hasWalkTarget = false;
		bot.currentPOI = nullptr;
	}
	s_returnPos.erase(bot.guid);
	s_returnStartTime.erase(bot.guid);
	const Skulls_t mySkull = player->getSkull();
	const bool marked = player->isPzLocked() || player->hasCondition(CONDITION_INFIGHT) || mySkull == SKULL_WHITE;
	const Position cur = player->getPosition();
	if (!marked) {
		botlog::debug("[GUILD_ASSIST] cooldown id=#{} ally='{}' kind={} waitedMs={} skull={} -> reroll", a.callId, bot.name,
			a.woken ? "woken" : "awake", now - a.phaseSinceMs, static_cast<int>(mySkull));
		guildAssistReroll(bot, a, "fight_over");
		return false;
	}
	if (now - a.phaseSinceMs > ASSIST_COOLDOWN_MAX_MS) {
		guildAssistReroll(bot, a, "cooldown_timeout");
		return false;
	}
	// Drift back the way it came while the marks run out.
	if (player->listWalkDir.empty() && a.origin.x != 0 && a.origin.z == cur.z && cheb(cur, a.origin) > 1
	    && bot.fcState == FloorChangeState::NONE) {
		goToWithDoors(bot, a.origin, 1);
	}
	return true;
}

// ============================================================================
// #80 round 13: the hibernate / deactivate hold
// ============================================================================

// An assist ally stays in the world until the assist releases it (#452: it then rerolls, no logout) or an
// operator's `/cavebot <bot> hibernate` (path "admin"); the callers skip that one. Every other path --
// the Lua hysteresis, roam, hibernateall, bed, a party cascade, the population scheduler, reclaim -- is
// held, as a trade holds a bot. Bounded by the record itself: approach TTL+30 s, fight 10 min, cooldown
// 15 min, 30 min overall; each cap releases the ally and with it the hold.
bool BotEngine::assistHoldsBot(uint32_t guid, std::string_view path) {
	auto it = assistAllies_.find(guid);
	if (it == assistAllies_.end()) return false;
	GuildAssistAlly& a = it->second;
	a.hibHolds++;
	assist60s_.hibHeld++;
	assistTotal_.hibHeld++;
	const int64_t now = OTSYS_TIME();
	if (now >= a.nextHoldLogMs) {
		a.nextHoldLogMs = now + ASSIST_HOLD_LOG_MS;
		auto bi = guidToIndex_.find(guid);
		botlog::debug("[GUILD_ASSIST] hibernate held id=#{} ally='{}' path={} reason=assist_ally kind={} phase={} phaseS={} holds={}",
			a.callId, bi != guidToIndex_.end() ? bots_[bi->second].name : std::to_string(guid), path, a.woken ? "woken" : "awake",
			phaseName(static_cast<uint8_t>(a.phase)), (now - a.phaseSinceMs) / 1000, a.hibHolds);
	}
	return true;
}

// ============================================================================
// /cavebot guilds assist [on|off|status], /cavebot guilds assisttest <victim>;<attacker>[;<ally>...]
// ============================================================================

std::string BotEngine::guildAssistCommand(const std::string& args) {
	// #440: machine-readable list of the allies every ambient hibernate path holds, with the retry-after the
	// Lua hysteresis applies to each (it polls this only after a refused ask, at most once per bot per 10 s).
	if (args == "held") {
		std::string guids;
		for (const auto& [guid, a] : assistAllies_) {
			if (!guids.empty()) guids += ',';
			guids += std::to_string(guid);
		}
		return fmt::format("assistheld n={} retryMs={} guids={}", assistAllies_.size(), ASSIST_LUA_RETRY_MS, guids);
	}
	if (args == "on" || args == "off") {
		assistOn_ = args == "on";
		botlog::debug("[GUILD_ASSIST] switch {} (runtime; botGuildAssistEnable={} is the default at every engine load)", args,
			g_configManager().getBoolean(BOT_GUILD_ASSIST_ENABLE) ? "true" : "false");
	} else if (args == "players on" || args == "players off") {
		// #452 sub-switch: player guilds (bot victims and real victims) take part. On at every engine load.
		assistPlayersOn_ = args == "players on";
		botlog::debug("[GUILD_ASSIST] switch players {} (runtime; on at every engine load)", assistPlayersOn_ ? "on" : "off");
	} else if (!args.empty() && args != "status") {
		return "usage: guilds assist [on|off|status|held|players on|players off] | guilds assisttest <victim>;<attacker>[;<ally>...]";
	}
	const int64_t now = OTSYS_TIME();
	std::string out = fmt::format("[GUILD_ASSIST] switch={} players={} playerGuildBots={} guilds={} chance={}% radius={} wakeRadius={} maxAllies={} maxWakes={} "
		"wakeSpacingMs={} ttlMs={} guildCooldownMs={} maxCalls={} allyChance={}% densityReserve={} gangTargetPlayers={} | "
		"total opened={} realVictims={} skipped={} joins={} wakes=ok:{}/held:{}/refused:{} reserveUsed={} allyRollSkips={} engages={} "
		"holds={} hibHeld={} rerolls={} releases={} drops={}\n",
		assistOn_ ? "on" : "off", assistPlayersOn_ ? "on" : "off", g_botPlayerGuildOfBot.size(), g_botGuildSides.empty() ? "off" : "on",
		g_configManager().getNumber(BOT_GUILD_ASSIST_CHANCE_PCT),
		g_configManager().getNumber(BOT_GUILD_ASSIST_RADIUS), g_configManager().getNumber(BOT_GUILD_ASSIST_WAKE_RADIUS),
		g_configManager().getNumber(BOT_GUILD_ASSIST_MAX_ALLIES), g_configManager().getNumber(BOT_GUILD_ASSIST_MAX_WAKES),
		g_configManager().getNumber(BOT_GUILD_ASSIST_WAKE_SPACING_MS), g_configManager().getNumber(BOT_GUILD_ASSIST_CALL_TTL_MS),
		g_configManager().getNumber(BOT_GUILD_ASSIST_GUILD_COOLDOWN_MS), g_configManager().getNumber(BOT_GUILD_ASSIST_MAX_CALLS),
		g_configManager().getNumber(BOT_GUILD_ASSIST_ALLY_CHANCE_PCT),
		g_configManager().getBoolean(BOT_GUILD_ASSIST_DENSITY_RESERVE) ? "on" : "off",
		g_configManager().getBoolean(BOT_GANG_TARGET_PLAYERS) ? "on" : "off", assistTotal_.opened, assistTotal_.realVictims, assistTotal_.skipped,
		assistTotal_.joins, assistTotal_.wakesOk, assistTotal_.wakesHeld, assistTotal_.wakesRefused, assistTotal_.reserveUsed,
		assistTotal_.allyRollSkips, assistTotal_.engages, assistTotal_.holds, assistTotal_.hibHeld, assistTotal_.rerolls, assistTotal_.releases,
		assistTotal_.drops);
	for (const auto& [id, c] : assistCalls_) {
		out += fmt::format("  call #{} {} victim='{}'{} attacker='{}' joined={} woken={} engaged={} queued={} ageS={}{}\n", id,
			c.closed ? fmt::format("closed({})", c.endReason) : std::string("open"), c.victimName, c.victimReal ? " (player)" : "",
			c.attackerName, c.joined, c.woken,
			c.engaged, c.wakeQueue.size(), (now - c.openedMs) / 1000, c.forced ? " forced" : "");
	}
	for (const auto& [guid, a] : assistAllies_) {
		auto it = guidToIndex_.find(guid);
		out += fmt::format("  ally '{}' call=#{} kind={} phase={} forS={} hibHolds={}\n",
			it != guidToIndex_.end() ? bots_[it->second].name : std::to_string(guid), a.callId, a.woken ? "woken" : "awake",
			phaseName(static_cast<uint8_t>(a.phase)), (now - a.phaseSinceMs) / 1000, a.hibHolds);
	}
	return out;
}

// #452: <victim> may also be a REAL player online in a player guild that has bots (allies = that guild's bots).
// #80 test hook (the gangtest pattern): opens a call as if <victim> had just been attacked by <attacker>,
// without waiting for an organic fight and its chance roll. Skipped: the switch, the chance roll, the
// guild cooldown, the call cap and the one-call-per-guild rule. Kept: every safety gate (managed guild,
// non-ally attacker, staff, no-PvP, #123 levels, outleveling, human party, PZ) and, at engage time, the
// skull rule -- so attack the victim first (a headless client, or `/cavebot <bot> pk <victim>`) to give the
// attacker its white skull. Named allies are used as given (radius and floor skipped; a named hibernated
// ally is woken through `wakeproximity off`, still through the in-view guard); none named = the normal
// selection.
std::string BotEngine::guildAssistTest(const std::string& args) {
	const auto names = splitNames(args);
	if (names.size() < 2) {
		return "usage: guilds assisttest <victim>;<attacker>[;<ally>...]  ('|' also separates)";
	}
	if (!botGuildSidesActive()) {
		return "assisttest: no bot guilds and no bots in player guilds in this engine (botGuildsEnable / guilds players off, or "
		       "nothing read yet)";
	}
	auto findBot = [&](const std::string& n) -> BotState* {
		for (auto& b : bots_) {
			if (strcasecmp(b.name.c_str(), n.c_str()) == 0) return &b;
		}
		return nullptr;
	};
	AssistVictim v;
	if (BotState* victim = findBot(names[0])) {
		if (victim->hibernated || !victim->getPlayer()) {
			return fmt::format("assisttest: victim '{}' is not an awake bot", names[0]);
		}
		v.bot = victim;
		v.player = victim->getPlayer();
		v.guid = victim->guid;
		v.name = victim->name;
		v.guildId = botSideGuildOf(victim->guid);
	} else {
		const auto rp = g_game().getPlayerByName(names[0]);
		if (!rp || rp->isBotPlayer()) {
			return fmt::format("assisttest: victim '{}' is neither an awake bot nor a real player online", names[0]);
		}
		v.player = rp;
		v.guid = rp->getGUID();
		v.name = rp->getName();
		v.guildId = rp->getGuild() ? rp->getGuild()->getId() : 0;
	}
	auto attacker = g_game().getPlayerByName(names[1]);
	if (!attacker) {
		return fmt::format("assisttest: attacker '{}' is not online", names[1]);
	}
	std::vector<BotState*> named;
	for (size_t i = 2; i < names.size(); ++i) {
		BotState* b = findBot(names[i]);
		if (!b) return fmt::format("assisttest: '{}' is not a registered bot", names[i]);
		named.push_back(b);
	}
	std::string why;
	std::string detail;
	const uint32_t id = openGuildAssistCall(v, attacker, true, named, why, detail);
	if (id == 0) {
		botlog::debug("[GUILD_ASSIST] skip reason={} victim='{}' attacker='{}' (forced assisttest){}{}", why, v.name,
			attacker->getName(), detail.empty() ? "" : " ", detail);
		return fmt::format("assisttest: no call, reason={}{}{}", why, detail.empty() ? "" : " ", detail);
	}
	const auto& c = assistCalls_[id];
	std::string awake;
	for (const auto& [g, a] : assistAllies_) {
		if (a.callId != id) continue;
		if (auto it = guidToIndex_.find(g); it != guidToIndex_.end()) {
			if (!awake.empty()) awake += ';';
			awake += bots_[it->second].name;
		}
	}
	std::string queued;
	for (uint32_t g : c.wakeQueue) {
		if (auto it = guidToIndex_.find(g); it != guidToIndex_.end()) {
			if (!queued.empty()) queued += ';';
			queued += bots_[it->second].name;
		}
	}
	return fmt::format("assisttest: call #{} victim='{}' attacker='{}' skull={} awake=[{}] queued=[{}]{}{}{}", id, v.name,
		attacker->getName(), static_cast<int>(attacker->getSkull()), awake, queued, detail.empty() ? "" : " refused=[", detail,
		detail.empty() ? "" : "]");
}
