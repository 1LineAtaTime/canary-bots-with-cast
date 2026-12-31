/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_runaway.cpp -- A ranged hunter whose target runs away at low health, or steps out of sight.
//
// Such a bot backed off from the other monsters while it kept a target it could not hit, and cast nothing:
// every attack, area spells included, waited for sight of that one target. Now (rules in
// bot_runawaycore.hpp):
//   - area spells and area runes go out whatever the target does (castSpell);
//   - a monster that runs away is no reason to back off (chaseTarget);
//   - the bot steps after its running target while that is safe (`finish`);
//   - if that is not possible, it takes another monster it can hit at once (`switch`), also while it runs
//     back along the route;
//   - a target whose health does not fall for 10 s is left alone for 7 s, not for the whole lap (`bench`).
// Only for bots that keep distance: a knight walks up to its target anyway.
//
// The fight meter below is the acceptance signal, and runs with the switch off as well:
// `/cavebot runaway status`, and `[RUNAWAY] 60s` in the log.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

namespace {
	constexpr int64_t METER_GAP_MS = 1000;     // longer without a target = the fight is over
	constexpr int64_t METER_PAUSE_MS = 4000;   // attacks go out every 2-2.3 s
	constexpr int64_t METER_RUNNER_MS = 8000;

	int32_t tileDist(const Position& a, const Position& b) {
		return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)),
		                std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
	}

	void closePause(FightMeter& m, int64_t end) {
		const int64_t len = m.sinceMs > 0 ? end - m.sinceMs : 0;
		if (len >= METER_PAUSE_MS) {
			auto& st = runawayStats();
			st.pauses++;
			st.pauseMs += len;
			if (m.reachMs >= METER_PAUSE_MS / 2) {
				st.idle++;
				st.idleMs += len;
				st.idleMaxMs = std::max(st.idleMaxMs, len);
				if (len >= 6000) st.idle6++;
			}
		}
		m.sinceMs = 0;
		m.reachMs = 0;
		m.reach = m.noted = false;
	}
}

std::shared_ptr<Creature> BotEngine::preyInReach(BotState& bot, const std::shared_ptr<Player>& player, uint32_t exceptId) {
	const HuntScript* script = nullptr;
	for (const auto& s : huntScripts_) {
		if (s.id == bot.huntScriptId) { script = &s; break; }
	}
	if (!script || botFightsBlockersOnly(bot, script)) return nullptr;

	const int32_t reach = getHitReach(bot, player);
	const int32_t nearest = getHoldBand(bot, getEffectiveKeepDistance(bot)).lo;
	const auto run = s_runaway.find(bot.guid);
	const int64_t now = OTSYS_TIME();
	refreshSpectatorCacheIfStale(bot);

	// In reach and in sight, so no path search. First any but the one just left, then one that is not
	// too close already, then the nearest.
	std::shared_ptr<Creature> best;
	int32_t bestRank = -1, bestDist = 999;
	for (const uint32_t mid : bot.cachedMonsterIds) {
		if (mid == exceptId) continue;
		const auto creature = g_game().getCreatureByID(mid);
		if (!creature || creature->isRemoved() || creature->getHealth() <= 0) continue;
		const Position pos = creature->getPosition();
		if (pos.z != bot.currentPos.z) continue;
		const int32_t dist = tileDist(pos, bot.currentPos);
		if (dist > reach || !g_game().map.isSightClear(bot.currentPos, pos, true)) continue;
		const bool dropped = run != s_runaway.end() && botrunaway::isDropped(run->second, mid, now);
		const int32_t rank = (dropped ? 0 : 2) + (dist >= nearest ? 1 : 0);
		if (rank < bestRank || (rank == bestRank && dist >= bestDist)) continue;
		if (!isHuntPrey(bot, player, *script, creature, "reach")) continue;
		best = creature;
		bestRank = rank;
		bestDist = dist;
	}
	return best;
}

