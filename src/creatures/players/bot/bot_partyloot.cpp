/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_partyloot.cpp -- In a team hunt of bots only, everybody opens the bodies.
//
// Before, only the leader did, one fight after the other, and walked back and forth for it. Now the team
// has one list of bodies and one pass per engine step (tickTeamLoot):
//   - passing: whoever stands beside a body opens it, with every other one around it (openNearbyCorpses),
//     in fights too. No bot waits or turns round for that;
//   - walking: the closest free bot goes to a body, never two to the same one (bot_partylootcore.hpp).
//     In a fight, and while the leader gathers monsters, only the bots that keep their distance do that,
//     a few steps, and only to a body with no monster near it;
//   - between two fights the leader waits a moment for the bots that are on their way to a body.
// The opening itself, and which bodies a bot may open, is the code of the solo hunt (bot_hunt.cpp). Solo
// hunts, and teams with a real player, do not come here.
//
// `/cavebot teamloot on|off|status|reset`; off = only the leader opens bodies, while the counters go on,
// for a comparison on one server. `[PARTY_LOOT] 60s` in the log.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"
#include "creatures/players/bot/bot_partylootcore.hpp"

using botpartyloot::End;
using botpartyloot::tiles;

namespace {
	constexpr int64_t SHARE_MS = 200;
	constexpr int64_t TEAM_IDLE_MS = 30000; // a team that stopped hunting this long ago is forgotten
	constexpr int32_t LEFT_BEHIND = 10;     // no bot of the team this close: it left the body behind
	constexpr int32_t THREAT_NEAR_BODY = 2;
	constexpr int32_t ATTACKER_REACH = 7; // a monster further from its target is not in the fight yet
	constexpr int32_t HEALER_FREE_PCT = 70; // the healer stays put while a member has less health
	constexpr size_t BODIES_MAX = 120;

	constexpr std::array<const char*, static_cast<size_t>(End::Count)> END_NAMES {
		"reached", "opened", "fight", "hit", "heal", "far", "floor", "retreat", "follow", "path", "time", "unable"
	};
	constexpr std::array<const char*, PARTY_ROLE_MONK + 1> ROLE_NAMES { "?", "leader", "healer", "mage", "paladin", "monk" };

	struct TeamBody {
		std::weak_ptr<Container> corpse;
		Position pos;
		int64_t seenMs = 0;
		int64_t readyMs = 0; // the pause a player makes before opening
		bool claimed = false; // seen while it was still ours by name; the server forgets that after 10 s
		bool left = false;
		bool opened = false;
		uint32_t openedBy = 0;
		std::vector<uint32_t> refused; // bots that could not get there
	};

	struct TeamLoot {
		std::vector<TeamBody> bodies;
		std::unordered_map<uint32_t, int64_t> nextOpenMs;
		std::unordered_map<uint32_t, int64_t> nextFightWalkMs;
		int64_t nextHealerWalkMs = 0;
		botpartyloot::Hold hold;
		int64_t censusMs = 0;
		int64_t shareMs = 0;
		int64_t windowUntilMs = 0; // somebody opened a body: the others are worth a walk for this long
		int64_t activeMs = 0;
		bool active = false;
		bool fight = false;
		bool holding = false;
	};
	// partyHuntId ->
	std::unordered_map<uint32_t, TeamLoot> s_teams;

	struct Goal {
		uint32_t partyHuntId = 0;
		std::weak_ptr<Container> corpse;
		Position pos;
		int64_t deadlineMs = 0;
		int64_t nextStepMs = 0;
		uint8_t fails = 0;
		bool fight = false;
		std::vector<Direction> route; // the steps queued for it; the next one is the last

		// Are the queued steps still these, or did something else send the bot elsewhere?
		[[nodiscard]] bool owns(const std::vector<Direction>& queued) const {
			return !queued.empty() && queued.size() <= route.size() && std::equal(queued.begin(), queued.end(), route.begin());
		}
	};
	// bot guid ->
	std::unordered_map<uint32_t, Goal> s_goals;

