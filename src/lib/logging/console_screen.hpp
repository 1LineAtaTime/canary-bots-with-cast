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

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// FORK(bot): what the server's console shows and how a command is typed. No system calls and nothing of the
// server in here, so the unit tests cover it; console_terminal.cpp connects it to the terminal.
namespace console {
	enum class Color {
		Normal,
		Dim,
		Green,
		Yellow,
		Red,
		Magenta,
	};

	struct Key {
		enum class Code {
			Character,
			Enter,
			Backspace,
			Delete,
			Left,
			Right,
			Up,
			Down,
			Home,
			End,
			PageUp,
			PageDown,
			Escape,
		};
		Code code = Code::Character;
		char32_t character = 0;

		bool operator==(const Key &) const = default;
	};

	inline void appendUtf8(std::string &out, char32_t c) {
		if (c < 0x80) {
			out += static_cast<char>(c);
		} else if (c < 0x800) {
			out += static_cast<char>(0xC0 | (c >> 6));
			out += static_cast<char>(0x80 | (c & 0x3F));
		} else if (c < 0x10000) {
			out += static_cast<char>(0xE0 | (c >> 12));
			out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
			out += static_cast<char>(0x80 | (c & 0x3F));
		} else {
			out += static_cast<char>(0xF0 | (c >> 18));
			out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
			out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
			out += static_cast<char>(0x80 | (c & 0x3F));
		}
	}

	// The character that starts at `position`, which moves behind it. What is not UTF-8 is read as Latin-1:
	// names and texts of players are.
	inline char32_t nextCharacter(std::string_view text, size_t &position) {
		const auto byte = [&](size_t offset) { return static_cast<uint8_t>(text[position + offset]); };
		const uint8_t first = byte(0);
		size_t length = 1;
		char32_t value = first;
		if (first >= 0xC2 && first <= 0xDF) {
			length = 2;
			value = first & 0x1F;
		} else if (first >= 0xE0 && first <= 0xEF) {
			length = 3;
			value = first & 0x0F;
		} else if (first >= 0xF0 && first <= 0xF4) {
			length = 4;
			value = first & 0x07;
		}
		if (length > 1) {
			bool valid = position + length <= text.size();
			for (size_t i = 1; valid && i < length; ++i) {
				valid = (byte(i) & 0xC0) == 0x80;
				value = (value << 6) | (byte(i) & 0x3F);
			}
			if (!valid || (length == 3 && (value < 0x800 || (value >= 0xD800 && value <= 0xDFFF))) || (length == 4 && (value < 0x10000 || value > 0x10FFFF))) {
				length = 1;
				value = first;
			}
		}
		position += length;
		return value;
	}

	// Valid UTF-8 without control characters: a line can hold what a player wrote, and an escape sequence in
	// it would steer the terminal.
	inline std::string clean(std::string_view text) {
		std::string out;
		out.reserve(text.size());
		for (size_t position = 0; position < text.size();) {
			const char32_t c = nextCharacter(text, position);
			if (c == '\t') {
				out += "    ";
			} else if (c < 0x20 || (c >= 0x7F && c < 0xA0)) {
				out += '?';
			} else {
				appendUtf8(out, c);
			}
		}
		return out;
	}

	// The command that is being typed, with the earlier ones on the up and down keys.
	class LineEditor {
	public:
		static constexpr size_t MAX_LENGTH = 1000;
		static constexpr size_t MAX_HISTORY = 50;

