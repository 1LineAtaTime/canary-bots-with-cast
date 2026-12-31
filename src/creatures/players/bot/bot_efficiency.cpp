/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// Bot efficiency in every fight (kernel bot_efficiency.hpp). config.lua holds one number per area; every bot of an
// area uses that percentage of its turns to attack, heal, drink, raise the magic shield or taunt.
//
// mayAct() is asked where the action is about to go out, turnLost() earlier, to save the work of choosing a spell.
// At 100 everywhere neither of them touches a map or a random number.
//
// Not asked, on purpose: a player's "heal me" order, sparring, haste, buffs, focus and virtue spells, magic walls,
// equipment, food, looting, walking and the tasks of events and raids. The weapon keeps hitting.
//
// State is private to this file.

#include "creatures/players/bot/bot_engine_impl.hpp"

namespace {
	using botefficiency::Kind;

	enum class Area : uint8_t {
		RAID,
		EVENT,
		PVP,
		TEAM_PLAYER, // a team with a real player in it
		TEAM,
		HUNT, // alone against monsters
		COUNT
	};
	constexpr size_t AREAS = static_cast<size_t>(Area::COUNT);
	constexpr std::array<const char*, AREAS> AREA_NAMES { "raid", "event", "pvp", "teamplayer", "team", "hunt" };
	constexpr std::array<const char*, botefficiency::KINDS> KIND_NAMES { "attack", "heal", "potion", "shield", "taunt" };
	constexpr int64_t JOURNAL_MS = 10 * 60'000;
	constexpr int64_t SAMPLE_GAP_MS = 1000;

	/** The numbers for fights outside events and raids; those two keep theirs in their own files. */
	struct FightKey {
		Area area;
		ConfigKey_t key;
		const char* name;
	};
	const std::array<FightKey, 4> FIGHT_KEYS { {
		{ Area::HUNT, BOT_HUNT_EFFICIENCY_PCT, "botHuntEfficiencyPct" },
		{ Area::TEAM, BOT_TEAM_HUNT_EFFICIENCY_PCT, "botTeamHuntEfficiencyPct" },
		{ Area::TEAM_PLAYER, BOT_TEAM_HUNT_WITH_PLAYER_EFFICIENCY_PCT, "botTeamHuntWithPlayerEfficiencyPct" },
		{ Area::PVP, BOT_PVP_EFFICIENCY_PCT, "botPvpEfficiencyPct" },
	} };

	std::array<int32_t, AREAS> s_pct {}; // as configured, 0 = not read yet (raid and event are not kept here)
	std::array<int32_t, AREAS> s_testPct {}; // /cavebot efficiency set, 0 = none
	std::unordered_map<uint32_t, int32_t> s_testBots; // /cavebot <bot> efficiency
	std::array<int64_t, FIGHT_KEYS.size()> s_toldRaw {}; // the number that was already reported as out of range
	bool s_active = false; // some number is below 100
	int64_t s_readMs = 0;

	std::unordered_map<uint32_t, botefficiency::Turns> s_turns;
	struct Count {
		uint64_t used = 0, lost = 0;
	};
	std::array<std::array<Count, botefficiency::KINDS>, AREAS> s_count {};

	/** What the number does to the fights, per area and percentage: bots at 100 are the yardstick. */
	struct Figures {
		int64_t fightMs = 0, below50Ms = 0, below25Ms = 0;
		uint64_t casts = 0, deaths = 0, stuck = 0, stale = 0;
		int32_t lowest = 100;
	};
	std::map<std::pair<Area, int32_t>, Figures> s_figures;
	struct Sample {
		int64_t at = 0, struckAt = 0;
	};
	std::unordered_map<uint32_t, Sample> s_samples;
	int64_t s_figuresSince = 0, s_journalAt = 0;

