/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#include "database/botguildstore.hpp"

#include "database/botdatabasetasks.hpp"
#include "database/database.hpp"
#include "game/game.hpp"
#include "game/worlds/gameworlds.hpp"

#include <set>

namespace {
	int64_t guildSteadyUs() {
		return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}
	// Results nobody collects (an engine unloaded while its job ran) are dropped past this many.
	constexpr size_t GUILD_MAX_KEPT_RESULTS = 8;
	// Per-statement lock wait inside the reconcile transaction (MySQL default 50 s): the bot-DB
	// worker is FIFO and shared, so a long wait would hold every other bot DB job.
	constexpr int GUILD_LOCK_WAIT_S = 10;

	// The error of the statement that just failed on `db`. SHOW ERRORS reads the server's diagnostics
	// area, which only a statement that uses a table clears, so it must run before the ROLLBACK.
	// Database keeps the MYSQL handle private, and executeQuery's trailing mysql_store_result makes
	// the client-side errno unreliable anyway.
	void readLastError(Database &db, uint32_t &code, std::string &text) {
		if (const auto res = db.storeQuery("SHOW ERRORS")) {
			code = res->getNumber<uint32_t>("Code");
			text = res->getString("Message");
		}
	}
}

BotGuildStore &g_botGuildStore() {
	// Never destroyed: the bot-DB worker may still run a job while statics die.
	static auto* instance = new BotGuildStore();
	return *instance;
}

uint64_t BotGuildStore::request(uint32_t accountId, std::vector<std::string> statements) {
	uint64_t ticket = 0;
	{
		std::scoped_lock lock(mutex_);
		ticket = ++nextTicket_;
		while (results_.size() >= GUILD_MAX_KEPT_RESULTS) {
			// the oldest ticket goes first (tickets only grow)
			auto oldest = results_.begin();
			for (auto it = results_.begin(); it != results_.end(); ++it) {
				if (it->first < oldest->first) {
					oldest = it;
				}
			}
			results_.erase(oldest);
		}
	}
	g_botDatabaseTasks().post([this, ticket, accountId, statements = std::move(statements)](Database* db) {
		run(db, ticket, accountId, statements);
	});
	return ticket;
}

bool BotGuildStore::takeResult(uint64_t ticket, Result &out) {
	std::scoped_lock lock(mutex_);
	const auto it = results_.find(ticket);
	if (it == results_.end() || !it->second.done) {
		return false;
	}
	out = std::move(it->second);
	results_.erase(it);
	return true;
}

BotGuildStore::OpResult BotGuildStore::runTransaction(Database &db, const std::vector<std::string> &statements) {
	OpResult r;
	r.committed = true;
	if (statements.empty()) {
		return r;
	}
	// The worker's own connection: plain START TRANSACTION/COMMIT/ROLLBACK (Database::beginTransaction is private
	// and DBTransaction binds the shared g_database()); this never takes the shared databaseLock.
	db.executeQuery("SET SESSION innodb_lock_wait_timeout = " + std::to_string(GUILD_LOCK_WAIT_S));
	if (!db.executeQuery("START TRANSACTION")) {
		r.committed = false;
		r.failedAt = 1;
		readLastError(db, r.errorCode, r.errorText);
	} else {
		for (size_t i = 0; i < statements.size(); ++i) {
			if (!db.executeQuery(statements[i])) {
				r.failedAt = static_cast<uint32_t>(i + 1);
				readLastError(db, r.errorCode, r.errorText);
				break;
			}
		}
		if (r.failedAt != 0) {
			db.executeQuery("ROLLBACK");
			r.committed = false;
		} else if (!db.executeQuery("COMMIT")) {
			r.committed = false;
			r.failedAt = static_cast<uint32_t>(statements.size() + 1); // the COMMIT itself
			readLastError(db, r.errorCode, r.errorText);
		}
	}
	// back to the server default for the other bot DB jobs on this connection
	db.executeQuery("SET SESSION innodb_lock_wait_timeout = DEFAULT");
	return r;
}

void BotGuildStore::run(Database* db, uint64_t ticket, uint32_t accountId, const std::vector<std::string> &statements) {
	Result r;
	r.statements = static_cast<uint32_t>(statements.size());
	const int64_t t0 = guildSteadyUs();
	if (!db) {
		r.snapshot.error = "bot-DB worker has no connection";
	} else {
		const OpResult t = runTransaction(*db, statements);
		r.committed = t.committed;
		r.failedAt = t.failedAt;
		r.errorCode = t.errorCode;
		r.errorText = t.errorText;
		r.snapshot = readSnapshot(*db, accountId);
	}
	r.dbUs = guildSteadyUs() - t0;
	r.done = true;
	std::scoped_lock lock(mutex_);
	results_[ticket] = std::move(r);
}

// ---- #81 player guilds ----------------------------------------------------------------------