	bool s_teamLootOn = true;

	struct Stats {
		int64_t teamMs = 0, holdMs = 0, waitSumMs = 0;
		uint64_t bodies = 0, opened = 0, left = 0, others = 0, walks = 0, fightWalks = 0, inFight = 0, viaWalk = 0;
		uint64_t refused = 0, sameBody = 0;
		std::array<uint64_t, ROLE_NAMES.size()> byRole {};
		std::array<uint64_t, static_cast<size_t>(End::Count)> ends {};
		std::array<uint32_t, 601> waits {}; // body -> opened, in tenths of a second; the last one = longer
	};
	std::array<Stats, 2> s_stats;
	Stats& stats() {
		return s_stats[s_teamLootOn ? 1 : 0];
	}

	TeamBody* findBody(TeamLoot& team, const std::shared_ptr<Container>& corpse) {
		for (auto& b : team.bodies) {
			if (b.corpse.lock() == corpse) return &b;
		}
		return nullptr;
	}

	struct Runner {
		BotState* bot = nullptr;
		std::shared_ptr<Player> player;
		Position pos;
		botpartyloot::Walker walker;
		End hinder = End::Count;
		bool free = false; // may take another body now
	};
}

bool BotEngine::teamLootActive(const BotState& leader) const {
	if (!s_teamLootOn || leader.partyHuntId == 0 || !leader.isPartyHuntLeader) return false;
	const auto it = s_teams.find(leader.partyHuntId);
	return it != s_teams.end() && it->second.active;
}

bool BotEngine::teamLootHolds(const BotState& leader) const {
	const auto it = s_teams.find(leader.partyHuntId);
	return it != s_teams.end() && it->second.active && it->second.holding;
}

bool BotEngine::teamLootWalking(uint32_t guid) const {
	return s_goals.contains(guid);
}

bool BotEngine::teamLootClaimed(const BotState& bot, const std::shared_ptr<Container>& corpse) const {
	if (!s_teamLootOn || bot.partyHuntId == 0) return false;
	const auto it = s_teams.find(bot.partyHuntId);
	if (it == s_teams.end() || !it->second.active) return false;
	const auto* body = findBody(it->second, corpse);
	return body && body->claimed;
}

void BotEngine::dropTeamLootWalk(uint32_t guid) {
	s_goals.erase(guid);
}

void BotEngine::dropTeamLoot(uint32_t partyHuntId) {
	s_teams.erase(partyHuntId);
	std::erase_if(s_goals, [&](const auto& g) { return g.second.partyHuntId == partyHuntId; });
}

// From openCorpse, whoever opened it and by whichever pass.
void BotEngine::teamLootOpened(const BotState& bot, const std::shared_ptr<Container>& corpse) {
	if (bot.partyHuntId == 0) return;
	const auto it = s_teams.find(bot.partyHuntId);
	if (it == s_teams.end() || !it->second.active) return;
	auto& team = it->second;
	const int64_t now = OTSYS_TIME();
	team.windowUntilMs = now + lootCfg_.windowMs;

	auto& st = stats();
	st.opened++;
	st.byRole[bot.isPartyHuntLeader ? PARTY_ROLE_TANK : std::min<size_t>(bot.partyRole, PARTY_ROLE_MONK)]++;
	if (team.fight) st.inFight++;
	if (const auto g = s_goals.find(bot.guid); g != s_goals.end() && g->second.corpse.lock() == corpse) st.viaWalk++;

	auto* body = findBody(team, corpse);
	if (!body) { // opened before the next look round
		st.bodies++;
		st.waits[0]++;
		return;
	}
	body->opened = true;
	body->openedBy = bot.guid;
	if (body->left) st.left--; // they came back for it
	const int64_t wait = std::max<int64_t>(0, now - body->seenMs);
	st.waitSumMs += wait;
	st.waits[std::min<size_t>(static_cast<size_t>(wait / 100), st.waits.size() - 1)]++;
}

