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
#pragma once

// The playerbots' own log level (config.lua: playerbotsLogLevel).
//
// The core compiles debug() out of release builds, and its one level covers the whole server. The bots write
// thousands of lines a minute, so they get a level of their own that works in every build and can change while
// the server runs. The lines go to the same console through the same log thread as the core's.
//
//   botlog::debug  one bot or one tick: what a bot does, counters, timing
//   botlog::info   the whole bot system, a few lines per start: loaded, restored, saved, reloaded
//   botlog::warn   something the server owner can fix: a missing file, a bad config value
//   botlog::slow   a measured delay: debug, or a warning once it is long enough for a player to notice
//
// Nothing is formatted when the level is off. No state lives in this header: libbot_engine.so includes it too and
// must use the executable's level.
namespace botlog {
	enum class Level : int {
		trace = 0,
		debug = 1,
		info = 2,
		warn = 3,
		error = 4,
		off = 6,
	};

	// A delay this long is noticeable in the game.
	inline constexpr int64_t kSlowWarnMs = 250;

	bool enabled(Level level);
	void write(Level level, const std::string &msg);

	// trace, debug, info, warning, error, off. Returns false and keeps the level when the name is unknown.
	bool setLevel(const std::string &name);
	std::string getLevel();

	// The server is busy while the bots load; slow() warns only after this was called.
	void setBotsLoaded(bool loaded);
	bool botsLoaded();

	template <typename... Args>
	void log(Level level, fmt::format_string<Args...> format, Args &&... args) {
		if (enabled(level)) {
			write(level, fmt::format(format, std::forward<Args>(args)...));
		}
	}

	template <typename... Args>
	void debug(fmt::format_string<Args...> format, Args &&... args) {
		log(Level::debug, format, std::forward<Args>(args)...);
	}

	template <typename... Args>
	void info(fmt::format_string<Args...> format, Args &&... args) {
		log(Level::info, format, std::forward<Args>(args)...);
	}

	template <typename... Args>
	void warn(fmt::format_string<Args...> format, Args &&... args) {
		log(Level::warn, format, std::forward<Args>(args)...);
	}

	template <typename... Args>
	void error(fmt::format_string<Args...> format, Args &&... args) {
		log(Level::error, format, std::forward<Args>(args)...);
	}

	template <typename... Args>
	void slow(int64_t durationMs, fmt::format_string<Args...> format, Args &&... args) {
		log(durationMs >= kSlowWarnMs && botsLoaded() ? Level::warn : Level::debug, format, std::forward<Args>(args)...);
	}
}
