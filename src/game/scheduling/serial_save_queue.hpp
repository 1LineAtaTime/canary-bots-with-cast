#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <utility>
#include <future>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

// Executable-owned per-character save serialization. Failed values stay retained;
// an older completion cannot release or acknowledge a newer requested generation.
template <typename Value>
class SerialSaveQueue {
public:
	struct Request { bool start; std::shared_future<bool> completed; };
	struct Work { Value value; uint64_t generation; };

	Request request(uint32_t guid, Value value) {
		std::lock_guard lock(mutex_);
		auto& entry = entries_[guid];
		entry.value = std::move(value);
		++entry.generation;
		const bool start = !entry.running;
		if (start) {
			entry.running = true;
			entry.promise = std::make_shared<std::promise<bool>>();
			entry.completed = entry.promise->get_future().share();
		}
		return {start, entry.completed};
	}

	std::optional<Work> take(uint32_t guid) const {
		std::lock_guard lock(mutex_);
		const auto found = entries_.find(guid);
		if (found == entries_.end() || !found->second.running) return std::nullopt;
		return Work {found->second.value, found->second.generation};
	}

	// true means the same worker must save the newer desired value next.
	bool finish(uint32_t guid, uint64_t generation, bool success) {
		std::lock_guard lock(mutex_);
		auto found = entries_.find(guid);
		if (found == entries_.end()) return false;
		auto& entry = found->second;
		if (generation != entry.generation) return true;
		entry.promise->set_value(success);
		if (success) entries_.erase(found);
		else entry.running = false;
		return false;
	}

	// Do not add maintenance work while all SQL workers have work in flight.
	// Retained failed entries are retryable and do not occupy a worker.
	size_t running() const {
		std::lock_guard lock(mutex_);
		size_t count = 0;
		for (const auto &[_, entry] : entries_) count += entry.running;
		return count;
	}

	std::optional<Value> find(uint32_t guid) const {
		std::lock_guard lock(mutex_);
		const auto found = entries_.find(guid);
		if (found == entries_.end()) return std::nullopt;
		return found->second.value;
	}

	std::vector<Value> snapshot() const {
		std::lock_guard lock(mutex_);
		std::vector<Value> result;
		for (const auto& [_, entry] : entries_) result.push_back(entry.value);
		return result;
	}

private:
	struct Entry {
		Value value {};
		uint64_t generation = 0;
		bool running = false;
		std::shared_ptr<std::promise<bool>> promise;
		std::shared_future<bool> completed;
	};
	mutable std::mutex mutex_;
	std::unordered_map<uint32_t, Entry> entries_;
};

// The dispatcher offers current live avatars. Only the serial SQL worker can
// advance the durable baseline. A request or a position update is not a commit.
template <typename Owner, typename Progress>
class ProgressRotation {
public:
	using Clock = std::chrono::steady_clock;
	// One selection per maintenance tick, never a catch-up batch after a pause.
	static constexpr auto tick = std::chrono::milliseconds(250);
	static constexpr auto cooldown = std::chrono::seconds(30);

	struct Sample {
		uint32_t guid;
		std::shared_ptr<Owner> player;
		Progress progress;
		// A failed full save or a component delta can be dirty at identical XP.
		bool pendingChanges = false;
	};

	std::shared_ptr<Owner> next(const std::vector<Sample> &samples, Clock::time_point now) {
		std::lock_guard lock(mutex_);
		std::erase_if(entries_, [](const auto &entry) { return entry.second.owner.expired(); });
		// Fair even if player iteration order changes between ticks.
		const auto rank = [cursor = cursor_](uint32_t guid) { return std::pair { guid <= cursor, guid }; };
		const Sample *chosen = nullptr;
		for (const auto &sample : samples) {
			if (!sample.player || !sample.guid) continue;
			const auto found = entries_.find(sample.guid);
			if (found != entries_.end() && found->second.owner.lock() == sample.player) {
				if (now < found->second.retryAfter) continue;
				if (!sample.pendingChanges && found->second.committed == sample.progress) continue;
			}
			if (!chosen || rank(sample.guid) < rank(chosen->guid)) chosen = &sample;
		}
		if (!chosen) return nullptr;
		cursor_ = chosen->guid;
		auto &entry = entries_[cursor_];
		if (entry.owner.lock() != chosen->player) entry.committed.reset();
		entry.owner = chosen->player;
		entry.retryAfter = now + cooldown;
		return chosen->player;
	}

	void committed(uint32_t guid, const std::shared_ptr<Owner> &player, const Progress &progress, Clock::time_point now) {
		std::lock_guard lock(mutex_);
		entries_[guid] = { player, progress, now + cooldown };
	}

private:
	struct Entry {
		std::weak_ptr<Owner> owner;
		std::optional<Progress> committed;
		Clock::time_point retryAfter;
	};
	std::mutex mutex_;
	std::unordered_map<uint32_t, Entry> entries_;
	uint32_t cursor_ = 0;
};