		// The finished line, on Enter.
		std::optional<std::u32string> press(const Key &key) {
			switch (key.code) {
				case Key::Code::Character:
					if (m_text.size() < MAX_LENGTH && key.character >= 0x20 && !(key.character >= 0x7F && key.character < 0xA0)) {
						m_text.insert(m_text.begin() + static_cast<std::ptrdiff_t>(m_cursor), key.character);
						++m_cursor;
					}
					break;
				case Key::Code::Enter: {
					auto line = std::move(m_text);
					set({});
					if (line.empty()) {
						break;
					}
					// compare(), not !=: the test library has its own != and || for strings, and they evaluate both sides.
					if (m_history.empty() || m_history.back().compare(line) != 0) {
						m_history.emplace_back(line);
						if (m_history.size() > MAX_HISTORY) {
							m_history.pop_front();
						}
					}
					m_historyIndex = m_history.size();
					return line;
				}
				case Key::Code::Backspace:
					if (m_cursor > 0) {
						m_text.erase(--m_cursor, 1);
					}
					break;
				case Key::Code::Delete:
					if (m_cursor < m_text.size()) {
						m_text.erase(m_cursor, 1);
					}
					break;
				case Key::Code::Left:
					m_cursor -= m_cursor > 0 ? 1 : 0;
					break;
				case Key::Code::Right:
					m_cursor += m_cursor < m_text.size() ? 1 : 0;
					break;
				case Key::Code::Home:
					m_cursor = 0;
					break;
				case Key::Code::End:
					m_cursor = m_text.size();
					break;
				case Key::Code::Escape:
					set({});
					m_historyIndex = m_history.size();
					break;
				case Key::Code::Up:
					if (m_historyIndex > 0) {
						if (m_historyIndex == m_history.size()) {
							m_draft = m_text;
						}
						set(m_history[--m_historyIndex]);
					}
					break;
				case Key::Code::Down:
					if (m_historyIndex < m_history.size()) {
						++m_historyIndex;
						set(m_historyIndex == m_history.size() ? m_draft : m_history[m_historyIndex]);
					}
					break;
				case Key::Code::PageUp:
				case Key::Code::PageDown:
					break;
			}
			return std::nullopt;
		}

		const std::u32string &text() const {
			return m_text;
		}

		struct View {
			std::u32string text;
			size_t cursor = 0;
		};

		// The part around the cursor that fits into `width` columns, so that the line never wraps.
		View view(size_t width) const {
			if (width == 0) {
				return {};
			}
			const size_t start = m_cursor < width ? 0 : m_cursor - width + 1;
			return { m_text.substr(start, width), m_cursor - start };
		}

	private:
		void set(std::u32string text) {
			m_text = std::move(text);
			m_cursor = m_text.size();
		}

		std::u32string m_text;
		std::u32string m_draft; // what was typed before the up key
		size_t m_cursor = 0;
		std::deque<std::u32string> m_history;
		size_t m_historyIndex = 0;
	};

	struct Line {
		std::string text;
		Color color = Color::Normal;
		bool answer = false; // of a command: shown even while the log waits
	};

	// Lines that are not on the screen yet. The oldest are given up when nobody looks for too long; the log
	// file or the journal has them.
	class LineQueue {
	public:
		explicit LineQueue(size_t limit) :
			m_limit(limit) { }

		void push(std::string_view text, Color color, bool answer) {
			while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
				text.remove_suffix(1);
			}
			for (size_t start = 0; start <= text.size();) {
				const size_t end = std::min(text.find('\n', start), text.size());
				m_lines.push_back({ clean(withoutReturn(text.substr(start, end - start))), color, answer });
				start = end + 1;
			}
			while (m_lines.size() > m_limit) {
				m_lines.pop_front();
				++m_lost;
			}
		}

		// Up to `limit` lines in their order; only the answers when `onlyAnswers`.
		std::vector<Line> take(size_t limit, bool onlyAnswers) {
			std::vector<Line> lines;
			if (m_lost > 0 && !onlyAnswers) {
				lines.push_back({ "--- " + std::to_string(m_lost) + " lines were not shown here ---", Color::Dim, false });
				m_lost = 0;
			}
			for (auto it = m_lines.begin(); it != m_lines.end() && lines.size() < limit;) {
				if (onlyAnswers && !it->answer) {
					++it;
					continue;
				}
				lines.emplace_back(std::move(*it));
				it = m_lines.erase(it);
			}
			return lines;
		}

		size_t size() const {
			return m_lines.size();
		}

		bool hasAnswers() const {
			return std::ranges::any_of(m_lines, &Line::answer);
		}

	private:
		static std::string_view withoutReturn(std::string_view line) {
			if (!line.empty() && line.back() == '\r') {
				line.remove_suffix(1);
			}
			return line;
		}