	void readNumbers(int64_t now) {
		s_readMs = now;
		bool below = !s_testBots.empty();
		for (size_t i = 0; i < FIGHT_KEYS.size(); ++i) {
			const auto &[area, key, name] = FIGHT_KEYS[i];
			const int64_t raw = g_configManager().getNumber(key);
			const int32_t pct = botefficiency::clamp(raw, botefficiency::FIGHT_LEAST);
			if (raw != pct && s_toldRaw[i] != raw) {
				botlog::warn("[EFFICIENCY] {} = {} is outside {}-{}, using {}", name, raw, botefficiency::FIGHT_LEAST, botefficiency::FULL, pct);
			}
			s_toldRaw[i] = raw;
			s_pct[static_cast<size_t>(area)] = pct;
			below = below || pct < botefficiency::FULL || s_testPct[static_cast<size_t>(area)] != 0;
		}
		s_active = below || BotEngine::eventBelowFull() || g_configManager().getNumber(BOT_WARZONE_EFFICIENCY_PCT) < botefficiency::FULL
			|| g_configManager().getNumber(BOT_DEEP_WARZONE_EFFICIENCY_PCT) < botefficiency::FULL;
		if (s_active && s_figuresSince == 0) {
			s_figuresSince = s_journalAt = now;
		}
	}
	bool active(int64_t now) {
		if (now - s_readMs >= 1000 || s_readMs == 0) {
			readNumbers(now);
		}
		return s_active;
	}
	bool isPlayer(const std::shared_ptr<Creature> &c) {
		return c && c->getPlayer();
	}
	/** A real player is in the party. An open invitation does not count. */
	bool playerInTeam(Party &party) {
		const auto real = [](const std::shared_ptr<Player> &p) { return p && !p->isBotPlayer(); };
		return real(party.getLeader()) || std::ranges::any_of(party.getMembers(), real);
	}
	double perMinute(double v, int64_t ms) {
		return ms > 0 ? v * 60000.0 / static_cast<double>(ms) : 0.0;
	}
	std::string figuresLine(const std::pair<Area, int32_t> &key, const Figures &f) {
		return fmt::format("area={} pct={} fightMin={:.1f} castsPerMin={:.1f} below50={:.1f}s/min below25={:.1f}s/min lowest={}% deaths={} stuck={} stale={}", AREA_NAMES[static_cast<size_t>(key.first)], key.second,
		                   static_cast<double>(f.fightMs) / 60000.0, perMinute(static_cast<double>(f.casts), f.fightMs), perMinute(static_cast<double>(f.below50Ms) / 1000.0, f.fightMs),
		                   perMinute(static_cast<double>(f.below25Ms) / 1000.0, f.fightMs), f.lowest, f.deaths, f.stuck, f.stale);
	}
	std::string turnsLine(size_t area) {
		std::string out;
		for (size_t k = 0; k < botefficiency::KINDS; ++k) {
			const auto &c = s_count[area][k];
			if (const uint64_t all = c.used + c.lost) {
				out += fmt::format(" {}={}/{} ({}%)", KIND_NAMES[k], c.used, all, (c.used * 100 + all / 2) / all);
			}
		}
		return out.empty() ? out : fmt::format("area={} turns used:{}", AREA_NAMES[area], out);
	}
	/** Which area this bot fights in now, and its number. `foe`: whom the action is aimed at, if anybody. */
	std::pair<Area, int32_t> efficiencyOf(const BotEngine &e, const BotState &bot, const std::shared_ptr<Player> &player, const std::shared_ptr<Creature> &foe) {
		const auto with = [&](Area area, int32_t pct) {
			if (const auto it = s_testBots.find(bot.guid); it != s_testBots.end()) {
				pct = it->second;
			} else if (const int32_t test = s_testPct[static_cast<size_t>(area)]) {
				pct = test;
			}
			return std::pair { area, pct };
		};
		if (const int32_t pct = e.raidEfficiencyOf(bot.guid)) {
			return with(Area::RAID, pct);
		}
		if (const int32_t pct = e.eventEfficiencyOf(bot.guid)) {
			return with(Area::EVENT, pct);
		}
		const bool hunted = (bot.state == BotAIState::COMBAT || bot.state == BotAIState::FLEEING) && bot.attackerId > 0 && g_game().getPlayerByID(bot.attackerId) != nullptr;
		if (isPlayer(foe) || (!foe && (hunted || bot.state == BotAIState::PK_ATTACK || isPlayer(player->getAttackedCreature())))) {
			return with(Area::PVP, s_pct[static_cast<size_t>(Area::PVP)]);
		}
		const auto &party = player->getParty();
		const Area area = party && playerInTeam(*party) ? Area::TEAM_PLAYER : (bot.partyHuntId > 0 || (party && party->getMemberCount() > 0) ? Area::TEAM : Area::HUNT);
		return with(area, s_pct[static_cast<size_t>(area)]);
	}
} // namespace