void BotEngine::endTeamLootWalk(BotState& bot, uint8_t why) {
	const auto it = s_goals.find(bot.guid);
	if (it == s_goals.end()) return;
	const Goal goal = it->second;
	s_goals.erase(it);
	const auto end = static_cast<End>(why);
	stats().ends[why]++;

	if (const auto t = s_teams.find(goal.partyHuntId); t != s_teams.end()) {
		t->second.shareMs = 0; // somebody is free: share out again at once
		if (goal.fight) t->second.nextFightWalkMs[bot.guid] = OTSYS_TIME() + botpartyloot::FIGHT_PAUSE_MS;
		if (end == End::Heal) t->second.nextHealerWalkMs = OTSYS_TIME() + botpartyloot::HEAL_PAUSE_MS;
		if (end == End::Path || end == End::Time) {
			if (auto* body = findBody(t->second, goal.corpse.lock()); body && !body->corpse.expired()) {
				body->refused.push_back(bot.guid);
				stats().refused++;
			}
		}
	}
	if (end == End::Reached) return;
	if (const auto player = bot.getPlayer(); player && goal.owns(player->listWalkDir)) {
		player->listWalkDir.clear();
		player->stopEventWalk();
	}
	castLog(bot, fmt::format("PARTY_LOOT: no longer going to the body at ({},{},{}): {}", goal.pos.x, goal.pos.y, goal.pos.z,
		END_NAMES[why]));
}

void BotEngine::tickTeamLoot(int64_t now) {
	if (!lootCfg_.enable || !lootCfg_.team) {
		if (!s_teams.empty()) {
			s_teams.clear();
			s_goals.clear();
		}
		return;
	}
	for (const auto& [partyHuntId, leaderGuid] : s_partyHuntLeaderGuid) {
		tickTeamLootOf(partyHuntId, leaderGuid, now);
	}
	std::erase_if(s_teams, [&](const auto& t) { return now - t.second.activeMs > TEAM_IDLE_MS; });
}

// One step of one team: what every part of it needs to know.
struct BotEngine::TeamLootPass {
	uint32_t partyHuntId = 0;
	int64_t now = 0;
	BotState& leader;
	std::shared_ptr<Player> leaderPlayer;
	Position leaderPos;
	TeamLoot& team;
	std::vector<Runner> runners; // the leader last: of two bots beside a body, the one that is not tanking opens it
	botpartyloot::Situation situation;
	std::vector<Position> monsters;

	[[nodiscard]] bool monsterNear(const Position& pos) const {
		return std::ranges::any_of(monsters, [&](const Position& m) { return m.z == pos.z && tiles(m, pos) <= THREAT_NEAR_BODY; });
	}
};

