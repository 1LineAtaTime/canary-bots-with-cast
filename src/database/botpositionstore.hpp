/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class Database;

// #284: who owns players.posx/posy/posz of a bot, and the periodic write of the hibernated ones.
//
// OWNERSHIP. A hibernated bot's position is the virtual simulator's; its Player (pooled, or an offline
// copy loaded for a market deal or a letter) only knows the tile it hibernated on. So while a bot is
// hibernated the FLUSH owns the three columns and a Player save of that guid leaves them out; while it
// is awake its Player save owns them and the flush must not touch the row.
//
// WHY NO STALE WRITE CAN LAND LATE. Flush statements run on the single FIFO bot-DB worker, Player saves
// on the main connection, so no queue orders the two. They are ordered here instead:
//  - every hibernation gets a new generation. A statement drops, when it STARTS, each row whose bot
//    has woken (no entry) or woken and slept again (other generation) since it was queued;
//  - the rows it keeps are in inFlight_ until the statement has returned (= committed, autocommit);
//  - a save that writes the position holds a SaveGuard around [check .. UPDATE]. It waits while its
//    guid is in flight, and a flush skips a row with a guard on it. The UPDATE then keeps the InnoDB
//    row lock to its commit, so the order of the two statements is the order of the two commits.
// Hence: a save after a flush overwrites it; a flush queued before the wake is dropped or finishes
// first; a flush of the NEXT hibernation starts after the save's UPDATE, with a newer position.
//
// Lives in the executable (not in libbot_engine.so): its jobs run on the worker and must survive a
// dlclose, and IOLoginDataSave needs it.
class BotPositionStore {
public:
	struct Row {
		uint32_t guid = 0;
		uint16_t x = 0;
		uint16_t y = 0;
		uint8_t z = 0;
	};

	struct Stats {
		uint32_t flushes = 0; // flush() calls that looked at the rows
		uint32_t overlap = 0; // flush() calls refused: the previous one is still running
		uint32_t candidates = 0;
		uint32_t unchanged = 0;
		uint32_t queued = 0;
		uint32_t written = 0;
		uint32_t stale = 0; // dropped at execution: the bot woke after the row was queued
		uint32_t busy = 0; // skipped at execution: a Player save of that bot was running
		uint32_t failed = 0; // rows of a failed statement (written again next period)
		uint32_t drift = 0; // bots whose flag here was not the engine's (a missed hook; healed)
		uint32_t statements = 0;
		uint32_t maxRows = 0; // rows of the largest flush
		int64_t dbUs = 0;
		int64_t dbUsMax = 0; // slowest statement
		int64_t queueUsMax = 0; // longest wait in the worker's queue
		uint32_t savesKept = 0; // Player saves of a hibernated bot that left the position alone
		uint32_t saveWaits = 0;
		int64_t saveWaitUsMax = 0;
		uint32_t saveTimeouts = 0; // must stay 0
	};

	// One UPDATE never names more rows than this.
	static constexpr size_t MAX_ROWS_PER_STATEMENT = 100;

	// Dispatcher thread. Called with every change of BotState::hibernated.
	void setHibernated(uint32_t guid, bool hibernated);
	// A new engine starts with nobody hibernated.
	void reset();

	// Dispatcher thread. `hibernated` = EVERY hibernated bot (x == 0: not a position, not written).
	// Queues the rows that differ from what was last committed; never blocks on the database.
	void flush(const std::vector<Row> &hibernated);
	// Shutdown only: queues every row behind whatever is already queued and waits for the commit.
	bool flushAndWait(const std::vector<Row> &hibernated, int timeoutMs);

	Stats takeStats();
	Stats peekStats();

	// Scope of a Player save's UPDATE `players`. writesPosition() false = leave the columns out.
	class SaveGuard {
	public:
		// isBot false = a real player: no bookkeeping at all, the save writes its position.
		SaveGuard(uint32_t guid, bool isBot);
		~SaveGuard();
		SaveGuard(const SaveGuard &) = delete;
		SaveGuard &operator=(const SaveGuard &) = delete;
		bool writesPosition() const {
			return writes_;
		}

	private:
		uint32_t guid_;
		bool writes_ = true;
		bool tracked_ = false; // holds a saving_ count
	};

private:
	struct Entry { // present = hibernated
		uint64_t gen = 0;
		uint64_t committed = 0; // packed position the database holds; 0 = unknown
		uint64_t seenFlush = 0;
	};
	struct Pending {
		Row row;
		uint64_t gen = 0;
	};

	static uint64_t pack(const Row &row);
	// Caller holds mutex_. Also counts the statements the result needs into pendingStatements_.
	std::vector<Pending> collectLocked(const std::vector<Row> &hibernated, bool force);
	void queueStatements(const std::vector<Pending> &rows);
	void runStatement(Database* db, const std::vector<Pending> &rows, int64_t queuedUs);

	std::mutex mutex_; // never held across a query
	std::condition_variable cv_;
	std::unordered_map<uint32_t, Entry> entries_;
	std::unordered_set<uint32_t> inFlight_;
	std::unordered_map<uint32_t, uint32_t> saving_;
	uint64_t nextGen_ = 0;
	uint64_t flushSeq_ = 0;
	uint32_t pendingStatements_ = 0;
	uint32_t failedStatements_ = 0;
	Stats stats_;
};

// Exported accessor (main binary, resolved by libbot_engine.so via -rdynamic).
BotPositionStore &g_botPositionStore();
