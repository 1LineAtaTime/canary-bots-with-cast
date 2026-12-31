/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */
#pragma once

#include "lib/logging/logger.hpp"

namespace spdlog {
	class logger;
}

class LogWithSpdLog final : public Logger {
public:
	LogWithSpdLog();
	~LogWithSpdLog() override = default;

	static Logger &getInstance();

	/** Gives every sink of the default logger the format of the server log. */
	static void applyPattern();

	// FORK(bot): the logger of the answers in the server's console, see server/server_console.cpp.
	static constexpr const char* CONSOLE_LOGGER = "console";

	// FORK(bot): another logger on the same console and log thread that logLevel does not filter.
	// Never freed, so a line written while the server exits cannot touch a destroyed logger.
	// nullptr when the tests put their own logger in place.
	static spdlog::logger* makeUnfilteredLogger(const std::string &name);

	void setLevel(const std::string &name) const override;
	std::string getLevel() const override;

	void info(const std::string &msg) const override;
	void warn(const std::string &msg) const override;
	void error(const std::string &msg) const override;
	void critical(const std::string &msg) const override;

#if defined(DEBUG_LOG)
	void debug(const std::string &msg) const override;
	void trace(const std::string &msg) const override;

	template <typename... Args>
	void debug(const fmt::format_string<Args...> &fmt, Args &&... args) const {
		debug(fmt::format(fmt, std::forward<Args>(args)...));
	}

	template <typename... Args>
	void trace(const fmt::format_string<Args...> &fmt, Args &&... args) const {
		trace(fmt::format(fmt, std::forward<Args>(args)...));
	}
#else
	void debug(const std::string &) const override { }
	void trace(const std::string &) const override { }

	template <typename... Args>
	void debug(const fmt::format_string<Args...> &, Args &&...) const { }

	template <typename... Args>
	void trace(const fmt::format_string<Args...> &, Args &&...) const { }
#endif
};

constexpr auto g_logger = LogWithSpdLog::getInstance;