void BotEngine::tickTeamLootOf(uint32_t partyHuntId, uint32_t leaderGuid, int64_t now) {
	const auto stop = [&] { // no team (yet, or any more): the leader's own passes take over
		const auto t = s_teams.find(partyHuntId);
		if (t == s_teams.end() || !t->second.active) return;
		t->second.active = false;
		t->second.holding = false;
		std::vector<uint32_t> walking;
		for (const auto& [guid, goal] : s_goals) {
			if (goal.partyHuntId == partyHuntId) walking.push_back(guid);
		}
		for (const uint32_t guid : walking) {
			if (const auto bi = guidToIndex_.find(guid); bi != guidToIndex_.end()) {
				endTeamLootWalk(bots_[bi->second], static_cast<uint8_t>(End::Unable));
			}
		}
	};
	const auto li = guidToIndex_.find(leaderGuid);
	if (li == guidToIndex_.end() || bots_[li->second].hibernated) return stop();
	BotState& leader = bots_[li->second];
	const auto leaderPlayer = leader.getPlayer();
	const auto party = leaderPlayer ? leaderPlayer->getParty() : nullptr;
	const auto members = s_partyHuntMembers.find(partyHuntId);
	if (!party || members == s_partyHuntMembers.end() || !leader.active || leader.state != BotAIState::HUNTING
		|| !lootGatePasses(leader, leaderPlayer)) {
		return stop();
	}

	std::vector<Runner> runners;
	const auto add = [&](BotState& bot, const std::shared_ptr<Player>& player) {
		if (player->isRemoved() || player->getHealth() <= 0) return;
		Runner r;
		r.bot = &bot;
		r.player = player;
		r.pos = player->getPosition();
		auto& w = r.walker;
		w.leader = bot.guid == leaderGuid;
		w.able = bot.active && !bot.aiPaused && bot.wakeQuietTicks == 0 && bot.deathPauseUntil <= now && !dyingBots_.contains(bot.guid)
			&& !tradeHoldsBot(bot.guid) && !pendingRescues_.contains(bot.guid) && !bedSleepers_.contains(bot.guid);
		w.caster = !w.leader && getPartyHuntKeepDistance(bot, &leader) > 0;
		w.healer = !w.leader && bot.partyRole == PARTY_ROLE_HEALER;
		runners.push_back(std::move(r));
	};
	for (const uint32_t guid : members->second) {
		const auto bi = guidToIndex_.find(guid);
		if (guid == leaderGuid || bi == guidToIndex_.end()) continue;
		BotState& bot = bots_[bi->second];
		if (bot.hibernated || bot.state != BotAIState::PARTY || bot.partyHuntId != partyHuntId) continue;
		if (const auto player = bot.getPlayer(); player && player->getParty() == party) add(bot, player);
	}
	if (runners.empty()) return stop();
	add(leader, leaderPlayer);

	auto& team = s_teams[partyHuntId];
	auto& st = stats();
	if (!team.active) {
		team.active = true;
		if (s_teamLootOn) {
			endLootRun(leader, false); // a walk of its own pass
			auto& run = s_lootRun[leaderGuid];
			run.adjPending.reset();
			run.candidates.clear();
			run.blocked.clear();
		}
	} else {
		const int64_t step = std::min<int64_t>(now - team.activeMs, 1000);
		st.teamMs += step;
		if (team.holding) st.holdMs += step;
	}
	team.activeMs = now;

	const auto target = leaderPlayer->getAttackedCreature();
	const auto lure = s_lure.find(leaderGuid);
	const bool luring = lure != s_lure.end() && lure->second.phase == LurePhase::Luring;
	const bool wasFight = team.fight;
	const bool leaderFights = leader.huntTargetId != 0 || (target && target->getHealth() > 0);
	TeamLootPass pass { .partyHuntId = partyHuntId,
		                .now = now,
		                .leader = leader,
		                .leaderPlayer = leaderPlayer,
		                .leaderPos = leaderPlayer->getPosition(),
		                .team = team,
		                .runners = std::move(runners),
		                .situation = { .combat = leaderFights || luring } };

	if (team.censusMs == 0 || now - team.censusMs >= lootCfg_.scanMs || leader.lastKillTime >= team.censusMs) {
		teamLootCensus(pass);
	}
	team.fight = leaderFights || wasFight; // until the look round below, for what is opened in passing
	if (s_teamLootOn) teamLootPassing(pass);
	team.fight = leaderFights;
	const bool walking = std::ranges::any_of(s_goals, [&](const auto& g) { return g.second.partyHuntId == partyHuntId; });
	if (!walking && (team.bodies.empty() || now - team.shareMs < SHARE_MS)) {
		team.fight = team.fight || (wasFight && !team.bodies.empty());
		team.holding = false;
		return;
	}
	teamLootLookRound(pass);
	if (!s_teamLootOn) { // measured only
		team.shareMs = now;
		return;
	}
	teamLootWalks(pass);
	if (now - team.shareMs >= SHARE_MS) {
		team.shareMs = now;
		teamLootShare(pass);
	}

	// Does the leader wait?
	bool own = false;
	bool others = false;
	std::vector<std::shared_ptr<Container>> wanted;
	for (const auto& r : pass.runners) {
		const auto g = s_goals.find(r.bot->guid);
		if (g == s_goals.end()) continue;
		(r.walker.leader ? own : others) = true;
		const auto corpse = g->second.corpse.lock();
		if (std::ranges::find(wanted, corpse) != wanted.end()) st.sameBody++;
		wanted.push_back(corpse);
	}
	const bool held = team.holding;
	team.holding = (team.fight || !luring) && team.hold.update(team.fight, own, others, now);
	if (!team.holding) return;
	if (!held && !own) {
		leaderPlayer->listWalkDir.clear();
		leaderPlayer->stopEventWalk();
	}
	// Standing here is no sign of being stuck on the way to the next waypoint.
	if (auto it = s_routeWpTimer.find(leaderGuid); it != s_routeWpTimer.end()) it->second.second = now;
}

