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

#include "lib/logging/console_terminal.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <thread>

#ifdef _WIN32
	#ifndef NOMINMAX
		#define NOMINMAX
	#endif
	#include <windows.h>
#else
	#include <cerrno>
	#include <fcntl.h>
	#include <poll.h>
	#include <sys/ioctl.h>
	#include <termios.h>
	#include <unistd.h>
#endif

namespace {
	constexpr size_t LINES_AT_ONCE = 100;
	constexpr int HOLD_CHECK_MS = 100;
}

#ifdef _WIN32

struct ConsoleTerminal::System {
	HANDLE in = INVALID_HANDLE_VALUE;
	HANDLE out = INVALID_HANDLE_VALUE;
	HANDLE wake = nullptr;
	DWORD inMode = 0;
	DWORD outMode = 0;
	bool raw = false;
	bool titleChanged = false;
	std::wstring title;

	bool open(bool &isStandardOutput) {
		in = GetStdHandle(STD_INPUT_HANDLE);
		if (!GetConsoleMode(in, &inMode)) {
			return false;
		}
		DWORD mode = 0;
		isStandardOutput = GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode) != 0;
		out = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (out == INVALID_HANDLE_VALUE) {
			return false;
		}
		if (!GetConsoleMode(out, &outMode) || !SetConsoleMode(out, outMode | ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) {
			CloseHandle(out); // before Windows 10
			return false;
		}
		wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);

