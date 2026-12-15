/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */


#include "game/camera_catalog.hpp"

#include "config/configmanager.hpp"
#include "creatures/players/bot/bot_engine.hpp"
#include "creatures/players/livestream/livestream.hpp"
#include "creatures/players/player.hpp"
#include "game/game.hpp"
#include "game/scheduling/dispatcher.hpp"
#include "lib/thread/thread_pool.hpp"

#include <nlohmann/json.hpp>

#ifndef USE_PRECOMPILED_HEADERS
	#include <algorithm>
	#include <atomic>
	#include <chrono>
	#include <cstdlib>
	#include <fstream>
#endif

namespace CameraCatalog {
	Snapshot capture() {
		Snapshot snapshot;
		snapshot.generatedAt = std::chrono::duration_cast<std::chrono::seconds>(
			std::chrono::system_clock::now().time_since_epoch()).count();
		const bool castEnabled = g_configManager().getBoolean(CAST_ENABLED);
		snapshot.allowPlayerCast = castEnabled && g_configManager().getBoolean(ALLOW_PLAYER_CAST);
		auto engine = getBotEngineIfLoaded();
		if (castEnabled && engine) {
			// The by-name getter arms a one-shot wake exemption. Listing a bot
			// must not arm it or wake the bot.
			for (const auto guid : engine->getHibernatedBotGuids()) {
				const auto state = engine->getBotState(guid);
				if (state && state->active && state->hibernated) snapshot.bots.push_back(guid);
			}
		}
		for (const auto &[id, player] : g_game().getPlayers()) {
			if (!player || player->isRemoved() || !player->isOnline() || !player->isCastBroadcasting()) continue;
			const auto guid = player->getGUID();
			if (castEnabled && player->isBotPlayer()) {
				const auto state = engine ? engine->getBotState(guid) : nullptr;
				if (state && state->active && !state->hibernated) snapshot.bots.push_back(guid);
			} else if (snapshot.allowPlayerCast && player->getClient()) {
				snapshot.cast.push_back(guid);
			}
		}
		// Session authority stays with the game. A listing never authenticates
		// a viewer, nor does it depend on an asynchronously updated SQL flag.
		for (const auto &caster : g_livestream().getBroadcastingCasters()) {
			if (caster->isOnline() && !caster->isBotPlayer() && caster->getClient()) {
				snapshot.livestream.push_back(caster->getGUID());
			}
		}
		return snapshot;
	}

	bool publish(const Snapshot &snapshot, const std::filesystem::path &path) {
		auto temporary = path;
		temporary += ".tmp";
		const nlohmann::json payload = {
			{ "version", 1 },
			{ "generated_at", snapshot.generatedAt },
			{ "allowPlayerCast", snapshot.allowPlayerCast },
			{ "bots", snapshot.bots },
			{ "cast", snapshot.cast },
			{ "livestream", snapshot.livestream }
		};
		const auto bytes = payload.dump();
		std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
		if (!file) return false;
		file << bytes;
		file.close();
		std::error_code error;
		if (file) {
			// Apache reads from a distinct UID on the read-only mount.
			using P = std::filesystem::perms;
			std::filesystem::permissions(temporary, P::owner_read | P::owner_write | P::group_read | P::others_read, error);
			if (!error) std::filesystem::rename(temporary, path, error);
			if (!error) return true;
		}
		std::filesystem::remove(temporary, error);
		return false;
	}

	void start() {
		const auto configured = std::getenv("CANARY_CAMERA_CATALOG");
		if (!configured || !*configured) return;
		const std::filesystem::path path(configured);
		const auto busy = std::make_shared<std::atomic_bool>(false);
		// One outstanding write at most. Never let a slow volume queue older
		// generations behind the latest one. The reader rejects expired captures.
		const auto tick = [path, busy] {
			if (g_game().getGameState() == GAME_STATE_SHUTDOWN || busy->exchange(true)) return;
			try {
				g_threadPool().detach_task([path, busy, snapshot = capture()] {
					try {
						if (!publish(snapshot, path)) g_logger().warn("[CameraCatalog] Publication failed");
					} catch (const std::exception &) {
						g_logger().warn("[CameraCatalog] Could not write snapshot");
					}
					busy->store(false);
				});
			} catch (const std::exception &) {
				busy->store(false);
				g_logger().warn("[CameraCatalog] Could not queue snapshot");
			}
		};
		[[maybe_unused]] const auto event = g_dispatcher().cycleEvent(
			2000, tick, "CameraCatalog::publish", DispatcherLane::Maintenance
		);
	}
}