// The bodies around the team, each tile looked at once.
void BotEngine::teamLootCensus(TeamLootPass& pass) {
	auto& team = pass.team;
	auto& st = stats();
	team.censusMs = pass.now;
	std::erase_if(team.bodies, [&](const TeamBody& b) {
		const auto corpse = b.corpse.lock();
		if (corpse && !b.opened && corpse->isCorpse() && corpse->hasLootHighlight()) return false;
		if (corpse && !b.opened) st.others++; // somebody else opened it
		return true;
	});
	const int32_t radius = std::clamp(lootCfg_.radius, 1, 12);
	for (size_t i = 0; i < pass.runners.size(); ++i) {
		const auto seen = [&](const Position& pos) {
			return std::any_of(pass.runners.begin(), pass.runners.begin() + static_cast<std::ptrdiff_t>(i),
				[&](const Runner& r) { return r.pos.z == pos.z && tiles(r.pos, pos) <= radius; });
		};
		eachCorpseNear(pass.runners[i].pos, radius, [&](const std::shared_ptr<Container>& corpse, const Position& pos) {
			if (seen(pos)) return;
			const bool ours = lootOwnerIsOurs(pass.leaderPlayer, corpse->getCorpseOwner());
			if (auto* known = findBody(team, corpse)) {
				known->claimed = known->claimed || ours;
				return;
			}
			if (team.bodies.size() >= BODIES_MAX || !botMayOpenCorpse(pass.leader, pass.leaderPlayer, corpse)) return;
			TeamBody body;
			body.corpse = corpse;
			body.pos = pos;
			body.seenMs = pass.now;
			body.readyMs = pass.now
				+ uniform_random(std::min(lootCfg_.delayMinMs, lootCfg_.delayMaxMs), std::max(lootCfg_.delayMinMs, lootCfg_.delayMaxMs));
			body.claimed = ours;
			team.bodies.push_back(std::move(body));
			team.shareMs = 0;
			st.bodies++;
		});
	}
	for (auto& body : team.bodies) {
		const bool left = std::ranges::none_of(pass.runners, [&](const Runner& r) {
			return r.pos.z == body.pos.z && tiles(r.pos, body.pos) <= LEFT_BEHIND;
		});
		if (left && !body.left) st.left++;
		if (!left && body.left) st.left--; // the team is back
		body.left = left;
	}
}

// Whoever stands beside a body opens it.
void BotEngine::teamLootPassing(TeamLootPass& pass) {
	auto& team = pass.team;
	for (const auto& r : pass.runners) {
		if (!r.walker.able || pass.now < team.nextOpenMs[r.bot->guid]) continue;
		for (const auto& body : team.bodies) {
			if (body.opened || pass.now < body.readyMs || body.pos.z != r.pos.z || tiles(r.pos, body.pos) > 1) continue;
			const auto corpse = body.corpse.lock();
			if (!corpse || !botMayOpenCorpse(*r.bot, r.player, corpse)) continue;
			if (const auto g = s_goals.find(r.bot->guid); g != s_goals.end() && g->second.corpse.lock() == corpse) {
				s_lootRun[r.bot->guid].deliveredByWalk = corpse;
			}
			openNearbyCorpses(*r.bot, r.player, corpse, body.pos, r.pos);
			team.nextOpenMs[r.bot->guid] = pass.now + LOOT_STEP_MS;
			break;
		}
	}
}

