/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#include "database/botdatabasetasks.hpp"

#include "game/scheduling/dispatcher.hpp"

#ifndef USE_PRECOMPILED_HEADERS
	#include <algorithm>
	#include <chrono>
	#include <utility>
#endif

BotDatabaseTasks &g_botDatabaseTasks() {
	static BotDatabaseTasks instance;
	return instance;
}

BotDatabaseTasks::~BotDatabaseTasks() {
	if (worker_.joinable()) {
		std::scoped_lock lock(mutex_);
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
	submit({ query, callback, false });
}

void BotDatabaseTasks::store(const std::string &query, const std::function<void(DBResult_ptr, bool)> &callback /* nullptr */) {
	submit({ query, callback, true });
}

void BotDatabaseTasks::executeTracked(const std::string &query) {
	submit({ query, nullptr, false, true });
}

BotDatabaseTasks::DangerStats BotDatabaseTasks::dangerStats() {
	std::scoped_lock lock(mutex_);
	auto stats = dangerStats_;
	stats.pending = dangerWrites_.size();
	stats.deferred = unreadEvents_.size();
	if (stats.deferred) stats.firstDeferredAt = unreadEvents_.front().timestamp;
	return stats;
}

void BotDatabaseTasks::retryDangerLoadAt(int64_t timestamp) {
	std::scoped_lock lock(mutex_);
	dangerStats_.retryLoadAt = timestamp;
}

bool BotDatabaseTasks::deferDanger(DangerEvent event) {
	std::scoped_lock lock(mutex_);
	if (unreadEvents_.size() < 256) {
		// Timestamps may go backwards after a clock correction. Preserve the
		// arrival order of events within the same second.
		const auto next = std::upper_bound(unreadEvents_.begin(), unreadEvents_.end(), event.timestamp,
			[](int64_t at, const DangerEvent &pending) { return at < pending.timestamp; });
		unreadEvents_.insert(next, event);
		return true;
	}
	++dangerStats_.failed;
	writeFailed_ = true;
	g_logger().error("[DANGER] failed script={} center=({},{},{}) reason=load_buffer_full",
		event.key.scriptId, event.key.x, event.key.y, event.key.z);
	return false;
}

std::vector<BotDatabaseTasks::DangerEvent> BotDatabaseTasks::takeDangerEvents() {
	std::scoped_lock lock(mutex_);
	dangerStats_.retryLoadAt = 0;
	return std::exchange(unreadEvents_, {});
}

uint64_t BotDatabaseTasks::writeDanger(DangerKey key, std::string query) {
	return submitDanger({ key, std::move(query), false });
}

bool BotDatabaseTasks::clearDanger(uint32_t scriptId) {
	std::string query = "DELETE FROM `bot_hunt_danger`";
	if (scriptId) query += " WHERE `script_id`=" + std::to_string(scriptId);
	return submitDanger({ { scriptId, 0, 0, 0 }, std::move(query), true }) != 0;
}

uint64_t BotDatabaseTasks::submitDanger(DangerWrite write) {
	std::scoped_lock lock(mutex_);
	// Keep in-flight writes in this bounded queue. An old result cannot
	// acknowledge a newer snapshot, even if both events share a timestamp.
	const auto key = write.key;
	dangerStats_.superseded += std::erase_if(dangerWrites_, [key, clear = write.clear](const DangerWrite &pending) {
		if (clear) return !key.scriptId || key.scriptId == pending.key.scriptId;
		return !pending.clear && key == pending.key;
	});
	if (dangerWrites_.size() >= 256) {
		writeFailed_ = true;
		++dangerStats_.failed;
		g_logger().error("[DANGER] failed script={} center=({},{},{}) reason=queue_full", key.scriptId, key.x, key.y, key.z);
		return 0;
	}
	ensureStartedLocked();
	write.version = ++dangerVersion_;
	dangerWrites_.push_back(std::move(write));
	cv_.notify_one();
	return dangerVersion_;
}

void BotDatabaseTasks::finishDangerLocked(uint64_t version, bool success, Clock::time_point reconnect) {
	const auto it = std::find_if(dangerWrites_.begin(), dangerWrites_.end(), [version](const auto &write) {
		return write.version == version;
	});
	if (it == dangerWrites_.end()) return; // superseded while SQL was in flight

	const auto &key = it->key;
	const auto operation = it->clear ? "clear" : "snapshot";
	if (success) {
		++dangerStats_.confirmed;
		g_logger().info("[DANGER] confirmed script={} center=({},{},{}) version={} attempt={} op={}",
			key.scriptId, key.x, key.y, key.z, version, it->attempts, operation);
	} else if (it->attempts < 3) {
		++dangerStats_.retries;
		it->due = std::max(reconnect, Clock::now() + std::chrono::milliseconds(200 * it->attempts));
		g_logger().warn("[DANGER] retry script={} center=({},{},{}) version={} attempt={} op={}",
			key.scriptId, key.x, key.y, key.z, version, it->attempts + 1, operation);
		return;
	} else {
		writeFailed_ = true;
		++dangerStats_.failed;
		g_logger().error("[DANGER] failed script={} center=({},{},{}) version={} attempt={} op={}",
			key.scriptId, key.x, key.y, key.z, version, it->attempts, operation);
	}
	dangerWrites_.erase(it);
}

BotDatabaseTasks::DrainResult BotDatabaseTasks::drain(std::chrono::milliseconds timeout) {
	std::unique_lock lock(mutex_);
	if (!idle_.wait_for(lock, timeout, [this] { return !executing_ && queue_.empty() && dangerWrites_.empty(); })) {
		return DrainResult::TimedOut;
	}
	return writeFailed_ || dangerStats_.retryLoadAt || !unreadEvents_.empty() ? DrainResult::WriteFailed : DrainResult::Complete;
}

void BotDatabaseTasks::submit(Job job) {
	constexpr size_t maxQueuedJobs = 1024;
	{
		std::scoped_lock lock(mutex_);
		if (queue_.size() < maxQueuedJobs) {
			ensureStartedLocked();
			queue_.push_back(std::move(job));
			cv_.notify_one();
			return;
		}
		if (job.tracked) writeFailed_ = true;
	}
	g_logger().warn("[BotDatabaseTasks] SQL queue is full; rejecting job");
	complete(std::move(job), nullptr, false);
}

void BotDatabaseTasks::complete(Job job, DBResult_ptr result, bool success) {
	if (job.callback) {
		g_dispatcher().addEvent([callback = std::move(job.callback), result = std::move(result), success]() {
			callback(result, success);
		}, "BotDatabaseTasks::complete");
	}
}

void BotDatabaseTasks::run(const std::stop_token &token) {
	constexpr auto reconnectInterval = std::chrono::seconds(2);
	auto nextConnect = Clock::now();
	bool connected = false;
	bool lastDanger = false;
	while (true) {
		Job job;
		uint64_t version = 0;
		{
			std::unique_lock lock(mutex_);
			if (token.stop_requested()) return;
			auto wake = Clock::time_point::max();
			if (queue_.empty() || !lastDanger) {
				const auto now = Clock::now();
				for (auto &write : dangerWrites_) {
					if (write.due <= now) {
						job.query = write.query;
						version = write.version;
						++write.attempts;
						break;
					}
					wake = std::min(wake, write.due);
					// No later snapshot may pass a DELETE awaiting retry.
					if (write.clear) break;
				}
			}
			if (!version) {
				if (queue_.empty()) {
					if (dangerWrites_.empty()) cv_.wait(lock);
					else cv_.wait_until(lock, wake);
					continue;
				}
				job = std::move(queue_.front());
				queue_.pop_front();
			}
			lastDanger = version != 0;
			executing_ = true;
		}

		if (!connected && Clock::now() >= nextConnect) {
			connected = db_.connect();
			nextConnect = Clock::now() + reconnectInterval;
			if (connected) {
				g_logger().info("[BotDatabaseTasks] dedicated database connection ready");
			}
		}

		DBResult_ptr result;
		bool success = false;
		if (connected) {
			if (job.isStore) {
				result = db_.storeQuery(job.query, success);
			} else {
				success = db_.executeQuery(job.query);
			}
			connected = db_.isConnected();
		}
		{
			std::scoped_lock lock(mutex_);
			if (version) finishDangerLocked(version, success, connected ? Clock::time_point{} : nextConnect);
			if (job.tracked && !success) writeFailed_ = true;
			executing_ = false;
			if (queue_.empty() && dangerWrites_.empty()) idle_.notify_all();
		}
		complete(std::move(job), std::move(result), success);
	}
}
