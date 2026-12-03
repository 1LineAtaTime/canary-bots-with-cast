/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_lfg.cpp — #451 World Chat team-finding.
//
// A real player's line in a listed public channel (World Chat by default) such as "looking for ed,
// ms", "lf ek for hunt", "need sd ms" or "lf 2 ek 300+" recruits bots into THAT player's party
// through the existing `party create <id> <voc> [min,max] near` flow (bot_command.cpp): the same
// findBotsForParty ranking (level band, vocation, awake/idle first, pinned/fishing/house/shrine/
// party-hunt bots excluded), the same off-screen proximity wake + walk-in assembly (in-view guard),
// the same human-led enrolment. `near` only adds a distance ranking inside a tier. There is no
// second recruiter here: this file parses, rate-limits, calls that command once per requested bot
// (so a partial fill is possible) and has each recruit PM the player after a typing delay.
//
// Entry: the game.cpp public-channel hook already sends every posted public line (not party/guild)
// to `trade hear <ch> #<id>;<text>` (#72). bot_trade.cpp asks lfgHear FIRST, because the router's
// buy words include "lf"/"need"/"looking for": a line with a vocation is LFG, one without
// ("lf boh", "need 100 sd") goes on to the router exactly as before. No core change.
//
// Bots never post in a channel (worldChatMode stays local): the only output is a PM per recruit.
// Rule/keyword based, no LLM. Words, limits and reply lines: data/bot_chat/lfg_talk.json.
// Runtime switch `/cavebot lfg on|off|status` (default = the file's _meta.enabled, reset at every
// engine load). Telemetry: [LFG] heard ... -> recruited|none why=..., [LFG] sent|dropped.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

namespace {

	using Phrase = std::vector<std::string>;

	struct LfgTalk {
		bool loaded = false;
		bool enabled = true;
		std::vector<uint16_t> channels { 3 };
		int32_t maxPerLine = 4;
		int32_t maxBotsPerPlayer = 4;
		int64_t playerCooldownMs = 60000;
		int32_t playerPerHour = 10;
		int64_t channelGapMs = 3000;
		int32_t maxLevelRatio = 3;
		int32_t pmDelayMinMs = 2500;
		int32_t pmDelayMaxMs = 6000;
		int32_t pmStaggerMs = 2500;
		std::vector<Phrase> trigger;
		std::vector<Phrase> triggerAfter;
		std::unordered_set<std::string> notLfg;
		std::unordered_set<std::string> levelWords;
		std::unordered_map<std::string, std::string> vocations;  // word(s) -> ek|ed|ms|rp|mk
		std::unordered_map<std::string, int32_t> numbers;
		std::unordered_map<std::string, std::vector<std::string>> lines;
	};
	LfgTalk s_lfg;
	bool s_lfgOn = true;

	struct LfgParse {
		bool lfg = false;
		std::string why;  // when !lfg: no_trigger|excluded_word|no_voc|self_offer
		std::vector<std::string> vocs;  // expanded, one entry per wanted bot (ek, ek, ed ...)
		uint32_t minLevel = 0;
		uint32_t maxLevel = 0;
	};

	struct LfgPending {
		int64_t fireAtMs = 0;
		uint32_t botGuid = 0;
		uint32_t playerId = 0;
		std::string line;
	};
	std::vector<LfgPending> s_lfgPending;

	struct LfgRate {
		int64_t lastMs = 0;
		std::deque<int64_t> hour;
	};
	std::unordered_map<uint32_t, LfgRate> s_lfgPlayerRate;  // player creature id
	std::unordered_map<uint16_t, int64_t> s_lfgChannelLast;  // channel id -> last served line

	struct LfgCounters {
		uint64_t heard = 0, recruited = 0, bots = 0, none = 0, sent = 0, dropped = 0;
	};
	LfgCounters s_lfgCnt;
	std::string s_lfgLastOutcome;
	int64_t s_lfgLastNoneLogMs = 0;

	constexpr int64_t kHourMs = 3600LL * 1000;

	std::string lfgLower(std::string s) {
		std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}

