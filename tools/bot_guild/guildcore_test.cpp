// Offline check of src/creatures/players/bot/bot_guildcore.hpp (#78): idempotency, the never-touch
// rules, stratified spread, ranks, a quota/motd/rank change, and the #79 relation table.
//   mkdir -p .work && g++ -std=c++20 -Wall -I src/creatures/players/bot tools/bot_guild/guildcore_test.cpp -o .work/gct && .work/gct
#include "bot_guildcore.hpp"
#include <cassert>
#include <cstdio>
#include <random>
using namespace botguild;
// Simulates the DB: applies a Plan the way the SQL statements would (same semantics), so the
// idempotency (second plan = no change) and the never-touch rules can be checked offline.
static void apply(Snapshot& s, const Plan& p, const std::vector<Spec>& specs, uint32_t& nextG, uint32_t& nextR) {
	for (const auto& gp : p.guilds) {
		if (gp.skip || gp.guildId) continue;
		GuildRow g; g.id = ++nextG; g.name = specs[gp.spec].name; g.ownerId = gp.ownerId; g.ownerIsBot = true; g.motd = specs[gp.spec].motd;
		s.guilds.push_back(g);
		const char* tn[] = {"", "Member", "Vice-Leader", "The Leader"};
		for (uint32_t lv = 3; lv >= 1; --lv) s.ranks.push_back({ ++nextR, g.id, tn[lv], lv });
	}
	auto gid = [&](const std::string& n) { for (auto& g : s.guilds) if (lower(g.name) == lower(n)) return g.id; return 0u; };
	for (const auto& gp : p.guilds) {
		if (gp.skip) continue;
		uint32_t id = gid(specs[gp.spec].name);
		for (uint32_t lv = 1; lv <= 3; ++lv) {
			if (gp.rankMissing[lv]) s.ranks.push_back({ ++nextR, id, specs[gp.spec].rankName[lv], lv });
			if (gp.rankRename[lv]) for (auto& r : s.ranks) if (r.guildId == id && r.level == lv) r.name = specs[gp.spec].rankName[lv];
		}
		if (gp.motdChange) for (auto& g : s.guilds) if (g.id == id) g.motd = specs[gp.spec].motd;
	}
	auto rankOf = [&](uint32_t g, uint32_t lv) { uint32_t b = 0; for (auto& r : s.ranks) if (r.guildId == g && r.level == lv && (!b || r.id < b)) b = r.id; return b; };
	for (const auto& c : p.changes) if (!c.rankOnly && c.fromGuild) std::erase_if(s.members, [&](auto& m) { return m.playerId == c.playerId && m.guildId == c.fromGuild; });
	for (const auto& c : p.changes) {
		if (c.toPlan == SIZE_MAX) continue;
		uint32_t g = gid(specs[p.guilds[c.toPlan].spec].name);
		if (c.rankOnly) { for (auto& m : s.members) if (m.playerId == c.playerId && m.guildId == g) m.rankId = rankOf(g, c.level); continue; }
		bool exists = false; for (auto& m : s.members) if (m.playerId == c.playerId) exists = true;
		if (!exists) s.members.push_back({ c.playerId, g, rankOf(g, c.level) }); // INSERT IGNORE
	}
}
int main() {
	std::mt19937 rng(7);
	Snapshot s; s.ok = true;
	for (uint32_t i = 0; i < 997; ++i) s.bots.push_back({ 65001 + i, static_cast<uint32_t>(8 + rng() % 600), static_cast<uint32_t>(1 + rng() % 10), std::vector<uint32_t>{5,6,7,8,9,10,11,12,13,14,15,16,17,20}[rng() % 14] });
	// a player-owned guild that shares a CSV name, and a player guild holding 2 bots
	s.guilds.push_back({ 1, "Red Rose", 7, false, "" }); s.ranks.push_back({ 1, 1, "Boss", 3 });
	s.guilds.push_back({ 2, "Humans Only", 8, false, "" }); s.ranks.push_back({ 2, 2, "Member", 1 });
	s.members.push_back({ 65010, 2, 2 }); s.members.push_back({ 65020, 2, 2 });
	std::vector<Spec> specs;
	auto mk = [&](std::string n, std::string a, uint32_t q, uint32_t mn, uint32_t mx, std::vector<uint32_t> towns, uint32_t voc) {
		Spec x; x.name = n; x.alliance = a; x.rankName = { "", "Recruit", "Officer", "Warlord" }; x.viceCount = 2; x.maxMembers = q; x.minLevel = mn; x.maxLevel = mx; x.towns = towns; x.vocMask = voc; x.motd = "hi " + n; specs.push_back(x); };
	mk("Red Rose", "north", 30, 0, 0, {}, 0); // collides with the player guild -> skipped
	mk("Iron Wolves", "north", 60, 100, 0, {}, 0);
	mk("Silver Dawn", "north", 50, 30, 200, { 8, 6, 5 }, 0);
	mk("Black Lotus", "south", 60, 50, 0, {}, VOC_SORCERER | VOC_DRUID);
	mk("Desert Kings", "south", 40, 20, 0, { 13, 10 }, 0);
	mk("Lonely", "", 20, 0, 0, {}, 0);
	uint32_t nextG = 10, nextR = 10;
	Plan p1 = plan(specs, s);
	auto st = statements(p1, specs);
	printf("boot1: created=%u members=%u changes=%zu meta=%u skipped=%u foreign=%u statements=%zu\n", p1.created, p1.members, p1.changes.size(), p1.metaChanges, p1.skippedGuilds, p1.foreignBots, st.size());
	assert(p1.skippedGuilds == 1 && p1.foreignBots == 2 && p1.created == 5);
	// round 11 (deadlock with an UPDATE players): only statement 1 reads `players`, and it share-locks
	// exactly the rows the foreign keys need (new owners + joining bots), ascending, in one statement.
	assert(st[0].rfind("SELECT `id` FROM `players` WHERE `id` IN (", 0) == 0 && st[0].find("LOCK IN SHARE MODE") != std::string::npos);
	for (size_t i = 1; i < st.size(); ++i) assert(st[i].find("`players`") == std::string::npos);
	{
		std::vector<uint32_t> ids; uint32_t v = 0; bool in = false;
		for (char c : st[0].substr(st[0].find('(') + 1)) { if (c >= '0' && c <= '9') { v = v * 10 + (c - '0'); in = true; } else { if (in) ids.push_back(v); v = 0; in = false; if (c == ')') break; } }
		assert(std::is_sorted(ids.begin(), ids.end()) && std::adjacent_find(ids.begin(), ids.end()) == ids.end());
		size_t joins = 0; for (auto& c : p1.changes) if (c.toPlan != SIZE_MAX && !c.rankOnly) joins++;
		std::set<uint32_t> want; for (auto& c : p1.changes) if (c.toPlan != SIZE_MAX && !c.rankOnly) want.insert(c.playerId);
		for (auto& gp : p1.guilds) if (!gp.skip && !gp.guildId) want.insert(gp.ownerId);
		assert(ids.size() == want.size() && std::equal(ids.begin(), ids.end(), want.begin()));
		printf("  lock statement: %zu player rows (joins=%zu)\n", ids.size(), joins);
	}
	for (auto& c : p1.changes) assert(c.playerId != 65010 && c.playerId != 65020);
	apply(s, p1, specs, nextG, nextR);
	Plan p2 = plan(specs, s);
	printf("boot2: changed=%u statements=%zu\n", p2.changed(), statements(p2, specs).size());
	assert(p2.changed() == 0 && statements(p2, specs).empty());
	// player guild untouched
	for (auto& m : s.members) if (m.playerId == 65010 || m.playerId == 65020) assert(m.guildId == 2);
	for (auto& r : s.ranks) if (r.guildId == 1) assert(r.name == "Boss");
	// spread: towns per guild
	for (auto& g : s.guilds) { std::set<uint32_t> towns; uint32_t n = 0, lo = 9999, hi = 0; for (auto& m : s.members) if (m.guildId == g.id) { n++; for (auto& b : s.bots) if (b.id == m.playerId) { towns.insert(b.town); lo = std::min(lo, b.level); hi = std::max(hi, b.level);} }
		if (n) printf("  %-13s n=%u towns=%zu lv %u..%u\n", g.name.c_str(), n, towns.size(), lo, hi); }
	// one leader per guild, == owner, vice count
	for (auto& g : s.guilds) { if (!g.ownerIsBot) continue; uint32_t l = 0, v = 0; for (auto& m : s.members) if (m.guildId == g.id) for (auto& r : s.ranks) if (r.id == m.rankId) { if (r.level == 3) { l++; assert(m.playerId == g.ownerId);} if (r.level == 2) v++; } assert(l == 1 && v == 2); }
	// quota lowered + motd + rank rename change -> converge in one step
	specs[1].maxMembers = 40; specs[1].motd = "new"; specs[1].rankName[1] = "Pup";
	Plan p3 = plan(specs, s);
	for (auto& x : statements(p3, specs)) assert(x.rfind("SELECT `id` FROM `players`", 0) == 0 || x.find("`players`") == std::string::npos);
	apply(s, p3, specs, nextG, nextR);
	printf("boot3 (quota 60->40, motd, rank): changed=%u\n", p3.changed());
	assert(plan(specs, s).changed() == 0);
	// relation
	assert(relation(5, true, "north", 6, true, "north") == Relation::ALLY);
	assert(relation(5, true, "north", 7, true, "south") == Relation::ENEMY);
	assert(relation(5, true, "", 7, true, "south") == Relation::NEUTRAL);
	assert(relation(5, true, "north", 0, false, "") == Relation::NEUTRAL);
	assert(relation(5, true, "", 5, true, "") == Relation::ALLY);
	assert(relation(5, true, "north", 2, false, "") == Relation::NEUTRAL);
	printf("%s\n", st[0].substr(0, 200).c_str());
	printf("%s\n", st[1].c_str());
	printf("%s\n", st.back().substr(0, 400).c_str());
	puts("PASS");
}
