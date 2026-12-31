/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (c) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */
#pragma once

#include "lib/logging/console_screen.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>

// FORK(bot): the terminal the server runs in. A thread of its own writes the log and keeps the command that is
// being typed on the last line. Nobody else ever waits for the terminal: selecting text in a Windows console
// blocks whoever writes to it.
//
// The log waits while somebody has scrolled up (Windows; other terminals keep the position themselves) and for
// a few seconds after a command, so that its answer can be read.
class ConsoleTerminal {
public:
	// Lines that can wait. A Windows console keeps 9001.
	static constexpr size_t MAX_WAITING_LINES = 9000;
	static constexpr std::chrono::seconds ANSWER_TIME { 5 };

	// Never destroyed: the log thread and the terminal's own thread use it until the process is gone.
	static ConsoleTerminal &getInstance();

	ConsoleTerminal(const ConsoleTerminal &) = delete;
	ConsoleTerminal &operator=(const ConsoleTerminal &) = delete;

	// Takes over the terminal the standard input comes from. False when there is none, or none that can do it.
	bool open();
	bool isOpen() const {
		return m_open.load(std::memory_order_acquire);
	}
	// False when the standard output goes somewhere else, such as a log file, which then still gets everything.
	bool isStandardOutput() const {
		return m_isStandardOutput;
	}

	// Any thread. Never waits for the terminal.
	void show(std::string_view text, console::Color color, bool answer = false);
	// What Lua's print() writes: here, to the standard output, or both.
	void print(std::string_view text);

	// From now on commands can be typed. `onCommand` runs on the terminal's thread.
	void readCommands(std::function<void(const std::u32string &)> onCommand);

	// Writes what is left and gives the terminal back. Waits at most `limit`.
	void close(std::chrono::milliseconds limit);

private:
	struct System;

	ConsoleTerminal();
	~ConsoleTerminal() = delete;

	void run();
	void handle(const console::Key &key);
	// True when more lines can be written at once.
	bool write();

	System* m_system = nullptr;
	std::atomic<bool> m_open { false };
	bool m_isStandardOutput = false;

	std::mutex m_mutex; // of the next five
	console::LineQueue m_lines { MAX_WAITING_LINES };
	std::function<void(const std::u32string &)> m_onCommand;
	bool m_closing = false;
	bool m_done = false;
	std::condition_variable m_doneSignal;

	// The terminal's thread only.
	console::LineEditor m_editor;
	bool m_reading = false;
	bool m_redraw = false;
	bool m_holding = false;
	std::chrono::steady_clock::time_point m_answerUntil;
};