	// Lower case; apostrophes dropped (i'm -> im); every other non [a-z0-9+-] char is a separator.
	std::vector<std::string> lfgTokens(const std::string &text) {
		std::vector<std::string> out;
		std::string cur;
		for (const unsigned char raw : text) {
			const auto c = static_cast<char>(std::tolower(raw));
			if (c == '\'' || raw == 0x60) {
				continue;
			}
			if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '-') {
				cur.push_back(c);
			} else if (!cur.empty()) {
				out.push_back(std::move(cur));
				cur.clear();
			}
		}
		if (!cur.empty()) {
			out.push_back(std::move(cur));
		}
		// a lone "-" or "+" is punctuation
		std::erase_if(out, [](const std::string &t) { return t.find_first_not_of("+-") == std::string::npos; });
		return out;
	}

	bool allDigits(std::string_view s) {
		return !s.empty() && std::ranges::all_of(s, [](char c) { return c >= '0' && c <= '9'; });
	}

	int32_t toInt(std::string_view s) {
		int32_t v = 0;
		for (const char c : s) {
			if (v > 100000) {
				break;
			}
			v = v * 10 + (c - '0');
		}
		return v;
	}

	// phrase match at token i; returns its length (0 = no match)
	size_t matchPhrase(const std::vector<std::string> &tok, size_t i, const Phrase &p) {
		if (p.empty() || i + p.size() > tok.size()) {
			return 0;
		}
		for (size_t k = 0; k < p.size(); ++k) {
			if (tok[i + k] != p[k]) {
				return 0;
			}
		}
		return p.size();
	}

	// vocation at token i: (voc, tokens used); a two-word name ("elite knight") first
	std::pair<std::string, size_t> vocAt(const std::vector<std::string> &tok, size_t i) {
		if (i + 1 < tok.size()) {
			if (const auto it = s_lfg.vocations.find(tok[i] + " " + tok[i + 1]); it != s_lfg.vocations.end()) {
				return { it->second, 2 };
			}
		}
		if (const auto it = s_lfg.vocations.find(tok[i]); it != s_lfg.vocations.end()) {
			return { it->second, 1 };
		}
		return { "", 0 };
	}

	// "2", "two", "x2", "2x" -> 2 (0 = not a count)
	int32_t countToken(const std::string &t, int32_t maxCount) {
		int32_t n = 0;
		if (allDigits(t)) {
			n = toInt(t);
		} else if (t.size() >= 2 && t.front() == 'x' && allDigits(std::string_view(t).substr(1))) {
			n = toInt(std::string_view(t).substr(1));
		} else if (t.size() >= 2 && t.back() == 'x' && allDigits(std::string_view(t).substr(0, t.size() - 1))) {
			n = toInt(std::string_view(t).substr(0, t.size() - 1));
		} else if (const auto it = s_lfg.numbers.find(t); it != s_lfg.numbers.end()) {
			n = it->second;
		}
		return n >= 1 && n <= maxCount ? n : 0;
	}

	bool plausibleLevel(int32_t v) {
		return v >= 8 && v <= 3000;
	}

	LfgParse lfgParse(const std::string &text) {
		LfgParse r;
		const auto tok = lfgTokens(text);
		if (tok.empty()) {
			r.why = "no_trigger";
			return r;
		}
		for (const auto &t : tok) {
			if (s_lfg.notLfg.contains(t)) {
				r.why = "excluded_word";
				return r;
			}
		}
		// first prefix trigger (longest phrase at the earliest token), else the first postfix one
		size_t trigPos = SIZE_MAX, trigEnd = 0, postPos = SIZE_MAX;
		for (size_t i = 0; i < tok.size() && trigPos == SIZE_MAX; ++i) {
			size_t best = 0;
			for (const auto &p : s_lfg.trigger) {
				best = std::max(best, matchPhrase(tok, i, p));
			}
			if (best > 0) {
				trigPos = i;
				trigEnd = i + best;
			}
		}
		if (trigPos == SIZE_MAX) {
			for (size_t i = 0; i < tok.size() && postPos == SIZE_MAX; ++i) {
				for (const auto &p : s_lfg.triggerAfter) {
					if (matchPhrase(tok, i, p) > 0) {
						postPos = i;
						break;
					}
				}
			}
			if (postPos == SIZE_MAX) {
				r.why = "no_trigger";
				return r;
			}
		}
		const size_t from = trigPos != SIZE_MAX ? trigEnd : 0;
		const size_t to = trigPos != SIZE_MAX ? tok.size() : postPos;

		std::vector<bool> used(tok.size(), false);
		const int32_t maxCount = std::max(1, s_lfg.maxPerLine);
		for (size_t i = from; i < to;) {
			auto [voc, len] = vocAt(tok, i);
			int32_t count = 0;
			if (len == 0) {
				// "2ek" / "2xek": a count glued to a vocation
				const std::string &t = tok[i];
				size_t d = 0;
				while (d < t.size() && t[d] >= '0' && t[d] <= '9') {
					++d;
				}
				if (d > 0 && d < t.size()) {
					const size_t v0 = (t[d] == 'x' && d + 1 < t.size()) ? d + 1 : d;
					if (const auto it = s_lfg.vocations.find(t.substr(v0)); it != s_lfg.vocations.end()) {
						voc = it->second;
						len = 1;
						count = std::clamp(toInt(std::string_view(t).substr(0, d)), 1, maxCount);
					}
				}
			}
			if (len == 0) {
				++i;
				continue;
			}
			for (size_t k = 0; k < len; ++k) {
				used[i + k] = true;
			}
			if (count == 0 && i > from && !used[i - 1]) {
				if ((count = countToken(tok[i - 1], maxCount)) > 0) {
					used[i - 1] = true;
				}
			}
			if (count == 0 && i + len < to) {
				const std::string &n = tok[i + len];
				if (!allDigits(n) && (count = countToken(n, maxCount)) > 0) {  // "x2"/"2x" after, never a bare number
					used[i + len] = true;
				}
			}
			for (int32_t c = 0; c < std::max(1, count); ++c) {
				r.vocs.push_back(voc);
			}
			i += len;
		}
		if (r.vocs.empty()) {
			bool before = false;
			if (trigPos != SIZE_MAX) {
				for (size_t i = 0; i < trigPos && !before; ++i) {
					before = vocAt(tok, i).second > 0;
				}
			}
			r.why = before ? "self_offer" : "no_voc";
			return r;
		}
		if (static_cast<int32_t>(r.vocs.size()) > maxCount) {
			r.vocs.resize(static_cast<size_t>(maxCount));
		}

		// level hint, anywhere on the line, from tokens not used as counts
		for (size_t i = 0; i < tok.size() && r.minLevel == 0; ++i) {
			if (used[i]) {
				continue;
			}
			std::string t = tok[i];
			if (s_lfg.levelWords.contains(t) && i + 1 < tok.size()) {
				t = tok[i + 1];
				++i;
			} else {
				for (const auto &w : s_lfg.levelWords) {  // "lvl300"
					if (t.size() > w.size() && t.starts_with(w) && (t[w.size()] >= '0' && t[w.size()] <= '9')) {
						t = t.substr(w.size());
						break;
					}
				}
			}
			std::string core = t;
			while (!core.empty() && core.front() == '+') {
				core.erase(core.begin());
			}
			while (!core.empty() && core.back() == '+') {
				core.pop_back();
			}
			if (const size_t dash = core.find('-'); dash != std::string::npos && dash > 0) {
				const std::string a = core.substr(0, dash), b = core.substr(dash + 1);
				if (allDigits(a) && allDigits(b) && plausibleLevel(toInt(a)) && plausibleLevel(toInt(b))) {
					r.minLevel = static_cast<uint32_t>(std::min(toInt(a), toInt(b)));
					r.maxLevel = static_cast<uint32_t>(std::max(toInt(a), toInt(b)));
				}
				continue;
			}
			if (allDigits(core) && plausibleLevel(toInt(core))) {
				r.minLevel = static_cast<uint32_t>(toInt(core));
			}
		}
		if (r.minLevel > 0 && r.maxLevel == 0) {
			r.maxLevel = r.minLevel * 3 / 2;
		}
		r.lfg = true;
		return r;
	}

	std::string joinVocs(const std::vector<std::string> &v) {
		std::string s;
		for (const auto &x : v) {
			if (!s.empty()) {
				s += ',';
			}
			s += x;
		}
		return s;
	}

	std::string heardLog(const std::string &text) {
		std::string s = text.substr(0, 100);
		std::ranges::replace(s, '\'', '`');
		std::ranges::replace(s, '\n', ' ');
		return s;
	}

	std::string fillLine(std::string line, const std::string &player, const std::string &bot, const std::string &voc, uint32_t level, const std::string &town) {
		auto sub = [&line](const std::string &key, const std::string &val) {
			for (size_t p = line.find(key); p != std::string::npos; p = line.find(key, p + val.size())) {
				line.replace(p, key.size(), val);
			}
		};
		sub("%player", player);
		sub("%bot", bot);
		sub("%voc", voc);
		sub("%level", std::to_string(level));
		sub("%town", town.empty() ? std::string("town") : town);
		return line;
	}

	Phrase phraseOf(const std::string &s) {
		Phrase p;
		std::istringstream in(lfgLower(s));
		std::string w;
		while (in >> w) {
			p.push_back(w);
		}
		return p;
	}

} // namespace