// Dangers, and what keeps each bot from walking to a body.
void BotEngine::teamLootLookRound(TeamLootPass& pass) {
	auto& now = pass.situation;
	now.retreat = partyRetreating(pass.leader.guid);
	now.hurt = std::ranges::any_of(pass.runners, [](const Runner& r) {
		return r.player->getHealth() * 100LL < static_cast<int64_t>(r.player->getMaxHealth()) * HEALER_FREE_PCT;
	});
	for (const auto& creature : Spectators().find<Monster>(pass.leaderPos, false, 14, 14, 14, 14)) {
		const auto monster = creature ? creature->getMonster() : nullptr;
		if (!monster || monster->isRemoved() || monster->getHealth() <= 0 || monster->isSummon()) continue;
		const Position pos = monster->getPosition();
		pass.monsters.push_back(pos);
		const auto target = monster->getAttackedCreature();
		if (!target || pass.leader.huntIgnoredMonsters.contains(monster->getID())) continue;
		for (auto& r : pass.runners) {
			// One behind a wall may keep its target for ever: that is no fight.
			if (target->getID() == r.player->getID() && pos.z == r.pos.z && tiles(pos, r.pos) <= ATTACKER_REACH
				&& g_game().map.isSightClear(pos, r.pos, true)) {
				r.walker.hit = true;
			}
		}
	}
	// The leader has no target for a moment after each kill; the fight goes on while a monster is on the team.
	if (std::ranges::any_of(pass.runners, [](const Runner& r) { return r.walker.hit; })) now.combat = pass.team.fight = true;

	for (auto& r : pass.runners) {
		const auto z = s_lastZChangeTime.find(r.bot->guid);
		auto& w = r.walker;
		w.toLeader = tiles(r.pos, pass.leaderPos);
		w.separated = s_followerSeparatedSince.contains(r.bot->guid);
		w.unsettled = r.pos.z != pass.leaderPos.z || r.bot->fcState != FloorChangeState::NONE
			|| (z != s_lastZChangeTime.end() && pass.now - z->second < Z_CHANGE_GRACE_MS);
		w.seesLeader = !w.healer || w.unsettled || g_game().map.isSightClear(r.pos, pass.leaderPos, true);
		r.hinder = botpartyloot::hinder(w, now);
	}
}

// The walks under way: next step, arrival, or the reason to give up.
void BotEngine::teamLootWalks(TeamLootPass& pass) {
	for (const auto& r : pass.runners) {
		const auto it = s_goals.find(r.bot->guid);
		if (it == s_goals.end()) continue;
		auto& goal = it->second;
		const auto corpse = goal.corpse.lock();
		const auto* body = corpse ? findBody(pass.team, corpse) : nullptr;
		const int32_t dist = tiles(r.pos, goal.pos);
		End why = End::Count;
		if (!body || body->opened || !corpse->hasLootHighlight()) {
			why = body && body->openedBy == r.bot->guid ? End::Reached : End::Opened;
		} else if (r.hinder != End::Count) {
			why = r.hinder;
		} else if (r.player->getFollowCreature()) {
			why = End::Follow;
		} else if (pass.situation.combat && dist > 1 && (dist > botpartyloot::FIGHT_REACH || pass.monsterNear(goal.pos))) {
			why = End::Fight;
		} else if (pass.now >= goal.deadlineMs) {
			why = End::Time;
		} else if (dist > 1 && r.player->listWalkDir.empty() && pass.now >= goal.nextStepMs) {
			goal.nextStepMs = pass.now + LOOT_STEP_MS;
			if (lootStepTo(*r.bot, r.player, goal.pos)) {
				goal.route = r.player->listWalkDir;
			} else if (++goal.fails >= LOOT_MAX_FAILS) {
				why = End::Path;
			}
		}
		if (why != End::Count) endTeamLootWalk(*r.bot, static_cast<uint8_t>(why));
	}
	// A bot that dropped out of the team keeps no walk: nobody would ever end it.
	std::vector<uint32_t> gone;
	for (const auto& [guid, goal] : s_goals) {
		if (goal.partyHuntId == pass.partyHuntId && std::ranges::none_of(pass.runners, [&](const Runner& r) { return r.bot->guid == guid; })) {
			gone.push_back(guid);
		}
	}
	for (const uint32_t guid : gone) {
		if (const auto bi = guidToIndex_.find(guid); bi != guidToIndex_.end()) {
			endTeamLootWalk(bots_[bi->second], static_cast<uint8_t>(End::Unable));
		} else {
			s_goals.erase(guid);
		}
	}
}

