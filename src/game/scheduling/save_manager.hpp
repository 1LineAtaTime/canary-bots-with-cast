/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#pragma once

#include "lib/thread/thread_pool.hpp"

#include <array>
#include <atomic>
#include <utility>
#include "creatures/creatures_definitions.hpp"
#include <functional>
#include <mutex>
#ifndef USE_PRECOMPILED_HEADERS
	#include <optional>
#endif
#include <unordered_map>
#include "game/scheduling/serial_save_queue.hpp"
#include "game/movement/position.hpp"

struct BotStateCheckpoint;
class KVStore;
class Logger;
class Game;
class Player;
class Guild;
struct PlayerSaveSnapshot;

class SaveManager {
public:
	explicit SaveManager(ThreadPool &threadPool, KVStore &kvStore, Logger &logger, Game &game);

	SaveManager(const SaveManager &) = delete;
	void operator=(const SaveManager &) = delete;

	static SaveManager &getInstance();

	void saveAll();
	static bool saveBotStates(const BotStateCheckpoint &checkpoint, bool restore);
	void beginFinalSave();
	bool saveFinal(const std::function<bool()> &saveMotd);
	bool finalCommitUncertain() const { return finalCommitUncertain_.load(); }
	void scheduleAll();
	void checkpointBotProgress();
	static constexpr uint32_t botCheckpointTickMs() {
		return Rotation::tick.count();
	}

	bool savePlayer(std::shared_ptr<Player> player, std::optional<Position> position = std::nullopt);
	void saveLogoutPlayer(const std::shared_ptr<Player> &player);
	bool hasPendingPlayerSave(uint32_t guid) const;
	bool hasPendingLogout(uint32_t guid) const;
	bool hasPendingLogout(const std::string &name) const;
	void saveBotPosition(uint32_t guid, const Position& position);
	// Reuse unsaved bot state instead of loading older progression from the database.
	std::shared_ptr<Player> getPendingBotPlayer(uint32_t guid) const;
	std::shared_ptr<Player> getPendingBotPlayer(const std::string &name) const;
	bool saveGuild(std::shared_ptr<Guild> guild);

private:
	struct BotProgress {
		uint64_t experience;
		uint32_t level;
		uint64_t manaSpent;
		uint32_t magicLevel;
		uint64_t balance;
		uint32_t inventoryWeight;
		std::array<std::pair<uint16_t, uint64_t>, SKILL_LAST + 1> skills;
		bool operator==(const BotProgress &) const = default;
	};
	static BotProgress progressOf(const Player &player);
	using Rotation = ProgressRotation<Player, BotProgress>;
	Rotation progress_;
	struct PlayerSave {
		uint32_t guid = 0;
		std::shared_ptr<Player> player;
		Position position;
		std::shared_ptr<const PlayerSaveSnapshot> checkpoint;
		std::string receipt;
		bool logout = false;
		std::shared_ptr<const BotProgress> progress;
		std::optional<Rotation::Clock::time_point> periodicStart;
	};
	struct SaveBatch {
		std::vector<std::pair<std::shared_future<bool>, std::string>> players;
		std::vector<std::shared_ptr<Guild>> guilds;
		bool final = false;
	};
	SaveBatch captureBatch(); // Dispatcher only; workers never inspect the engine.
	bool saveBatch(SaveBatch batch, const std::function<bool()> &saveMotd = {});
	void captureCheckpoint(PlayerSave &save);
	std::shared_future<bool> enqueuePlayerSave(PlayerSave save, std::optional<Rotation::Clock::time_point> periodicStart = std::nullopt);
	void runPlayerSave(uint32_t guid);
	SerialSaveQueue<PlayerSave> playerSaves_;
	// Bound DB connections and keep queued saves off the general worker pool.
	static constexpr size_t saveWorkers = 4;
	BS::thread_pool<BS::tp::none> playerSavePool_ {saveWorkers};
	bool saveFinalStage(const std::string &stage, const std::function<bool()> &save);
	bool saveMap(bool final);
	bool saveKV(bool final);
	void observeFinalOutcome();
	std::atomic_bool finalSaving_ = false;
	std::atomic_bool finalCommitUncertain_ = false;
	std::string finalSaveToken_;
	std::shared_ptr<const BotStateCheckpoint> finalBots_;
	std::unordered_map<uint32_t, PlayerSave> finalPlayers_;

	/**
	 * Schedules saving the current online player object.
	 *
	 * The weak pointer is intentional: GUID or player runtime ID re-resolution
	 * can point at a later session for the same character, while the save must
	 * target the object that requested it or skip if that object is gone.
	 */
	void schedulePlayer(std::weak_ptr<Player> player);
	bool consumeSaveTicket(uint32_t guid, uint64_t ticket);
	bool doSavePlayer(std::shared_ptr<Player> player, std::optional<uint64_t> ticket = std::nullopt);

	std::mutex saveTicketsMutex_;
	std::unordered_map<uint32_t, uint64_t> saveTickets_;
	uint64_t nextSaveTicket_ = 0;

	ThreadPool &threadPool;
	KVStore &kv;
	Logger &logger;
	Game &game;
};

constexpr auto g_saveManager = SaveManager::getInstance;
