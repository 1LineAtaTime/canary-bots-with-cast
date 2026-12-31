/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#include "database/botpositionstore.hpp"

#include "database/botdatabasetasks.hpp"
#include "game/game.hpp"
#include "game/worlds/gameworlds.hpp"

namespace {
	// A save waits for one statement of at most MAX_ROWS_PER_STATEMENT rows (milliseconds). The bound
	// only exists so that a database that hangs cannot hang a save with it.
	constexpr auto SAVE_WAIT_MAX = std::chrono::seconds(2);

	int64_t steadyUs() {
		return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}
}

BotPositionStore &g_botPositionStore() {
	// Never destroyed: the bot-DB worker and the save threads may still use it while statics die.
	static auto* instance = new BotPositionStore();
	return *instance;
}

uint64_t BotPositionStore::pack(const Row &row) {
	return (static_cast<uint64_t>(row.x) << 24) | (static_cast<uint64_t>(row.y) << 8) | row.z;
}

void BotPositionStore::setHibernated(uint32_t guid, bool hibernated) {
	std::scoped_lock lock(mutex_);
	if (hibernated) {
		// Unknown committed position: the first flush after a hibernation always writes the row.
		entries_[guid] = Entry { ++nextGen_, 0, 0 };
	} else {
		entries_.erase(guid);
	}
}

void BotPositionStore::reset() {
	std::scoped_lock lock(mutex_);
	entries_.clear();
}

std::vector<BotPositionStore::Pending> BotPositionStore::collectLocked(const std::vector<Row> &hibernated, bool force) {
	std::vector<Pending> rows;
	++flushSeq_;
	++stats_.flushes;
	stats_.candidates += static_cast<uint32_t>(hibernated.size());
	for (const auto &row : hibernated) {
		auto [it, added] = entries_.try_emplace(row.guid);
		if (added) {
			it->second.gen = ++nextGen_;
			++stats_.drift;
		}
		it->second.seenFlush = flushSeq_;
		if (row.x == 0) {
			continue;
		}
		if (!force && it->second.committed == pack(row)) {
			++stats_.unchanged;
			continue;
		}
		rows.push_back({ row, it->second.gen });
	}
	stats_.drift += static_cast<uint32_t>(std::erase_if(entries_, [this](const auto &kv) {
		return kv.second.seenFlush != flushSeq_;
	}));
	stats_.queued += static_cast<uint32_t>(rows.size());
	stats_.maxRows = std::max(stats_.maxRows, static_cast<uint32_t>(rows.size()));
	pendingStatements_ += static_cast<uint32_t>((rows.size() + MAX_ROWS_PER_STATEMENT - 1) / MAX_ROWS_PER_STATEMENT);
	return rows;
}

void BotPositionStore::queueStatements(const std::vector<Pending> &rows) {
	for (size_t i = 0; i < rows.size(); i += MAX_ROWS_PER_STATEMENT) {
		std::vector<Pending> part(rows.begin() + i, rows.begin() + std::min(i + MAX_ROWS_PER_STATEMENT, rows.size()));
		g_botDatabaseTasks().post([this, part = std::move(part), queuedUs = steadyUs()](Database* db) {
			runStatement(db, part, queuedUs);
		});
	}
}

void BotPositionStore::flush(const std::vector<Row> &hibernated) {
	std::vector<Pending> rows;
	{
		std::scoped_lock lock(mutex_);
		if (pendingStatements_ > 0) {
			++stats_.overlap; // the queue never grows behind a slow database
			return;
		}
		rows = collectLocked(hibernated, false);
	}
	queueStatements(rows);
}

bool BotPositionStore::flushAndWait(const std::vector<Row> &hibernated, int timeoutMs) {
	std::vector<Pending> rows;
	uint32_t failedBefore = 0;
	{
		std::scoped_lock lock(mutex_);
		// force: a row equal to the committed one may still have an older statement queued ahead.
		rows = collectLocked(hibernated, true);
		failedBefore = failedStatements_;
	}
	queueStatements(rows);
	std::unique_lock lock(mutex_);
	const bool done = cv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] {
		return pendingStatements_ == 0;
	});
	return done && failedStatements_ == failedBefore;
}