// Who goes where next.
void BotEngine::teamLootShare(TeamLootPass& pass) {
	auto& team = pass.team;
	const int64_t now = pass.now;
	const int64_t lastKill = pass.leader.lastKillTime;
	if (!lootCfg_.walk || !((lastKill > 0 && now - lastKill <= lootCfg_.windowMs) || now < team.windowUntilMs)) return;

	std::vector<const TeamBody*> open;
	std::vector<botpartyloot::Body> bodies;
	for (const auto& body : team.bodies) {
		if (body.opened || body.left || body.pos.z != pass.leaderPos.z || body.refused.size() >= botpartyloot::REFUSALS_MAX
			|| body.readyMs > now + botpartyloot::RIPE_WAIT_MS) {
			continue;
		}
		open.push_back(&body);
		bodies.push_back({ body.pos.x, body.pos.y });
	}
	if (open.empty()) return;

	const bool combat = pass.situation.combat;
	std::vector<botpartyloot::Member> members;
	for (auto& r : pass.runners) {
		botpartyloot::Member m { r.bot->guid, r.pos.x, r.pos.y, r.walker.leader, -1 };
		r.free = r.hinder == End::Count;
		if (const auto g = s_goals.find(r.bot->guid); g != s_goals.end()) {
			const auto corpse = g->second.corpse.lock();
			for (size_t i = 0; i < open.size(); ++i) {
				if (open[i]->corpse.lock() == corpse) m.goal = static_cast<int32_t>(i);
			}
			r.free = r.free && m.goal >= 0;
		} else if ((combat && (!r.player->listWalkDir.empty() || now < team.nextFightWalkMs[r.bot->guid]))
			|| (r.walker.healer && now < team.nextHealerWalkMs)) {
			r.free = false;
		}
		members.push_back(m);
	}
	const int32_t radius = std::clamp(lootCfg_.radius, 1, 12);
	const auto may = [&](size_t m, size_t b) {
		const auto& r = pass.runners[m];
		const auto& body = *open[b];
		if (!r.free || std::ranges::find(body.refused, r.bot->guid) != body.refused.end()) return false;
		if (!inReach(r.walker, pass.situation, tiles(r.pos, body.pos), tiles(body.pos, pass.leaderPos), radius)) return false;
		if (combat && pass.monsterNear(body.pos)) return false;
		if (r.walker.healer && !g_game().map.isSightClear(body.pos, pass.leaderPos, true)) return false;
		const auto corpse = body.corpse.lock();
		return corpse && botMayOpenCorpse(*r.bot, r.player, corpse) && g_game().map.isSightClear(r.pos, body.pos, true);
	};
	for (const auto& task : botpartyloot::share(members, bodies, may)) {
		const auto& r = pass.runners[task.member];
		const auto& body = *open[task.body];
		const int32_t dist = tiles(r.pos, body.pos);
		Goal goal;
		goal.partyHuntId = pass.partyHuntId;
		goal.corpse = body.corpse;
		goal.pos = body.pos;
		goal.fight = combat;
		goal.deadlineMs = now + (combat ? botpartyloot::FIGHT_WALK_MS : lootCfg_.maxWalkMs);
		goal.nextStepMs = now + LOOT_STEP_MS;
		r.player->setFollowCreature(nullptr);
		r.player->listWalkDir.clear();
		r.player->stopEventWalk();
		if (dist > 1) {
			if (lootStepTo(*r.bot, r.player, body.pos)) {
				goal.route = r.player->listWalkDir;
			} else {
				goal.fails = 1;
			}
		}
		s_goals[r.bot->guid] = std::move(goal);
		stats().walks++;
		if (combat) stats().fightWalks++;
		castLog(*r.bot, fmt::format("PARTY_LOOT: going to the body at ({},{},{}), {} tiles", body.pos.x, body.pos.y, body.pos.z, dist));
	}
}