void BotEngine::loadLfgTalk() {
	s_lfg = LfgTalk {};
	s_lfgPending.clear();
	s_lfgPlayerRate.clear();
	s_lfgChannelLast.clear();
	s_lfgCnt = LfgCounters {};
	const std::string path = "data/bot_chat/lfg_talk.json";
	std::ifstream file(path);
	if (!file.is_open()) {
		s_lfgOn = false;
		g_logger().warn("[LFG] {} not found: World Chat team-finding is off", path);
		return;
	}
	nlohmann::json doc;
	try {
		file >> doc;
	} catch (const nlohmann::json::exception &e) {
		s_lfgOn = false;
		g_logger().error("[LFG] {} does not parse ({}): World Chat team-finding is off", path, e.what());
		return;
	}
	if (doc.contains("_meta") && doc["_meta"].is_object()) {
		const auto &m = doc["_meta"];
		auto num = [&m](const char* k, int64_t def) { return m.contains(k) && m[k].is_number_integer() ? m[k].get<int64_t>() : def; };
		s_lfg.enabled = !m.contains("enabled") || !m["enabled"].is_boolean() || m["enabled"].get<bool>();
		if (m.contains("channels") && m["channels"].is_array()) {
			s_lfg.channels.clear();
			for (const auto &c : m["channels"]) {
				if (c.is_number_integer()) {
					s_lfg.channels.push_back(static_cast<uint16_t>(c.get<int32_t>()));
				}
			}
		}
		s_lfg.maxPerLine = static_cast<int32_t>(std::clamp<int64_t>(num("max_per_line", 4), 1, 8));
		s_lfg.maxBotsPerPlayer = static_cast<int32_t>(std::clamp<int64_t>(num("max_bots_per_player", 4), 1, 16));
		s_lfg.playerCooldownMs = std::clamp<int64_t>(num("player_cooldown_sec", 60), 0, 3600) * 1000;
		s_lfg.playerPerHour = static_cast<int32_t>(std::clamp<int64_t>(num("player_per_hour", 10), 1, 1000));
		s_lfg.channelGapMs = std::clamp<int64_t>(num("channel_gap_sec", 3), 0, 600) * 1000;
		s_lfg.maxLevelRatio = static_cast<int32_t>(std::clamp<int64_t>(num("max_level_ratio", 3), 0, 100));
		s_lfg.pmDelayMinMs = static_cast<int32_t>(std::clamp<int64_t>(num("pm_delay_min_ms", 2500), 0, 60000));
		s_lfg.pmDelayMaxMs = static_cast<int32_t>(std::clamp<int64_t>(num("pm_delay_max_ms", 6000), s_lfg.pmDelayMinMs, 60000));
		s_lfg.pmStaggerMs = static_cast<int32_t>(std::clamp<int64_t>(num("pm_stagger_ms", 2500), 0, 60000));
	}
	if (doc.contains("words") && doc["words"].is_object()) {
		const auto &w = doc["words"];
		auto strings = [&w](const char* k) {
			std::vector<std::string> out;
			if (w.contains(k) && w[k].is_array()) {
				for (const auto &x : w[k]) {
					if (x.is_string() && !x.get<std::string>().empty()) {
						out.push_back(lfgLower(x.get<std::string>()));
					}
				}
			}
			return out;
		};
		for (const auto &s : strings("trigger")) {
			s_lfg.trigger.push_back(phraseOf(s));
		}
		for (const auto &s : strings("trigger_after")) {
			s_lfg.triggerAfter.push_back(phraseOf(s));
		}
		for (const auto &s : strings("not_lfg")) {
			s_lfg.notLfg.insert(s);
		}
		for (const auto &s : strings("level_words")) {
			s_lfg.levelWords.insert(s);
		}
	}
	size_t badVoc = 0;
	if (doc.contains("vocations") && doc["vocations"].is_object()) {
		for (auto it = doc["vocations"].begin(); it != doc["vocations"].end(); ++it) {
			const std::string v = it.value().is_string() ? lfgLower(it.value().get<std::string>()) : std::string();
			if (parseVocShorthand(v) == 0) {
				++badVoc;
				g_logger().warn("[LFG] lfg_talk vocation '{}' -> '{}': not ek|ed|ms|rp|mk, skipped", it.key(), v);
				continue;
			}
			s_lfg.vocations[lfgLower(it.key())] = v;
		}
	}
	if (doc.contains("numbers") && doc["numbers"].is_object()) {
		for (auto it = doc["numbers"].begin(); it != doc["numbers"].end(); ++it) {
			if (it.value().is_number_integer()) {
				s_lfg.numbers[lfgLower(it.key())] = it.value().get<int32_t>();
			}
		}
	}
	if (doc.contains("lines") && doc["lines"].is_object()) {
		for (auto it = doc["lines"].begin(); it != doc["lines"].end(); ++it) {
			if (!it.value().is_array()) {
				continue;
			}
			auto &v = s_lfg.lines[it.key()];
			for (const auto &l : it.value()) {
				if (l.is_string() && !l.get<std::string>().empty()) {
					v.push_back(l.get<std::string>());
				}
			}
		}
	}
	s_lfg.loaded = true;
	s_lfgOn = s_lfg.enabled;
	g_logger().info("[LFG] talk loaded triggers={}+{} vocations={} (bad {}) joined_lines={} channels={} switch={} limits: per_line={} per_player={} cooldown={}s hour={} channel_gap={}s",
		s_lfg.trigger.size(), s_lfg.triggerAfter.size(), s_lfg.vocations.size(), badVoc,
		s_lfg.lines.contains("joined") ? s_lfg.lines["joined"].size() : 0, s_lfg.channels.size(), s_lfgOn ? "on" : "off",
		s_lfg.maxPerLine, s_lfg.maxBotsPerPlayer, s_lfg.playerCooldownMs / 1000, s_lfg.playerPerHour, s_lfg.channelGapMs / 1000);
}

