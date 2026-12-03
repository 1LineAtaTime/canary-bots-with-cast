// Offline check of the #81 part of src/creatures/players/bot/bot_guildcore.hpp: the invite rules
// (acceptInvite), the per-op SQL (only the bot's own rows; the one FK lock first), and that a bot in a
// player guild stays `locked` for the #78 planner (the reconcile never moves it, never counts it).
//   mkdir -p .work && g++ -std=c++20 -Wall -Wextra -I src/creatures/players/bot tools/bot_guild/playerguild_test.cpp -o .work/pgt && .work/pgt
#include "bot_guildcore.hpp"
#include <cassert>
#include <cstdio>
#include <string>
using namespace botguild;

static bool has(const std::string& s, const std::string& sub) {
	return s.find(sub) != std::string::npos;
}

int main() {
	InviteRules r; // defaults (#452 owner rules): 5 bots, ratio 3, never at war
	PlayerGuildInfo g;
	g.id = 500; g.name = "Real Ones"; g.humans = 3; g.bots = 0; g.maxHumanLevel = 100;
	InviteInput in;
	in.botLevel = 120;

	// 1. a plain invite passes
	auto d = acceptInvite(r, g, in);
	assert(d.verdict == InviteVerdict::ACCEPT && std::string(d.reason) == "ok");
	// 2. already in a guild (bot guild or player guild) -> decline, first
	in.inAnyGuild = true;
	assert(std::string(acceptInvite(r, g, in).reason) == "already_in_guild");
	in.inAnyGuild = false;
	// 3. no real members
	{ auto g0 = g; g0.humans = 0; assert(std::string(acceptInvite(r, g0, in).reason) == "no_real_members"); }
	// 4. bot cap (5): 4 bots + 1 pending -> the 6th is refused
	{ auto g5 = g; g5.humans = 50; g5.bots = 4; InviteInput p = in; p.pendingJoins = 1;
	  assert(std::string(acceptInvite(r, g5, p).reason) == "too_many_bots");
	  p.pendingJoins = 0; assert(acceptInvite(r, g5, p).verdict == InviteVerdict::ACCEPT); }
	// 5. #452: no bot-share rule any more -- a solo leader may take up to the cap (5)
	{ auto g1 = g; g1.humans = 1; g1.bots = 3; assert(acceptInvite(r, g1, in).verdict == InviteVerdict::ACCEPT);
	  g1.bots = 4; assert(acceptInvite(r, g1, in).verdict == InviteVerdict::ACCEPT);
	  g1.bots = 5; assert(std::string(acceptInvite(r, g1, in).reason) == "too_many_bots"); }
	// 6. level gap: ratio 3 x top level 100 = 300
	{ InviteInput hi = in; hi.botLevel = 301; assert(std::string(acceptInvite(r, g, hi).reason) == "level_gap");
	  hi.botLevel = 300; assert(acceptInvite(r, g, hi).verdict == InviteVerdict::ACCEPT);
	  InviteRules off = r; off.maxLevelRatio = 0; hi.botLevel = 5000; assert(acceptInvite(off, g, hi).verdict == InviteVerdict::ACCEPT); }
	// 7. #452: a guild at war is refused (before the cap and level reasons); no vocation rule any more
	{ auto gw = g; gw.atWar = true; assert(std::string(acceptInvite(r, gw, in).reason) == "at_war");
	  gw.bots = 5; assert(std::string(acceptInvite(r, gw, in).reason) == "at_war");
	  gw.atWar = false; gw.bots = 4; assert(acceptInvite(r, gw, in).verdict == InviteVerdict::ACCEPT); }

	// 8. SQL: only the bot's own rows; the FK parent lock is the FIRST statement and the only `players` read
	{
		auto a = acceptStatements(65010, 500, 77);
		assert(a.size() == 3);
		assert(has(a[0], "FROM `players` WHERE `id` = 65010 LOCK IN SHARE MODE"));
		assert(has(a[1], "DELETE FROM `guild_invites` WHERE `player_id` = 65010 AND `guild_id` = 500"));
		assert(has(a[2], "INSERT IGNORE INTO `guild_membership`") && has(a[2], "(65010, 500, 77, '')"));
		for (size_t i = 1; i < a.size(); ++i) assert(!has(a[i], "`players`"));
		auto dcl = declineStatements(65010, 500);
		assert(dcl.size() == 1 && has(dcl[0], "DELETE FROM `guild_invites` WHERE `player_id` = 65010 AND `guild_id` = 500"));
		auto lv = leaveStatements(65010, 500);
		assert(lv.size() == 1 && has(lv[0], "DELETE FROM `guild_membership` WHERE `player_id` = 65010 AND `guild_id` = 500"));
		auto inv = inviteStatements(65010, 500);
		assert(inv.size() == 2 && has(inv[0], "LOCK IN SHARE MODE") && has(inv[1], "INSERT IGNORE INTO `guild_invites`"));
		auto byName = inviteByNameStatements(65010, "Real O'nes", 65000);
		assert(byName.size() == 2 && has(byName[1], "'Real O\\'nes'") && has(byName[1], "`o`.`account_id` <> 65000"));
		printf("sql: accept=%zu decline=%zu leave=%zu invite=%zu statements, players read only by the FK lock\n", a.size(), dcl.size(), lv.size(), inv.size());
	}

	// 9. the #78 planner never moves or counts a bot that is in a player guild
	{
		Snapshot s; s.ok = true;
		for (uint32_t i = 0; i < 20; ++i) s.bots.push_back({ 65001 + i, 50 + i, 4, 5 });
		s.guilds.push_back({ 500, "Real Ones", 7, false, "" }); s.ranks.push_back({ 900, 500, "Member", 1 });
		s.members.push_back({ 65003, 500, 900 }); // a bot that accepted a player invite
		Spec sp; sp.name = "Bot Band"; sp.alliance = "x"; sp.rankName = { "", "M", "V", "L" }; sp.viceCount = 1; sp.maxMembers = 20;
		std::vector<Spec> specs { sp };
		Plan p = plan(specs, s);
		assert(p.foreignBots == 1);
		for (const auto& c : p.changes) assert(c.playerId != 65003);
		for (const auto& gp : p.guilds) for (const auto& lvv : gp.members) for (uint32_t id : lvv) assert(id != 65003);
		auto st = statements(p, specs);
		for (const auto& q : st) {
			if (has(q, "DELETE FROM `guild_membership`")) assert(!has(q, "`guild_id` = 500"));
		}
		printf("plan: members=%u foreign=%u (the player-guild bot is locked, never planned)\n", p.members, p.foreignBots);
	}

	// 10. sides: same player guild = ally (managed flags do not matter), different player guilds = neutral
	assert(relation(500, false, "", 500, false, "") == Relation::ALLY);
	assert(relation(500, false, "", 501, false, "") == Relation::NEUTRAL);
	assert(relation(500, false, "", 10, true, "crown") == Relation::NEUTRAL);
	printf("playerguild_test: all checks passed\n");
	return 0;
}