		// A classic window with little to scroll back. Windows Terminal has no more rows than it shows here.
		CONSOLE_SCREEN_BUFFER_INFO info {};
		if (GetConsoleScreenBufferInfo(out, &info) && info.dwSize.Y > info.srWindow.Bottom - info.srWindow.Top + 1 && info.dwSize.Y < 9001) {
			SetConsoleScreenBufferSize(out, { info.dwSize.X, 9001 });
		}
		return true;
	}

	void signal() const {
		SetEvent(wake);
	}

	void wait(bool reading, int milliseconds) const {
		const std::array<HANDLE, 2> handles { wake, in };
		WaitForMultipleObjects(reading ? 2 : 1, handles.data(), FALSE, milliseconds < 0 ? INFINITE : static_cast<DWORD>(milliseconds));
	}

	// Keys one by one. Ctrl+C stays a signal; selecting and pasting with the mouse stay as they are.
	void startReading() {
		constexpr DWORD LINE_MODE = ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_MOUSE_INPUT | ENABLE_WINDOW_INPUT | ENABLE_VIRTUAL_TERMINAL_INPUT;
		SetConsoleMode(in, (inMode & ~LINE_MODE) | ENABLE_PROCESSED_INPUT);
		raw = true;
	}

	bool canType() const {
		return true;
	}

	std::vector<console::Key> readKeys() const {
		using Code = console::Key::Code;
		std::vector<console::Key> keys;
		DWORD waiting = 0;
		if (!GetNumberOfConsoleInputEvents(in, &waiting) || waiting == 0) {
			return keys;
		}
		std::array<INPUT_RECORD, 128> records {};
		DWORD count = 0;
		if (!ReadConsoleInputW(in, records.data(), static_cast<DWORD>(records.size()), &count)) {
			return keys;
		}
		for (DWORD i = 0; i < count; ++i) {
			if (records[i].EventType != KEY_EVENT) {
				continue;
			}
			const auto &event = records[i].Event.KeyEvent;
			const wchar_t character = event.uChar.UnicodeChar;
			// A character entered as Alt+number comes when Alt is released.
			if (!event.bKeyDown && !(event.wVirtualKeyCode == VK_MENU && character != 0)) {
				continue;
			}
			console::Key key;
			switch (event.wVirtualKeyCode) {
				case VK_RETURN:
					key.code = Code::Enter;
					break;
				case VK_BACK:
					key.code = Code::Backspace;
					break;
				case VK_DELETE:
					key.code = Code::Delete;
					break;
				case VK_LEFT:
					key.code = Code::Left;
					break;
				case VK_RIGHT:
					key.code = Code::Right;
					break;
				case VK_UP:
					key.code = Code::Up;
					break;
				case VK_DOWN:
					key.code = Code::Down;
					break;
				case VK_HOME:
					key.code = Code::Home;
					break;
				case VK_END:
					key.code = Code::End;
					break;
				case VK_PRIOR:
					key.code = Code::PageUp;
					break;
				case VK_NEXT:
					key.code = Code::PageDown;
					break;
				case VK_ESCAPE:
					key.code = Code::Escape;
					break;
				default:
					if (character == L'\r' || character == L'\n') {
						key.code = Code::Enter; // pasted
					} else if (character < 0x20 || (character >= 0xD800 && character <= 0xDFFF)) {
						continue; // Shift, Ctrl, Alt, F keys
					} else {
						key.character = character;
					}
					break;
			}
			for (WORD repeat = 0; repeat < std::max<WORD>(event.wRepeatCount, 1); ++repeat) {
				keys.push_back(key);
			}
		}
		return keys;
	}

	size_t columns() const {
		CONSOLE_SCREEN_BUFFER_INFO info {};
		return GetConsoleScreenBufferInfo(out, &info) ? static_cast<size_t>(std::max<SHORT>(info.dwSize.X, 1)) : 80;
	}

	// The last line is below what the window shows.
	bool isScrolledUp() const {
		CONSOLE_SCREEN_BUFFER_INFO info {};
		return GetConsoleScreenBufferInfo(out, &info) && info.dwCursorPosition.Y > info.srWindow.Bottom;
	}

	// By pages, up is negative; 0 goes to the last line.
	void scroll(int pages) const {
		CONSOLE_SCREEN_BUFFER_INFO info {};
		if (!GetConsoleScreenBufferInfo(out, &info)) {
			return;
		}
		const int height = info.srWindow.Bottom - info.srWindow.Top;
		const int last = std::max<int>(info.dwCursorPosition.Y - height, 0);
		const int top = pages == 0 ? last : std::clamp(info.srWindow.Top + pages * height, 0, last);
		if (top == info.srWindow.Top || (pages == 0 && info.srWindow.Bottom >= info.dwCursorPosition.Y && info.srWindow.Top <= info.dwCursorPosition.Y)) {
			return;
		}
		auto window = info.srWindow;
		window.Top = static_cast<SHORT>(top);
		window.Bottom = static_cast<SHORT>(top + height);
		SetConsoleWindowInfo(out, TRUE, &window);
	}

	void showWaiting(size_t lines) {
		if (lines > 0) {
			if (!titleChanged) {
				std::array<wchar_t, 512> text {};
				title.assign(text.data(), GetConsoleTitleW(text.data(), static_cast<DWORD>(text.size())));
				titleChanged = true;
			}
			SetConsoleTitleW((title + L" - the log waits: " + std::to_wstring(lines) + L" new lines below").c_str());
		} else if (titleChanged) {
			SetConsoleTitleW(title.c_str());
			titleChanged = false;
		}
	}

	void write(const std::string &text) const {
		std::wstring wide(text.size(), L'\0');
		wide.resize(static_cast<size_t>(std::max(MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), static_cast<int>(wide.size())), 0)));
		for (size_t position = 0; position < wide.size();) {
			DWORD written = 0;
			if (!WriteConsoleW(out, wide.data() + position, static_cast<DWORD>(wide.size() - position), &written, nullptr) || written == 0) {
				return;
			}
			position += written;
		}
	}

	void restore() {
		showWaiting(0);
		if (raw) {
			SetConsoleMode(in, inMode);
		}
		SetConsoleMode(out, outMode);
	}
};

#else

struct ConsoleTerminal::System {
	std::array<int, 2> wake { -1, -1 };
	termios mode {};
	bool raw = false;
	console::KeyDecoder decoder;