bool BotEngine::lfgHear(uint32_t playerId, uint16_t channelId, const std::string &text) {
	if (!s_lfg.loaded || !s_lfgOn) {
		return false;  // off = exactly the pre-#451 behaviour (the router sees every line)
	}
	if (std::ranges::find(s_lfg.channels, channelId) == s_lfg.channels.end()) {
		return false;
	}
	const LfgParse in = lfgParse(text);
	if (!in.lfg) {
		return false;  // not a team request: say nothing, log nothing (World Chat is busy)
	}
	const auto player = g_game().getPlayerByID(playerId);
	if (!player || player->isRemoved() || player->isBotPlayer()) {
		return false;
	}
	++s_lfgCnt.heard;
	const int64_t nowMs = OTSYS_TIME();
	const std::string head = fmt::format("[LFG] heard player='{}' lvl={} chan={} text='{}' vocs={} hint={}", player->getName(), player->getLevel(), channelId,
		heardLog(text), joinVocs(in.vocs), in.minLevel > 0 ? fmt::format("{}-{}", in.minLevel, in.maxLevel) : std::string("-"));
	auto none = [&](const std::string &why) {
		++s_lfgCnt.none;
		s_lfgLastOutcome = fmt::format("{} -> none why={}", head, why);
		// a flood of refused lines must not flood the journal: at most one `none` per second
		if (nowMs - s_lfgLastNoneLogMs >= 1000) {
			s_lfgLastNoneLogMs = nowMs;
			g_logger().info("{}", s_lfgLastOutcome);
		}
		return true;  // still an LFG line: the trade router stays out of it
	};

	if (player->getSkull() == SKULL_RED || player->getSkull() == SKULL_BLACK) {
		return none("murderer");
	}
	if (const auto party = player->getParty(); party && party->getLeader() != player) {
		return none("not_leader");
	}
	// per-player limits
	auto &rate = s_lfgPlayerRate[playerId];
	while (!rate.hour.empty() && nowMs - rate.hour.front() > kHourMs) {
		rate.hour.pop_front();
	}
	if (rate.lastMs > 0 && nowMs - rate.lastMs < s_lfg.playerCooldownMs) {
		return none(fmt::format("cooldown left={}s", (s_lfg.playerCooldownMs - (nowMs - rate.lastMs) + 999) / 1000));
	}
	if (static_cast<int32_t>(rate.hour.size()) >= s_lfg.playerPerHour) {
		return none("rate_hour");
	}
	// per-channel gap (several players at once)
	if (const auto it = s_lfgChannelLast.find(channelId); it != s_lfgChannelLast.end() && nowMs - it->second < s_lfg.channelGapMs) {
		return none("channel_rate");
	}
	// bots this player already leads
	int32_t have = 0;
	for (const auto &[guid, leaderId] : s_partyLeaderId) {
		have += leaderId == playerId ? 1 : 0;
	}
	const int32_t slots = s_lfg.maxBotsPerPlayer - have;
	if (slots <= 0) {
		return none(fmt::format("party_full have={}", have));
	}
	// the hint may not be far from the player's own level (no level-20 summoning a level-500 escort)
	const uint32_t lvl = player->getLevel();
	if (in.minLevel > 0 && s_lfg.maxLevelRatio > 0
	    && (in.minLevel > lvl * static_cast<uint32_t>(s_lfg.maxLevelRatio) || in.maxLevel * static_cast<uint32_t>(s_lfg.maxLevelRatio) < lvl)) {
		return none(fmt::format("level_hint_far ratio={}", s_lfg.maxLevelRatio));
	}

	std::vector<std::string> want = in.vocs;
	if (static_cast<int32_t>(want.size()) > slots) {
		want.resize(static_cast<size_t>(slots));
	}
	rate.lastMs = nowMs;
	rate.hour.push_back(nowMs);
	s_lfgChannelLast[channelId] = nowMs;
	if (s_lfgPlayerRate.size() > 1024) {
		std::erase_if(s_lfgPlayerRate, [&](const auto &kv) { return nowMs - kv.second.lastMs > kHourMs; });
	}

	// The existing party command, once per wanted bot: a missing vocation does not undo the others.
	const std::string range = in.minLevel > 0 ? fmt::format(" [{},{}]", in.minLevel, in.maxLevel) : std::string();
	std::vector<uint32_t> got;
	std::string firstFail;
	for (const auto &voc : want) {
		std::unordered_set<uint32_t> before;
		for (const auto &[guid, leaderId] : s_partyLeaderId) {
			if (leaderId == playerId) {
				before.insert(guid);
			}
		}
		const std::string msg = executeCommand("*", fmt::format("party create {} {}{} near", playerId, voc, range));
		bool added = false;
		for (const auto &[guid, leaderId] : s_partyLeaderId) {
			if (leaderId == playerId && !before.contains(guid)) {
				got.push_back(guid);
				added = true;
			}
		}
		if (!added && firstFail.empty()) {
			firstFail = fmt::format("{}: {}", voc, msg.substr(0, 120));
		}
	}
	if (got.empty()) {
		return none(fmt::format("no_bots msg='{}'", heardLog(firstFail)));
	}

	// one PM per recruit, after a typing delay, staggered
	std::string names;
	const auto linesIt = s_lfg.lines.find("joined");
	int64_t at = nowMs + uniform_random(s_lfg.pmDelayMinMs, s_lfg.pmDelayMaxMs);
	for (const uint32_t guid : got) {
		const BotState* b = getBotState(guid);
		if (!b) {
			continue;
		}
		const auto bp = b->getPlayer();
		const uint32_t blvl = bp ? bp->getLevel() : b->cachedLevel;
		const std::string voc = vocShortName(getBaseVocation(b->vocationId));
		if (!names.empty()) {
			names += ", ";
		}
		names += fmt::format("{}({} {})", b->name, voc, blvl);
		if (linesIt != s_lfg.lines.end() && !linesIt->second.empty()) {
			const auto &pool = linesIt->second;
			LfgPending p;
			p.fireAtMs = at;
			p.botGuid = guid;
			p.playerId = playerId;
			p.line = fillLine(pool[uniform_random(0, static_cast<int32_t>(pool.size()) - 1)], player->getName(), b->name, voc, blvl, b->townName);
			s_lfgPending.push_back(std::move(p));
			at += uniform_random(s_lfg.pmStaggerMs / 2, s_lfg.pmStaggerMs * 3 / 2 + 1);
		}
	}
	++s_lfgCnt.recruited;
	s_lfgCnt.bots += got.size();
	s_lfgLastOutcome = fmt::format("{} -> recruited n={}/{} bots={}{}", head, got.size(), in.vocs.size(), names,
		firstFail.empty() ? std::string() : fmt::format(" short='{}'", heardLog(firstFail)));
	g_logger().info("{}", s_lfgLastOutcome);
	return true;
}

