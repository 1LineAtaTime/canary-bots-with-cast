/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#include "game/scheduling/save_manager.hpp"

#include "config/configmanager.hpp"
#include "creatures/players/grouping/guild.hpp"
#include "database/database.hpp"
#include "game/game.hpp"
#include "io/ioguild.hpp"
#include "io/iologindata.hpp"
#include "kv/kv.hpp"
#include "lib/di/container.hpp"
#include "creatures/players/player.hpp"

SaveManager::SaveManager(ThreadPool &threadPool, KVStore &kvStore, Logger &logger, Game &game) :
	threadPool(threadPool), kv(kvStore), logger(logger), game(game) { }

SaveManager &SaveManager::getInstance() {
	return inject<SaveManager>();
}

bool SaveManager::saveAll() {
	bool saved = true;
	Benchmark bm_saveAll;
	logger.info("Saving server...");
	Benchmark bm_players;
	const auto &players = game.getPlayers();
	const bool savePlayersInParallel = threadPool.get_thread_count() > 1 && players.size() > 1;
	std::vector<std::pair<std::future<bool>, std::string>> pending;
	logger.info("Saving {} players...", players.size());
	if (savePlayersInParallel) {
		pending.reserve(players.size());
	}

	for (const auto &[_, player] : players) {
		if (player->isDead()) {
			player->loginPosition = player->getTemplePosition();
		} else if (player->isBotPlayer() || player->loginPosition != player->getTemplePosition()) {
			// FORK(bot): upstream #3903 keeps a temple loginPosition sticky until the next logout,
			// which refreshes it. Bots never log out, and Player::death leaves their
			// loginPosition at the temple, so without this every later save would write the
			// temple instead of where the bot is.
			player->loginPosition = player->getPosition();
		}

		if (savePlayersInParallel) {
			auto fut = threadPool.submit_task([this, player] {
				return doSavePlayer(player);
			});
			pending.emplace_back(std::move(fut), player->getName());
		} else {
			try {
				saved = doSavePlayer(player) && saved;
			} catch (const std::exception &e) {
				saved = false;
				logger.error("Failed to save player {}: {}", player->getName(), e.what());
			}
		}
	}

	for (auto &[future, name] : pending) {
		try {
			saved = future.get() && saved;
		} catch (const std::exception &e) {
			saved = false;
			logger.error("Failed to save player {}: {}", name, e.what());
		}
	}

	double duration_players = bm_players.duration();
	if (duration_players > 1000.0) {
		logger.info("Players saved in {:.2f} seconds.", duration_players / 1000.0);
	} else {
		logger.info("Players saved in {} milliseconds.", duration_players);
	}

	Benchmark bm_guilds;
	const auto &guilds = game.getGuilds();
	for (const auto &[_, guild] : guilds) {
		saveGuild(guild);
	}
	double duration_guilds = bm_guilds.duration();
	if (duration_guilds > 1000.0) {
		logger.info("Guilds saved in {:.2f} seconds.", duration_guilds / 1000.0);
	} else {
		logger.info("Guilds saved in {} milliseconds.", duration_guilds);
	}

	saved = saveMap() && saved;
	saved = saveKV() && saved;

	double duration_saveAll = bm_saveAll.duration();
	if (duration_saveAll > 1000.0) {
		logger.info("Server saved in {:.2f} seconds.", duration_saveAll / 1000.0);
	} else {
		logger.info("Server saved in {} milliseconds.", duration_saveAll);
	}
	return saved;
}

bool SaveManager::scheduleAll() {
	auto scheduledAt = std::chrono::steady_clock::now();
	m_scheduledAt = scheduledAt;

	// Disable save async if the config is set to false
	if (!g_configManager().getBoolean(TOGGLE_SAVE_ASYNC)) {
		return saveAll();
	}

	threadPool.detach_task([this, scheduledAt]() {
		if (m_scheduledAt.load() != scheduledAt) {
			logger.warn("Skipping save for server because another save has been scheduled.");
			return;
		}
		saveAll();
	});
	return true;
}