/** True: the bot does it now. False: it lets this turn pass, the caller does nothing. */
bool BotEngine::mayAct(BotState &bot, Kind kind, const std::shared_ptr<Creature> &foe) {
	const int64_t now = OTSYS_TIME();
	if (!active(now)) {
		return true;
	}
	const auto player = bot.getPlayer();
	if (!player || isSparring(bot.guid) || !isInFight(bot, player)) {
		return true;
	}
	const auto [area, pct] = efficiencyOf(*this, bot, player, foe);
	auto it = s_turns.find(bot.guid);
	if (it == s_turns.end()) {
		if (pct >= botefficiency::FULL) {
			return true;
		}
		it = s_turns.try_emplace(bot.guid).first;
	}
	bool fresh = false;
	const bool may = botefficiency::mayAct(it->second, kind, pct, now, [] { return static_cast<int32_t>(uniform_random(1, 100)); }, fresh);
	if (fresh) {
		auto &count = s_count[static_cast<size_t>(area)][static_cast<size_t>(kind)];
		++(may ? count.used : count.lost);
		if (!may) {
			castLog(bot, fmt::format("EFFICIENCY: lets a turn pass ({}, {}%)", KIND_NAMES[static_cast<size_t>(kind)], pct));
			if (kind == Kind::ATTACK) {
				// the hunt gives a target up after some seconds without damage: a turn it let pass is not one of them
				if (const auto hp = s_targetHpTracker.find(bot.guid); hp != s_targetHpTracker.end()) {
					hp->second.second += botefficiency::TURN_MS[static_cast<size_t>(Kind::ATTACK)];
				}
			}
		}
	}
	return may;
}

/** Only looks: the bot is letting a turn of this kind pass. */
bool BotEngine::turnLost(const BotState &bot, Kind kind) {
	if (s_turns.empty()) {
		return false;
	}
	const auto it = s_turns.find(bot.guid);
	return it != s_turns.end() && botefficiency::turnLost(it->second, kind, OTSYS_TIME());
}

uint64_t BotEngine::raidTurnsLost() {
	uint64_t n = 0;
	for (const auto &c : s_count[static_cast<size_t>(Area::RAID)]) {
		n += c.lost;
	}
	return n;
}
uint64_t BotEngine::eventTurnsLost() {
	uint64_t n = 0;
	for (const auto &c : s_count[static_cast<size_t>(Area::EVENT)]) {
		n += c.lost;
	}
	return n;
}

/** From the heal slot of every awake bot (200 ms). Measures only while some number is below 100. */
void BotEngine::efficiencySample(const BotState &bot) {
	const int64_t now = OTSYS_TIME();
	if (!active(now)) {
		return;
	}
	const auto player = bot.getPlayer();
	auto &s = s_samples[bot.guid];
	const int64_t dt = now - s.at;
	const bool struck = bot.lastAttackTime != s.struckAt;
	s.at = now;
	s.struckAt = bot.lastAttackTime;
	if (!player || player->getHealth() <= 0 || dt > SAMPLE_GAP_MS || (bot.huntTargetId == 0 && bot.attackerId == 0 && !player->getAttackedCreature())) {
		return;
	}
	auto &f = s_figures[efficiencyOf(*this, bot, player, nullptr)];
	const auto hp = static_cast<int32_t>(static_cast<int64_t>(player->getHealth()) * 100 / std::max(1, player->getMaxHealth()));
	f.fightMs += dt;
	f.below50Ms += hp < 50 ? dt : 0;
	f.below25Ms += hp < 25 ? dt : 0;
	f.lowest = std::min(f.lowest, hp);
	f.casts += struck ? 1 : 0;
}
void BotEngine::efficiencyNote(const BotState &bot, EfficiencyNote what) {
	const auto player = bot.getPlayer();
	if (!player || !active(OTSYS_TIME())) {
		return;
	}
	auto &f = s_figures[efficiencyOf(*this, bot, player, nullptr)];
	switch (what) {
		case EfficiencyNote::DEATH:
			f.deaths++;
			break;
		case EfficiencyNote::STUCK:
			f.stuck++;
			break;
		case EfficiencyNote::STALE:
			f.stale++;
			break;
	}
}
/** Every 60 s; writes every ten minutes while some number is below 100. */
void BotEngine::efficiencyJournal() {
	const int64_t now = OTSYS_TIME();
	if (!active(now) || now - s_journalAt < JOURNAL_MS) {
		return;
	}
	s_journalAt = now;
	for (const auto &[key, f] : s_figures) {
		botlog::debug("[EFFICIENCY] {} (since {} min)", figuresLine(key, f), (now - s_figuresSince) / 60000);
	}
	for (size_t a = 0; a < AREAS; ++a) {
		if (const auto line = turnsLine(a); !line.empty()) {
			botlog::debug("[EFFICIENCY] {}", line);
		}
	}
}

