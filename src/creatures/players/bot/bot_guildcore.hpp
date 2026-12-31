/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

#pragma once

// ============================================================================
// bot_guildcore.hpp — #78/#79: bot guilds. Dependency-free (stdlib only).
//
// Shared by the executable (src/database/botguildstore.cpp: reads the guild tables on the bot-DB
// worker and runs the statements) and libbot_engine.so (bot_guild.cpp: loads the CSV, plans,
// applies the result to the Player objects). It holds only plain data and pure functions, so it
// can be checked offline and nothing in it can carry a pointer into the unloadable engine.
//
// Design credit: bot guilds joined against the real guild tables, with alliances as a shared
// key, come from the Deletera server's OTX 15.25 fork (research notes 02_OTX_FORK_DELTA.md item
// 1). No code was taken from it: that design refreshed with synchronous queries on the
// dispatcher; this one reads and writes on the bot-DB worker and plans in memory.
//
// RECONCILIATION RULES (the planner below; BOT_SYSTEM_DOCS §6d):
//  - A guild is MANAGED when its name is in bot_guilds.csv (enabled) AND its row's owner is a
//    player of the bot account. A CSV name that exists with a non-bot owner is SKIPPED whole:
//    no row of it is ever written.
//  - Only bot-account players are ever added, moved, re-ranked or removed, and only between
//    "no guild" and managed guilds. A bot that is a member of any other guild (a player guild,
//    or a bot guild no longer in the CSV) is left where it is and counted as skipped.
//  - Existing members stay while they still match the guild's criteria (sticky), so a second
//    boot with the same data and population plans ZERO statements. The owner always stays,
//    as the leader rank.
//  - New members are picked STRATIFIED: the eligible pool sorted by (town, level, id), taken at
//    evenly spaced indices, so a guild spreads across towns and levels deterministically.
//  - Guilds are never deleted, owners never changed, nicks never written.
// ============================================================================

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace botguild {

// --- authored spec (one bot_guilds.csv row) ---------------------------------------------------
struct Spec {
	std::string name;
	std::string alliance; // "" = no alliance (only its own members are allies)
	std::array<std::string, 4> rankName {}; // [1]=member, [2]=vice, [3]=leader ([0] unused)
	uint32_t viceCount = 0;
	uint32_t maxMembers = 0;
	std::vector<uint32_t> towns; // empty = any town
	uint32_t minLevel = 0;
	uint32_t maxLevel = 0; // 0 = no cap
	uint32_t vocMask = 0; // bit per base vocation (VOC_* below); 0 = any
	std::string motd;
	size_t line = 0; // CSV source line, for log lines
};

inline constexpr uint32_t VOC_SORCERER = 1u << 0;
inline constexpr uint32_t VOC_DRUID = 1u << 1;
inline constexpr uint32_t VOC_PALADIN = 1u << 2;
inline constexpr uint32_t VOC_KNIGHT = 1u << 3;
inline constexpr uint32_t VOC_MONK = 1u << 4;

// Canary vocation id -> VOC_* bit (1/5 sorcerer, 2/6 druid, 3/7 paladin, 4/8 knight, 9/10 monk).
inline uint32_t vocBit(uint32_t vocationId) {
	switch (vocationId) {
		case 1: case 5: return VOC_SORCERER;
		case 2: case 6: return VOC_DRUID;
		case 3: case 7: return VOC_PALADIN;
		case 4: case 8: return VOC_KNIGHT;
		case 9: case 10: return VOC_MONK;
		default: return 0;
	}
}

// --- database snapshot (plain rows; filled on the bot-DB worker) ------------------------------
struct BotRow {
	uint32_t id = 0;
	uint32_t level = 0;
	uint32_t vocation = 0;
	uint32_t town = 0;
};
struct GuildRow {
	uint32_t id = 0;
	std::string name;
	uint32_t ownerId = 0;
	bool ownerIsBot = false;
	std::string motd;
};
struct RankRow { // ranks of bot-owned guilds only
	uint32_t id = 0;
	uint32_t guildId = 0;
	std::string name;
	uint32_t level = 0;
};
struct MemberRow { // memberships of bot-account players only
	uint32_t playerId = 0;
	uint32_t guildId = 0;
	uint32_t rankId = 0;
};
struct Snapshot {
	bool ok = false;
	std::string error;
	std::vector<BotRow> bots;
	std::vector<GuildRow> guilds; // ALL guilds (names and owners are needed for the skip rules)
	std::vector<RankRow> ranks;
	std::vector<MemberRow> members;
};

// --- plan -------------------------------------------------------------------------------------
struct GuildPlan {
	size_t spec = 0;
	uint32_t guildId = 0; // 0 = to be created
	bool skip = false;
	std::string skipReason;
	uint32_t ownerId = 0;
	bool motdChange = false;
	std::array<bool, 4> rankRename {}; // by level
	std::array<bool, 4> rankMissing {}; // by level (existing guild lacks one)
	std::array<std::vector<uint32_t>, 4> members {}; // desired members by rank level
};
struct Change { // one membership change
	uint32_t playerId = 0;
	uint32_t fromGuild = 0; // managed guild id it leaves (0 = none)
	size_t toPlan = SIZE_MAX; // index into Plan::guilds (SIZE_MAX = leaves only)
	uint32_t level = 0; // rank level in the new guild
	bool rankOnly = false; // same guild, other rank
};
struct Plan {
	std::vector<GuildPlan> guilds;
	std::vector<Change> changes;
	uint32_t created = 0;
	uint32_t members = 0; // desired members across managed guilds
	uint32_t metaChanges = 0; // motd + rank renames/inserts
	uint32_t skippedGuilds = 0;
	uint32_t foreignBots = 0; // bots in a guild that is not managed (left alone)
	[[nodiscard]] uint32_t changed() const {
		return static_cast<uint32_t>(changes.size()) + metaChanges + created;
	}
};

inline std::string lower(std::string s) {
	for (auto &c : s) {
		if (c >= 'A' && c <= 'Z') {
			c = static_cast<char>(c - 'A' + 'a');
		}
	}
	return s;
}

inline bool matches(const Spec &s, const BotRow &b) {
	if (b.level < s.minLevel) {
		return false;
	}
	if (s.maxLevel != 0 && b.level > s.maxLevel) {
		return false;
	}
	if (s.vocMask != 0 && (s.vocMask & vocBit(b.vocation)) == 0) {
		return false;
	}
	if (!s.towns.empty() && std::find(s.towns.begin(), s.towns.end(), b.town) == s.towns.end()) {
		return false;
	}
	return true;
}

// Evenly spaced picks over a pool sorted by (town, level, id): floor(k * N / need), k < need.
inline std::vector<uint32_t> stratifiedPick(std::vector<BotRow> pool, size_t need) {
	std::sort(pool.begin(), pool.end(), [](const BotRow &a, const BotRow &b) {
		if (a.town != b.town) {
			return a.town < b.town;
		}
		if (a.level != b.level) {
			return a.level < b.level;
		}
		return a.id < b.id;
	});
	std::vector<uint32_t> out;
	if (need == 0 || pool.empty()) {
		return out;
	}
	if (need >= pool.size()) {
		for (const auto &b : pool) {
			out.push_back(b.id);
		}
		return out;
	}
	out.reserve(need);
	for (size_t k = 0; k < need; ++k) {
		out.push_back(pool[k * pool.size() / need].id);
	}
	return out;
}

inline Plan plan(const std::vector<Spec> &specs, const Snapshot &snap) {
	Plan p;
	std::unordered_map<uint32_t, const BotRow*> botById;
	for (const auto &b : snap.bots) {
		botById[b.id] = &b;
	}
	std::unordered_map<std::string, const GuildRow*> guildByName; // lowercase: the column is case-insensitive
	std::unordered_set<uint32_t> owners; // every guild owner (guilds.ownerid is UNIQUE)
	for (const auto &g : snap.guilds) {
		guildByName[lower(g.name)] = &g;
		owners.insert(g.ownerId);
	}
	// rank lookups of bot-owned guilds: (guild, level) -> lowest id; id -> level
	std::map<std::pair<uint32_t, uint32_t>, const RankRow*> rankAt;
	std::unordered_map<uint32_t, uint32_t> rankLevel;
	for (const auto &r : snap.ranks) {
		rankLevel[r.id] = r.level;
		auto &slot = rankAt[{ r.guildId, r.level }];
		if (!slot || r.id < slot->id) {
			slot = &r;
		}
	}
	std::unordered_map<uint32_t, const MemberRow*> memberOf;
	for (const auto &m : snap.members) {
		memberOf[m.playerId] = &m;
	}

	// 1. resolve every spec to an existing managed guild, a guild to create, or a skip.
	std::unordered_map<uint32_t, size_t> planOfGuild; // managed guild id -> plan index
	for (size_t i = 0; i < specs.size(); ++i) {
		GuildPlan gp;
		gp.spec = i;
		const auto it = guildByName.find(lower(specs[i].name));
		if (it != guildByName.end()) {
			if (!it->second->ownerIsBot) {
				gp.skip = true;
				gp.skipReason = "player_owned";
			} else {
				gp.guildId = it->second->id;
				gp.ownerId = it->second->ownerId;
				planOfGuild[gp.guildId] = p.guilds.size();
			}
		}
		p.guilds.push_back(std::move(gp));
	}

	// 2. bots in a non-managed guild are locked where they are.
	std::unordered_set<uint32_t> locked;
	for (const auto &b : snap.bots) {
		const auto m = memberOf.find(b.id);
		if (m != memberOf.end() && planOfGuild.count(m->second->guildId) == 0) {
			locked.insert(b.id);
			p.foreignBots++;
		}
	}

	// 3. sticky pass: the owner, then current members that still match, up to the quota.
	std::unordered_set<uint32_t> claimed;
	std::vector<std::vector<uint32_t>> roster(p.guilds.size());
	for (size_t gi = 0; gi < p.guilds.size(); ++gi) {
		auto &gp = p.guilds[gi];
		if (gp.skip || gp.guildId == 0) {
			continue;
		}
		const Spec &s = specs[gp.spec];
		if (botById.count(gp.ownerId) && !locked.count(gp.ownerId)) {
			roster[gi].push_back(gp.ownerId);
			claimed.insert(gp.ownerId);
		}
		std::vector<uint32_t> current;
		for (const auto &m : snap.members) {
			if (m.guildId == gp.guildId && m.playerId != gp.ownerId) {
				const auto b = botById.find(m.playerId);
				if (b != botById.end() && matches(s, *b->second)) {
					current.push_back(m.playerId);
				}
			}
		}
		std::sort(current.begin(), current.end());
		for (uint32_t id : current) {
			if (roster[gi].size() >= s.maxMembers) {
				break;
			}
			roster[gi].push_back(id);
			claimed.insert(id);
		}
	}

	// 4. fill pass in CSV order: a new guild first gets its owner (highest level, lowest id, who
	//    owns no guild yet), then stratified members up to the quota.
	for (size_t gi = 0; gi < p.guilds.size(); ++gi) {
		auto &gp = p.guilds[gi];
		if (gp.skip) {
			continue;
		}
		const Spec &s = specs[gp.spec];
		std::vector<BotRow> pool;
		for (const auto &b : snap.bots) {
			if (!claimed.count(b.id) && !locked.count(b.id) && matches(s, b)) {
				pool.push_back(b);
			}
		}
		if (gp.guildId == 0) {
			const BotRow* best = nullptr;
			for (const auto &b : pool) {
				if (owners.count(b.id)) {
					continue;
				}
				if (!best || b.level > best->level || (b.level == best->level && b.id < best->id)) {
					best = &b;
				}
			}
			if (!best || s.maxMembers == 0) {
				gp.skip = true;
				gp.skipReason = "no_candidates";
				continue;
			}
			gp.ownerId = best->id;
			owners.insert(best->id);
			claimed.insert(best->id);
			roster[gi].push_back(best->id);
			std::erase_if(pool, [&](const BotRow &b) { return b.id == gp.ownerId; });
			p.created++;
		}
		const size_t have = roster[gi].size();
		if (have < s.maxMembers) {
			for (uint32_t id : stratifiedPick(pool, s.maxMembers - have)) {
				roster[gi].push_back(id);
				claimed.insert(id);
			}
		}
	}

	// 5. ranks: owner = leader (3); vice (2) = current vices first, then the highest levels; rest 1.
	std::unordered_map<uint32_t, std::pair<size_t, uint32_t>> desired; // bot -> (plan, level)
	for (size_t gi = 0; gi < p.guilds.size(); ++gi) {
		auto &gp = p.guilds[gi];
		if (gp.skip) {
			continue;
		}
		const Spec &s = specs[gp.spec];
		std::vector<uint32_t> rest;
		std::vector<uint32_t> curVice;
		for (uint32_t id : roster[gi]) {
			if (id == gp.ownerId) {
				continue;
			}
			const auto m = memberOf.find(id);
			if (gp.guildId != 0 && m != memberOf.end() && m->second->guildId == gp.guildId) {
				const auto lv = rankLevel.find(m->second->rankId);
				if (lv != rankLevel.end() && lv->second == 2) {
					curVice.push_back(id);
					continue;
				}
			}
			rest.push_back(id);
		}
		std::sort(curVice.begin(), curVice.end());
		std::vector<uint32_t> vice;
		for (uint32_t id : curVice) {
			if (vice.size() < s.viceCount) {
				vice.push_back(id);
			} else {
				rest.push_back(id);
			}
		}
		std::sort(rest.begin(), rest.end(), [&](uint32_t a, uint32_t b) {
			const uint32_t la = botById.at(a)->level;
			const uint32_t lb = botById.at(b)->level;
			return la != lb ? la > lb : a < b;
		});
		size_t r = 0;
		while (vice.size() < s.viceCount && r < rest.size()) {
			vice.push_back(rest[r++]);
		}
		gp.members[3].push_back(gp.ownerId);
		desired[gp.ownerId] = { gi, 3 };
		for (uint32_t id : vice) {
			gp.members[2].push_back(id);
			desired[id] = { gi, 2 };
		}
		for (; r < rest.size(); ++r) {
			gp.members[1].push_back(rest[r]);
			desired[rest[r]] = { gi, 1 };
		}
		for (auto &v : gp.members) {
			std::sort(v.begin(), v.end());
		}
		p.members += static_cast<uint32_t>(roster[gi].size());

		// guild meta: motd and rank names (rank rows of a created guild come from the trigger and
		// are renamed by name in the same transaction, so they always count as a change).
		if (gp.guildId == 0) {
			for (uint32_t lv = 1; lv <= 3; ++lv) {
				gp.rankRename[lv] = true;
			}
			continue;
		}
		const auto g = guildByName.at(lower(s.name));
		if (g->motd != s.motd) {
			gp.motdChange = true;
			p.metaChanges++;
		}
		for (uint32_t lv = 1; lv <= 3; ++lv) {
			const auto rk = rankAt.find({ gp.guildId, lv });
			if (rk == rankAt.end()) {
				gp.rankMissing[lv] = true;
				p.metaChanges++;
			} else if (rk->second->name != s.rankName[lv]) {
				gp.rankRename[lv] = true;
				p.metaChanges++;
			}
		}
	}

	// 6. membership diff (bots only; locked bots never appear here).
	for (const auto &b : snap.bots) {
		if (locked.count(b.id)) {
			continue;
		}
		const auto m = memberOf.find(b.id);
		const uint32_t curGuild = m != memberOf.end() ? m->second->guildId : 0;
		const auto d = desired.find(b.id);
		if (d == desired.end()) {
			if (curGuild != 0) {
				p.changes.push_back({ b.id, curGuild, SIZE_MAX, 0, false });
			}
			continue;
		}
		const auto &gp = p.guilds[d->second.first];
		if (curGuild != 0 && curGuild == gp.guildId) {
			// The member must hold THE rank row of its level (the lowest id), not just any row of it.
			const auto want = rankAt.find({ gp.guildId, d->second.second });
			if (want == rankAt.end() || want->second->id != m->second->rankId) {
				p.changes.push_back({ b.id, curGuild, d->second.first, d->second.second, true });
			}
			continue;
		}
		p.changes.push_back({ b.id, curGuild, d->second.first, d->second.second, false });
	}
	for (const auto &gp : p.guilds) {
		if (gp.skip) {
			p.skippedGuilds++;
		}
	}
	return p;
}

// --- SQL --------------------------------------------------------------------------------------
// String literal for MySQL (the names are validated to a plain alphabet; the motd is free text).
inline std::string quote(const std::string &s) {
	std::string out = "'";
	for (char c : s) {
		switch (c) {
			case '\\': out += "\\\\"; break;
			case '\'': out += "\\'"; break;
			case '"': out += "\\\""; break;
			case '\0': out += "\\0"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\x1a': out += "\\Z"; break;
			default: out += c; break;
		}
	}
	out += "'";
	return out;
}

inline std::string idList(const std::vector<uint32_t> &ids, size_t from, size_t to) {
	std::string s;
	for (size_t i = from; i < to; ++i) {
		if (!s.empty()) {
			s += ',';
		}
		s += std::to_string(ids[i]);
	}
	return s;
}

// The statements, in the order they must run (one transaction on the bot-DB worker).
//
// #78 round 11 (MySQL 1213 at every boot): no statement READS `players`. The first version guarded
// every write with `... FROM players WHERE account_id = <bot account>` (INSERT..SELECT, IN-subqueries),
// and under REPEATABLE READ each of those took S locks on `players` rows one statement at a time
// (the IN-subqueries on all ~1000 bot rows). bot_market_funding.lua's `UPDATE players ... WHERE
// account_id = 65000`, 30 s after boot, X-locks the same rows in id order and the two deadlocked.
// Now the player ids come from the snapshot (read WHERE account_id = <bot account>, so they are bot
// ids; a bot never changes account) and the statements touch only the guild tables, by id. The
// foreign keys `guilds.ownerid` and `guild_membership.player_id` still S-lock the parent `players`
// row of every INSERT, which no SQL form avoids, so statement 1 takes exactly those locks up front,
// in ascending id order, in one statement: another transaction that locks bot rows in id order (the
// funding UPDATE, a player save) then WAITS for this one instead of deadlocking with it. A deadlock or
// lock timeout that still happens is retried by the engine (bot_guild.cpp, [GUILD] reconcile attempt=).
// worldId: the multi-world core's `guilds.world_id` for created guilds (Crystal); 0 = the column does
// not exist (Canary), and the INSERT names no such column.
inline std::vector<std::string> statements(const Plan &p, const std::vector<Spec> &specs, uint32_t worldId = 0) {
	std::vector<std::string> out;
	constexpr size_t CHUNK = 200;

	// The guild a statement addresses: an existing managed guild by id; a guild created in this
	// transaction by name AND the bot owner it was inserted with (if INSERT IGNORE skipped it because
	// a player took the name meanwhile, that owner does not match and nothing is written).
	auto guildRef = [&](const GuildPlan &gp) {
		if (gp.guildId != 0) {
			return "`g`.`id` = " + std::to_string(gp.guildId);
		}
		return "`g`.`name` = " + quote(specs[gp.spec].name) + " AND `g`.`ownerid` = " + std::to_string(gp.ownerId);
	};

	// 0. the players rows the foreign keys will lock: owners of new guilds + every joining bot.
	std::vector<uint32_t> fkRows;
	for (const auto &gp : p.guilds) {
		if (!gp.skip && gp.guildId == 0) {
			fkRows.push_back(gp.ownerId);
		}
	}
	for (const auto &c : p.changes) {
		if (c.toPlan != SIZE_MAX && !c.rankOnly) {
			fkRows.push_back(c.playerId);
		}
	}
	std::sort(fkRows.begin(), fkRows.end());
	fkRows.erase(std::unique(fkRows.begin(), fkRows.end()), fkRows.end());
	if (!fkRows.empty()) {
		out.push_back("SELECT `id` FROM `players` WHERE `id` IN (" + idList(fkRows, 0, fkRows.size()) + ") ORDER BY `id` LOCK IN SHARE MODE");
	}

	// 1. create guilds (the oncreate_guilds trigger adds three ranks: levels 3, 2, 1). The UNIQUE name
	//    and UNIQUE ownerid constraints make IGNORE skip a guild that appeared meanwhile.
	for (const auto &gp : p.guilds) {
		if (gp.skip || gp.guildId != 0) {
			continue;
		}
		const Spec &s = specs[gp.spec];
		out.push_back(std::string("INSERT IGNORE INTO `guilds` (`name`, `ownerid`, `creationdata`, `motd`") + (worldId != 0 ? ", `world_id`" : "")
		              + ") VALUES (" + quote(s.name) + ", " + std::to_string(gp.ownerId) + ", UNIX_TIMESTAMP(), " + quote(s.motd)
		              + (worldId != 0 ? ", " + std::to_string(worldId) : std::string()) + ")");
	}
	// 2. guild meta: missing ranks, rank names, motd
	for (const auto &gp : p.guilds) {
		if (gp.skip) {
			continue;
		}
		const Spec &s = specs[gp.spec];
		const std::string ref = guildRef(gp);
		for (uint32_t lv = 1; lv <= 3; ++lv) {
			const std::string l = std::to_string(lv);
			if (gp.rankMissing[lv]) {
				// the plan saw no rank of this level; a duplicate would be harmless (MIN(id) is used everywhere)
				out.push_back("INSERT INTO `guild_ranks` (`guild_id`, `name`, `level`) SELECT `g`.`id`, " + quote(s.rankName[lv]) + ", " + l
				              + " FROM `guilds` `g` WHERE " + ref);
			}
			if (gp.rankRename[lv]) {
				out.push_back("UPDATE `guild_ranks` `r` JOIN `guilds` `g` ON `g`.`id` = `r`.`guild_id` SET `r`.`name` = " + quote(s.rankName[lv])
				              + " WHERE " + ref + " AND `r`.`level` = " + l);
			}
		}
		if (gp.motdChange) {
			out.push_back("UPDATE `guilds` `g` SET `g`.`motd` = " + quote(s.motd) + " WHERE " + ref);
		}
	}
	// 3. leave: a bot leaves a managed guild (moving out, or dropping out of the quota/criteria)
	std::map<uint32_t, std::vector<uint32_t>> leaves; // guild -> bots
	for (const auto &c : p.changes) {
		if (!c.rankOnly && c.fromGuild != 0) {
			leaves[c.fromGuild].push_back(c.playerId);
		}
	}
	for (auto &[gid, ids] : leaves) {
		std::sort(ids.begin(), ids.end());
		for (size_t i = 0; i < ids.size(); i += CHUNK) {
			out.push_back("DELETE FROM `guild_membership` WHERE `guild_id` = " + std::to_string(gid) + " AND `player_id` IN ("
			              + idList(ids, i, std::min(ids.size(), i + CHUNK)) + ")");
		}
	}
	// 4. re-rank inside the same guild; 5. join (INSERT IGNORE: an existing row is never overwritten)
	std::map<std::pair<size_t, uint32_t>, std::vector<uint32_t>> rerank, join; // (plan, level) -> bots
	for (const auto &c : p.changes) {
		if (c.toPlan == SIZE_MAX) {
			continue;
		}
		(c.rankOnly ? rerank : join)[{ c.toPlan, c.level }].push_back(c.playerId);
	}
	for (auto &[key, ids] : rerank) {
		const auto &gp = p.guilds[key.first];
		std::sort(ids.begin(), ids.end());
		for (size_t i = 0; i < ids.size(); i += CHUNK) {
			out.push_back("UPDATE `guild_membership` `m` SET `m`.`rank_id` = (SELECT MIN(`r`.`id`) FROM `guild_ranks` `r` WHERE `r`.`guild_id` = `m`.`guild_id` AND `r`.`level` = "
			              + std::to_string(key.second) + ") WHERE `m`.`guild_id` = " + std::to_string(gp.guildId) + " AND `m`.`player_id` IN ("
			              + idList(ids, i, std::min(ids.size(), i + CHUNK)) + ")");
		}
	}
	for (auto &[key, ids] : join) {
		const auto &gp = p.guilds[key.first];
		const std::string l = std::to_string(key.second);
		std::sort(ids.begin(), ids.end());
		for (size_t i = 0; i < ids.size(); i += CHUNK) {
			// The bot ids as a derived table (no `players` read); a row only appears when the guild and
			// its rank of that level exist, so nothing is written for a guild that was not created.
			std::string rows;
			for (size_t k = i; k < std::min(ids.size(), i + CHUNK); ++k) {
				rows += rows.empty() ? "SELECT " + std::to_string(ids[k]) + " AS `id`" : " UNION ALL SELECT " + std::to_string(ids[k]);
			}
			out.push_back("INSERT IGNORE INTO `guild_membership` (`player_id`, `guild_id`, `rank_id`, `nick`) SELECT `x`.`id`, `g`.`id`, `r`.`id`, '' "
			              "FROM `guilds` `g` JOIN `guild_ranks` `r` ON `r`.`guild_id` = `g`.`id` AND `r`.`level` = " + l
			              + " AND `r`.`id` = (SELECT MIN(`r2`.`id`) FROM `guild_ranks` `r2` WHERE `r2`.`guild_id` = `g`.`id` AND `r2`.`level` = " + l + ") "
			              "JOIN (" + rows + ") `x` WHERE " + guildRef(gp));
		}
	}
	return out;
}

// --- sides (#79) ------------------------------------------------------------------------------
enum class Relation : uint8_t { NEUTRAL = 0, ALLY = 1, ENEMY = 2 };

inline const char* relationName(Relation r) {
	switch (r) {
		case Relation::ALLY: return "ally";
		case Relation::ENEMY: return "enemy";
		default: return "neutral";
	}
}

// guild ids (0 = none) and their alliance keys ("" = none); `managedA/B` = the guild is a bot guild.
// Same guild = ally. Two bot guilds: same alliance key = ally, both keyed and different = enemy.
// Anything else (no guild, a guild outside the CSV, a bot guild without a key) = neutral.
inline Relation relation(uint32_t guildA, bool managedA, const std::string &allianceA,
                         uint32_t guildB, bool managedB, const std::string &allianceB) {
	if (guildA == 0 || guildB == 0) {
		return Relation::NEUTRAL;
	}
	if (guildA == guildB) {
		return Relation::ALLY;
	}
	if (!managedA || !managedB || allianceA.empty() || allianceB.empty()) {
		return Relation::NEUTRAL;
	}
	return allianceA == allianceB ? Relation::ALLY : Relation::ENEMY;
}

// ============================================================================
// #81 player guilds opting in to bot members.
//
// A real guild invites a bot the stock way (a `guild_invites` row: the website, or the in-game verb
// `ginvite`, which writes the same row). The engine polls the tables on the bot-DB worker, decides each
// invite with acceptInvite() below and writes only the bot's OWN rows: its invite, its membership.
// Leave/kick = that bot's membership row only. A bot in a player guild is a `locked` bot for plan()
// above, so the #78 reconcile never moves it; a bot in a bot guild declines every player invite.
// ============================================================================
struct InviteRow {
	uint32_t playerId = 0; // bot
	uint32_t guildId = 0; // a guild NOT owned by the bot account
};
struct BotMembership { // every guild membership of a bot-account player
	uint32_t playerId = 0;
	uint32_t guildId = 0;
	uint32_t rankId = 0;
	uint32_t vocation = 0;
	bool botOwned = false; // the guild's owner is a bot (a #78 bot guild, managed or not)
};
struct PlayerGuildInfo { // a guild that is not bot-owned, with an invite to or a membership of a bot
	uint32_t id = 0;
	std::string name;
	uint32_t ownerId = 0;
	std::string motd;
	uint32_t humans = 0; // members that are not bot-account players
	uint32_t bots = 0;
	uint32_t maxHumanLevel = 0;
	bool atWar = false; // #452: an active war (`guild_wars`.`status` = 1, the stock IOGuild::getWarList rule)
};
struct PlayerSnapshot {
	bool ok = false;
	std::string error;
	std::vector<InviteRow> invites;
	std::vector<BotMembership> members;
	std::vector<PlayerGuildInfo> guilds;
	std::vector<RankRow> ranks; // ranks of `guilds`
};

// #452 owner rules (2026-12-03): max 5 bots per guild, level <= 3x the top real member, never a guild at
// war. Dropped on purpose: "never more bots than real members" and "max 2 bots of one vocation".
struct InviteRules {
	uint32_t maxBots = 5; // bots per player guild
	uint32_t maxLevelRatio = 3; // bot level <= ratio * the guild's highest real member (0 = off)
};
struct InviteInput {
	uint32_t botLevel = 0;
	bool inAnyGuild = false; // DB or memory: any guild (bot guild, player guild)
	uint32_t pendingJoins = 0; // accepts already decided for this guild in this round
};
enum class InviteVerdict : uint8_t { ACCEPT = 0, DECLINE = 1 };
struct InviteDecision {
	InviteVerdict verdict = InviteVerdict::DECLINE;
	const char* reason = "";
};

// The fixed rules (the engine adds the transient ones: not registered, reconcile running, guild
// cooldown, recent decline, chance). Order matters only for the reason that is reported.
inline InviteDecision acceptInvite(const InviteRules &r, const PlayerGuildInfo &g, const InviteInput &in) {
	if (in.inAnyGuild) {
		return { InviteVerdict::DECLINE, "already_in_guild" };
	}
	if (g.humans == 0) {
		return { InviteVerdict::DECLINE, "no_real_members" };
	}
	if (g.atWar) {
		return { InviteVerdict::DECLINE, "at_war" };
	}
	const uint64_t botsAfter = static_cast<uint64_t>(g.bots) + in.pendingJoins + 1;
	if (botsAfter > r.maxBots) {
		return { InviteVerdict::DECLINE, "too_many_bots" };
	}
	if (r.maxLevelRatio > 0 && static_cast<uint64_t>(in.botLevel) > static_cast<uint64_t>(g.maxHumanLevel) * r.maxLevelRatio) {
		return { InviteVerdict::DECLINE, "level_gap" };
	}
	return { InviteVerdict::ACCEPT, "ok" };
}

// --- #81 SQL (each list = ONE transaction on the bot-DB worker) --------------------------------
// Same discipline as statements() above: no statement reads `players` except the first, which takes
// the one FK parent lock an INSERT needs (the bot's own row), up front. A DELETE takes no parent lock.
inline std::string lockBotRow(uint32_t botId) {
	return "SELECT `id` FROM `players` WHERE `id` = " + std::to_string(botId) + " LOCK IN SHARE MODE";
}
// in-game `ginvite`: the row the website would write. IGNORE: an invite that exists stays as it is.
inline std::vector<std::string> inviteStatements(uint32_t botId, uint32_t guildId) {
	return { lockBotRow(botId),
		     "INSERT IGNORE INTO `guild_invites` (`player_id`, `guild_id`, `date`) VALUES (" + std::to_string(botId) + ", "
		         + std::to_string(guildId) + ", UNIX_TIMESTAMP())" };
}
// the `playerinvite` test hook (stands in for the website): the guild by name, never a bot-owned one.
// worldId != 0 (multi-world core): only the guild of that world.
inline std::vector<std::string> inviteByNameStatements(uint32_t botId, const std::string &guildName, uint32_t botAccount, uint32_t worldId = 0) {
	return { lockBotRow(botId),
		     "INSERT IGNORE INTO `guild_invites` (`player_id`, `guild_id`, `date`) SELECT " + std::to_string(botId)
		         + ", `g`.`id`, UNIX_TIMESTAMP() FROM `guilds` `g` JOIN `players` `o` ON `o`.`id` = `g`.`ownerid` WHERE `g`.`name` = "
		         + quote(guildName) + " AND `o`.`account_id` <> " + std::to_string(botAccount)
		         + (worldId != 0 ? " AND `g`.`world_id` = " + std::to_string(worldId) : std::string()) };
}
// accept: the invite goes, the membership comes (PRIMARY KEY player_id + IGNORE: a bot that is in any
// guild by now keeps that membership and nothing is written; the after-snapshot tells).
inline std::vector<std::string> acceptStatements(uint32_t botId, uint32_t guildId, uint32_t rankId) {
	const std::string b = std::to_string(botId), g = std::to_string(guildId);
	return { lockBotRow(botId),
		     "DELETE FROM `guild_invites` WHERE `player_id` = " + b + " AND `guild_id` = " + g,
		     "INSERT IGNORE INTO `guild_membership` (`player_id`, `guild_id`, `rank_id`, `nick`) VALUES (" + b + ", " + g + ", "
		         + std::to_string(rankId) + ", '')" };
}
inline std::vector<std::string> declineStatements(uint32_t botId, uint32_t guildId) {
	return { "DELETE FROM `guild_invites` WHERE `player_id` = " + std::to_string(botId) + " AND `guild_id` = " + std::to_string(guildId) };
}
// leave / kick: only that bot's row, and only while it is in THAT guild.
inline std::vector<std::string> leaveStatements(uint32_t botId, uint32_t guildId) {
	return { "DELETE FROM `guild_membership` WHERE `player_id` = " + std::to_string(botId) + " AND `guild_id` = " + std::to_string(guildId) };
}

} // namespace botguild