std::shared_ptr<Creature> BotEngine::runawayTick(BotState& bot, const std::shared_ptr<Player>& player,
	const std::shared_ptr<Creature>& target, bool& finish) {
	finish = false;
	if (!s_runawayEnabled) return target;
	const int32_t keepDist = getEffectiveKeepDistance(bot);
	if (keepDist <= 0) return target;

	const int64_t now = OTSYS_TIME();
	auto& run = s_runaway[bot.guid];
	const auto monster = target->getMonster();
	botrunaway::observe(run, target->getID(), target->getHealth(), canHitNow(bot, player, target),
		monster && monster->isFleeing(), now);
	if (run.canHit) return target;

	auto& st = runawayStats();
	const Position tpos = target->getPosition();
	if (run.fleeing && bot.huntPhase == HuntPhase::PATROLLING) {
		botrunaway::Situation s;
		s.kiting = botIsKiting(bot.guid);
		s.hpPct = player->getMaxHealth() > 0 ? static_cast<int32_t>(static_cast<int64_t>(player->getHealth()) * 100 / player->getMaxHealth()) : 100;
		s.dist = tileDist(tpos, bot.currentPos);
		for (const auto& script : huntScripts_) {
			if (script.id != bot.huntScriptId) continue;
			if (bot.huntWaypointIdx < script.patrolWaypoints.size()) {
				s.wpDist = tileDist(script.patrolWaypoints[bot.huntWaypointIdx].pos, bot.currentPos);
			}
			break;
		}
		const int32_t nearest = getHoldBand(bot, keepDist).lo;
		refreshSpectatorCacheIfStale(bot);
		for (const uint32_t mid : bot.cachedMonsterIds) {
			const auto creature = mid == run.target ? nullptr : g_game().getCreatureByID(mid);
			if (!creature || creature->isRemoved() || creature->getHealth() <= 0) continue;
			const Position pos = creature->getPosition();
			if (pos.z != bot.currentPos.z || tileDist(pos, bot.currentPos) >= nearest) continue;
			if (const auto m = creature->getMonster(); m && !m->isFleeing()) s.threats++;
		}
		const auto verdict = botrunaway::finishCheck(run, s);
		st.finish[static_cast<size_t>(verdict)]++;
		if (verdict == botrunaway::Finish::Go) {
			if (run.finishTickMs == 0) {
				st.finishes++;
				botlog::debug("[RUNAWAY] finish bot='{}' target='{}' hp={}/{} dist={} threats={} hpPct={}", bot.name,
					target->getName(), target->getHealth(), target->getMaxHealth(), s.dist, s.threats, s.hpPct);
			}
			botrunaway::spendFinish(run, now);
			finish = true;
			return target;
		}
	}

	if (!botrunaway::switchDue(run, now)) return target;
	run.scannedMs = now;
	const auto next = preyInReach(bot, player, target->getID());
	if (!next) return target;

	botlog::debug("[RUNAWAY] switch bot='{}' from='{}' hp={}/{} dist={} flees={} unhitMs={} finishMs={} kite={} -> '{}' hp={}/{} dist={}",
		bot.name, target->getName(), target->getHealth(), target->getMaxHealth(), tileDist(tpos, bot.currentPos), run.fleeing,
		now - run.unhitSinceMs, run.finishMs, botIsKiting(bot.guid), next->getName(), next->getHealth(), next->getMaxHealth(),
		tileDist(next->getPosition(), bot.currentPos));
	st.switches++;
	if (botrunaway::noteSwitch(run, next->getID(), now)) st.pingpong++;
	// The fight goes on: s_fightProgress keeps its per-target lows, only the 10 s health rule starts over.
	bot.huntTargetId = next->getID();
	bot.huntChaseFailCount = 0;
	s_targetHpTracker.erase(bot.guid);
	s_lastTrackedTargetId.erase(bot.guid);
	player->setFollowCreature(nullptr);
	return next;
}

void BotEngine::noteRunawayKill(BotState& bot) {
	if (getEffectiveKeepDistance(bot) <= 0) return;
	runawayStats().kills++;
	const auto it = s_runaway.find(bot.guid);
	if (it == s_runaway.end()) return;
	if (it->second.target == bot.huntTargetId && it->second.finishTickMs > 0) runawayStats().finishKills++;
	botrunaway::noteKill(it->second);
}