		size_t m_limit;
		size_t m_lost = 0;
		std::deque<Line> m_lines;
	};

	inline constexpr std::string_view PROMPT = "> ";

	inline std::string_view escapeOf(Color color) {
		switch (color) {
			case Color::Dim:
				return "\x1b[90m";
			case Color::Green:
				return "\x1b[92m";
			case Color::Yellow:
				return "\x1b[93m";
			case Color::Red:
				return "\x1b[91m";
			case Color::Magenta:
				return "\x1b[95m";
			case Color::Normal:
				break;
		}
		return "";
	}

	// The input line goes away, the new lines are written in its place and it is written again below them.
	// `editor` is null when nothing can be typed.
	inline std::string render(const std::vector<Line> &lines, const LineEditor* editor, size_t columns) {
		std::string out = "\r\x1b[K";
		for (const auto &line : lines) {
			const auto color = escapeOf(line.color);
			out += color;
			out += line.text;
			out += color.empty() ? "\r\n" : "\x1b[0m\r\n";
		}
		if (editor) {
			// One column stays free: a terminal wraps when the last one is written.
			const size_t width = columns > PROMPT.size() + 1 ? columns - PROMPT.size() - 1 : 0;
			const auto view = editor->view(width);
			out += PROMPT;
			for (const char32_t c : view.text) {
				appendUtf8(out, c);
			}
			if (const size_t behind = view.text.size() - std::min(view.cursor, view.text.size()); behind > 0) {
				out += "\x1b[" + std::to_string(behind) + "D";
			}
		}
		return out;
	}

	// Turns what a Unix terminal sends into keys.
	class KeyDecoder {
	public:
		std::vector<Key> decode(std::string_view bytes) {
			m_rest.append(bytes);
			std::vector<Key> keys;
			size_t position = 0;
			while (position < m_rest.size()) {
				const auto first = static_cast<uint8_t>(m_rest[position]);
				if (first == 0x1B) {
					const size_t length = escape(std::string_view(m_rest).substr(position), keys);
					if (length == 0) {
						break; // the rest of the sequence comes with the next read
					}
					position += length;
				} else if (first == '\r' || first == '\n') {
					keys.push_back({ Key::Code::Enter });
					++position;
				} else if (first == 0x7F || first == 0x08) {
					keys.push_back({ Key::Code::Backspace });
					++position;
				} else if (first < 0x20) {
					++position;
				} else {
					const size_t length = first >= 0xF0 ? 4 : first >= 0xE0 ? 3 : first >= 0xC2 ? 2 : 1;
					if (position + length > m_rest.size() && m_rest.size() - position < 4) {
						break; // the rest of the character comes with the next read
					}
					keys.push_back({ Key::Code::Character, nextCharacter(m_rest, position) });
				}
			}
			m_rest.erase(0, position);
			return keys;
		}

	private:
		// How many bytes the sequence has, 0 = its end is missing. A lone escape is the key itself.
		static size_t escape(std::string_view text, std::vector<Key> &keys) {
			if (text.size() < 2 || (text[1] != '[' && text[1] != 'O')) {
				keys.push_back({ Key::Code::Escape });
				return 1;
			}
			size_t end = 2;
			while (end < text.size() && !(text[end] >= '@' && text[end] <= '~')) {
				++end;
			}
			if (end == text.size()) {
				return end < 16 ? 0 : end;
			}
			switch (text[end]) {
				case 'A':
					keys.push_back({ Key::Code::Up });
					break;
				case 'B':
					keys.push_back({ Key::Code::Down });
					break;
				case 'C':
					keys.push_back({ Key::Code::Right });
					break;
				case 'D':
					keys.push_back({ Key::Code::Left });
					break;
				case 'H':
					keys.push_back({ Key::Code::Home });
					break;
				case 'F':
					keys.push_back({ Key::Code::End });
					break;
				case '~':
					switch (text[2]) {
						case '1':
						case '7':
							keys.push_back({ Key::Code::Home });
							break;
						case '3':
							keys.push_back({ Key::Code::Delete });
							break;
						case '4':
						case '8':
							keys.push_back({ Key::Code::End });
							break;
						default:
							break;
					}
					break;
				default:
					break;
			}
			return end + 1;
		}

		std::string m_rest;
	};
}