	bool open(bool &isStandardOutput) {
		const char* type = std::getenv("TERM");
		if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO) || !type || std::string_view(type) == "dumb" || tcgetattr(STDIN_FILENO, &mode) != 0 || pipe(wake.data()) != 0) {
			return false;
		}
		for (const int end : wake) {
			fcntl(end, F_SETFL, fcntl(end, F_GETFL) | O_NONBLOCK);
			fcntl(end, F_SETFD, FD_CLOEXEC);
		}
		isStandardOutput = true;
		return true;
	}

	void signal() const {
		[[maybe_unused]] const auto ignored = ::write(wake[1], "", 1);
	}

	void wait(bool reading, int milliseconds) {
		// Not in the foreground: look again now and then. Only Windows needs the end of a hold sooner.
		const bool typing = reading && canType();
		if (reading && !typing) {
			milliseconds = milliseconds < 0 ? 500 : std::min(milliseconds, 500);
		}
		std::array<pollfd, 2> waiting { pollfd { wake[0], POLLIN, 0 }, pollfd { STDIN_FILENO, POLLIN, 0 } };
		poll(waiting.data(), typing ? 2 : 1, milliseconds);
		std::array<char, 64> bytes {};
		while (read(wake[0], bytes.data(), bytes.size()) > 0) { }
	}

	void startReading() {
		raw = true;
	}

	// Started with "&", reading or changing the mode would stop the whole server until it is back in front.
	bool canType() const {
		return tcgetpgrp(STDIN_FILENO) == getpgrp();
	}

	std::vector<console::Key> readKeys() {
		if (!canType()) {
			return {};
		}
		// Every time: the shell puts its own mode back after Ctrl+Z and "fg".
		termios now {};
		if (tcgetattr(STDIN_FILENO, &now) == 0 && (now.c_lflag & (ICANON | ECHO)) != 0) {
			now.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO);
			now.c_cc[VMIN] = 1;
			now.c_cc[VTIME] = 0;
			tcsetattr(STDIN_FILENO, TCSANOW, &now);
		}
		pollfd waiting { STDIN_FILENO, POLLIN, 0 };
		if (poll(&waiting, 1, 0) <= 0 || (waiting.revents & POLLIN) == 0) {
			return {};
		}
		std::array<char, 1024> bytes {};
		const auto count = read(STDIN_FILENO, bytes.data(), bytes.size());
		return count > 0 ? decoder.decode({ bytes.data(), static_cast<size_t>(count) }) : std::vector<console::Key> {};
	}

	size_t columns() const {
		winsize size {};
		return ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col > 0 ? size.ws_col : 80;
	}

	// These terminals keep the position by themselves and do not tell.
	bool isScrolledUp() const {
		return false;
	}
	void scroll(int) const { }
	void showWaiting(size_t) const { }

	void write(const std::string &text) const {
		for (size_t position = 0; position < text.size();) {
			const auto written = ::write(STDOUT_FILENO, text.data() + position, text.size() - position);
			if (written < 0 && errno == EINTR) {
				continue;
			}
			if (written <= 0) {
				return;
			}
			position += static_cast<size_t>(written);
		}
	}

	void restore() const {
		if (raw && canType()) {
			tcsetattr(STDIN_FILENO, TCSANOW, &mode);
		}
	}
};

#endif

ConsoleTerminal::ConsoleTerminal() = default;

ConsoleTerminal &ConsoleTerminal::getInstance() {
	static auto* terminal = new ConsoleTerminal();
	return *terminal;
}

bool ConsoleTerminal::open() {
	if (isOpen()) {
		return true;
	}
	auto* system = new System();
	if (m_system || !system->open(m_isStandardOutput)) {
		delete system;
		return false;
	}
	m_system = system;
	m_open.store(true, std::memory_order_release);
	std::thread([this] { run(); }).detach();
	return true;
}