void BotEngine::tickLfg(int64_t nowMs) {
	if (s_lfgPending.empty()) [[likely]] {
		return;
	}
	for (auto it = s_lfgPending.begin(); it != s_lfgPending.end();) {
		if (nowMs < it->fireAtMs) {
			++it;
			continue;
		}
		const LfgPending p = std::move(*it);
		it = s_lfgPending.erase(it);
		const auto target = g_game().getPlayerByID(p.playerId);
		BotState* b = getBotState(p.botGuid);
		const auto bp = b ? b->getPlayer() : nullptr;
		const auto lIt = s_partyLeaderId.find(p.botGuid);
		const char* why = !target || target->isRemoved() ? "player_gone"
			: (!bp || bp->isRemoved()) ? "bot_gone"
			: (lIt == s_partyLeaderId.end() || lIt->second != p.playerId) ? "left_party"
			: nullptr;
		if (why) {
			++s_lfgCnt.dropped;
			g_logger().info("[LFG] dropped bot_guid={} player_id={} why={}", p.botGuid, p.playerId, why);
			continue;
		}
		target->sendPrivateMessage(bp, TALKTYPE_PRIVATE_FROM, p.line);
		++s_lfgCnt.sent;
		g_logger().info("[LFG] sent bot='{}' player='{}' via=pm line='{}'", b->name, target->getName(), heardLog(p.line));
	}
}

