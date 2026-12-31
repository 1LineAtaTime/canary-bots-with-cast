////////////////////////////////////////////////////////////////////////
// Crystal Server - an opensource roleplaying game
////////////////////////////////////////////////////////////////////////
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
////////////////////////////////////////////////////////////////////////

#include "lib/logging/bot_log.hpp"

#include "utils/tools.hpp"

#include <spdlog/spdlog.h>

namespace {
	std::atomic<int> s_level { static_cast<int>(botlog::Level::info) };
	std::atomic<bool> s_botsLoaded { false };

	struct LevelName {
		std::string_view name;
		botlog::Level level;
	};

	constexpr std::array<LevelName, 6> LEVELS { {
		{ "trace", botlog::Level::trace },
		{ "debug", botlog::Level::debug },
		{ "info", botlog::Level::info },
		{ "warning", botlog::Level::warn },
		{ "error", botlog::Level::error },
		{ "off", botlog::Level::off },
	} };

	spdlog::logger* botLogger() {
		static spdlog::logger* logger = LogWithSpdLog::makeUnfilteredLogger("playerbots");
		return logger;
	}
}

namespace botlog {
	bool enabled(Level level) {
		return static_cast<int>(level) >= s_level.load(std::memory_order_relaxed);
	}

	void write(Level level, const std::string &msg) {
		if (auto* logger = botLogger()) {
			// As a value, not as the format string: replies and names may hold braces.
			logger->log(static_cast<spdlog::level::level_enum>(level), "{}", msg);
			return;
		}

		if (level >= Level::error) {
			g_logger().error(msg);
		} else if (level == Level::warn) {
			g_logger().warn(msg);
		} else {
			g_logger().info(msg);
		}
	}

	bool setLevel(const std::string &name) {
		const auto lowered = asLowerCaseString(name);
		const auto wanted = lowered == "warn" ? std::string("warning") : lowered;
		const auto it = std::ranges::find(LEVELS, std::string_view(wanted), &LevelName::name);
		if (it == LEVELS.end()) {
			return false;
		}
		s_level.store(static_cast<int>(it->level), std::memory_order_relaxed);
		return true;
	}

	std::string getLevel() {
		const auto level = static_cast<Level>(s_level.load(std::memory_order_relaxed));
		const auto it = std::ranges::find(LEVELS, level, &LevelName::level);
		return std::string(it != LEVELS.end() ? it->name : "info");
	}

	void setBotsLoaded(bool loaded) {
		s_botsLoaded.store(loaded, std::memory_order_relaxed);
	}

	bool botsLoaded() {
		return s_botsLoaded.load(std::memory_order_relaxed);
	}
}