void ConsoleTerminal::show(std::string_view text, console::Color color, bool answer) {
	bool wasEmpty = false;
	{
		std::scoped_lock lock(m_mutex);
		wasEmpty = m_lines.size() == 0;
		m_lines.push(text, color, answer);
	}
	// Else the thread is writing, or it looks every HOLD_CHECK_MS.
	if (wasEmpty) {
		m_system->signal();
	}
}

void ConsoleTerminal::print(std::string_view text) {
	const bool open = isOpen();
	if (open) {
		show(text, console::Color::Normal);
	}
	if (!open || !m_isStandardOutput) {
		std::fwrite(text.data(), 1, text.size(), stdout);
		std::fputc('\n', stdout);
		std::fflush(stdout); // into a file it would wait for the end of the program
	}
}

void ConsoleTerminal::readCommands(std::function<void(const std::u32string &)> onCommand) {
	{
		std::scoped_lock lock(m_mutex);
		m_onCommand = std::move(onCommand);
	}
	m_system->signal();
}

void ConsoleTerminal::close(std::chrono::milliseconds limit) {
	if (!isOpen()) {
		return;
	}
	std::unique_lock lock(m_mutex);
	m_closing = true;
	m_system->signal();
	m_doneSignal.wait_for(lock, limit, [this] { return m_done; });
}

void ConsoleTerminal::run() {
	while (true) {
		bool closing = false;
		{
			std::scoped_lock lock(m_mutex);
			closing = m_closing;
			if (m_onCommand && !m_reading) {
				m_system->startReading();
				m_reading = true;
				m_redraw = true;
			}
		}
		if (m_reading && !closing) {
			for (const auto &key : m_system->readKeys()) {
				handle(key);
			}
		}
		if (write()) {
			continue;
		}
		if (closing) {
			break;
		}
		m_system->wait(m_reading, m_holding ? HOLD_CHECK_MS : -1);
	}

	std::scoped_lock lock(m_mutex);
	// With the lines that came meanwhile: from here on show() finds the terminal closed.
	m_system->write(console::render(m_lines.take(MAX_WAITING_LINES, false), nullptr, 0));
	m_system->restore();
	m_open.store(false, std::memory_order_release);
	m_done = true;
	m_doneSignal.notify_all();
}

void ConsoleTerminal::handle(const console::Key &key) {
	using Code = console::Key::Code;
	if (key.code == Code::PageUp || key.code == Code::PageDown) {
		m_system->scroll(key.code == Code::PageUp ? -1 : 1);
		return;
	}

	m_system->scroll(0);
	m_redraw = true;
	const auto line = m_editor.press(key);
	if (!line) {
		// Enter or Escape on an empty line: go on with the log.
		if ((key.code == Code::Enter || key.code == Code::Escape) && m_editor.text().empty()) {
			m_answerUntil = {};
		}
		return;
	}
	m_answerUntil = std::chrono::steady_clock::now() + ANSWER_TIME;
	std::scoped_lock lock(m_mutex);
	m_onCommand(*line);
}

bool ConsoleTerminal::write() {
	const bool scrolledUp = m_system->isScrolledUp();
	std::vector<console::Line> lines;
	size_t waiting = 0;
	bool holding = false;
	{
		std::scoped_lock lock(m_mutex);
		const bool answering = std::chrono::steady_clock::now() < m_answerUntil;
		holding = !m_closing && (scrolledUp || answering);
		if (m_closing || !scrolledUp) {
			lines = m_lines.take(LINES_AT_ONCE, holding);
		}
		waiting = m_lines.size();
	}
	if (!lines.empty() || (m_redraw && !scrolledUp)) {
		m_redraw = false;
		m_system->write(console::render(lines, m_reading && m_system->canType() ? &m_editor : nullptr, m_system->columns()));
	}
	m_holding = holding && waiting > 0;
	m_system->showWaiting(m_holding ? waiting : 0);
	return !holding && waiting > 0;
}