void BotPositionStore::runStatement(Database* db, const std::vector<Pending> &rows, int64_t queuedUs) {
	const int64_t startUs = steadyUs();
	std::vector<Pending> kept;
	kept.reserve(rows.size());
	{
		std::scoped_lock lock(mutex_);
		stats_.queueUsMax = std::max(stats_.queueUsMax, startUs - queuedUs);
		for (const auto &pending : rows) {
			const auto it = entries_.find(pending.row.guid);
			if (it == entries_.end() || it->second.gen != pending.gen) {
				++stats_.stale;
			} else if (saving_.contains(pending.row.guid)) {
				++stats_.busy;
			} else {
				inFlight_.insert(pending.row.guid);
				kept.push_back(pending);
			}
		}
	}

	bool ok = true;
	if (!kept.empty()) {
		std::string ids, xs, ys, zs;
		for (const auto &pending : kept) {
			const Row &row = pending.row;
			if (!ids.empty()) {
				ids += ',';
			}
			ids += std::to_string(row.guid);
			xs += fmt::format(" WHEN {} THEN {}", row.guid, row.x);
			ys += fmt::format(" WHEN {} THEN {}", row.guid, row.y);
			zs += fmt::format(" WHEN {} THEN {}", row.guid, row.z);
		}
		ok = db != nullptr && db->executeQuery(fmt::format("UPDATE `players` SET `posx` = CASE `id`{} END, `posy` = CASE `id`{} END, `posz` = CASE `id`{} END WHERE `id` IN ({}) AND `world_id` = {}", xs, ys, zs, ids, g_game().worlds().getCurrentWorld()->id));
	}
	const int64_t us = steadyUs() - startUs;

	{
		std::scoped_lock lock(mutex_);
		for (const auto &pending : kept) {
			inFlight_.erase(pending.row.guid);
			if (const auto it = entries_.find(pending.row.guid); ok && it != entries_.end() && it->second.gen == pending.gen) {
				it->second.committed = pack(pending.row);
			}
		}
		if (!kept.empty()) {
			++stats_.statements;
			stats_.dbUs += us;
			stats_.dbUsMax = std::max(stats_.dbUsMax, us);
			(ok ? stats_.written : stats_.failed) += static_cast<uint32_t>(kept.size());
			if (!ok) {
				++failedStatements_;
			}
		}
		--pendingStatements_;
	}
	cv_.notify_all();
}

BotPositionStore::Stats BotPositionStore::takeStats() {
	std::scoped_lock lock(mutex_);
	return std::exchange(stats_, Stats {});
}

BotPositionStore::Stats BotPositionStore::peekStats() {
	std::scoped_lock lock(mutex_);
	return stats_;
}

BotPositionStore::SaveGuard::SaveGuard(uint32_t guid, bool isBot) :
	guid_(guid) {
	if (!isBot) {
		return;
	}
	auto &store = g_botPositionStore();
	std::unique_lock lock(store.mutex_);
	if (store.entries_.contains(guid_)) {
		writes_ = false;
	} else if (store.inFlight_.contains(guid_)) {
		const int64_t startUs = steadyUs();
		const bool landed = store.cv_.wait_for(lock, SAVE_WAIT_MAX, [&] {
			return !store.inFlight_.contains(guid_);
		});
		++store.stats_.saveWaits;
		store.stats_.saveWaitUsMax = std::max(store.stats_.saveWaitUsMax, steadyUs() - startUs);
		if (!landed) {
			++store.stats_.saveTimeouts;
		}
		// It may have hibernated again meanwhile.
		writes_ = landed && !store.entries_.contains(guid_);
	}
	if (writes_) {
		++store.saving_[guid_];
		tracked_ = true;
	} else {
		++store.stats_.savesKept;
	}
}

BotPositionStore::SaveGuard::~SaveGuard() {
	if (!tracked_) {
		return;
	}
	auto &store = g_botPositionStore();
	std::scoped_lock lock(store.mutex_);
	if (const auto it = store.saving_.find(guid_); it != store.saving_.end() && --it->second == 0) {
		store.saving_.erase(it);
	}
}