std::string BotEngine::teamLootReport(bool on) const {
	const auto& st = s_stats[on ? 1 : 0];
	const double min = std::max<double>(1.0, static_cast<double>(st.teamMs)) / 60000.0;
	uint64_t timed = 0;
	for (const uint32_t n : st.waits) timed += n;
	int64_t p90 = 0;
	for (uint64_t i = 0, sum = 0; i < st.waits.size(); ++i) {
		sum += st.waits[i];
		if (sum * 10 >= timed * 9) {
			p90 = static_cast<int64_t>(i) * 100;
			break;
		}
	}
	std::string out = fmt::format("arm={} teamMin={:.1f} bodies={} opened={} left={} others={} avgMs={} p90Ms={} by[", on ? "on" : "off", min,
		st.bodies, st.opened, st.left, st.others, timed > 0 ? st.waitSumMs / static_cast<int64_t>(timed) : 0, p90);
	for (size_t i = 1; i < ROLE_NAMES.size(); ++i) out += fmt::format("{}{}={}", i > 1 ? " " : "", ROLE_NAMES[i], st.byRole[i]);
	out += fmt::format("] walkOpens={} fightOpens={} walks={} fightWalks={} refused={} sameBody={} holdPct={:.1f} ends[", st.viaWalk,
		st.inFight, st.walks, st.fightWalks, st.refused, st.sameBody,
		100.0 * static_cast<double>(st.holdMs) / static_cast<double>(std::max<int64_t>(1, st.teamMs)));
	for (size_t i = 0; i < END_NAMES.size(); ++i) out += fmt::format("{}{}={}", i ? " " : "", END_NAMES[i], st.ends[i]);
	return out + "]";
}

void BotEngine::logTeamLoot() const {
	if (stats().teamMs > 0) botlog::debug("[PARTY_LOOT] 60s {}", teamLootReport(s_teamLootOn));
}

std::string BotEngine::teamLootCommand(const std::string& arg) {
	if (arg == "on" || arg == "off") {
		std::vector<uint32_t> walking;
		for (const auto& [guid, goal] : s_goals) walking.push_back(guid);
		for (const uint32_t guid : walking) {
			if (const auto bi = guidToIndex_.find(guid); bi != guidToIndex_.end()) {
				endTeamLootWalk(bots_[bi->second], static_cast<uint8_t>(End::Unable));
			}
		}
		s_goals.clear();
		s_teams.clear(); // a body must not count for both arms
		s_teamLootOn = arg == "on";
		return fmt::format("teamloot={}", arg);
	}
	if (arg == "reset") {
		s_stats = {};
		s_teams.clear();
		s_goals.clear();
		return "teamloot counters cleared.";
	}
	if (arg != "status") return "usage: /cavebot teamloot [status|on|off|reset]";
	size_t active = 0;
	size_t bodies = 0;
	for (const auto& [id, team] : s_teams) {
		active += team.active ? 1 : 0;
		bodies += team.bodies.size();
	}
	return fmt::format("teamloot={} (botLootTeam={}) teams={} bodies={} walking={}\n{}\n{}", s_teamLootOn ? "on" : "off",
		lootCfg_.enable && lootCfg_.team ? "true" : "false", active, bodies, s_goals.size(), teamLootReport(false), teamLootReport(true));
}
