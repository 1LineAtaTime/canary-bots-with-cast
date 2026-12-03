/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#pragma once

#include "creatures/players/bot/bot_guildcore.hpp"

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

class Database;

// #78: the database side of bot guilds. Lives in the EXECUTABLE (like BotPositionStore): its jobs
// run on the bot-DB worker (BotDatabaseTasks::post, own connection, FIFO) and may still be queued
// when /cavebot reload unloads libbot_engine.so, so no job may hold engine code. The engine hands
// in plain data (statements) and POLLS for plain data back (takeResult) from its tick; there is no
// callback into the engine and nothing here touches the dispatcher.
//
// One job = [run `statements` in ONE transaction (none = read only)] then read a snapshot of the
// guild tables as they are after it. A failed statement rolls the whole batch back and reports its
// MySQL error code; the job itself never retries or sleeps (the worker is shared by every bot DB
// job), the engine schedules a retry. The transaction runs with innodb_lock_wait_timeout = 10 s, so
// a lock held elsewhere stalls the worker for at most that long per statement.
class BotGuildStore {
public:
	struct Result {
		bool done = false;
		bool committed = false; // statements ran and committed (true when there were none)
		uint32_t statements = 0;
		uint32_t failedAt = 0; // 1-based index of the statement that failed (0 = none)
		// MySQL error of the failed statement (SHOW ERRORS, read before the ROLLBACK; 0 = unknown).
		// 1213 (deadlock) and 1205 (lock wait timeout) are worth a retry: the engine re-plans and
		// re-runs the whole batch (bot_guild.cpp).
		uint32_t errorCode = 0;
		std::string errorText;
		int64_t dbUs = 0;
		botguild::Snapshot snapshot;
	};

	// Dispatcher thread. Returns a ticket for takeResult. Never blocks on the database.
	uint64_t request(uint32_t accountId, std::vector<std::string> statements);
	// Dispatcher thread. True (and the result moved out) once the job has finished.
	bool takeResult(uint64_t ticket, Result &out);

	// #81 player guilds opting in to bot members. One job = every op in order, EACH its own
	// transaction (one bot's invite / accept / decline / leave: a failure rolls back that op only),
	// then a read of the player-guild snapshot (bot_guildcore.hpp PlayerSnapshot) as it is after them.
	// Same worker, same lock-wait cap, same polling as request(); no callback into the engine.
	struct OpResult {
		bool committed = false;
		uint32_t failedAt = 0; // 1-based statement of the op (0 = none)
		uint32_t errorCode = 0;
		std::string errorText;
	};
	struct PlayersResult {
		bool done = false;
		std::vector<OpResult> ops; // one per op, same order
		int64_t dbUs = 0;
		botguild::PlayerSnapshot snapshot;
	};
	uint64_t requestPlayers(uint32_t accountId, std::vector<std::vector<std::string>> ops);
	bool takePlayersResult(uint64_t ticket, PlayersResult &out);

private:
	void run(Database* db, uint64_t ticket, uint32_t accountId, const std::vector<std::string> &statements);
	void runPlayers(Database* db, uint64_t ticket, uint32_t accountId, const std::vector<std::vector<std::string>> &ops);
	// The statements in ONE transaction on `db` (none = committed, nothing run).
	static OpResult runTransaction(Database &db, const std::vector<std::string> &statements);
	static botguild::Snapshot readSnapshot(Database &db, uint32_t accountId);
	static botguild::PlayerSnapshot readPlayerSnapshot(Database &db, uint32_t accountId);

	std::mutex mutex_; // never held across a query
	uint64_t nextTicket_ = 0;
	std::unordered_map<uint64_t, Result> results_;
	std::unordered_map<uint64_t, PlayersResult> playerResults_; // #81
};

// Exported accessor (main binary, resolved by libbot_engine.so via -rdynamic).
BotGuildStore &g_botGuildStore();