uint64_t BotGuildStore::requestPlayers(uint32_t accountId, std::vector<std::vector<std::string>> ops) {
	uint64_t ticket = 0;
	{
		std::scoped_lock lock(mutex_);
		ticket = ++nextTicket_;
		while (playerResults_.size() >= GUILD_MAX_KEPT_RESULTS) {
			auto oldest = playerResults_.begin();
			for (auto it = playerResults_.begin(); it != playerResults_.end(); ++it) {
				if (it->first < oldest->first) {
					oldest = it;
				}
			}
			playerResults_.erase(oldest);
		}
	}
	g_botDatabaseTasks().post([this, ticket, accountId, ops = std::move(ops)](Database* db) {
		runPlayers(db, ticket, accountId, ops);
	});
	return ticket;
}

bool BotGuildStore::takePlayersResult(uint64_t ticket, PlayersResult &out) {
	std::scoped_lock lock(mutex_);
	const auto it = playerResults_.find(ticket);
	if (it == playerResults_.end() || !it->second.done) {
		return false;
	}
	out = std::move(it->second);
	playerResults_.erase(it);
	return true;
}

void BotGuildStore::runPlayers(Database* db, uint64_t ticket, uint32_t accountId, const std::vector<std::vector<std::string>> &ops) {
	PlayersResult r;
	const int64_t t0 = guildSteadyUs();
	if (!db) {
		r.snapshot.error = "bot-DB worker has no connection";
		r.ops.resize(ops.size());
	} else {
		for (const auto &op : ops) {
			r.ops.push_back(runTransaction(*db, op));
		}
		r.snapshot = readPlayerSnapshot(*db, accountId);
	}
	r.dbUs = guildSteadyUs() - t0;
	r.done = true;
	std::scoped_lock lock(mutex_);
	playerResults_[ticket] = std::move(r);
}

botguild::Snapshot BotGuildStore::readSnapshot(Database &db, uint32_t accountId) {
	botguild::Snapshot s;
	const std::string acct = std::to_string(accountId);
	const std::string world = std::to_string(g_game().worlds().getCurrentWorld()->id); // Crystal: multi-world tables

	if (auto res = db.storeQuery("SELECT `id`, `level`, `vocation`, `town_id` FROM `players` WHERE `account_id` = " + acct + " AND `world_id` = " + world)) {
		do {
			botguild::BotRow b;
			b.id = res->getNumber<uint32_t>("id");
			b.level = res->getNumber<uint32_t>("level");
			b.vocation = res->getNumber<uint32_t>("vocation");
			b.town = res->getNumber<uint32_t>("town_id");
			s.bots.push_back(b);
		} while (res->next());
	}
	if (s.bots.empty()) {
		s.error = "no players on the bot account " + acct;
		return s;
	}
	if (auto res = db.storeQuery("SELECT `g`.`id`, `g`.`name`, `g`.`ownerid`, `g`.`motd`, IFNULL(`p`.`account_id`, 0) AS `owner_account` "
	                             "FROM `guilds` `g` LEFT JOIN `players` `p` ON `p`.`id` = `g`.`ownerid` WHERE `g`.`world_id` = "
	                             + world)) {
		do {
			botguild::GuildRow g;
			g.id = res->getNumber<uint32_t>("id");
			g.name = res->getString("name");
			g.ownerId = res->getNumber<uint32_t>("ownerid");
			g.motd = res->getString("motd");
			g.ownerIsBot = res->getNumber<uint32_t>("owner_account") == accountId;
			s.guilds.push_back(std::move(g));
		} while (res->next());
	}
	if (auto res = db.storeQuery("SELECT `r`.`id`, `r`.`guild_id`, `r`.`name`, `r`.`level` FROM `guild_ranks` `r` "
	                             "JOIN `guilds` `g` ON `g`.`id` = `r`.`guild_id` JOIN `players` `p` ON `p`.`id` = `g`.`ownerid` "
	                             "WHERE `p`.`account_id` = "
	                             + acct + " AND `g`.`world_id` = " + world)) {
		do {
			botguild::RankRow r;
			r.id = res->getNumber<uint32_t>("id");
			r.guildId = res->getNumber<uint32_t>("guild_id");
			r.name = res->getString("name");
			r.level = res->getNumber<uint32_t>("level");
			s.ranks.push_back(std::move(r));
		} while (res->next());
	}
	if (auto res = db.storeQuery("SELECT `m`.`player_id`, `m`.`guild_id`, `m`.`rank_id` FROM `guild_membership` `m` "
	                             "JOIN `players` `p` ON `p`.`id` = `m`.`player_id` WHERE `p`.`account_id` = "
	                             + acct + " AND `p`.`world_id` = " + world)) {
		do {
			botguild::MemberRow m;
			m.playerId = res->getNumber<uint32_t>("player_id");
			m.guildId = res->getNumber<uint32_t>("guild_id");
			m.rankId = res->getNumber<uint32_t>("rank_id");
			s.members.push_back(m);
		} while (res->next());
	}
	s.ok = true;
	return s;
}

