/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#include <spdlog/spdlog.h>
#include <spdlog/async.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include "lib/di/container.hpp"
#include "lib/logging/console_terminal.hpp"
#ifdef FEATURE_GUI
	#include "gui/log_sink.hpp"
#endif

namespace {
	// FORK(bot): the standard output, and the server's terminal once it is open. One instance for all loggers.
	class ServerSink final : public spdlog::sinks::base_sink<std::mutex> {
	protected:
		void sink_it_(const spdlog::details::log_msg &msg) override {
			auto &terminal = ConsoleTerminal::getInstance();
			if (terminal.isOpen()) {
				const bool answer = msg.logger_name == spdlog::string_view_t(LogWithSpdLog::CONSOLE_LOGGER);
				spdlog::memory_buf_t text;
				formatter_->format(msg, text);
				terminal.show({ text.data(), text.size() }, answer ? console::Color::Green : colorOf(msg.level), answer);
				if (terminal.isStandardOutput()) {
					return;
				}
			}
			m_stdout.log(msg);
		}

		void flush_() override {
			m_stdout.flush();
		}

		void set_formatter_(std::unique_ptr<spdlog::formatter> formatter) override {
			m_stdout.set_formatter(formatter->clone());
			formatter_ = std::move(formatter);
		}

	private:
		static console::Color colorOf(spdlog::level::level_enum level) {
			switch (level) {
				case spdlog::level::trace:
				case spdlog::level::debug:
					return console::Color::Dim;
				case spdlog::level::warn:
					return console::Color::Yellow;
				case spdlog::level::err:
					return console::Color::Red;
				case spdlog::level::critical:
					return console::Color::Magenta;
				default:
					return console::Color::Normal;
			}
		}

		spdlog::sinks::stdout_color_sink_mt m_stdout;
	};
}

LogWithSpdLog::LogWithSpdLog() {
	// Registered before the log thread exists, so it runs after that thread has written its last lines.
	std::atexit([] { ConsoleTerminal::getInstance().close(std::chrono::seconds(1)); });
	// Set by whoever starts the server this way: the standard output goes to a log file and this window shows it too.
	if (const char* show = std::getenv("SERVER_LOG_WINDOW"); show && std::string_view(show) == "1") {
		ConsoleTerminal::getInstance().open();
	}

	// Async thread pool: 8192 queue slots, 1 background writer thread
	spdlog::init_thread_pool(8192, 1);

	auto async_logger = std::make_shared<spdlog::async_logger>(
		"async_default",
		std::make_shared<ServerSink>(),
		spdlog::thread_pool(),
		spdlog::async_overflow_policy::overrun_oldest
	);
	spdlog::set_default_logger(async_logger);

#ifdef FEATURE_GUI
	gui::installLogSink();
#endif
	setLevel("info");
	applyPattern();
}

void LogWithSpdLog::applyPattern() {
	spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] %v ");
	spdlog::flush_on(spdlog::level::warn);
	spdlog::flush_every(std::chrono::seconds(3));

#ifdef DEBUG_LOG
	spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [thread %t] [%^%l%$] %v ");
#endif
}

Logger &LogWithSpdLog::getInstance() {
	return inject<Logger>();
}

spdlog::logger* LogWithSpdLog::makeUnfilteredLogger(const std::string &name) {
	// Also starts the log thread. The unit tests have another logger and no log thread.
	if (!dynamic_cast<LogWithSpdLog*>(&getInstance())) {
		return nullptr;
	}
	// Not registered: spdlog::set_level() changes every registered logger.
	const auto &sinks = spdlog::default_logger()->sinks();
	const auto* logger = new std::shared_ptr<spdlog::async_logger>(std::make_shared<spdlog::async_logger>(
		name, sinks.begin(), sinks.end(), spdlog::thread_pool(), spdlog::async_overflow_policy::overrun_oldest
	));
	(*logger)->set_level(spdlog::level::trace);
	(*logger)->flush_on(spdlog::level::warn);
	return logger->get();
}

void LogWithSpdLog::setLevel(const std::string &name) const {
	debug("Setting log level to: {}.", name);
	const auto level = spdlog::level::from_str(name);
	spdlog::set_level(level);
}

std::string LogWithSpdLog::getLevel() const {
	const auto level = spdlog::level::to_string_view(spdlog::get_level());
	return std::string { level.begin(), level.end() };
}

void LogWithSpdLog::info(const std::string &msg) const {
	SPDLOG_INFO("{}", msg);
}

void LogWithSpdLog::warn(const std::string &msg) const {
	SPDLOG_WARN("{}", msg);
}

void LogWithSpdLog::error(const std::string &msg) const {
	SPDLOG_ERROR("{}", msg);
}

void LogWithSpdLog::critical(const std::string &msg) const {
	SPDLOG_CRITICAL("{}", msg);
}

#if defined(DEBUG_LOG)
void LogWithSpdLog::debug(const std::string &msg) const {
	SPDLOG_DEBUG("{}", msg);
}

void LogWithSpdLog::trace(const std::string &msg) const {
	SPDLOG_TRACE("{}", msg);
}
#endif