void SaveManager::schedulePlayer(std::weak_ptr<Player> playerPtr) {
	auto playerToSave = playerPtr.lock();
	if (!playerToSave) {
		logger.debug("Skipping save for player because player is no longer online.");
		return;
	}

	// PERF_INVESTIGATION_2026-05-24 Tier 1-F + 1-G: bot players ALWAYS go through
	// the async save path regardless of toggleSaveAsync config. The bot save chain
	// is ~150 sync DB queries per bot (BEGIN + UPDATE players + many DELETE/INSERT
	// for player_stash/spells/kills/charms/items/rewards/prey/taskhunt/bosstiary/
	// storage). During bot load (500 bots starting) AND during hibernate sweeps
	// (player walks away from a populated area), firing this chain synchronously
	// on the dispatcher thread starves all globalevents and stalls the dispatcher
	// for minutes (TF1/TF4 in PERF_INVESTIGATION_2026-05-24.md). Bot data loss on
	// server crash is acceptable: bot population is re-derivable from the
	// generator script + bot_state_persistence table.
	// Real-player save path is unchanged (still respects toggleSaveAsync config).
	const bool forceBotAsync = playerToSave->isBotPlayer();

	// Disable save async if the config is set to false
	if (!g_configManager().getBoolean(TOGGLE_SAVE_ASYNC) && !forceBotAsync) {
		if (g_game().getGameState() == GAME_STATE_NORMAL) {
			logger.debug("Saving player {}.", playerToSave->getName());
		}
		doSavePlayer(playerToSave);
		return;
	}

	logger.debug("Scheduling player {} for saving.", playerToSave->getName());
	auto scheduledAt = std::chrono::steady_clock::now();
	m_playerMap[playerToSave->getGUID()] = scheduledAt;
	threadPool.detach_task([this, playerPtr, scheduledAt]() {
		auto player = playerPtr.lock();
		if (!player) {
			logger.debug("Skipping save for player because player is no longer online.");
			return;
		}
		if (m_playerMap[player->getGUID()] != scheduledAt) {
			logger.warn("Skipping save for player because another save has been scheduled.");
			return;
		}
		try {
			doSavePlayer(player);
		} catch (const std::exception &e) {
			logger.error("Failed to save player {}: {}", player->getName(), e.what());
		}
	});
}

bool SaveManager::doSavePlayer(std::shared_ptr<Player> player) {
	if (!player) {
		logger.debug("Failed to save player because player is null.");
		return false;
	}

	Benchmark bm_savePlayer;
	m_playerMap.erase(player->getGUID());
	if (g_game().getGameState() == GAME_STATE_NORMAL) {
		logger.debug("Saving player {}.", player->getName());
	}

	bool saveSuccess = IOLoginData::savePlayer(player);
	if (!saveSuccess) {
		logger.error("Failed to save player {}.", player->getName());
	}

	auto duration = bm_savePlayer.duration();
	logger.debug("Saving player {} took {} milliseconds.", player->getName(), duration);
	return saveSuccess;
}

bool SaveManager::savePlayer(std::shared_ptr<Player> player) {
	if (player->isOnline() && g_game().getGameState() != GAME_STATE_SHUTDOWN) {
		schedulePlayer(player);
		return true;
	}
	// PERF Tier 1-F+1-G: route offline bot saves to async too (some bot code paths
	// call savePlayer after player->setOnline(false)). Avoids sync 150-query stall
	// on the dispatcher even in the rare offline-bot save case.
	if (player->isBotPlayer() && g_game().getGameState() != GAME_STATE_SHUTDOWN) {
		schedulePlayer(player);
		return true;
	}
	return doSavePlayer(player);
}

void SaveManager::saveGuild(std::shared_ptr<Guild> guild) {
	if (!guild) {
		logger.debug("Failed to save guild because guild is null.");
		return;
	}

	Benchmark bm_saveGuild;
	logger.debug("Saving guild {}...", guild->getName());
	IOGuild::saveGuild(guild);

	auto duration = bm_saveGuild.duration();
	logger.debug("Saving guild {} took {} milliseconds.", guild->getName(), duration);
}

bool SaveManager::saveMap() {
	Benchmark bm_saveMap;
	logger.debug("Saving map...");
	bool saveSuccess = Map::save();
	if (!saveSuccess) {
		logger.error("Failed to save map.");
	}

	auto duration = bm_saveMap.duration();
	logger.debug("Map saved in {} milliseconds.", duration);
	return saveSuccess;
}

bool SaveManager::saveKV() {
	Benchmark bm_saveKV;
	logger.debug("Saving key-value store...");
	bool saveSuccess = kv.saveAll();
	if (!saveSuccess) {
		logger.error("Failed to save key-value store.");
	}

	auto duration = bm_saveKV.duration();
	logger.debug("Key-value store saved in {} milliseconds.", duration);
	return saveSuccess;
}

bool SaveManager::prepareAuctionTransfer(uint32_t playerId, std::shared_ptr<Player> livePlayer) {
	if (livePlayer) {
		if (livePlayer->getGUID() != playerId) {
			return false;
		}
		const auto [entry, inserted] = auctionTransfers.try_emplace(playerId, livePlayer);
		if (!inserted && entry->second != livePlayer) {
			return false;
		}
		livePlayer->removePlayer(true);
	}
	const auto entry = auctionTransfers.find(playerId);
	if (entry == auctionTransfers.end()) {
		return true;
	}
	if (!entry->second->isRemoved() || !IOLoginData::savePlayer(entry->second, true)) {
		return false;
	}
	auctionTransfers.erase(entry);
	return true;
}

void SaveManager::clearAuctionTransfers() {
	auctionTransfers.clear();
}