// Plain consistent reads (no locking reads): invites to bots, every bot membership, and the guilds that
// are not bot-owned and have an invite to or a member from the bot account, with their ranks.
botguild::PlayerSnapshot BotGuildStore::readPlayerSnapshot(Database &db, uint32_t accountId) {
	botguild::PlayerSnapshot s;
	const std::string acct = std::to_string(accountId);
	const std::string world = std::to_string(g_game().worlds().getCurrentWorld()->id); // Crystal: multi-world tables
	std::set<uint32_t> guildIds;

	if (auto res = db.storeQuery("SELECT `i`.`player_id`, `i`.`guild_id` FROM `guild_invites` `i` "
	                             "JOIN `players` `p` ON `p`.`id` = `i`.`player_id` JOIN `guilds` `g` ON `g`.`id` = `i`.`guild_id` "
	                             "LEFT JOIN `players` `o` ON `o`.`id` = `g`.`ownerid` "
	                             "WHERE `p`.`account_id` = "
	                             + acct + " AND IFNULL(`o`.`account_id`, 0) <> " + acct + " AND `p`.`world_id` = " + world + " AND `g`.`world_id` = " + world)) {
		do {
			botguild::InviteRow i;
			i.playerId = res->getNumber<uint32_t>("player_id");
			i.guildId = res->getNumber<uint32_t>("guild_id");
			guildIds.insert(i.guildId);
			s.invites.push_back(i);
		} while (res->next());
	}
	if (auto res = db.storeQuery("SELECT `m`.`player_id`, `m`.`guild_id`, `m`.`rank_id`, `p`.`vocation`, "
	                             "(IFNULL(`o`.`account_id`, 0) = "
	                             + acct + ") AS `bot_owned` FROM `guild_membership` `m` "
	                                      "JOIN `players` `p` ON `p`.`id` = `m`.`player_id` JOIN `guilds` `g` ON `g`.`id` = `m`.`guild_id` "
	                                      "LEFT JOIN `players` `o` ON `o`.`id` = `g`.`ownerid` WHERE `p`.`account_id` = "
	                             + acct + " AND `p`.`world_id` = " + world)) {
		do {
			botguild::BotMembership m;
			m.playerId = res->getNumber<uint32_t>("player_id");
			m.guildId = res->getNumber<uint32_t>("guild_id");
			m.rankId = res->getNumber<uint32_t>("rank_id");
			m.vocation = res->getNumber<uint32_t>("vocation");
			m.botOwned = res->getNumber<uint32_t>("bot_owned") != 0;
			if (!m.botOwned) {
				guildIds.insert(m.guildId);
			}
			s.members.push_back(m);
		} while (res->next());
	}
	if (!guildIds.empty()) {
		std::string ids;
		for (uint32_t id : guildIds) {
			ids += (ids.empty() ? "" : ",") + std::to_string(id);
		}
		if (auto res = db.storeQuery("SELECT `g`.`id`, `g`.`name`, `g`.`ownerid`, `g`.`motd`, "
		                             "SUM(`p`.`id` IS NOT NULL AND `p`.`account_id` <> "
		                             + acct + ") AS `humans`, SUM(IFNULL(`p`.`account_id`, 0) = " + acct + ") AS `bots`, "
		                             "MAX(IF(`p`.`account_id` <> " + acct + ", `p`.`level`, 0)) AS `max_level` "
		                             "FROM `guilds` `g` LEFT JOIN `guild_membership` `m` ON `m`.`guild_id` = `g`.`id` "
		                             "LEFT JOIN `players` `p` ON `p`.`id` = `m`.`player_id` WHERE `g`.`id` IN (" + ids + ") AND `g`.`world_id` = " + world + " GROUP BY `g`.`id`")) {
			do {
				botguild::PlayerGuildInfo g;
				g.id = res->getNumber<uint32_t>("id");
				g.name = res->getString("name");
				g.ownerId = res->getNumber<uint32_t>("ownerid");
				g.motd = res->getString("motd");
				g.humans = res->getNumber<uint32_t>("humans");
				g.bots = res->getNumber<uint32_t>("bots");
				g.maxHumanLevel = res->getNumber<uint32_t>("max_level");
				s.guilds.push_back(std::move(g));
			} while (res->next());
		}
		// #452: a guild at war refuses new bots. Active = `status` = 1, the stock rule (IOGuild::getWarList).
		// A plain consistent read like the rest: no lock, read in the same job the decision is made from.
		if (auto res = db.storeQuery("SELECT `guild1`, `guild2` FROM `guild_wars` WHERE `status` = 1 AND (`guild1` IN (" + ids
		                             + ") OR `guild2` IN (" + ids + "))")) {
			std::set<uint32_t> atWar;
			do {
				atWar.insert(res->getNumber<uint32_t>("guild1"));
				atWar.insert(res->getNumber<uint32_t>("guild2"));
			} while (res->next());
			for (auto& g : s.guilds) {
				g.atWar = atWar.contains(g.id);
			}
		}
		if (auto res = db.storeQuery("SELECT `id`, `guild_id`, `name`, `level` FROM `guild_ranks` WHERE `guild_id` IN (" + ids + ")")) {
			do {
				botguild::RankRow r;
				r.id = res->getNumber<uint32_t>("id");
				r.guildId = res->getNumber<uint32_t>("guild_id");
				r.name = res->getString("name");
				r.level = res->getNumber<uint32_t>("level");
				s.ranks.push_back(std::move(r));
			} while (res->next());
		}
	}
	s.ok = true;
	return s;
}