std::string BotEngine::efficiencyCommand(const std::string &arg) {
	const int64_t now = OTSYS_TIME();
	if (arg == "reset") {
		s_figures.clear();
		s_count = {};
		s_figuresSince = s_journalAt = now;
		return "efficiency: figures cleared.";
	}
	if (arg.rfind("set ", 0) == 0) {
		const size_t sp = arg.find(' ', 4);
		const std::string name = arg.substr(4, sp == std::string::npos ? std::string::npos : sp - 4);
		const std::string value = sp == std::string::npos ? "" : arg.substr(sp + 1);
		for (const auto &k : FIGHT_KEYS) {
			if (name != AREA_NAMES[static_cast<size_t>(k.area)]) {
				continue;
			}
			const int32_t pct = std::atoi(value.c_str());
			if (value != "off" && pct <= 0) {
				break;
			}
			s_testPct[static_cast<size_t>(k.area)] = value == "off" ? 0 : botefficiency::clamp(pct);
			readNumbers(now);
			return value == "off" ? fmt::format("efficiency {}: {}% from config.lua again.", name, s_pct[static_cast<size_t>(k.area)])
			                      : fmt::format("efficiency {}: {}% until the restart or 'off'.", name, s_testPct[static_cast<size_t>(k.area)]);
		}
		return "usage: /cavebot efficiency set hunt|team|teamplayer|pvp <percent>|off";
	}
	if (!arg.empty() && arg != "status") {
		return "usage: /cavebot efficiency [status|reset|set hunt|team|teamplayer|pvp <percent>|off]";
	}
	readNumbers(now);
	std::string out = "Bot efficiency (percent of their turns that bots use):";
	for (const auto &k : FIGHT_KEYS) {
		const auto a = static_cast<size_t>(k.area);
		out += fmt::format("\n  {} = {}{}", k.name, s_pct[a], s_testPct[a] != 0 ? fmt::format(" (test: {})", s_testPct[a]) : "");
	}
	out += fmt::format("\n  events: {}\n  warzones 1-3 = {}, warzones 4-6 = {}", eventEfficiencyText(), botefficiency::clamp(g_configManager().getNumber(BOT_WARZONE_EFFICIENCY_PCT)),
	                   botefficiency::clamp(g_configManager().getNumber(BOT_DEEP_WARZONE_EFFICIENCY_PCT)));
	for (const auto &[guid, pct] : s_testBots) {
		const auto it = guidToIndex_.find(guid);
		out += fmt::format("\n  test: {} = {}", it != guidToIndex_.end() ? bots_[it->second].name : std::to_string(guid), pct);
	}
	if (!s_active) {
		return out + "\nEverything is at 100: nothing is measured.";
	}
	out += fmt::format("\nSince {} min:", (now - s_figuresSince) / 60000);
	for (const auto &[key, f] : s_figures) {
		out += "\n  " + figuresLine(key, f);
	}
	for (size_t a = 0; a < AREAS; ++a) {
		if (const auto line = turnsLine(a); !line.empty()) {
			out += "\n  " + line;
		}
	}
	return out;
}
/** `/cavebot <bot> efficiency <percent>|off`: tests only, whatever it does. */
std::string BotEngine::efficiencyBotCommand(const BotState &bot, const std::string &arg) {
	const int32_t pct = std::atoi(arg.c_str());
	if (arg == "off") {
		s_testBots.erase(bot.guid);
	} else if (pct > 0) {
		s_testBots[bot.guid] = botefficiency::clamp(pct);
	} else {
		return "usage: /cavebot <bot> efficiency <percent>|off";
	}
	readNumbers(OTSYS_TIME());
	return arg == "off" ? fmt::format("Bot '{}': efficiency of its area again.", bot.name) : fmt::format("Bot '{}': efficiency {}% until the restart or 'off'.", bot.name, s_testBots[bot.guid]);
}
