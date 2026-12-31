/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// How sharp bots are, in percent. At 100 they use every turn. At 80 every bot lets one turn in five pass, as a
// player does who is a little slow. No game headers.
//
// A turn starts when a bot wants to do something and could: one roll decides, and the answer stands until the turn is over.
// So neither the tick rate nor a second place that asks changes the share. There is no limit on lost turns in a row.

#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace botefficiency {
	inline constexpr int32_t FULL = 100;
	inline constexpr int32_t LEAST = 10; // events and raids: below that nothing would ever get done
	inline constexpr int32_t FIGHT_LEAST = 50; // hunts and PvP: a bot that waits longer loses its target

	inline constexpr int32_t clamp(int64_t pct, int32_t least = LEAST) {
		return static_cast<int32_t>(std::clamp<int64_t>(pct, least, FULL));
	}

	enum class Kind : uint8_t {
		ATTACK, // spells and attack runes
		HEAL, // itself and others: they share the server's cooldown
		POTION,
		SHIELD, // utamo vita
		TAUNT,
		COUNT
	};
	inline constexpr size_t KINDS = static_cast<size_t>(Kind::COUNT);
	inline constexpr std::array<int64_t, KINDS> TURN_MS { 2000, 1000, 1000, 1000, 2000 };

	/** The running turns of one bot. */
	struct Turns {
		std::array<int64_t, KINDS> until {};
		std::array<bool, KINDS> lost {};
	};

	/** Asked when the action could go out now. `roll` gives 1..100 and is not asked at 100 %. `fresh`: this call rolled. */
	template <class Roll>
	bool mayAct(Turns &t, Kind kind, int32_t pct, int64_t now, Roll &&roll, bool &fresh) {
		const auto k = static_cast<size_t>(kind);
		fresh = false;
		if (now < t.until[k]) {
			return !t.lost[k];
		}
		if (pct >= FULL) {
			return true;
		}
		fresh = true;
		t.until[k] = now + TURN_MS[k];
		t.lost[k] = roll() > pct;
		return !t.lost[k];
	}

	/** Only looks: a turn of this kind is running, and the bot lets it pass. */
	inline bool turnLost(const Turns &t, Kind kind, int64_t now) {
		const auto k = static_cast<size_t>(kind);
		return t.lost[k] && now < t.until[k];
	}

	/** "cake=80, halloween=100" -> { cake: 80, halloween: 100 }. What cannot be read goes to `bad`. */
	inline std::map<std::string, int32_t> parse(const std::string &text, std::vector<std::string> &bad) {
		std::map<std::string, int32_t> out;
		size_t at = 0;
		while (at <= text.size()) {
			const size_t end = std::min(text.find(',', at), text.size());
			std::string entry;
			for (const char c : text.substr(at, end - at)) {
				if (!std::isspace(static_cast<unsigned char>(c))) {
					entry += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				}
			}
			at = end + 1;
			if (entry.empty()) {
				continue;
			}
			const size_t eq = entry.find('=');
			const std::string number = eq == std::string::npos ? "" : entry.substr(eq + 1);
			if (eq == 0 || number.empty() || number.size() > 6 || number.find_first_not_of("0123456789") != std::string::npos) {
				bad.push_back(entry);
				continue;
			}
			out[entry.substr(0, eq)] = clamp(std::strtol(number.c_str(), nullptr, 10));
		}
		return out;
	}

	/** The number of one event: its own entry, else `all=`, else 100. */
	inline int32_t of(const std::map<std::string, int32_t> &list, const std::string &event) {
		auto it = list.find(event);
		if (it == list.end()) {
			it = list.find("all");
		}
		return it == list.end() ? FULL : it->second;
	}
}
