/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#include "database/botdatabasetasks.hpp"
#include "config/configmanager.hpp"

#include "game/scheduling/dispatcher.hpp"
#include "lib/logging/bot_log.hpp"

BotDatabaseTasks &g_botDatabaseTasks() {
	static BotDatabaseTasks instance;
	return instance;
}

BotDatabaseTasks::~BotDatabaseTasks() {
	if (worker_.joinable()) {
		worker_.request_stop();
		cv_.notify_all();
	}
	// std::jthread joins in its destructor.
}

void BotDatabaseTasks::ensureStartedLocked() {
	if (started_) {
		return;
	}
	started_ = true;
	worker_ = std::jthread([this](const std::stop_token &token) { run(token); });
}

void BotDatabaseTasks::execute(const std::string &query, const std::function<void(DBResult_ptr, bool)> &callback /* nullptr */) {
	{
		std::scoped_lock lock(mutex_);
		ensureStartedLocked();
		queue_.push_back(Job { query, callback, false });
	}
	cv_.notify_one();
}

void BotDatabaseTasks::store(const std::string &query, const std::function<void(DBResult_ptr, bool)> &callback /* nullptr */) {
	{
		std::scoped_lock lock(mutex_);
		ensureStartedLocked();
		queue_.push_back(Job { query, callback, true });
	}
	cv_.notify_one();
}

void BotDatabaseTasks::post(std::function<void(Database*)> body) {
	{
		std::scoped_lock lock(mutex_);
		ensureStartedLocked();
		queue_.push_back(Job { {}, nullptr, false, std::move(body) });
	}
	cv_.notify_one();
}

void BotDatabaseTasks::run(const std::stop_token &token) {
	// Connect on the worker thread with the same credentials as the main
	// connection. Config is loaded long before bot systems enqueue anything.
	// ONE connection, not Crystal's MYSQL_POOL_SIZE pool: Crystal's Database hands every
	// executeQuery a round-robin pooled connection, so the bot jobs' START TRANSACTION /
	// statements / COMMIT sequences (BotGuildStore) and SET SESSION settings would land on
	// different connections and leave an orphan open transaction holding row locks (seen on
	// the first Crystal boot: guild reconcile -> 1205 lock wait timeouts, server stalled).
	// Canary's worker has a single connection, so this is the same model.
	const auto &cfg = g_configManager();
	connected_ = db_.connect(&cfg.getString(MYSQL_HOST), &cfg.getString(MYSQL_USER), &cfg.getString(MYSQL_PASS),
	                         &cfg.getString(MYSQL_DB), cfg.getNumber(SQL_PORT), &cfg.getString(MYSQL_SOCK), 1);
	if (!connected_) {
		botlog::error("[BotDatabaseTasks] dedicated DB connection FAILED — bot async queries will be dropped (check MySQL max_connections)");
	} else {
		botlog::info("[BotDatabaseTasks] dedicated bot-DB worker online (own connection, off the shared pool)");
	}

	while (true) {
		Job job;
		{
			std::unique_lock lock(mutex_);
			cv_.wait(lock, [&] { return token.stop_requested() || !queue_.empty(); });
			if (token.stop_requested()) {
				return; // process teardown — drop any remainder, mirrors DatabaseTasks pool teardown
			}
			job = std::move(queue_.front());
			queue_.pop_front();
		}

		if (job.body) {
			job.body(connected_ ? &db_ : nullptr);
			continue;
		}

		if (!connected_) {
			continue;
		}

		if (job.isStore) {
			DBResult_ptr result = db_.storeQuery(job.query);
			if (job.callback != nullptr) {
				g_dispatcher().addEvent([callback = std::move(job.callback), result]() { callback(result, true); }, "BotDatabaseTasks::store");
			}
		} else {
			bool success = db_.executeQuery(job.query);
			if (job.callback != nullptr) {
				g_dispatcher().addEvent([callback = std::move(job.callback), success]() { callback(nullptr, success); }, "BotDatabaseTasks::execute");
			}
		}
	}
}