std::string BotEngine::lfgCommand(const std::string &argsIn) {
	std::string args = argsIn;
	while (!args.empty() && args.front() == ' ') {
		args.erase(args.begin());
	}
	if (args == "on" || args == "off") {
		s_lfgOn = args == "on" && s_lfg.loaded;
		g_logger().info("[LFG] switch {}", s_lfgOn ? "on" : "off");
		return fmt::format("[LFG] switch {}{}", s_lfgOn ? "on" : "off", s_lfg.loaded ? "" : " (lfg_talk.json not loaded)");
	}
	if (args.empty() || args == "status") {
		return fmt::format("[LFG] switch={} loaded={} channels={} heard={} recruited={} bots={} none={} sent={} dropped={} pending={} players_tracked={} | last: {}",
			s_lfgOn ? "on" : "off", s_lfg.loaded ? 1 : 0, s_lfg.channels.size(), s_lfgCnt.heard, s_lfgCnt.recruited, s_lfgCnt.bots,
			s_lfgCnt.none, s_lfgCnt.sent, s_lfgCnt.dropped, s_lfgPending.size(), s_lfgPlayerRate.size(),
			s_lfgLastOutcome.empty() ? std::string("-") : s_lfgLastOutcome);
	}
	// test hook: `hear <player name>;<text>` = that player's line in the first listed channel (World Chat)
	if (args.rfind("hear ", 0) == 0) {
		const std::string rest = args.substr(5);
		const size_t semi = rest.find(';');
		if (semi == std::string::npos) {
			return "usage: lfg hear <player>;<text>";
		}
		const auto player = g_game().getPlayerByName(rest.substr(0, semi));
		if (!player) {
			return "[LFG] hear: no such player online";
		}
		if (player->isBotPlayer()) {
			return "[LFG] hear: bots never recruit bots";
		}
		const uint16_t channel = s_lfg.channels.empty() ? 3 : s_lfg.channels.front();
		s_lfgLastOutcome.clear();
		const bool lfg = lfgHear(player->getID(), channel, rest.substr(semi + 1));
		if (!lfg) {
			const LfgParse in = lfgParse(rest.substr(semi + 1));
			return fmt::format("[LFG] hear: not LFG ({}) -- the trade router would get it", s_lfgOn ? (in.lfg ? "ok" : in.why) : "switch off");
		}
		return s_lfgLastOutcome.empty() ? "[LFG] hear: handled" : s_lfgLastOutcome;
	}
	if (args.rfind("parse ", 0) == 0) {
		const LfgParse in = lfgParse(args.substr(6));
		return fmt::format("[LFG] parse '{}' -> lfg={} why={} vocs={} level={}", heardLog(args.substr(6)), in.lfg ? 1 : 0, in.why.empty() ? "-" : in.why,
			joinVocs(in.vocs), in.minLevel > 0 ? fmt::format("{}-{}", in.minLevel, in.maxLevel) : std::string("-"));
	}
	// regression table: one journal line per case, summary returned
	if (args == "parsecheck") {
		struct Case {
			const char* text;
			const char* vocs;  // "" = not LFG
			uint32_t minLevel;
			uint32_t maxLevel;
		};
		static const std::array<Case, 30> kCases { {
			{ "looking for ed, ms", "ed,ms", 0, 0 },
			{ "lf ek for hunt", "ek", 0, 0 },
			{ "need sd ms", "ms", 0, 0 },
			{ "lf 2 ek 300+", "ek,ek", 300, 450 },
			{ "LF EK ED MS RP", "ek,ed,ms,rp", 0, 0 },
			{ "lf ek, ed, ms, rp, em", "ek,ed,ms,rp", 0, 0 },
			{ "lf 2 eds lvl 150", "ed,ed", 150, 225 },
			{ "lf knight and druid 200-250", "ek,ed", 200, 250 },
			{ "need a blocker 100+ for gs", "ek", 100, 150 },
			{ "looking for sorc and pally", "ms,rp", 0, 0 },
			{ "lf monk 500+", "mk", 500, 750 },
			{ "lf 300 ek", "ek", 300, 450 },
			{ "lf ek x2", "ek,ek", 0, 0 },
			{ "lf 2ek", "ek,ek", 0, 0 },
			{ "lf elite knight", "ek", 0, 0 },
			{ "ek ed needed for 300+ hunt", "ek,ed", 300, 450 },
			{ "any ed? need heals", "ed", 0, 0 },
			{ "lfm ed, lvl300", "ed", 300, 450 },
			{ "lf two rps", "rp,rp", 0, 0 },
			{ "lf ek ed ms rp ek ek", "ek,ed,ms,rp", 0, 0 },
			// not LFG: the router or nobody gets these
			{ "lf boh", "", 0, 0 },
			{ "need 100 sd", "", 0, 0 },
			{ "wts ms set", "", 0, 0 },
			{ "lf ms set", "", 0, 0 },
			{ "ek 300 lf team", "", 0, 0 },
			{ "im ek lfg", "", 0, 0 },
			{ "lf druid for guild", "", 0, 0 },
			{ "hi all", "", 0, 0 },
			{ "selling sd runes", "", 0, 0 },
			{ "ed ms ek rp", "", 0, 0 },
		} };
		int32_t pass = 0;
		std::string fails;
		for (const auto &c : kCases) {
			const LfgParse in = lfgParse(c.text);
			const std::string got = in.lfg ? joinVocs(in.vocs) : std::string();
			const bool ok = got == c.vocs && (!in.lfg || (in.minLevel == c.minLevel && in.maxLevel == c.maxLevel));
			pass += ok ? 1 : 0;
			g_logger().info("[LFG] parsecheck '{}' -> lfg={} why={} vocs={} level={}-{} {}", c.text, in.lfg ? 1 : 0, in.why.empty() ? "-" : in.why,
				got.empty() ? "-" : got, in.minLevel, in.maxLevel, ok ? "PASS" : "FAIL");
			if (!ok) {
				fails += fmt::format(" '{}'", c.text);
			}
		}
		g_logger().info("[LFG] parsecheck {}/{} pass", pass, kCases.size());
		return fmt::format("[LFG] parsecheck {}/{} pass{}", pass, kCases.size(), fails.empty() ? std::string() : " FAIL:" + fails);
	}
	return "usage: lfg [on|off|status] | hear <player>;<text> | parse <text> | parsecheck";
}