void BotEngine::tickFightMeter(BotState& bot, const std::shared_ptr<Player>& player) {
	if (getEffectiveKeepDistance(bot) <= 0) return;
	const int64_t now = OTSYS_TIME();
	auto& st = runawayStats();
	auto& m = s_fightMeter[bot.guid];

	std::erase_if(m.runners, [&](const auto& r) {
		const auto c = g_game().getCreatureByID(r.first);
		if (!c || c->isRemoved() || c->getHealth() <= 0) {
			(now - r.second <= METER_RUNNER_MS ? st.runnersFast : st.runnersLate)++;
			return true;
		}
		if (now - r.second <= METER_RUNNER_MS) return false;
		st.runnersLate++;
		return true;
	});

	const int64_t dt = now - m.tickMs;
	m.tickMs = now;
	const auto target = bot.huntTargetId > 0 ? g_game().getCreatureByID(bot.huntTargetId) : nullptr;
	if (!target || target->isRemoved() || target->getHealth() <= 0) {
		if (m.sinceMs > 0 && now - m.targetMs > METER_GAP_MS) closePause(m, m.targetMs);
		return;
	}
	if (m.sinceMs == 0 || dt > METER_GAP_MS) {
		closePause(m, m.targetMs);
		m.sinceMs = now;
	} else {
		st.fightMs += dt;
		st.hurt += std::max(0, m.hp - player->getHealth());
		if (player->getExperience() > m.xp) st.xp += static_cast<int64_t>(player->getExperience() - m.xp);
	}
	m.targetMs = now;
	m.hp = player->getHealth();
	m.xp = player->getExperience();

	if (const auto monster = target->getMonster(); monster && monster->isFleeing() && m.runner != target->getID()) {
		m.runner = target->getID();
		st.runners++;
		m.runners.emplace_back(m.runner, now);
	}

	if (const auto it = s_lastAttackCast.find(bot.guid); it != s_lastAttackCast.end() && it->second > m.sinceMs) {
		const int64_t cast = it->second;
		closePause(m, cast);
		m.sinceMs = cast;
	} else if (now - m.sinceMs > METER_GAP_MS) {
		if (now - m.scanMs >= METER_GAP_MS) {
			m.scanMs = now;
			m.reach = preyInReach(bot, player, 0) != nullptr;
		}
		// The strongest area spells block all attack spells for 4 s: that is the game, not a pause. Nor is a turn it lets pass.
		const bool cooldown = player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, SPELLGROUP_ATTACK) || turnLost(bot, botefficiency::Kind::ATTACK);
		if (m.reach && !cooldown) m.reachMs += std::min(dt, METER_GAP_MS);
		if (!m.noted && m.reachMs >= METER_PAUSE_MS / 2 && now - m.sinceMs >= METER_PAUSE_MS) {
			m.noted = true;
			const auto other = preyInReach(bot, player, 0);
			const auto monster = target->getMonster();
			botlog::debug("[RUNAWAY] idle arm={} bot='{}' voc={} hunt={} hp={}% mana={}% kite={} attackCooldown={} target='{}' hp={}/{} dist={} flees={} canHit={} reach='{}' dist={}",
				s_runawayEnabled ? "on" : "off", bot.name, getBaseVocation(bot.vocationId), bot.huntScriptId,
				player->getHealth() * 100LL / std::max(1, player->getMaxHealth()), player->getMana() * 100LL / std::max<int64_t>(1, player->getMaxMana()),
				botIsKiting(bot.guid), cooldown,
				target->getName(), target->getHealth(), target->getMaxHealth(), tileDist(target->getPosition(), bot.currentPos),
				monster && monster->isFleeing(), canHitNow(bot, player, target), other ? other->getName() : "",
				other ? tileDist(other->getPosition(), bot.currentPos) : 0);
		}
	}
}

std::string BotEngine::runawayReport(bool on) {
	static constexpr std::array<const char*, static_cast<size_t>(botrunaway::Finish::Count)> FINISH_NAMES {
		"go", "hittable", "spent", "kiting", "health", "threats", "range", "drift"
	};
	static constexpr std::array<const char*, static_cast<size_t>(ChaseBranch::Count)> CHASE_NAMES {
		"walking", "pause", "kite", "drift", "retreat", "corner", "clear", "hold", "approach", "nopath", "finish"
	};
	const auto& st = s_runawayStats[on ? 1 : 0];
	const double min = std::max(1.0, static_cast<double>(st.fightMs)) / 60000.0;
	std::string out = fmt::format(
		"arm={} fightMin={:.1f} idlePct={:.2f} idle={} idle6={} idleMaxMs={} pausePct={:.2f} pauses={} runners={} fast={} late={} "
		"stuck={} stuckFlee={} finishes={} finishKills={} switches={} pingpong={} kills={} xp={} hurt={} noSight={} noOption={} areaNoSight={} kites={}",
		on ? "on" : "off", min, 100.0 * static_cast<double>(st.idleMs) / (min * 60000.0), st.idle, st.idle6, st.idleMaxMs,
		100.0 * static_cast<double>(st.pauseMs) / (min * 60000.0), st.pauses, st.runners, st.runnersFast, st.runnersLate, st.stuck,
		st.stuckFlee, st.finishes, st.finishKills, st.switches, st.pingpong, st.kills, st.xp, st.hurt, st.noSight, st.noOption,
		st.areaNoSight, st.kites);
	out += " finish[";
	for (size_t i = 0; i < st.finish.size(); ++i) out += fmt::format("{}{}={}", i ? " " : "", FINISH_NAMES[i], st.finish[i]);
	out += "] ticks[";
	for (size_t i = 0; i < st.chase.size(); ++i) out += fmt::format("{}{}={}", i ? " " : "", CHASE_NAMES[i], st.chase[i]);
	return out + "]";
}

std::string BotEngine::runawayCommand(const std::string& arg) {
	if (arg == "on" || arg == "off") {
		s_runawayEnabled = arg == "on";
		s_runaway.clear();
		s_fightMeter.clear(); // a pause must not be split between the arms
		return fmt::format("runaway={}", arg);
	}
	if (arg == "reset") {
		s_runawayStats = {};
		s_fightMeter.clear();
		return "runaway counters cleared.";
	}
	if (arg != "status") return "usage: /cavebot runaway [status|on|off|reset]";
	return fmt::format("runaway={}\n{}\n{}", s_runawayEnabled ? "on" : "off", runawayReport(false), runawayReport(true));
}
